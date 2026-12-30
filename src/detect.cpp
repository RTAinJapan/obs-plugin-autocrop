#include "detect.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <functional>

namespace autocrop {

namespace {

inline uint8_t max3(uint8_t a, uint8_t b, uint8_t c)
{
	return std::max(a, std::max(b, c));
}

// よくあるゲーム画面の縦横比。ウィンドウ候補の優先順位付けにだけ使う。
bool knownAspect(const Rect &r)
{
	static const double ratios[] = {4.0 / 3, 16.0 / 9,  16.0 / 10, 3.0 / 2, 10.0 / 9, 8.0 / 7,
					5.0 / 4, 16.0 / 15, 1.0,       3.0 / 4, 9.0 / 16, 21.0 / 9};
	if (r.width() <= 0 || r.height() <= 0)
		return false;
	const double a = double(r.width()) / r.height();
	const double tolerance = std::max(0.004, 1.5 / std::min(r.width(), r.height()));
	for (double ratio : ratios) {
		if (std::fabs(a / ratio - 1.0) < tolerance)
			return true;
	}
	return false;
}

int percentile(const std::vector<uint32_t> &hist, double p)
{
	uint64_t total = 0;
	for (uint32_t n : hist)
		total += n;
	const double limit = p * double(total);
	uint64_t seen = 0;
	for (size_t i = 0; i < hist.size(); i++) {
		seen += hist[i];
		if (double(seen) >= limit)
			return int(i);
	}
	return int(hist.size()) - 1;
}

// ---------------------------------------------------------------------------
// 黒枠
// ---------------------------------------------------------------------------

struct BlackDetector {
	const int w, h;
	const std::vector<uint8_t> &maxImage;    // 時間方向の最大
	const std::vector<uint16_t> &meanImage8; // 平均の 8 倍（端数を残すため）

	int maxThreshold = 0;
	int meanThreshold = 0;
	bool noisy = false;

	bool content(int x, int y) const
	{
		const size_t i = size_t(y) * w + x;
		return maxImage[i] > maxThreshold || meanImage8[i] > meanThreshold;
	}

	// 端から数えて pos 本目の線の画素を順に渡す
	template<typename F> void line(Side side, const Rect &area, int pos, F f) const
	{
		if (side == SideLeft || side == SideRight) {
			const int x = side == SideLeft ? area.left + pos : area.right - 1 - pos;
			for (int y = area.top; y < area.bottom; y++)
				f(x, y);
		} else {
			const int y = side == SideTop ? area.top + pos : area.bottom - 1 - pos;
			for (int x = area.left; x < area.right; x++)
				f(x, y);
		}
	}

	bool darkLine(Side side, const Rect &area, int pos) const
	{
		int total = 0, dark = 0;
		line(side, area, pos, [&](int x, int y) {
			total++;
			dark += maxImage[size_t(y) * w + x] < 56;
		});
		return total > 0 && dark >= total * 0.97;
	}

	// 黒枠は端から端まで同じ明るさ。暗い壁紙のグラデーションは場所によって変わる。
	bool evenLine(Side side, const Rect &area, int pos) const
	{
		constexpr int parts = 12;
		std::vector<int> values;
		line(side, area, pos, [&](int x, int y) { values.push_back(meanImage8[size_t(y) * w + x]); });
		const size_t size = values.size() / parts;
		if (size < 8)
			return true;
		std::vector<int> mids;
		for (int i = 0; i < parts; i++) {
			auto from = values.begin() + ptrdiff_t(i * size);
			std::nth_element(from, from + ptrdiff_t(size / 2), from + ptrdiff_t(size));
			mids.push_back(from[ptrdiff_t(size / 2)]);
		}
		// タスクバーの端やゲーム画面が一部にかかる分は、明るい側から 2 つまで除く
		std::sort(mids.begin(), mids.end());
		return mids[parts - 3] - mids[0] <= 3 * 8;
	}

