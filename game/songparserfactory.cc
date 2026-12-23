#include "songparserfactory.hh"

#include "log.hh"
#include "song.hh"
#include "songparser-ass.hh"
#include "songparser-ini.hh"
#include "songparser-sm.hh"
#include "songparser-sora.hh"
#include "songparser-txt.hh"
#include "songparser-xml.hh"
#include "unicode.hh"
#include "util.hh"

#include <chrono>
#include <cstdint>
#include <fstream>
#include <sstream>

std::unique_ptr<ISongParser> SongParserFactory::create(Song& song) const {
	auto t0 = std::chrono::steady_clock::now();
	auto const filename = song.filename.string();
	std::ifstream f(filename, std::ios::binary);
	if (!f.is_open()) {
		throw SongParserException(song, "Could not open song file", 0);
	}
	// Check the size before reading: any *.txt in the song folders is tried, including huge ones
	constexpr std::uintmax_t maxSize = 10000000;  // ass files can be quite big.
	std::error_code ec;
	auto const fileSize = fs::file_size(song.filename, ec);
	if (!ec && fileSize > maxSize) {
		throw SongParserException(song, "Does not look like a song file (wrong size)");
	}
	std::stringstream raw;
	raw << f.rdbuf();
	auto t0End = std::chrono::steady_clock::now();
	auto const rawStr = raw.str();
	size_t size = rawStr.length();
	if ((size < 10) || (size > maxSize)) {
		throw SongParserException(song, "Does not look like a song file (wrong size)");
	}
	auto t1 = std::chrono::steady_clock::now();
	std::string utf8 = UnicodeUtil::convertToUTF8(rawStr, filename);
	auto t1End = std::chrono::steady_clock::now();
	if (!isText(utf8)) {
		throw SongParserException(song, "Does not look like a song file (binary)");
	}
	auto t2End = std::chrono::steady_clock::now();
	SpdLogger::notice(LogSystem::SONGS, "{}: ReadBuf took {}ms\nconvertToUTF8 took {}ms\nisText took {}ms",
		song.filename,
		std::chrono::duration<double, std::milli>(t0End - t0).count(),
		std::chrono::duration<double, std::milli>(t1End - t1).count(),
		std::chrono::duration<double, std::milli>(t2End - t1End).count()
	);

	if (XmlSongParser::check(rawStr)) {
		song.type = Song::Type::XML; // XMLPP should deal with encoding so we don't have to.
		return std::make_unique<XmlSongParser>(rawStr);
	}
	// SM has to come first as it's very similar in structure to TXT and thus it's possible for SM songs to be erroneously categorized as TXT songs.
	if (SmSongParser::check(utf8)) {
		song.type = Song::Type::SM;
		return std::make_unique<SmSongParser>(utf8);
	}
	if (TxtSongParser::check(utf8)) {
		song.type = Song::Type::TXT;
		return std::make_unique<TxtSongParser>(utf8);
	}
	if (IniSongParser::check(utf8)) {
		song.type = Song::Type::INI;
		return std::make_unique<IniSongParser>(utf8);
	}
	if (AssSongParser::check(utf8)) {
		song.type = Song::Type::ASS;
		return std::make_unique<AssSongParser>(utf8);
	}
	if (SoraSongParser::check(utf8)) {
		song.type = Song::Type::SORA;
		return std::make_unique<SoraSongParser>(utf8);
	}
	throw SongParserException(song, "Does not look like a song file (wrong header)");
}
