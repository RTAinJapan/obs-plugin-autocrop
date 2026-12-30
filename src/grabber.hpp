// クロップ前の映像をメモリに読み出す。
#pragma once

#include <obs.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

struct Frame {
	int width = 0;
	int height = 0;
	std::vector<uint8_t> bgra; // 1 行 = width * 4
};
using FramePtr = std::shared_ptr<const Frame>;

class Grabber {
public:
	// callback は OBS の描画スレッドから呼ばれる
	explicit Grabber(std::function<void(FramePtr)> callback);
	~Grabber();
	Grabber(const Grabber &) = delete;
	Grabber &operator=(const Grabber &) = delete;

	bool attach(obs_source_t *cropFilter);
	void detach();
	bool attached() const { return attached_; }

	// シーンの中身（入力の切り替えなど）の変化を取り込む。UI スレッドから時々呼ぶ。
	void refresh();

	// 直接入力ソースのときだけ使う補助フィルタ。フィルタ一覧から隠すために使う。
	obs_source_t *probe() const { return probe_; }

	static void registerProbe();
	static void removeStaleProbes();

private:
	friend struct Probe;

	void capture(const std::function<void()> &draw, uint32_t width, uint32_t height);
	static void renderClone(void *param, uint32_t, uint32_t);
	OBSSourceAutoRelease makeClone() const;

	std::function<void(FramePtr)> callback_;
	OBSWeakSourceAutoRelease crop_;
	bool attached_ = false;

	std::mutex cloneMutex_;
	OBSSourceAutoRelease clone_;
	OBSSourceAutoRelease probe_;

	// 以下は描画スレッドだけが触る
	gs_texrender_t *render_ = nullptr;
	gs_stagesurf_t *stage_ = nullptr;
	uint32_t stageWidth_ = 0;
	uint32_t stageHeight_ = 0;
	bool staged_ = false;
	uint64_t lastTime_ = 0;
};