	// 外周の暗い線だけから、黒の明るさとノイズの幅を見積もる
	bool calibrate(const Rect &area)
	{
		struct Sample {
			std::vector<uint32_t> histMax = std::vector<uint32_t>(256);
			std::vector<uint32_t> histMean = std::vector<uint32_t>(256 * 8);
			int mid = 0;
			double grain = 0; // 隣の画素との差の平均。ノイズなら大きく、なだらかな色なら小さい
		};
		std::vector<Sample> samples;
		for (Side side : {SideLeft, SideTop, SideRight, SideBottom}) {
			Sample sample;
			bool any = false;
			for (int pos = 0; pos < 6; pos++) {
				if (!darkLine(side, area, pos) || !evenLine(side, area, pos))
					continue;
				any = true;
				line(side, area, pos, [&](int x, int y) {
					const size_t i = size_t(y) * w + x;
					sample.histMax[maxImage[i]]++;
					sample.histMean[std::min<int>(meanImage8[i], 256 * 8 - 1)]++;
				});
				if (pos >= 1)
					break; // 1 辺につき外側の 2 本で足りる
			}
			if (any) {
				int previous = -1, n = 0;
				line(side, area, 1, [&](int x, int y) {
					const int v = maxImage[size_t(y) * w + x];
					if (previous >= 0 && std::abs(v - previous) < 24) {
						sample.grain += std::abs(v - previous);
						n++;
					}
					previous = v;
				});
				sample.grain /= std::max(1, n);
				sample.mid = percentile(sample.histMax, 0.5);
				samples.push_back(std::move(sample));
			}
		}
		if (samples.empty())
			return false;

		// 一番暗い辺に合わせる。暗いタスクバーなど、黒枠でない辺を混ぜない。
		int darkest = 255;
		for (const Sample &sample : samples)
			darkest = std::min(darkest, sample.mid);
		std::vector<uint32_t> histMax(256), histMean(256 * 8);
		double grain = 0;
		for (const Sample &sample : samples) {
			if (sample.mid > darkest + 4)
				continue;
			grain = std::max(grain, sample.grain);
			for (size_t i = 0; i < histMax.size(); i++)
				histMax[i] += sample.histMax[i];
			for (size_t i = 0; i < histMean.size(); i++)
				histMean[i] += sample.histMean[i];
		}

		// 端の線にタスクバーの端などが少し混ざっていても、ノイズの幅に数えない
		const int maxMid = percentile(histMax, 0.5), meanMid = percentile(histMean, 0.5);
		for (size_t i = maxMid + 16; i < histMax.size(); i++)
			histMax[i] = 0;
		for (size_t i = meanMid + 16 * 8; i < histMean.size(); i++)
			histMean[i] = 0;
		const int maxHigh = percentile(histMax, 0.98), meanHigh = percentile(histMean, 0.98);
		noisy = maxHigh - maxMid >= 2 && grain > 0.2;
		// 暗いだけのタスクバーやゲーム内の帯を黒枠と取り違えない
		if (maxMid > (noisy ? 40 : 20))
			return false;
		maxThreshold = std::min(maxHigh + (noisy ? 2 + (maxHigh - maxMid) : 3), 72);
		meanThreshold = std::min(meanHigh + (noisy ? 8 + (meanHigh - meanMid) : 10), 72 * 8);
		return true;
	}

	double fraction(Side side, const Rect &area, int pos) const
	{
		int total = 0, lit = 0;
		line(side, area, pos, [&](int x, int y) {
			total++;
			lit += content(x, y);
		});
		return total ? double(lit) / total : 0.0;
	}

	double level(Side side, const Rect &area, int pos) const
	{
		uint64_t total = 0, sum = 0;
		line(side, area, pos, [&](int x, int y) {
			total++;
			sum += meanImage8[size_t(y) * w + x];
		});
		return total ? double(sum) / total : 0.0;
	}

