#include "crop-bar.hpp"
#include "zoom-window.hpp"

#include <obs-module.h>

#include <QHBoxLayout>
#include <QVBoxLayout>

#include <algorithm>
#include <chrono>
#include <cstring>

using namespace autocrop;

namespace {

constexpr int sampleFrames = 30; // 毎秒 15 枚なので約 2 秒
// 描画が重くて 30 枚そろわないときは、この時間で集まった分だけで判定する
constexpr auto sampleTime = std::chrono::milliseconds(2500);
constexpr int minimumFrames = 6;

QString text(const char *key)
{
	return QString::fromUtf8(obs_module_text(key));
}

// 一覧の項目が持つ OBSSource を取り出す。型の登録は OBS 本体側にあるので中身のポインタを読み、
// OBS に実在するソースと照合してから使う。
OBSSource sourceOf(const QListWidgetItem *item)
{
	if (!item)
		return nullptr;
	const QVariant value = item->data(Qt::UserRole);
	if (!value.isValid() || value.metaType().sizeOf() != sizeof(obs_source_t *) || !value.constData())
		return nullptr;
	struct Search {
		obs_source_t *pointer;
		OBSSource found;
	} search{*static_cast<obs_source_t *const *>(value.constData()), nullptr};
	obs_enum_all_sources(
		[](void *param, obs_source_t *source) {
			auto *s = static_cast<Search *>(param);
			if (source != s->pointer)
				return true;
			s->found = source;
			return false;
		},
		&search);
	return search.found;
}

bool isCropFilter(obs_source_t *source)
{
	const char *id = source ? obs_source_get_unversioned_id(source) : nullptr;
	return id && strcmp(id, "crop_filter") == 0;
}

} // namespace

void CropBar::install(QWidget *dialog)
{
	if (!dialog->inherits("OBSBasicFilters") || dialog->findChild<QWidget *>(QStringLiteral("autoCropBar")))
		return;
	auto *layout = dialog->findChild<QVBoxLayout *>(QStringLiteral("propertiesLayout"));
	auto *filters = dialog->findChild<QListWidget *>(QStringLiteral("effectFilters"));
	if (!layout || !filters) {
		blog(LOG_WARNING,
		     "[obs-plugin-autocrop] filter dialog layout not recognized; auto crop is unavailable");
		return;
	}
	auto *bar = new CropBar(dialog, filters);
	layout->insertWidget(0, bar);
}

CropBar::CropBar(QWidget *dialog, QListWidget *filters) : QWidget(dialog), filters_(filters)
{
	setObjectName(QStringLiteral("autoCropBar"));

	detect_ = new QPushButton(text("Detect"), this);
	detect_->setToolTip(text("DetectTip"));
	next_ = new QPushButton(text("Next"), this);
	next_->setToolTip(text("NextTip"));
	restore_ = new QPushButton(text("Restore"), this);
	restore_->setToolTip(text("RestoreTip"));
	magnify_ = new QPushButton(text("Magnify"), this);
	magnify_->setToolTip(text("MagnifyTip"));
	magnify_->setCheckable(true);
	status_ = new QLabel(this);
	status_->setWordWrap(true);

	auto *buttons = new QHBoxLayout;
	for (QPushButton *button : {detect_, next_, restore_, magnify_}) {
		button->setAutoDefault(false);
		buttons->addWidget(button);
	}
	buttons->addStretch(1);
	auto *layout = new QVBoxLayout(this);
	layout->addLayout(buttons);
	layout->addWidget(status_);

	zoom_ = new ZoomWindow(dialog, [this](Side side, int delta) { nudge(side, delta); });
	zoom_->onVisibleChanged = [this]() {
		magnify_->setChecked(zoom_->isVisible());
		updateGrabber();
	};

	connect(detect_, &QPushButton::clicked, this, [this]() { startDetection(); });
	connect(next_, &QPushButton::clicked, this, [this]() {
		if (!candidates_.empty())
			applyCandidate((candidate_ + 1) % candidates_.size());
	});
	connect(restore_, &QPushButton::clicked, this, [this]() { restore(); });
	connect(magnify_, &QPushButton::clicked, this, [this](bool on) { zoom_->setVisible(on); });

	// 一覧の入れ替え中に呼ばれるので、OBS 側の処理が終わってから読む
	auto later = [this]() {
		QTimer::singleShot(0, this, [this]() { followSelection(); });
	};
	connect(filters, &QListWidget::currentItemChanged, this, later);
	connect(filters, &QListWidget::itemSelectionChanged, this, later);
	connect(filters->model(), &QAbstractItemModel::rowsInserted, this, [this]() { hideProbe(); });

	refresh_.setInterval(1000);
	connect(&refresh_, &QTimer::timeout, this, [this]() {
		if (grabber_)
			grabber_->refresh();
	});
	reload_.setInterval(120);
	reload_.setSingleShot(true);
	connect(&reload_, &QTimer::timeout, this, [this]() {
		OBSSourceAutoRelease crop = obs_weak_source_get_source(crop_);
		if (crop)
			obs_source_update_properties(crop);
	});
	timeout_.setInterval(6000);
	timeout_.setSingleShot(true);
	connect(&timeout_, &QTimer::timeout, this, [this]() {
		stopDetection();
		updateGrabber();
		setStatus(text("NoVideo"), true);
	});

	hide();
	later();
}

