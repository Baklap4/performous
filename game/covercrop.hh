#pragma once

#include "image.hh"

/// The part of a picture to use as its square cover, in pixels
struct CoverArea {
	unsigned x = 0, y = 0, size = 0;
	bool inset = false;  ///< The picture is cover art on a blurred enlargement of itself, and this is that art
};

/// Finds the square to show as the cover. kara.moe puts cover art at a fixed place on a wide, blurred enlargement
/// of that art; then it is the art. For any other picture it is the middle.
CoverArea findCover(Bitmap const& bitmap);

/// Crops a picture to its cover (see findCover). Pictures that are (nearly) square are left as they are.
void cropToCover(Bitmap& bitmap);