	// 1 辺について、中身が始まるまでの本数を返す。見つからなければ -1。
	int scan(Side side, const Rect &area, bool &unsure) const
	{
		const int length = (side == SideLeft || side == SideRight) ? area.width() : area.height();
		constexpr double minimum = 0.006;
		constexpr int look = 10;

		std::vector<double> f(length);
		for (int i = 0; i < length; i++)
			f[i] = fraction(side, area, i);

		int start = -1;
		for (int i = 0; i < length; i++) {
			if (f[i] < minimum)
				continue;
			// 端に出る 1〜3 本のゴミ線は中身とみなさない
			int hits = 0, n = 0;
			for (int k = i; k < std::min(length, i + look); k++, n++)
				hits += f[k] >= minimum;
			if (hits * 10 >= n * 7) {
				start = i;
				break;
			}
		}
		if (start < 0)
			return -1;

		// ゴミ線が中身のすぐ外にあると hits を満たすので、間に黒い線があれば内側へ寄せる
		for (int k = std::min(length - 1, start + 3); k > start; k--) {
			if (f[k] < minimum) {
				start = k + 1;
				break;
			}
		}

		auto peak = [&](int from, int to) {
			double best = 0;
			for (int k = from; k < std::min(length, to); k++)
				best = std::max(best, f[k]);
			return best;
		};

		const double atEdge = peak(start, start + 5);
		double inside = 0;
		int n = 0;
		for (int k = start + 5; k < std::min(length, start + 45); k++, n++)
			inside += f[k];
		inside = n ? inside / n : atEdge;
		unsure = start > 0 && (atEdge < 0.12 || atEdge < inside * 0.45);

		// アナログや拡大縮小でにじんだ線は、半分より暗ければ切る側に入れる
		if (start > 0 && !unsure) {
			const double base = level(side, area, std::max(0, start - 3));
			double solid = 0;
			for (int k = start + 3; k < std::min(length, start + 7); k++)
				solid = std::max(solid, level(side, area, k) - base);
			for (int moved = 0; moved < 3 && start + 1 < length; moved++) {
				if (level(side, area, start) - base >= solid * 0.5)
					break;
				start++;
			}
		}
		return start;
	}

	bool detect(const Rect &area, Rect &out, uint8_t &unsure)
	{
		out = area;
		unsure = 0;
		if (!calibrate(area))
			return true;

		// 上下と左右を交互に。片方が決まるともう片方の割合が正確になる。
		for (int pass = 0; pass < 3; pass++) {
			const Rect before = out;
			for (Side side : {SideTop, SideBottom, SideLeft, SideRight}) {
				Rect range = area;
				if (side == SideTop || side == SideBottom) {
					range.left = out.left;
					range.right = out.right;
				} else {
					range.top = out.top;
					range.bottom = out.bottom;
				}
				bool vague = false;
				const int n = scan(side, range, vague);
				if (n < 0)
					return false;
				switch (side) {
				case SideLeft:
					out.left = area.left + n;
					break;
				case SideRight:
					out.right = area.right - n;
					break;
				case SideTop:
					out.top = area.top + n;
					break;
				case SideBottom:
					out.bottom = area.bottom - n;
					break;
				}
				unsure = uint8_t(vague ? unsure | side : unsure & ~side);
			}
			if (out.width() < 16 || out.height() < 16)
				return false;
			if (out == before)
				break;
		}
		return true;
	}
};

// ---------------------------------------------------------------------------
// デスクトップ上のウィンドウ
// ---------------------------------------------------------------------------

struct WindowDetector {
	const int w, h;
	const std::vector<uint8_t> &mean; // 平均画像 BGR
	const std::vector<uint8_t> &maxImage;
	const std::vector<uint8_t> &minImage;

	// 縦線 x は「x-1 と x の間」。各列を縦に積算。横線も同様。
	std::vector<int> vertical, horizontal, active;

	int diff(size_t a, size_t b) const
	{
		int d = 0;
		for (int c = 0; c < 3; c++)
			d = std::max(d, std::abs(int(mean[a * 3 + c]) - int(mean[b * 3 + c])));
		return d;
	}

	void prepare()
	{
		constexpr int edge = 9;
		vertical.assign(size_t(w + 1) * (h + 1), 0);
		horizontal.assign(size_t(w + 1) * (h + 1), 0);
		active.assign(size_t(w + 1) * (h + 1), 0);
		for (int y = 0; y < h; y++) {
			int run = 0, row = 0;
			for (int x = 0; x < w; x++) {
				const size_t i = size_t(y) * w + x;
				const bool v = x > 0 && diff(i, i - 1) > edge;
				const bool u = y > 0 && diff(i, i - w) > edge;
				vertical[size_t(y + 1) * (w + 1) + x] = vertical[size_t(y) * (w + 1) + x] + v;
				run += u;
				horizontal[size_t(y) * (w + 1) + x + 1] = run;
				row += maxImage[i] - minImage[i] > 20;
				active[size_t(y + 1) * (w + 1) + x + 1] = active[size_t(y) * (w + 1) + x + 1] + row;
			}
		}
	}

	double coverV(int x, int y0, int y1) const
	{
		return double(vertical[size_t(y1) * (w + 1) + x] - vertical[size_t(y0) * (w + 1) + x]) / (y1 - y0);
	}
	double coverH(int y, int x0, int x1) const
	{
		return double(horizontal[size_t(y) * (w + 1) + x1] - horizontal[size_t(y) * (w + 1) + x0]) / (x1 - x0);
	}

