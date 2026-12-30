#include "grabber.hpp"

#include <obs-module.h>

#include <cstring>

namespace {

constexpr const char *probeId = "autocrop_probe";
constexpr uint64_t interval = 1000000000ULL / 15;

int filterIndex(obs_source_t *parent, obs_source_t *filter)
{
	struct Search {
		obs_source_t *target;
		int index = 0;
		int found = -1;
	} search{filter};
	obs_source_enum_filters(
		parent,
		[](obs_source_t *, obs_source_t *child, void *param) {
			auto *s = static_cast<Search *>(param);
			if (child == s->target)
				s->found = s->index;
			s->index++;
		},
		&search);
	return search.found;
}

std::vector<OBSSource> filtersOf(obs_source_t *source)
{
	std::vector<OBSSource> filters;
	obs_source_enum_filters(
		source,
		[](obs_source_t *, obs_source_t *child, void *param) {
			static_cast<std::vector<OBSSource> *>(param)->emplace_back(child);
		},
		&filters);
	return filters;
}

} // namespace

// ---------------------------------------------------------------------------
// 補助フィルタ。映像はそのまま通し、通った映像の写しだけを取る。
// ---------------------------------------------------------------------------

struct Probe {
	obs_source_t *context = nullptr;
	std::mutex mutex;
	Grabber *grabber = nullptr;

	static void render(void *data, gs_effect_t *)
	{
		auto *self = static_cast<Probe *>(data);
		obs_source_t *target = obs_filter_get_target(self->context);
		obs_source_t *parent = obs_filter_get_parent(self->context);
		{
			std::lock_guard<std::mutex> lock(self->mutex);
			if (self->grabber && target && parent) {
				const uint32_t flags = obs_source_get_output_flags(target);
				const bool plain = target == parent &&
						   !(flags & (OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_ASYNC));
				self->grabber->capture(
					[&]() {
						if (plain)
							obs_source_default_render(target);
						else
							obs_source_video_render(target);
					},
					obs_source_get_base_width(target), obs_source_get_base_height(target));
			}
		}
		obs_source_skip_video_filter(self->context);
	}
};

void Grabber::registerProbe()
{
	static obs_source_info info = {};
	info.id = probeId;
	info.type = OBS_SOURCE_TYPE_FILTER;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_SRGB | OBS_SOURCE_CAP_DISABLED;
	info.get_name = [](void *) {
		return obs_module_text("ProbeName");
	};
	info.create = [](obs_data_t *, obs_source_t *source) -> void * {
		auto *probe = new Probe;
		probe->context = source;
		return probe;
	};
	info.destroy = [](void *data) {
		delete static_cast<Probe *>(data);
	};
	info.video_render = Probe::render;
	obs_register_source(&info);
}

// 使用中に OBS が落ちると、補助フィルタがシーンコレクションに残ることがある
void Grabber::removeStaleProbes()
{
	std::vector<OBSSource> stale;
	obs_enum_all_sources(
		[](void *param, obs_source_t *source) {
			const char *id = obs_source_get_id(source);
			if (id && strcmp(id, probeId) == 0)
				static_cast<std::vector<OBSSource> *>(param)->emplace_back(source);
			return true;
		},
		&stale);
	for (const OBSSource &source : stale) {
		auto *probe = static_cast<Probe *>(obs_obj_get_data(source));
		if (probe && probe->grabber)
			continue;
		if (obs_source_t *parent = obs_filter_get_parent(source))
			obs_source_filter_remove(parent, source);
	}
}

// ---------------------------------------------------------------------------

Grabber::Grabber(std::function<void(FramePtr)> callback) : callback_(std::move(callback)) {}

Grabber::~Grabber()
{
	detach();
}

// 元のシーンと同じ中身で、クロップより手前（ソース側）のフィルタだけを持つ非公開の複製。
// 複製の方を描けば、配信中の映像にも元のクロップの値にも触れずに、クロップ前の映像が手に入る。
OBSSourceAutoRelease Grabber::makeClone() const
{
	OBSSourceAutoRelease crop = obs_weak_source_get_source(crop_);
	obs_source_t *parent = crop ? obs_filter_get_parent(crop) : nullptr;
	obs_scene_t *scene = obs_group_or_scene_from_source(parent);
	if (!scene)
		return nullptr;
	const int cropIndex = filterIndex(parent, crop);
	if (cropIndex < 0)
		return nullptr;

	obs_scene_t *copy = obs_scene_duplicate(scene, "autocrop_view", OBS_SCENE_DUP_PRIVATE_REFS);
	if (!copy)
		return nullptr;
	obs_source_t *source = obs_scene_get_source(copy);
	const std::vector<OBSSource> filters = filtersOf(source);
	for (size_t i = size_t(cropIndex); i < filters.size(); i++)
		obs_source_filter_remove(source, filters[i]);
	return source;
}

