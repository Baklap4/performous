#pragma once

#include "isongparser.hh"
#include "song.hh"

#include <string>

/// Parses Aegisub .ass karaoke files, with the metadata of a kara.moe repository next to them.
class AssSongParser : public ISongParser {
public:
	explicit AssSongParser(std::string content);
	void parse(Song&) override;

	/// 'Magick' to check if the data looks like this format
	static bool check(std::string const& data);

private:
	void assParseMetadata(Song&);
	void assParse(Song&);
	void buildFileIndex(fs::path const& directory);
	bool checkOverlap(VocalTrack const& track, double const& startTimeStr, double const& endTimeStr);
	double timeToSeconds(std::string const& timeStr);
	int timeToBeat(double seconds);
};