CropBar::~CropBar()
{
	zoom_->onVisibleChanged = nullptr;
	release();
}

void CropBar::release()
{
	stopDetection();
	grabber_.reset();
	refresh_.stop();
	reload_.stop();
	crop_ = nullptr;
}

// ---------------------------------------------------------------------------
// 選択中のフィルタ
// ---------------------------------------------------------------------------

void CropBar::followSelection()
{
	if (!filters_)
		return;
	OBSSource source = sourceOf(filters_->currentItem());
	if (grabber_ && grabber_->probe() && source == grabber_->probe())
		return; // 補助フィルタの追加で一瞬選択が移っただけ
	if (!isCropFilter(source))
		source = nullptr;

	OBSSourceAutoRelease current = obs_weak_source_get_source(crop_);
	if (source && current == source) {
		show();
		return;
	}

	release();
	candidates_.clear();
	before_.reset();
	width_ = height_ = 0;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		latest_ = nullptr;
	}
	next_->setEnabled(false);
	restore_->setEnabled(false);
	zoom_->setUnsure(0);
	setStatus({});
	if (!source) {
		zoom_->hide();
		hide();
		return;
	}
	crop_ = obs_source_get_weak_source(source);
	show();
	updateGrabber();
}

void CropBar::hideProbe()
{
	if (!filters_ || !grabber_ || !grabber_->probe())
		return;
	QListWidgetItem *cropItem = nullptr;
	OBSSourceAutoRelease crop = obs_weak_source_get_source(crop_);
	bool hidden = false;
	for (int i = 0; i < filters_->count(); i++) {
		QListWidgetItem *item = filters_->item(i);
		const OBSSource source = sourceOf(item);
		if (source && source == grabber_->probe()) {
			item->setHidden(true);
			hidden = true;
		} else if (source && source == crop) {
			cropItem = item;
		}
	}
	if (hidden && cropItem)
		filters_->setCurrentItem(cropItem);
}

void CropBar::updateGrabber()
{
	const bool zoomed = zoom_ && zoom_->isVisible();
	bool detecting;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		wantsImage_ = zoomed;
		detecting = detecting_;
	}
	OBSSourceAutoRelease crop = obs_weak_source_get_source(crop_);
	if (!crop || !(zoomed || detecting)) {
		grabber_.reset();
		refresh_.stop();
		return;
	}
	if (grabber_)
		return;
	grabber_ = std::make_unique<Grabber>([this](FramePtr frame) { onFrame(std::move(frame)); });
	if (!grabber_->attach(crop)) {
		grabber_.reset();
		return;
	}
	refresh_.start();
	if (grabber_->probe()) {
		// OBS が一覧に項目を足すのは、この後のイベント処理の中
		QTimer::singleShot(0, this, [this]() { hideProbe(); });
		QTimer::singleShot(50, this, [this]() { hideProbe(); });
	}
}

// ---------------------------------------------------------------------------
// フレーム
// ---------------------------------------------------------------------------

