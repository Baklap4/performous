#include "covercrop.hh"

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace {
	/// Reads the pixels of a Bitmap as loaded from a file
	struct Pixels {
		Bitmap const& bitmap;
		unsigned bpp, stride;
		explicit Pixels(Bitmap const& b): bitmap(b), bpp(b.fmt == pix::Format::RGB ? 3 : 4), stride((b.width * bpp + 3) & ~3u) {
			if (b.fmt != pix::Format::RGB && b.fmt != pix::Format::CHAR_RGBA) throw std::logic_error("Unsupported pixel format for a cover");
		}
		unsigned char const* at(unsigned x, unsigned y) const { return bitmap.data() + std::size_t{y} * stride + std::size_t{x} * bpp; }
		/// How much two pixels differ, 0..765
		int difference(unsigned x1, unsigned y1, unsigned x2, unsigned y2) const {
			auto const a = at(x1, y1), b = at(x2, y2);
			return std::abs(a[0] - b[0]) + std::abs(a[1] - b[1]) + std::abs(a[2] - b[2]);
		}
		/// Average difference between horizontal neighbours: high for sharp pictures, near zero for blurred ones
		double sharpness(unsigned x1, unsigned y1, unsigned x2, unsigned y2) const {
			double sum = 0.0;
			unsigned count = 0;
			for (unsigned y = y1; y < y2; y += 4) {
				for (unsigned x = x1; x + 1 < x2; x += 3, ++count) sum += difference(x, y, x + 1, y);
			}
			return count > 0 ? sum / count : 0.0;
		}
		/// Average difference between a column and the next one
		double edge(unsigned x, unsigned y1, unsigned y2) const {
			double sum = 0.0;
			unsigned count = 0;
			for (unsigned y = y1; y < y2; y += 2, ++count) sum += difference(x - 1, y, x, y);
			return count > 0 ? sum / count : 0.0;
		}
	};
}

CoverArea findCover(Bitmap const& bitmap) {
	unsigned const w = bitmap.width, h = bitmap.height;
	unsigned const size = std::min(w, h);
	CoverArea const middle{ (w - size) / 2, (h - size) / 2, size, false };
	// kara.moe's layout is 16:9, with the art at 1/16 of the width and 1/5 of the height, and 3/5 of the height high
	if (h < 180 || std::abs(static_cast<int>(w * 9) - static_cast<int>(h * 16)) > 32) return middle;
	Pixels const pixels(bitmap);
	unsigned const left = w / 16, top = h / 5, artHeight = h * 3 / 5, bottom = top + artHeight, margin = h / 100 + 2;
	double const art = pixels.sharpness(left + margin, top + margin, left + artHeight / 2, bottom - margin);
	double const surroundings = std::max(pixels.sharpness(margin, margin, w - margin, top - margin), pixels.sharpness(margin, bottom + margin, w - margin, h - margin));
	if (art < 0.5 || art < 2.0 * surroundings) return middle;
	// The width depends on the art: look for its right edge, the strongest one with only blurred picture after it
	auto const blurred = [&](unsigned x1, unsigned x2) {
		return pixels.sharpness(x1, top + margin, x2, bottom - margin) < std::max(2.0 * surroundings, 0.1 * art);
	};
	unsigned right = left + artHeight;
	double best = 0.0;
	for (unsigned x = left + artHeight * 2 / 5; x < std::min(w - margin, left + artHeight * 5 / 2); ++x) {
		double const e = pixels.edge(x, top + margin, bottom - margin);
		if (e > best && blurred(x + 2, x + 2 + artHeight / 10) && blurred(x + 2, w - margin)) { best = e; right = x; }
	}
	// Most art is square: ignore small errors, caused by lines in the art itself
	if (std::abs(static_cast<int>(right - left) - static_cast<int>(artHeight)) < static_cast<int>(artHeight / 20)) right = left + artHeight;
	unsigned const center = (left + right) / 2;
	unsigned const x = center > artHeight / 2 ? center - artHeight / 2 : 0;
	return { std::min(x, w - artHeight), top, artHeight, true };
}

void cropToCover(Bitmap& bitmap) {
	if (bitmap.width == 0 || bitmap.height == 0) return;
	if (std::max(bitmap.width, bitmap.height) * 10 <= std::min(bitmap.width, bitmap.height) * 11) return;
	CoverArea const area = findCover(bitmap);
	Bitmap cover;
	cover.fmt = bitmap.fmt;
	cover.linearPremul = bitmap.linearPremul;
	cover.resize(area.size, area.size);
	Pixels const from(bitmap), to(cover);
	for (unsigned y = 0; y < area.size; ++y) std::memcpy(cover.data() + std::size_t{y} * to.stride, from.at(area.x, area.y + y), std::size_t{area.size} * from.bpp);
	bitmap.swap(cover);
}