	// 線の濃さ。周りも同じくらいざらついている所（写真の壁紙など）は差し引く。
	double strength(bool isVertical, int pos, int a, int b) const
	{
		const int size = isVertical ? w : h;
		auto cover = [&](int p) {
			return isVertical ? coverV(p, a, b) : coverH(p, a, b);
		};
		if (pos <= 0 || pos >= size)
			return 0.75; // 画面の端に接したウィンドウ
		double around = 0;
		int n = 0;
		for (int d : {-7, -5, 5, 7}) {
			if (pos + d > 0 && pos + d < size) {
				around += cover(pos + d);
				n++;
			}
		}
		return cover(pos) - (n ? around / n : 0.0) * 0.8;
	}

	int activeIn(const Rect &r) const
	{
		auto at = [&](int x, int y) {
			return active[size_t(y) * (w + 1) + x];
		};
		return at(r.right, r.bottom) - at(r.left, r.bottom) - at(r.right, r.top) + at(r.left, r.top);
	}

	std::vector<int> lines(bool isVertical, size_t count) const
	{
		const int size = isVertical ? w : h, other = isVertical ? h : w;
		std::vector<std::pair<double, int>> scored;
		for (int p = 1; p < size; p++)
			scored.push_back({strength(isVertical, p, 0, other), p});
		std::sort(scored.begin(), scored.end(), std::greater<>());
		std::vector<int> result{0, size};
		for (size_t i = 0; i < std::min(count, scored.size()) && scored[i].first > 0.1; i++)
			result.push_back(scored[i].second);
		std::sort(result.begin(), result.end());
		return result;
	}

	// タイトルバーや枠のような「動かない、ほぼ一色の帯」か
	bool flatStrip(const Rect &r) const
	{
		if (r.width() <= 0 || r.height() <= 0)
			return false;
		const int area = r.width() * r.height();
		if (activeIn(r) > area * 0.03)
			return false;
		std::vector<uint32_t> hist[3];
		for (auto &one : hist)
			one.assign(256, 0);
		for (int y = r.top; y < r.bottom; y++)
			for (int x = r.left; x < r.right; x++)
				for (int c = 0; c < 3; c++)
					hist[c][mean[(size_t(y) * w + x) * 3 + c]]++;
		int mid[3];
		for (int c = 0; c < 3; c++)
			mid[c] = percentile(hist[c], 0.5);
		int same = 0;
		for (int y = r.top; y < r.bottom; y++) {
			for (int x = r.left; x < r.right; x++) {
				const uint8_t *p = &mean[(size_t(y) * w + x) * 3];
				same += std::abs(p[0] - mid[0]) < 14 && std::abs(p[1] - mid[1]) < 14 &&
					std::abs(p[2] - mid[2]) < 14;
			}
		}
		return same >= area * 0.6;
	}

	// 既定の配色のタイトルバーは白・灰・黒
	bool grayStrip(const Rect &r) const
	{
		int gray = 0;
		for (int y = r.top; y < r.bottom; y++) {
			for (int x = r.left; x < r.right; x++) {
				const uint8_t *p = &mean[(size_t(y) * w + x) * 3];
				gray += max3(p[0], p[1], p[2]) - std::min(p[0], std::min(p[1], p[2])) < 10;
			}
		}
		return gray >= r.width() * r.height() * 0.9;
	}

	bool goodSides(const Rect &r, double *average = nullptr) const
	{
		const double s[] = {strength(true, r.left, r.top, r.bottom), strength(true, r.right, r.top, r.bottom),
				    strength(false, r.top, r.left, r.right),
				    strength(false, r.bottom, r.left, r.right)};
		double sum = 0, worst = 1;
		for (double v : s) {
			sum += v;
			worst = std::min(worst, v);
		}
		if (average)
			*average = sum / 4;
		return worst >= 0.5;
	}

	// 線の両側の色の差（平均）
	double contrast(bool isVertical, int pos, const Rect &r) const
	{
		double sum = 0;
		int n = 0;
		for (int k = isVertical ? r.top : r.left; k < (isVertical ? r.bottom : r.right); k++, n++) {
			const size_t i = isVertical ? size_t(k) * w + pos : size_t(pos) * w + k;
			sum += diff(i, isVertical ? i - 1 : i - w);
		}
		return n ? sum / n : 0;
	}

