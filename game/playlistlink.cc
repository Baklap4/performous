#include "playlistlink.hh"

#include <zlib.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <stdexcept>

namespace {
	/// Tabs and line breaks separate the fields and the songs
	std::string field(std::string text) {
		std::replace_if(text.begin(), text.end(), [](char c) { return c == '\t' || c == '\n' || c == '\r'; }, ' ');
		return text;
	}

	std::string compress(std::string const& text) {
		uLongf size = compressBound(static_cast<uLong>(text.size()));
		std::string result(size, '\0');
		if (compress2(reinterpret_cast<Bytef*>(&result[0]), &size, reinterpret_cast<Bytef const*>(text.data()),
		  static_cast<uLong>(text.size()), Z_BEST_COMPRESSION) != Z_OK) throw std::runtime_error("Compressing the playlist failed");
		result.resize(size);
		return result;
	}
}

std::string playlistlink::toDigits(std::string const& bytes) {
	constexpr std::size_t digitCount[] = { 0, 3, 5, 8, 10, 13, 15 };  // Enough for 256^n values
	std::string result;
	result.reserve(bytes.size() * 5 / 2 + 3);
	for (std::size_t pos = 0; pos < bytes.size(); pos += 6) {
		std::size_t const count = std::min<std::size_t>(6, bytes.size() - pos);
		std::uint64_t value = 0;
		for (std::size_t i = 0; i < count; ++i) value = value << 8 | static_cast<unsigned char>(bytes[pos + i]);
		std::string const digits = std::to_string(value);
		result.append(digitCount[count] - digits.size(), '0').append(digits);
	}
	return result;
}

std::string playlistlink::pageAddress(std::string const& setting) {
	constexpr char const* whiteSpace = " \t\r\n\f\v";
	auto const begin = setting.find_first_not_of(whiteSpace);
	if (begin == std::string::npos) return {};
	return setting.substr(begin, setting.find_last_not_of(whiteSpace) - begin + 1);
}

std::string playlistlink::make(std::string const& page, std::string const& event, double start, double pause, std::vector<Entry> const& songs, std::size_t maxSize) {
	std::vector<std::string> lines;
	lines.reserve(songs.size());
	for (auto const& song: songs) {
		lines.push_back(std::to_string(std::lround(song.length)) + '\t' + field(song.artist) + '\t' + field(song.title));
	}
	std::string const header = std::to_string(std::lround(start)) + '\t' + std::to_string(std::lround(pause)) + '\t' + field(event);
	auto const pack = [&lines, &header](std::size_t count) {
		std::string text = header;
		for (std::size_t i = 0; i < count; ++i) text += '\n' + lines[i];
		if (count < lines.size()) text += "\n+" + std::to_string(lines.size() - count);
		return compress(text);
	};
	std::size_t count = lines.size();
	std::string data = pack(count);
	while (data.size() > maxSize && count > 1) {
		// In proportion first, then one by one
		count = std::max<std::size_t>(1, std::min(count - 1, count * maxSize / data.size() + 2));
		data = pack(count);
	}
	return page + "#3." + toDigits(data);
}
