// テストから呼ぶための薄い C API
#include "../src/detect.hpp"
#include <cstring>
extern "C" {
void *ac_new(int w, int h)
{
	auto *a = new autocrop::Accumulator;
	a->reset(w, h);
	return a;
}
void ac_add(void *p, const uint8_t *d, size_t s)
{
	static_cast<autocrop::Accumulator *>(p)->add(d, s);
}
int ac_detect(void *p, int *out, int cap)
{
	auto r = static_cast<autocrop::Accumulator *>(p)->detect();
	int n = 0;
	for (auto &c : r.candidates) {
		if (n >= cap)
			break;
		int v[] = {c.rect.left, c.rect.top, c.rect.right, c.rect.bottom, int(c.kind), c.unsure};
		std::memcpy(out + n * 6, v, sizeof v);
		n++;
	}
	return r.tooDark ? -n : n;
}
void ac_free(void *p)
{
	delete static_cast<autocrop::Accumulator *>(p);
}
}