	// 外枠・タイトルバー・メニューバーを順に外す
	int trim(Rect &r) const
	{
		int titleBars = 0;
		for (int round = 0; round < 8; round++) {
			bool changed = false;
			for (Side side : {SideLeft, SideRight, SideBottom, SideTop}) {
				const int limit = side == SideTop ? 72 : 10;
				for (int n = 1; n <= limit; n++) {
					Rect inner = r, strip = r;
					switch (side) {
					case SideLeft:
						inner.left += n;
						strip.right = inner.left;
						break;
					case SideRight:
						inner.right -= n;
						strip.left = inner.right;
						break;
					case SideTop:
						inner.top += n;
						strip.bottom = inner.top;
						break;
					case SideBottom:
						inner.bottom -= n;
						strip.top = inner.bottom;
						break;
					}
					if (inner.width() < 160 || inner.height() < 120)
						break;
					const bool isVertical = side == SideLeft || side == SideRight;
					const int pos = side == SideLeft    ? inner.left
							: side == SideRight ? inner.right
							: side == SideTop   ? inner.top
									    : inner.bottom;
					const double s = isVertical ? strength(true, pos, r.top, r.bottom)
								    : strength(false, pos, r.left, r.right);
					if (s < 0.62 || !flatStrip(strip))
						continue;
					// 色差の間引きで色がにじんだだけの線を、ウィンドウの枠と間違えて削らない
					if (n <= 2 && contrast(isVertical, pos, r) < 24)
						continue;
					// 今の形がきれいな比率なら、中の帯はゲーム側の表示とみなす
					if (n > 3 && knownAspect(r) && !knownAspect(inner))
						continue;
					r = inner;
					titleBars += side == SideTop && n >= 18;
					changed = true;
					break;
				}
			}
			if (!changed)
				break;
		}
		return titleBars;
	}

	// 暗いゲーム画面と暗いタイトルバーは境目の線が出ない。
	// 上の帯を外すとちょうどよくある比率になるなら、そこで切る。
	bool trimTitleByAspect(Rect &r) const
	{
		if (knownAspect(r))
			return false;
		double best = 0.15;
		int at = 0;
		for (int n = 20; n <= 60 && r.height() - n >= 120; n++) {
			const Rect inner{r.left, r.top + n, r.right, r.bottom};
			const double s = strength(false, inner.top, r.left, r.right);
			if (knownAspect(inner) && s > best && flatStrip({r.left, r.top, r.right, inner.top})) {
				best = s;
				at = n;
			}
		}
		r.top += at;
		return at > 0;
	}

	struct Found {
		Rect rect;
		double score = -1;
		bool titled = false;
		bool moving = false;
		bool strong = false; // 第一候補にしてよいだけの根拠がある
	};