void CropBar::onFrame(FramePtr frame)
{
	bool post = false;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (detecting_ && queue_.size() < 4) {
			queue_.push_back(frame);
			wake_.notify_one();
		}
		latest_ = std::move(frame);
		if (wantsImage_ && !posted_)
			post = posted_ = true;
	}
	if (post)
		QMetaObject::invokeMethod(this, [this]() { showFrame(); }, Qt::QueuedConnection);
}

void CropBar::showFrame()
{
	FramePtr frame;
	{
		std::lock_guard<std::mutex> lock(mutex_);
		posted_ = false;
		frame = latest_;
	}
	if (!frame || !zoom_->isVisible())
		return;
	width_ = frame->width;
	height_ = frame->height;
	// フィルタ画面の数値を直接いじった場合もここで追従する
	zoom_->setFrame(frame, currentRect());
}

// ---------------------------------------------------------------------------
// 検出
// ---------------------------------------------------------------------------

void CropBar::startDetection()
{
	stopDetection();
	{
		std::lock_guard<std::mutex> lock(mutex_);
		detecting_ = true;
		cancel_ = false;
	}
	updateGrabber();
	if (!grabber_) {
		stopDetection();
		setStatus(text("NoVideo"), true);
		return;
	}
	detect_->setEnabled(false);
	next_->setEnabled(false);
	setStatus(text("Detecting"));
	timeout_.start();

	worker_ = std::thread([this]() {
		Accumulator accumulator;
		const auto started = std::chrono::steady_clock::now();
		while (accumulator.frames() < sampleFrames) {
			if (accumulator.frames() >= minimumFrames &&
			    std::chrono::steady_clock::now() - started > sampleTime)
				break;
			FramePtr frame;
			{
				std::unique_lock<std::mutex> lock(mutex_);
				wake_.wait(lock, [this]() { return cancel_ || !queue_.empty(); });
				if (cancel_)
					return;
				frame = std::move(queue_.front());
				queue_.pop_front();
			}
			if (frame->width != accumulator.width() || frame->height != accumulator.height())
				accumulator.reset(frame->width, frame->height);
			accumulator.add(frame->bgra.data(), size_t(frame->width) * 4);
		}
		Result result = accumulator.detect();
		const int width = accumulator.width(), height = accumulator.height();
		std::lock_guard<std::mutex> lock(mutex_);
		if (cancel_)
			return;
		QMetaObject::invokeMethod(
			this, [this, result, width, height]() { finishDetection(result, width, height); },
			Qt::QueuedConnection);
	});
}

void CropBar::stopDetection()
{
	{
		std::lock_guard<std::mutex> lock(mutex_);
		cancel_ = true;
		detecting_ = false;
		queue_.clear();
	}
	wake_.notify_all();
	if (worker_.joinable())
		worker_.join();
	timeout_.stop();
	detect_->setEnabled(true);
}

void CropBar::finishDetection(const Result &result, int width, int height)
{
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (!detecting_)
			return; // 取り消し済み
	}
	stopDetection();
	updateGrabber();
	width_ = width;
	height_ = height;
	candidates_ = result.candidates;

	for (size_t i = 0; i < candidates_.size(); i++) {
		const Candidate &c = candidates_[i];
		blog(LOG_INFO,
		     "[obs-plugin-autocrop] candidate %zu: left %d top %d right %d bottom %d (kind %d, unsure %d)", i,
		     c.rect.left, c.rect.top, width - c.rect.right, height - c.rect.bottom, int(c.kind), c.unsure);
	}
	if (result.tooDark || candidates_.empty()) {
		candidates_.clear();
		setStatus(text("TooDark"), true);
		return;
	}
	if (!before_)
		before_ = readSettings();
	restore_->setEnabled(true);
	applyCandidate(0);
	if (zoom_->isVisible())
		zoom_->autoPosition();
}

