#pragma once

#include <cstddef>
#include <string>
#include <vector>

/// A link that holds the playlist itself, so that a phone that scans it needs no connection to this computer.
///
/// The link is <page>#3.<digits>. The part after the # stays in the phone's browser; the page decodes and shows it.
/// The digits are zlib data, six bytes at a time (big endian) as 15 digits; the last 1 to 5 bytes take 3, 5, 8, 10 or
/// 13 digits. A QR code stores digits in 3.33 bits each, so this takes 20 % less room than base64.
/// The data is UTF-8 text, with tabs between the fields of a line. The first line has the seconds until the first song
/// starts (negative if it is playing now), the seconds between two songs and the event's name (may be empty). Then a line
/// per song: its length in seconds, artist, title. A reader ignores further fields. A last line "+N" says that N more songs did not fit.
namespace playlistlink {
	struct Entry {
		double length = 0.0;  ///< In seconds
		std::string artist;
		std::string title;
	};

	/// Compressed bytes in a link: about 45 songs. With more, the QR code gets too fine to scan from a distance.
	constexpr std::size_t maxBytes = 1000;

	/// The page's address from the setting, without white space around it: empty if there is nothing else in it
	std::string pageAddress(std::string const& setting);

	/// The link for these songs, leaving out the last ones if they take more than maxSize compressed bytes
	/// @param event name of the event, may be empty
	/// @param start seconds until the first song starts, negative if it is playing now
	/// @param pause seconds between two songs
	std::string make(std::string const& page, std::string const& event, double start, double pause, std::vector<Entry> const& songs, std::size_t maxSize = maxBytes);

	/// Bytes as digits, as described above
	std::string toDigits(std::string const& bytes);
}