	bool detect(Found &best)
	{
		prepare();
		const Rect all{0, 0, w, h};
		const int totalActive = activeIn(all);
		const bool moving = totalActive > w * h / 200;

		const std::vector<int> xs = lines(true, 56), ys = lines(false, 56);
		struct Scored {
			double score;
			Rect rect;
		};
		std::vector<Scored> found;
		for (size_t l = 0; l < xs.size(); l++) {
			for (size_t r = l + 1; r < xs.size(); r++) {
				if (xs[r] - xs[l] < 200)
					continue;
				for (size_t t = 0; t < ys.size(); t++) {
					if (strength(false, ys[t], xs[l], xs[r]) < 0.5)
						continue;
					for (size_t b = t + 1; b < ys.size(); b++) {
						const Rect rect{xs[l], ys[t], xs[r], ys[b]};
						if (rect.height() < 160 || rect == all)
							continue;
						double average = 0;
						if (!goodSides(rect, &average))
							continue;
						if (moving &&
						    totalActive - activeIn(rect) > std::max(totalActive * 0.02, 1500.0))
							continue;
						const double size = double(rect.width()) * rect.height() / (w * h);
						// 動きがあれば「動きを全部含む」条件で小さすぎる枠は落ちている。
						// 動きが無いときは大きい枠を優先する。
						found.push_back({average + (knownAspect(rect) ? 0.25 : 0.0) +
									 (moving ? 0.05 : 0.5) * std::sqrt(size),
								 rect});
					}
				}
			}
		}
		if (found.empty())
			return false;
		std::sort(found.begin(), found.end(),
			  [](const Scored &a, const Scored &b) { return a.score > b.score; });

		for (size_t i = 0; i < std::min<size_t>(found.size(), 40); i++) {
			Found one;
			one.rect = found[i].rect;
			one.moving = moving;
			one.titled = trim(one.rect) > 0;
			if (!one.titled)
				one.titled = trimTitleByAspect(one.rect);
			// タイトルバーが枠の外側に付いている（中身だけを直接見つけた）場合
			for (int n = 18; !one.titled && n <= 72 && one.rect.top - n >= 0; n++) {
				const Rect strip{one.rect.left, one.rect.top - n, one.rect.right, one.rect.top};
				if (strength(false, strip.top, strip.left, strip.right) > 0.6 && flatStrip(strip) &&
				    strength(true, strip.left, strip.top, strip.bottom) > 0.5 &&
				    strength(true, strip.right, strip.top, strip.bottom) > 0.5)
					one.titled = true;
			}
			const bool aspect = knownAspect(one.rect);
			one.score = found[i].score + (aspect ? 0.3 : 0) + (one.titled ? 0.3 : 0);
			const double size = double(one.rect.width()) * one.rect.height() / (double(w) * h);
			const bool spans = (one.rect.left == 0 && one.rect.right == w) ||
					   (one.rect.top == 0 && one.rect.bottom == h);
			// 動きの無い画面では、ゲーム内のメニュー枠とウィンドウの区別が難しい
			one.strong = moving ? (one.titled || aspect) : (one.titled && aspect && size > 0.1 && !spans);
			if (size > 0.97)
				continue;
			if (one.score > best.score)
				best = one;
		}
		return best.score >= 0;
	}
};

} // namespace

void Accumulator::reset(int width, int height)
{
	w_ = width;
	h_ = height;
	frames_ = 0;
	const size_t n = size_t(width) * height;
	max_.assign(n, 0);
	min_.assign(n, 255);
	sum_.assign(n * 3, 0);
}

void Accumulator::add(const uint8_t *bgra, size_t linesize)
{
	for (int y = 0; y < h_; y++) {
		const uint8_t *src = bgra + size_t(y) * linesize;
		const size_t row = size_t(y) * w_;
		uint8_t *hi = &max_[row], *lo = &min_[row];
		uint32_t *sum = &sum_[row * 3];
		for (int x = 0; x < w_; x++, src += 4, sum += 3) {
			const uint8_t v = max3(src[0], src[1], src[2]);
			hi[x] = std::max(hi[x], v);
			lo[x] = std::min(lo[x], v);
			sum[0] += src[0];
			sum[1] += src[1];
			sum[2] += src[2];
		}
	}
	frames_++;
}

Result Accumulator::detect() const
{
	Result result;
	const Rect all{0, 0, w_, h_};
	if (frames_ == 0 || w_ < 64 || h_ < 64)
		return result;

	const size_t n = size_t(w_) * h_;
	std::vector<uint8_t> mean(n * 3);
	std::vector<uint16_t> mean8(n);
	for (size_t i = 0; i < n; i++) {
		uint32_t top = 0;
		for (int c = 0; c < 3; c++) {
			mean[i * 3 + c] = uint8_t(sum_[i * 3 + c] / frames_);
			top = std::max(top, sum_[i * 3 + c]);
		}
		mean8[i] = uint16_t(uint64_t(top) * 8 / frames_);
	}

	auto push = [&](const Rect &rect, Kind kind, uint8_t unsure) {
		for (const Candidate &c : result.candidates)
			if (c.rect == rect)
				return;
		result.candidates.push_back({rect, rect == all ? Kind::Full : kind, unsure});
	};

	BlackDetector black{w_, h_, max_, mean8};
	Rect blackRect;
	uint8_t unsure = 0;
	if (!black.detect(all, blackRect, unsure)) {
		result.tooDark = true;
		push(all, Kind::Full, 0);
		return result;
	}

	WindowDetector windows{w_, h_, mean, max_, min_, {}, {}, {}};
	WindowDetector::Found window;
	const bool hasWindow = windows.detect(window);

	// ウィンドウの中がさらに黒枠付き（4:3 のゲームを 16:9 で表示など）なら、その内側
	Rect inner = window.rect;
	uint8_t innerUnsure = 0;
	bool hasInner = false;
	if (hasWindow) {
		BlackDetector inside{w_, h_, max_, mean8};
		hasInner = inside.detect(window.rect, inner, innerUnsure) && innerUnsure == 0 &&
			   !(inner == window.rect);
		// 本物の黒帯は左右・上下で対称。暗い絵の一部を黒帯と取り違えない。
		const int l = inner.left - window.rect.left, t = inner.top - window.rect.top;
		const int rr = window.rect.right - inner.right, b = window.rect.bottom - inner.bottom;
		hasInner = hasInner && std::abs(l - rr) <= 3 && std::abs(t - b) <= 3;
	}

	const bool sameAsBlack = std::abs(window.rect.left - blackRect.left) <= 2 &&
				 std::abs(window.rect.top - blackRect.top) <= 2 &&
				 std::abs(window.rect.right - blackRect.right) <= 2 &&
				 std::abs(window.rect.bottom - blackRect.bottom) <= 2;
	// 左右とも黒枠がはっきりしていれば据え置き機の映像。中の四角はゲーム側の表示とみなす。
	// ただし黒い壁紙の上のウィンドウは、タイトルバーの分だけ上がずれて見つかる。
	const bool pillars = blackRect.left > 0 && blackRect.right < w_ && !(unsure & (SideLeft | SideRight));
	const bool onBlackDesktop = std::abs(window.rect.left - blackRect.left) <= 4 &&
				    std::abs(window.rect.right - blackRect.right) <= 4 &&
				    std::abs(window.rect.bottom - blackRect.bottom) <= 4;
	// 画面の下端いっぱいに動かない明るい帯があれば、タスクバーのあるデスクトップ
	const Rect bar{0, h_ - 36, w_, h_ - 6};
	int lit = 0;
	for (int y = bar.top; y < bar.bottom; y++)
		for (int x = 0; x < w_; x++)
			lit += black.maxThreshold == 0 || black.content(x, y);
	const int barArea = bar.width() * bar.height();
	bool barLine = false;
	for (int y = h_ - 80; y <= h_ - 28 && !barLine; y++)
		barLine = windows.strength(false, y, 0, w_) > 0.6;
	const bool taskbar = barLine && lit > barArea * 0.92 && windows.activeIn(bar) < barArea * 0.03;

	bool windowFirst = hasWindow && !sameAsBlack && window.strong;
	if (windowFirst && !window.moving && !taskbar && !onBlackDesktop)
		windowFirst = false; // 動きもタスクバーも無ければ、ゲーム内のメニュー枠と見分けられない
	if (windowFirst && pillars) {
		const Rect title{window.rect.left, window.rect.top - 26, window.rect.right, window.rect.top - 4};
		windowFirst = taskbar ||
			      (window.titled && onBlackDesktop && title.top >= 0 && windows.grayStrip(title));
	}

	if (windowFirst) {
		if (hasInner)
			push(inner, Kind::Window, 0);
		push(window.rect, Kind::Window, 0);
	}
	// 3 辺以上あいまいなら、残りの 1 辺も暗い絵の途中を拾っている疑いが強い
	int vague = 0;
	for (Side side : {SideLeft, SideTop, SideRight, SideBottom})
		vague += (unsure & side) != 0;
	if (vague >= 3)
		unsure = SideLeft | SideTop | SideRight | SideBottom;

	// あいまいな辺は、ゲーム画面を削るより黒枠を残す方が安全。推定値は次の候補に回す。
	Rect safe = blackRect;
	if (unsure & SideLeft)
		safe.left = 0;
	if (unsure & SideTop)
		safe.top = 0;
	if (unsure & SideRight)
		safe.right = w_;
	if (unsure & SideBottom)
		safe.bottom = h_;
	if (unsure)
		push(safe, Kind::BlackBorder, unsure);
	push(blackRect, Kind::BlackBorder, unsure);
	// はっきりした黒枠を含んでしまう枠は、候補に出しても使い道が無い
	const bool insideBlack = window.rect.left >= blackRect.left - 2 && window.rect.top >= blackRect.top - 2 &&
				 window.rect.right <= blackRect.right + 2 && window.rect.bottom <= blackRect.bottom + 2;
	if (hasWindow && !windowFirst && !sameAsBlack && (unsure || insideBlack))
		push(window.rect, Kind::Window, 0);
	push(all, Kind::Full, 0);
	return result;
}

} // namespace autocrop
