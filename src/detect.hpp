// 自動クロップの検出部。OBS にも Qt にも依存しない（単体でテストできる）。
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace autocrop {

// 残す範囲。right / bottom は「その手前まで」（含まない）。
struct Rect {
	int left = 0;
	int top = 0;
	int right = 0;
	int bottom = 0;

	int width() const { return right - left; }
	int height() const { return bottom - top; }
	bool operator==(const Rect &o) const
	{
		return left == o.left && top == o.top && right == o.right && bottom == o.bottom;
	}
};

enum class Kind {
	BlackBorder, // 黒枠を除いた範囲
	Window,      // デスクトップ上のウィンドウの中身
	Full,        // クロップなし
};

enum Side : uint8_t {
	SideLeft = 1,
	SideTop = 2,
	SideRight = 4,
	SideBottom = 8,
};

struct Candidate {
	Rect rect;
	Kind kind = Kind::Full;
	uint8_t unsure = 0; // 境目があいまいな辺（Side の OR）
};

struct Result {
	std::vector<Candidate> candidates; // 先頭が第一候補
	bool tooDark = false;              // ほぼ真っ暗で判定できない
};

// 複数フレームを重ねて、画素ごとの最大・最小・平均を持つ。
class Accumulator {
public:
	void reset(int width, int height);
	// BGRA 8bit。大きさが reset と違うフレームは呼び出し側で弾くこと。
	void add(const uint8_t *bgra, size_t linesize);

	int width() const { return w_; }
	int height() const { return h_; }
	int frames() const { return frames_; }

	Result detect() const;

private:
	int w_ = 0;
	int h_ = 0;
	int frames_ = 0;
	std::vector<uint8_t> max_;  // 画素ごとの max(R,G,B) の時間方向の最大
	std::vector<uint8_t> min_;  // 同、最小
	std::vector<uint32_t> sum_; // B,G,R の合計（平均画像用）
};

} // namespace autocrop
