#include "common.hh"

#include "covercrop.hh"

#include <algorithm>
#include <cstddef>

namespace {
	unsigned stride(Bitmap const& b) { return (b.width * 3 + 3) & ~3u; }

	/// Sharp vertical stripes in the given area; the red value is the column number, to recognise it after cropping
	void drawArt(Bitmap& b, unsigned x1, unsigned y1, unsigned x2, unsigned y2) {
		for (unsigned y = y1; y < y2; ++y) for (unsigned x = x1; x < x2; ++x) {
			unsigned char* p = &b.buf[std::size_t{y} * stride(b) + x * 3];
			p[0] = static_cast<unsigned char>(x % 251);
			p[1] = p[2] = (x % 4 < 2) ? 255 : 0;
		}
	}
	Bitmap picture(unsigned w, unsigned h) {
		Bitmap b;
		b.fmt = pix::Format::RGB;
		b.resize(w, h);
		std::fill(b.buf.begin(), b.buf.end(), static_cast<unsigned char>(100));
		return b;
	}
}

TEST(CoverCrop, FindsArtOnBlurredBackground) {
	Bitmap b = picture(1920, 1080);
	drawArt(b, 120, 216, 768, 864);
	CoverArea const area = findCover(b);
	EXPECT_TRUE(area.inset);
	EXPECT_EQ(120u, area.x);
	EXPECT_EQ(216u, area.y);
	EXPECT_EQ(648u, area.size);
	cropToCover(b);
	EXPECT_EQ(648u, b.width);
	EXPECT_EQ(648u, b.height);
	EXPECT_FLOAT_EQ(1.0f, b.ar);
	EXPECT_EQ(120, b.data()[0]);
}

TEST(CoverCrop, CentersOnNarrowAndWideArt) {
	Bitmap narrow = picture(1920, 1080);
	drawArt(narrow, 120, 216, 580, 864);
	EXPECT_TRUE(findCover(narrow).inset);
	EXPECT_NEAR(26.0, findCover(narrow).x, 10.0);
	Bitmap wide = picture(1920, 1080);
	drawArt(wide, 120, 216, 1080, 864);
	EXPECT_TRUE(findCover(wide).inset);
	EXPECT_NEAR(276.0, findCover(wide).x, 10.0);
}

TEST(CoverCrop, TakesTheMiddleOfOtherPictures) {
	Bitmap b = picture(301, 200);  // Rows are padded: 301 * 3 is not a multiple of 4
	drawArt(b, 0, 0, 301, 200);
	EXPECT_FALSE(findCover(b).inset);
	cropToCover(b);
	EXPECT_EQ(200u, b.width);
	EXPECT_EQ(200u, b.height);
	EXPECT_EQ(50, b.data()[0]);
	EXPECT_EQ(50, b.data()[std::size_t{stride(b)} * 199]);
}

TEST(CoverCrop, KeepsNearlySquarePictures) {
	Bitmap b = picture(500, 470);
	cropToCover(b);
	EXPECT_EQ(500u, b.width);
	EXPECT_EQ(470u, b.height);
}