void CropBar::applyCandidate(size_t index)
{
	candidate_ = index;
	const Candidate &c = candidates_[index];
	applyRect(c.rect, true);
	next_->setEnabled(candidates_.size() > 1);
	zoom_->setUnsure(c.unsure);

	const char *key = c.kind == Kind::BlackBorder ? "FoundBlack"
			  : c.kind == Kind::Window    ? "FoundWindow"
						      : "FoundFull";
	QString message = text(key);
	if (c.kind != Kind::Full)
		message += QStringLiteral("  %1×%2").arg(c.rect.width()).arg(c.rect.height());
	if (candidates_.size() > 1)
		message += QStringLiteral("  ") + text("Candidate").arg(index + 1).arg(candidates_.size());
	if (c.unsure) {
		QStringList sides;
		if (c.unsure & SideLeft)
			sides << text("Left");
		if (c.unsure & SideTop)
			sides << text("Top");
		if (c.unsure & SideRight)
			sides << text("Right");
		if (c.unsure & SideBottom)
			sides << text("Bottom");
		message += QStringLiteral("\n") + text("Unsure").arg(sides.join(text("Separator")));
	}
	setStatus(message, c.unsure != 0);
}

// ---------------------------------------------------------------------------
// クロップの値
// ---------------------------------------------------------------------------

CropBar::Settings CropBar::readSettings() const
{
	Settings s;
	OBSSourceAutoRelease crop = obs_weak_source_get_source(crop_);
	if (!crop)
		return s;
	OBSDataAutoRelease data = obs_source_get_settings(crop);
	s.relative = obs_data_get_bool(data, "relative");
	s.left = int(obs_data_get_int(data, "left"));
	s.top = int(obs_data_get_int(data, "top"));
	s.right = int(obs_data_get_int(data, "right"));
	s.bottom = int(obs_data_get_int(data, "bottom"));
	s.cx = int(obs_data_get_int(data, "cx"));
	s.cy = int(obs_data_get_int(data, "cy"));
	return s;
}

void CropBar::writeSettings(const Settings &s, bool reloadNow)
{
	OBSSourceAutoRelease crop = obs_weak_source_get_source(crop_);
	if (!crop)
		return;
	OBSDataAutoRelease data = obs_data_create();
	obs_data_set_int(data, "left", s.left);
	obs_data_set_int(data, "top", s.top);
	if (s.relative) {
		obs_data_set_int(data, "right", s.right);
		obs_data_set_int(data, "bottom", s.bottom);
	} else {
		obs_data_set_int(data, "cx", s.cx);
		obs_data_set_int(data, "cy", s.cy);
	}
	obs_source_update(crop, data);
	if (reloadNow)
		obs_source_update_properties(crop);
	else
		reload_.start(); // ホイールを回している間は、数値欄の作り直しをまとめる
}

Rect CropBar::currentRect() const
{
	const Settings s = readSettings();
	if (s.relative)
		return {s.left, s.top, width_ - s.right, height_ - s.bottom};
	return {s.left, s.top, s.left + s.cx, s.top + s.cy};
}

void CropBar::applyRect(const Rect &rect, bool reloadNow)
{
	Settings s = readSettings();
	s.left = rect.left;
	s.top = rect.top;
	s.right = width_ - rect.right;
	s.bottom = height_ - rect.bottom;
	s.cx = rect.width();
	s.cy = rect.height();
	writeSettings(s, reloadNow);
	zoom_->setRect(rect);
}

void CropBar::nudge(Side side, int delta)
{
	if (!width_ || !height_)
		return;
	if (!before_) {
		before_ = readSettings();
		restore_->setEnabled(true);
	}
	Rect rect = currentRect();
	switch (side) {
	case SideLeft:
		rect.left = std::clamp(rect.left + delta, 0, std::max(0, rect.right - 1));
		break;
	case SideTop:
		rect.top = std::clamp(rect.top + delta, 0, std::max(0, rect.bottom - 1));
		break;
	case SideRight:
		rect.right = std::clamp(rect.right - delta, std::min(width_, rect.left + 1), width_);
		break;
	case SideBottom:
		rect.bottom = std::clamp(rect.bottom - delta, std::min(height_, rect.top + 1), height_);
		break;
	}
	applyRect(rect, false);
}

void CropBar::restore()
{
	if (!before_)
		return;
	writeSettings(*before_, true);
	before_.reset();
	restore_->setEnabled(false);
	zoom_->setUnsure(0);
	if (width_ && height_)
		zoom_->setRect(currentRect());
	setStatus(text("Restored"));
}

void CropBar::setStatus(const QString &message, bool warning)
{
	status_->setText(warning ? QStringLiteral("⚠ ") + message : message);
	status_->setStyleSheet(warning ? QStringLiteral("color: #ffb020;") : QString());
	status_->setVisible(!message.isEmpty());
}
