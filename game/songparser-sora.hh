#pragma once

#include "isongparser.hh"
#include "song.hh"

#include <string>

/// Parses Soramimi Karaoke (.txt + optional .xml) and LRC / Enhanced LRC lyrics.
class SoraSongParser : public ISongParser {
public:
	explicit SoraSongParser(std::string content);
	void parse(Song&) override;

	/// 'Magick' to check if the data looks like this format
	static bool check(std::string const& data);

private:
	bool soraParseXml(Song&);
	void soraParseMetadata(Song&);
	void soraParse(Song&);
};
