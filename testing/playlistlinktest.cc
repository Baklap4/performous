#include "common.hh"

#include "game/playlistlink.hh"

#include <zlib.h>

#include <algorithm>

#include <cstdint>
#include <string>
#include <vector>

namespace {
	std::string const page = "https://example.com/qr";

	/// What the web page does
	std::string fromDigits(std::string const& digits) {
		std::string bytes;
		for (std::size_t pos = 0; pos < digits.size(); pos += 15) {
			std::string const group = digits.substr(pos, 15);
			std::size_t const count = group.size() * 2 / 5;
			std::uint64_t const value = std::stoull(group);
			for (std::size_t i = count; i-- > 0;) bytes += static_cast<char>(value >> (8 * i) & 0xFF);
		}
		return bytes;
	}

	std::string textOf(std::string const& link) {
		std::string const start = page + "#3.";
		EXPECT_EQ(link.substr(0, start.size()), start);
		std::string const data = fromDigits(link.substr(start.size()));
		std::string text(100000, '\0');
		uLongf size = static_cast<uLongf>(text.size());
		EXPECT_EQ(uncompress(reinterpret_cast<Bytef*>(&text[0]), &size, reinterpret_cast<Bytef const*>(data.data()), static_cast<uLong>(data.size())), Z_OK);
		text.resize(size);
		return text;
	}
}

TEST(PlaylistLink, DigitsKeepEveryByte) {
	EXPECT_EQ(playlistlink::toDigits(std::string("\x00\xFF", 2)), "00255");
	EXPECT_EQ(playlistlink::toDigits("\xFF\xFF\xFF\xFF\xFF\xFF"), "281474976710655");
	std::string bytes;
	for (int i = 0; i < 40; ++i) {
		EXPECT_EQ(fromDigits(playlistlink::toDigits(bytes)), bytes) << i << " bytes";
		bytes += static_cast<char>(i % 3 ? 255 - i : 0);
	}
}

TEST(PlaylistLink, HoldsTimesArtistsAndTitles) {
	EXPECT_EQ(textOf(playlistlink::make(page, "Ota\tkat", 12.4, 15.0, {{ 261.6, "Beyonc\xC3\xA9", "Halo" }, { 300.0, "A\tB", "C\nD" }})), "12\t15\tOta kat\n262\tBeyonc\xC3\xA9\tHalo\n300\tA B\tC D");
}

TEST(PlaylistLink, PageAddressIgnoresWhiteSpace) {
	EXPECT_EQ(playlistlink::pageAddress(""), "");
	EXPECT_EQ(playlistlink::pageAddress(" \t\r\n "), "");
	EXPECT_EQ(playlistlink::pageAddress("https://example.com/qr"), "https://example.com/qr");
	EXPECT_EQ(playlistlink::pageAddress("\n\t\thttps://example.com/qr \n"), "https://example.com/qr");
}

TEST(PlaylistLink, FirstSongMayBePlaying) {
	EXPECT_EQ(textOf(playlistlink::make(page, "", -83.2, 15.0, {{ 200.0, "A", "B" }})), "-83\t15\t\n200\tA\tB");
}

TEST(PlaylistLink, SaysHowManySongsDidNotFit) {
	std::vector<playlistlink::Entry> songs;
	std::uint32_t random = 1;
	for (int i = 0; i < 200; ++i) {
		std::string title;
		for (int c = 0; c < 16; ++c) title += static_cast<char>('a' + (random = random * 1103515245u + 12345u) / 65536u % 26);
		songs.push_back({ 200.0 + i, "Artist", title });
	}
	std::string const link = playlistlink::make(page, "Otakat", 0.0, 15.0, songs);
	EXPECT_LE(link.size(), page.size() + 3 + playlistlink::maxBytes * 5 / 2 + 3);
	std::string const text = textOf(link);
	std::size_t const shown = static_cast<std::size_t>(std::count(text.begin(), text.end(), '\n')) - 1;  // Not the "+N" line
	EXPECT_GT(shown, 20u);
	EXPECT_EQ(text.substr(text.rfind('\n') + 1), "+" + std::to_string(songs.size() - shown));
}