bool Grabber::attach(obs_source_t *crop)
{
	detach();
	obs_source_t *parent = crop ? obs_filter_get_parent(crop) : nullptr;
	if (!parent)
		return false;
	crop_ = obs_source_get_weak_source(crop);

	if (obs_group_or_scene_from_source(parent)) {
		clone_ = makeClone();
		if (!clone_)
			return false;
		obs_add_main_render_callback(renderClone, this);
	} else {
		probe_ = obs_source_create_private(probeId, obs_module_text("ProbeName"), nullptr);
		if (!probe_)
			return false;
		obs_source_filter_add(parent, probe_);
		for (int guard = 0; guard < 64 && filterIndex(parent, probe_) > filterIndex(parent, crop); guard++)
			obs_source_filter_set_order(parent, probe_, OBS_ORDER_MOVE_UP);
		auto *probe = static_cast<Probe *>(obs_obj_get_data(probe_));
		std::lock_guard<std::mutex> lock(probe->mutex);
		probe->grabber = this;
	}
	attached_ = true;
	return true;
}

void Grabber::detach()
{
	if (attached_ && clone_)
		obs_remove_main_render_callback(renderClone, this);
	if (probe_) {
		auto *probe = static_cast<Probe *>(obs_obj_get_data(probe_));
		if (probe) {
			std::lock_guard<std::mutex> lock(probe->mutex);
			probe->grabber = nullptr;
		}
		if (obs_source_t *parent = obs_filter_get_parent(probe_))
			obs_source_filter_remove(parent, probe_);
		probe_ = nullptr;
	}
	clone_ = nullptr;
	crop_ = nullptr;
	attached_ = false;

	if (render_ || stage_) {
		obs_enter_graphics();
		gs_texrender_destroy(render_);
		gs_stagesurface_destroy(stage_);
		obs_leave_graphics();
		render_ = nullptr;
		stage_ = nullptr;
	}
	staged_ = false;
	lastTime_ = 0;
}

void Grabber::refresh()
{
	if (!attached_ || !clone_)
		return;
	OBSSourceAutoRelease next = makeClone();
	if (!next)
		return;
	{
		std::lock_guard<std::mutex> lock(cloneMutex_);
		std::swap(clone_, next);
	}
	// 古い複製は、描画スレッドを待たせないようロックの外で解放される
}

void Grabber::renderClone(void *param, uint32_t, uint32_t)
{
	auto *self = static_cast<Grabber *>(param);
	std::lock_guard<std::mutex> lock(self->cloneMutex_);
	obs_source_t *source = self->clone_;
	if (!source)
		return;
	self->capture([&]() { obs_source_video_render(source); }, obs_source_get_width(source),
		      obs_source_get_height(source));
}

void Grabber::capture(const std::function<void()> &draw, uint32_t width, uint32_t height)
{
	const uint64_t now = obs_get_video_frame_time();
	if (now == lastTime_)
		return; // 同じフレームが複数回描かれるとき（プレビューと番組など）

	// 前回コピーを頼んだ分を受け取る。1 フレーム空けるので GPU を待たせない。
	if (staged_) {
		staged_ = false;
		uint8_t *data = nullptr;
		uint32_t linesize = 0;
		if (gs_stagesurface_map(stage_, &data, &linesize)) {
			auto frame = std::make_shared<Frame>();
			frame->width = int(stageWidth_);
			frame->height = int(stageHeight_);
			const size_t row = size_t(stageWidth_) * 4;
			frame->bgra.resize(row * stageHeight_);
			for (uint32_t y = 0; y < stageHeight_; y++)
				memcpy(&frame->bgra[y * row], data + size_t(y) * linesize, row);
			gs_stagesurface_unmap(stage_);
			callback_(std::move(frame));
		}
	}

	if (!width || !height || now - lastTime_ < interval)
		return;
	lastTime_ = now;

	if (!render_)
		render_ = gs_texrender_create(GS_BGRA, GS_ZS_NONE);
	if (!stage_ || stageWidth_ != width || stageHeight_ != height) {
		gs_stagesurface_destroy(stage_);
		stage_ = gs_stagesurface_create(width, height, GS_BGRA);
		stageWidth_ = width;
		stageHeight_ = height;
	}
	if (!render_ || !stage_)
		return;

	gs_texrender_reset(render_);
	const bool linear = gs_set_linear_srgb(false);
	const bool framebuffer = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(false);
	gs_blend_state_push();
	gs_reset_blend_state();
	if (gs_texrender_begin(render_, width, height)) {
		struct vec4 black;
		vec4_set(&black, 0.0f, 0.0f, 0.0f, 1.0f);
		gs_clear(GS_CLEAR_COLOR, &black, 0.0f, 0);
		gs_ortho(0.0f, float(width), 0.0f, float(height), -100.0f, 100.0f);
		draw();
		gs_texrender_end(render_);
		gs_stage_texture(stage_, gs_texrender_get_texture(render_));
		staged_ = true;
	}
	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(framebuffer);
	gs_set_linear_srgb(linear);
}
