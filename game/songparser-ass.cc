#include "songparser-ass.hh"

#include "attachedpicture.hh"
#include "songparserutil.hh"
#include "json.hh"
#include "log.hh"
#include "unicode.hh"

#include <fmt/format.h>

#include <sstream>
#include <regex>
#include <fstream>
#include <nlohmann/json.hpp>
#include "fs.hh"

using namespace SongParserUtil;

namespace {
	/// kara.moe tag files by the first 8 characters of their id; built once, as there are thousands
	std::unordered_map<std::string, fs::path> assTagsFileIndex;
}

AssSongParser::AssSongParser(std::string) {}  // The notes pass reads the file itself

void AssSongParser::parse(Song& song) {
	try {
		SongParserUtil::parseSong(song,
			[this](Song& s) { assParseMetadata(s); },
			[this](Song& s) { assParse(s); SongParserUtil::finalize(s, 0, 0, 0.0); }, false, false);
	}
	catch (SongParserException&) {
		throw;
	}
	catch (std::exception& e) {
		throw SongParserException(song, fmt::format("Caught exception={}", e.what()), 0, false);
	}
}

bool AssSongParser::check(std::string const& data) {
    // Basic check to confirm it's an Aegisub .ass file by looking for the necessary headers.
    return data.find("[Script Info]") != std::string::npos &&
        data.find("[Events]") != std::string::npos;
}

struct Syllable {
    int duration;
    std::string syllable;
    bool isBeginOfLine;
};

void AssSongParser::buildFileIndex(const fs::path& directory) {
    std::unordered_map<std::string, fs::path> fileIndex;

    for (const auto& entry : fs::directory_iterator(directory, fs::directory_options::skip_permission_denied)) {
        if (entry.is_regular_file()) {
            std::string filename = entry.path().filename().string();
            size_t firstDot = filename.find('.');
            if (firstDot == std::string::npos || firstDot + 9 > filename.size()) continue;
            std::string guidPrefix = std::string(filename.substr(firstDot + 1, 8));
            fileIndex[guidPrefix] = entry.path();
        }
    }

    assTagsFileIndex = fileIndex;
}

void AssSongParser::assParseMetadata(Song& song) {
    // Determine starting path (lyrics folder which contains the ass files.)
    auto filePath = song.filename;
    // Song Guid we're working with.
    auto karaId = filePath.stem().string();

    // Setup paths for easy access.
    auto parentPath = filePath.parent_path().parent_path();
    auto lyricsPath = parentPath / "lyrics" / (karaId + ".ass");
    auto metadataPath = parentPath / "karaokes" / (karaId + ".kara.json");

    auto mediaPath = parentPath / "medias";
    // Extra metadata paths
    auto systemTagsPath = parentPath / "system-tags";
    auto tagsPath = parentPath / "tags";
    auto languageTagsPath = parentPath / "language-tags";

    if (assTagsFileIndex.empty())
    {
        buildFileIndex(tagsPath);
    }

    bool isFullSize = false;
    bool isInstrumental = false;
    bool isAlternative = false;
    bool isCreditless = false;

    // Read metadata file.
    nlohmann::json jsonData;
    std::ifstream file(metadataPath);
    if (!file.is_open()) throw std::runtime_error("Can't open metadata file: " + metadataPath.string());
    file >> jsonData;
    file.close();

    // Determine the media file.
    if (jsonData.contains("medias") && jsonData["medias"].is_array() && !jsonData["medias"].empty()) {
        const auto& firstItem = jsonData["medias"].front();
        if (firstItem.contains("filename") && firstItem["filename"].is_string()) {
            mediaPath /= getJsonEntry<std::string>(firstItem, "filename").value_or("");
        }
    }

    std::string title;
    const auto& data = jsonData.find("data");

    if (data != jsonData.end() && data->is_object()) {
        const auto& titles = data->find("titles");
        const auto& langKey = data->find("titles_default_language");

        if (titles != data->end() && titles->is_object() && langKey != data->end() && langKey->is_string()) {
            const auto& titleEntry = titles->find(langKey->get<std::string>());
            if (titleEntry != titles->end() && titleEntry->is_string()) {
                title = titleEntry->get<std::string>();
            }
        }
        else if (titles != data->end() && titles->is_object() && jsonData["data"]["titles"].contains("eng")) {
			title = jsonData["data"]["titles"]["eng"].get<std::string>();
        }
        else {
            title = jsonData["data"]["titles"].front().get<std::string>();
        }


        for (const auto& singerId : jsonData["data"]["tags"]["versions"])
        {
            auto singerIdstr = singerId.get<std::string>();
            auto singerIdStrFirstChunk = singerIdstr.substr(0, 8);
            auto it = assTagsFileIndex.find(singerIdStrFirstChunk);
            if (it == assTagsFileIndex.end()) {
                continue;
            }
            fs::path tagFilePath = it->second;

            nlohmann::json tagData;
            std::ifstream tagFile(tagFilePath);
            if (!tagFile.is_open()) throw std::runtime_error("Can't open tag file: " + tagFilePath.string());
            tagFile >> tagData;
            tagFile.close();

            if (data != jsonData.end() && data->is_object()) {

                if (tagData.contains("tag") && tagData["tag"].is_object() && tagData["tag"].contains("name"))
                {
                    auto value = tagData["tag"]["name"].get<std::string>();
                    if (value == "Full")
                    {
						isFullSize = true;
                    }
                    else if (value == "Off Vocal")
                    {
                        isInstrumental = true;
                    }
                    else if (value == "Alternative")
                    {
                        isAlternative = true;
                    }
                    else if (value == "Creditless")
                    {
                        isCreditless = true;
                    }
                }
            }
        }
    }

    std::string artist;
    if (jsonData.contains("data") && jsonData["data"].is_object() &&
        jsonData["data"].contains("tags") && jsonData["data"]["tags"].is_object() &&
        jsonData["data"]["tags"].contains("singergroups") && jsonData["data"]["tags"]["singergroups"].is_array())
    {
        for (const auto& singerGroupId : jsonData["data"]["tags"]["singergroups"])
        {
            auto singerGroupIdstr = singerGroupId.get<std::string>();
            auto singerGroupIdStrFirstChunk = singerGroupIdstr.substr(0, 8);

            auto it = assTagsFileIndex.find(singerGroupIdStrFirstChunk);
            if (it == assTagsFileIndex.end()) {
                continue;
            }
            fs::path tagFilePath = it->second;

            nlohmann::json tagData;
            std::ifstream tagFile(tagFilePath);
            if (!tagFile.is_open()) throw std::runtime_error("Can't open tag file: " + tagFilePath.string());
            tagFile >> tagData;
            tagFile.close();

            if (data != jsonData.end() && data->is_object()) {
                const auto& langKey = data->find("titles_default_language");// ->get<std::string>();

                if (tagData.contains("tag") && tagData["tag"].is_object() &&
                    tagData["tag"].contains("i18n") && tagData["tag"].is_object())
                {
                    if (langKey != data->end() && langKey->is_string())
                    {
						auto langKeyStr = langKey->get<std::string>();
                        if (tagData["tag"]["i18n"].contains(langKeyStr)) {
                            artist = tagData["tag"]["i18n"][langKeyStr].get<std::string>();
                        }
                    }
                    if (artist.empty() && !tagData["tag"]["name"].empty()) {
                        artist = tagData["tag"]["name"].get<std::string>();
                    }
                    if (artist.empty() && !tagData["tag"]["i18n"].empty())
                    {
                        artist = tagData["tag"]["i18n"].front().get<std::string>();
                    }
                }
            }
        }
    }
    if (artist.empty() && jsonData.contains("data") && jsonData["data"].is_object() &&
        jsonData["data"].contains("tags") && jsonData["data"]["tags"].is_object() &&
        jsonData["data"]["tags"].contains("singers") && jsonData["data"]["tags"]["singers"].is_array())
    {
        for (const auto& singerId : jsonData["data"]["tags"]["singers"])
        {
			auto singerIdstr = singerId.get<std::string>();
            auto singerIdStrFirstChunk = singerIdstr.substr(0, 8);
            auto it = assTagsFileIndex.find(singerIdStrFirstChunk);
            if (it == assTagsFileIndex.end()) {
                continue;
            }
            fs::path tagFilePath = it->second;

            nlohmann::json tagData;
            std::ifstream tagFile(tagFilePath);
            if (!tagFile.is_open()) throw std::runtime_error("Can't open tag file: " + tagFilePath.string());
            tagFile >> tagData;
            tagFile.close();

            if (data != jsonData.end() && data->is_object()) {
                const auto& langKey = data->find("titles_default_language");

                if (tagData.contains("tag") && tagData["tag"].is_object() &&
                    tagData["tag"].contains("i18n") && tagData["tag"].is_object())
                {
                    if (langKey != data->end() && langKey->is_string())
                    {
						auto langKeyStr = langKey->get<std::string>();
                        if (tagData["tag"]["i18n"].contains(langKeyStr)) {
                            artist = tagData["tag"]["i18n"][langKeyStr].get<std::string>();
                        }
                    }
                    if (artist.empty() && !tagData["tag"]["name"].empty()) {
                        artist = tagData["tag"]["name"].get<std::string>();
                    }
                    if (artist.empty() && !tagData["tag"]["i18n"].empty())
                    {
                        artist = tagData["tag"]["i18n"].front().get<std::string>();
                    }
                }
            }
        }
    }
    if (artist.empty() && jsonData.contains("data") && jsonData["data"].is_object() &&
        jsonData["data"].contains("tags") && jsonData["data"]["tags"].is_object() &&
        jsonData["data"]["tags"].contains("franchises") && jsonData["data"]["tags"]["franchises"].is_array())
    {
        for (const auto& franchiseId : jsonData["data"]["tags"]["franchises"])
        {
            auto franchiseIdstr = franchiseId.get<std::string>();
            auto franchiseIdStrFirstChunk = franchiseIdstr.substr(0, 8);
            auto it = assTagsFileIndex.find(franchiseIdStrFirstChunk);
            if (it == assTagsFileIndex.end()) {
                continue;
            }
            fs::path tagFilePath = it->second;

            nlohmann::json tagData;
            std::ifstream tagFile(tagFilePath);
            if (!tagFile.is_open()) throw std::runtime_error("Can't open tag file: " + tagFilePath.string());
            tagFile >> tagData;
            tagFile.close();

            if (data != jsonData.end() && data->is_object()) {
                const auto& langKey = data->find("titles_default_language");

                if (tagData.contains("tag") && tagData["tag"].is_object() &&
                    tagData["tag"].contains("i18n") && tagData["tag"].is_object())
                {
                    if (langKey != data->end() && langKey->is_string())
                    {
                        auto langKeyStr = langKey->get<std::string>();
                        if (tagData["tag"]["i18n"].contains(langKeyStr)) {
                            artist = tagData["tag"]["i18n"][langKeyStr].get<std::string>();
                        }
                    }
                    if (artist.empty() && !tagData["tag"]["name"].empty()) {
                        artist = tagData["tag"]["name"].get<std::string>();
                    }
                    if (artist.empty() && !tagData["tag"]["i18n"].empty())
                    {
                        artist = tagData["tag"]["i18n"].front().get<std::string>();
                    }
                }
            }
        }
    }
    if (artist.empty() && jsonData.contains("data") && jsonData["data"].is_object() &&
        jsonData["data"].contains("tags") && jsonData["data"]["tags"].is_object() &&
        jsonData["data"]["tags"].contains("series") && jsonData["data"]["tags"]["series"].is_array())
        {
            for (const auto& serieId : jsonData["data"]["tags"]["series"])
            {
                auto serieIdstr = serieId.get<std::string>();
                auto serieIdStrFirstChunk = serieIdstr.substr(0, 8);
                auto it = assTagsFileIndex.find(serieIdStrFirstChunk);
                if (it == assTagsFileIndex.end()) {
                    continue;
                }
                fs::path tagFilePath = it->second;

                nlohmann::json tagData;
                std::ifstream tagFile(tagFilePath);
                if (!tagFile.is_open()) throw std::runtime_error("Can't open tag file: " + tagFilePath.string());
                tagFile >> tagData;
                tagFile.close();

                if (data != jsonData.end() && data->is_object()) {
                    const auto& langKey = data->find("titles_default_language");

                    if (tagData.contains("tag") && tagData["tag"].is_object() &&
                        tagData["tag"].contains("i18n") && tagData["tag"].is_object())
                    {
                        if (langKey != data->end() && langKey->is_string())
                        {
                            auto langKeyStr = langKey->get<std::string>();
                            if (tagData["tag"]["i18n"].contains(langKeyStr)) {
                                artist = tagData["tag"]["i18n"][langKeyStr].get<std::string>();
                            }
                        }
                        if (artist.empty() && !tagData["tag"]["name"].empty()) {
                            artist = tagData["tag"]["name"].get<std::string>();
                        }
                        if (artist.empty() && !tagData["tag"]["i18n"].empty())
                        {
                            artist = tagData["tag"]["i18n"].front().get<std::string>();
                        }
                    }
                }
            }
        }
    if (artist.empty()) {
        artist = "N/A";
        SpdLogger::notice(LogSystem::SONGPARSER, "ASS Parser ({}) -- Artist not found for title={}, metadata={}.", song.filename, title, metadataPath);
    }

    std::string language;
    if (jsonData.contains("data") && jsonData["data"].is_object() &&
        jsonData["data"].contains("tags") && jsonData["data"]["tags"].is_object() &&
        jsonData["data"]["tags"].contains("langs") && jsonData["data"]["tags"]["langs"].is_array())
    {
        for (const auto& singerId : jsonData["data"]["tags"]["langs"])
        {
            auto singerIdstr = singerId.get<std::string>();
            auto singerIdStrFirstChunk = singerIdstr.substr(0, 8);
            auto it = assTagsFileIndex.find(singerIdStrFirstChunk);
            if (it == assTagsFileIndex.end()) {
                continue;
            }
            fs::path tagFilePath = it->second;

            nlohmann::json tagData;
            std::ifstream tagFile(tagFilePath);
            if (!tagFile.is_open()) throw std::runtime_error("Can't open tag file: " + tagFilePath.string());
            tagFile >> tagData;
            tagFile.close();

            if (data != jsonData.end() && data->is_object()) {

                if (tagData.contains("tag") && tagData["tag"].is_object() &&
                    tagData["tag"].contains("i18n") && tagData["tag"].is_object())
                {
                    if (tagData["tag"]["i18n"].contains("eng")) {
                        language = tagData["tag"]["i18n"]["eng"].get<std::string>();
                    }
                }
            }
        }
    }

    std::string creator;
    if (jsonData.contains("data") && jsonData["data"].is_object() &&
        jsonData["data"].contains("tags") && jsonData["data"]["tags"].is_object() &&
        jsonData["data"]["tags"].contains("authors") && jsonData["data"]["tags"]["authors"].is_array())
    {
        for (const auto& singerId : jsonData["data"]["tags"]["authors"])
        {
            auto singerIdstr = singerId.get<std::string>();
            auto singerIdStrFirstChunk = singerIdstr.substr(0, 8);
            auto it = assTagsFileIndex.find(singerIdStrFirstChunk);
            if (it == assTagsFileIndex.end()) {
                continue;
            }
            fs::path tagFilePath = it->second;

            nlohmann::json tagData;
            std::ifstream tagFile(tagFilePath);
            if (!tagFile.is_open()) throw std::runtime_error("Can't open tag file: " + tagFilePath.string());
            tagFile >> tagData;
            tagFile.close();

            if (data != jsonData.end() && data->is_object()) {

                if (tagData.contains("tag") && tagData["tag"].is_object() && tagData["tag"].contains("name"))
                {
					creator = tagData["tag"]["name"].get<std::string>();
                }
            }
        }
    }

    int year = 0;
    if (jsonData.contains("data") && jsonData["data"].is_object() &&
        jsonData["data"].contains("year") && jsonData["data"]["year"].is_number_integer())
    {
        year = jsonData["data"]["year"].get<int>();
    }

    std::string tags;
    if (jsonData.contains("data") && jsonData["data"].is_object() &&
        jsonData["data"].contains("tags") && jsonData["data"]["tags"].is_object() &&
        jsonData["data"]["tags"].contains("series") && jsonData["data"]["tags"]["series"].is_array())
    {
        for (const auto& singerId : jsonData["data"]["tags"]["series"])
        {
            auto singerIdstr = singerId.get<std::string>();
            auto singerIdStrFirstChunk = singerIdstr.substr(0, 8);
            auto it = assTagsFileIndex.find(singerIdStrFirstChunk);
            if (it == assTagsFileIndex.end()) {
                continue;
            }
            fs::path tagFilePath = it->second;

            nlohmann::json tagData;
            std::ifstream tagFile(tagFilePath);
            if (!tagFile.is_open()) throw std::runtime_error("Can't open tag file: " + tagFilePath.string());
            tagFile >> tagData;
            tagFile.close();

            if (data != jsonData.end() && data->is_object()) {

                if (tagData.contains("tag") && tagData["tag"].is_object() && tagData["tag"].contains("name"))
                {
                    tags = tagData["tag"]["name"].get<std::string>();
                }
            }
        }
    }

    // Dummy note to indicate there is a track;
	// This is actually wrong since the song can be a duet... we don't know untill we process the dialogues.
    song.insertVocalTrack(TrackName::VOCAL_LEAD, VocalTrack(TrackName::VOCAL_LEAD));
    song.artist = artist;
    song.title = title;
    if (isFullSize)
    {
		song.title += " (Full Size)";
    }
	if (isInstrumental)
	{
		song.title += " (Instrumental)";
	}
    song.music[TrackName::BGMUSIC] = mediaPath;
    // An audio file has no video; parseSong() uses the picture inside it, as kara.moe does
    if (!isAudioFile(mediaPath)) song.video = mediaPath;
    song.language = language;
	song.creator = creator;
	song.tags = tags;
	if (isAlternative)
	{
		song.tags += ", Alternative";
	}
    if (isCreditless)
    {
        song.tags += ", Creditless";
    }
    song.providedBy = "Kara.Moe";
    if (year != 0)
    {
        song.year = year;
    }

    if (song.title.empty()) {
        throw std::runtime_error("Required header title missing");
    }
    if (song.artist.empty())
    {
        throw std::runtime_error("Required header artist fields missing");
    }
    if (song.music[TrackName::BGMUSIC].empty() || !fs::exists(song.music[TrackName::BGMUSIC]))
    {
        song.loadStatus = Song::LoadStatus::PARSERERROR;
        SpdLogger::error(LogSystem::SONGPARSER, "ASS Parser ({}) -- Required song file is not available at path={}", song.filename, song.music[TrackName::BGMUSIC]);
    }


    auto instrumental = song.music.find(TrackName::INSTRUMENTAL);
    auto vocal = song.music.find(TrackName::VOCAL_LEAD);

    song.supportsInstrumental = instrumental != song.music.end() &&
        vocal != song.music.end() &&
        fs::exists(instrumental->second) &&
        fs::exists(vocal->second);

}
void AssSongParser::assParse(Song& song) {
    // Read the file content
    std::ifstream file(song.filename);
    std::string line;

    if (!file.is_open()) {
        throw std::runtime_error("Could not open Aegisub .ass file.");
    }

    if (!song.vocalTracks.empty()) { song.vocalTracks.clear(); }
    std::unordered_map<std::string, std::string> styleMap;
    song.insertVocalTrack(TrackName::VOCAL_LEAD, VocalTrack(TrackName::VOCAL_LEAD)); 

    auto basePath = song.path;
    addBPM(song, 0, 1500, 0.0);
    bool inEvents = false;
    std::vector<std::string> detectedStyles;
    while (std::getline(file, line)) {
        // Start processing after the '[Events]' section
        if (line.find("[Events]") != std::string::npos) {
            inEvents = true;
            continue;
        }

        if (inEvents) {
            if (line.empty() || line[0] == ';') continue;  // Ignore empty lines or comments

            // Parsing the dialogue line in [Events]
            std::regex dialoguePattern(R"(^Dialogue:\s*\d+,([0-9:.]+),([0-9:.]+),([^,]+),([^,]*),([^,]+),([^,]+),([^,]+),([^,]*),(.+)$)");
            std::smatch match;

            if (std::regex_match(line, match, dialoguePattern)) {
                std::string startTimeStr = match[1].str();
                std::string endTimeStr = match[2].str();
                std::string style = match[3].str();
                std::string text = match[9].str();

                if (styleMap.find(style) == styleMap.end() && detectedStyles.size() < 2) {
                    std::string trackName = detectedStyles.empty() ? TrackName::VOCAL_LEAD : SongParserUtil::DUET_P2;
                    song.insertVocalTrack(trackName, VocalTrack(style));
                    styleMap[style] = trackName;
                    detectedStyles.push_back(style);
                }
                bool addedToLead = false;
                bool addedToBacking = false;
                if (styleMap.find(style) == styleMap.end()) {
                    // Try inserting the style into VOCAL_LEAD if no overlap
                    if (!addedToLead) {
                        auto& leadTrack = song.getVocalTrack(TrackName::VOCAL_LEAD);
                        if (!checkOverlap(leadTrack, timeToSeconds(startTimeStr)*100, timeToSeconds(endTimeStr)*100)) {
                            styleMap[style] = TrackName::VOCAL_LEAD;
                            addedToLead = true;
                        }
                    }

                    // Try inserting the style into VOCAL_BACKING if no overlap
                    else if (!addedToBacking) {
                        auto& backingTrack = song.getVocalTrack(SongParserUtil::DUET_P2);
                        if (!checkOverlap(backingTrack, timeToSeconds(startTimeStr)*100, timeToSeconds(endTimeStr)*100)) {
                            styleMap[style] = SongParserUtil::DUET_P2;
                            addedToBacking = true;
                        }
                    }

                    // If it doesn't fit in either, log the issue
                    else if (!addedToLead && !addedToBacking) {
                        SpdLogger::warn(LogSystem::SONGPARSER, "ASS Parser ({}) -- Style {} at {} overlaps both tracks, skipping.", song.filename, style, startTimeStr);
                        continue;
                    }
                }

                std::string trackName = styleMap[style];
                auto& track = song.getVocalTrack(trackName);
                if (addedToBacking) 
                {
					track = song.getVocalTrack(SongParserUtil::DUET_P2);
                }
                else if (addedToLead) 
                {
                    track = song.getVocalTrack(TrackName::VOCAL_LEAD);
				}

                std::vector<Syllable> syllables;

                std::regex overrideBlock(R"(\{([^}]*)\})");
                std::smatch block;

                size_t searchPos = 0;
                int pendingDuration = 0;

                auto begin = text.cbegin();
                auto end = text.cend();
                int count = 0;

                while (std::regex_search(begin, end, block, overrideBlock)) {
                    size_t blockStart = block.position(0) + (begin - text.cbegin());
                    size_t blockEnd = blockStart + block.length(0);
                    std::string blockContent = block[1].str();

                    // Find all \k tags inside the override block and sum them
                    std::regex kTag(R"(\\k[fko]?(\d+))");
                    auto blockBegin = blockContent.cbegin();
                    auto blockEndIter = blockContent.cend();
                    std::smatch kMatch;

                    while (std::regex_search(blockBegin, blockEndIter, kMatch, kTag)) {
                        pendingDuration += std::stoi(kMatch[1].str());
                        blockBegin = kMatch.suffix().first;
                    }

                    // Check for syllable text after this override block
                    size_t syllableStart = blockEnd;
                    size_t nextBrace = text.find('{', syllableStart);
                    std::string syllable;

                    if (nextBrace != std::string::npos) {
                        syllable = text.substr(syllableStart, nextBrace - syllableStart);
                    }
                    else {
                        syllable = text.substr(syllableStart);
                    }

                    auto isBeginOfLine = count == 0 && (kMatch.suffix().str().find("\\fad") != std::string::npos || kMatch.prefix().str().find("\\fad") != std::string::npos);
                    
                    // Sometimes songs have \N in their actual text -> https://kara.moe/kara/popipo/6c41d3c8-176c-4bf5-9778-0eb0fd37f4d7
                    // This is used to display each syllable on a new line to the side of the screen
                    std::string to_remove = "\\N";
                    size_t pos;
                    while ((pos = syllable.find(to_remove)) != std::string::npos) {
                        syllable.erase(pos, to_remove.length());
                    }

                    if (isBeginOfLine)
                    {
                        syllables.push_back({ pendingDuration, syllable, isBeginOfLine });
                        pendingDuration = 0;
                    }
                    if (!syllable.empty()) {
                        syllables.push_back({ pendingDuration, syllable, isBeginOfLine });
                        pendingDuration = 0;
                    }
                    
                    count++;

                    searchPos = blockEnd;
                    begin = text.cbegin() + searchPos;
                }

                // OLD SITUATION WORKED GREAT EXCEPT FOR DOUBLE TIMINGS IN A SINGLE BLOCK.
                // 
                // Regex to capture valid \k karaoke timing tags inside {} blocks
                //std::regex kTagRegex(R"(\{[^}]*\\k[fko]?(\d+)[^}]*\})");
                //std::smatch kMatch;
                //int count = 0;
                //while (std::regex_search(text, kMatch, kTagRegex)) {
                //    //std::string kValueKey = kMatch[0].str(); // use this to add missing k tags. Contains: {\fad(149,100)\k90\k24}

                //    std::string kValue = kMatch[1].str();  // Extract numeric value after \k
                //    int duration = kValue.empty() ? 0: std::stoi(kValue);

                //    // Find the actual syllable text **after** the closing `}`
                //    size_t syllableStart = kMatch.position() + kMatch.length();
                //    size_t nextTag = text.find_first_of("\\{", syllableStart);
                //    if (nextTag == std::string::npos) nextTag = text.length();

                //    std::string syllable = text.substr(syllableStart, nextTag - syllableStart);
                //    auto isBeginOfLine = count == 0 && kMatch[0].str().find("\\fad") != std::string::npos;
                //    syllables.push_back({ duration, syllable, isBeginOfLine});
                //    count++;

                //    // Move text past this match for the next search
                //    text = text.substr(syllableStart);
                //}

                auto beatsPerSecond = 100;
				auto currentBeat = timeToSeconds(startTimeStr) * beatsPerSecond;

				track.beginTime = currentBeat / 100;
                track.noteMin = 30;
                track.noteMax = 30;
                track.m_scoreFactor = 1.0;

                // Process syllables and generate notes
                for (const auto& s : syllables) {
                    int convertedDuration = static_cast<int>(s.duration / 100.0 * beatsPerSecond); // Convert centiseconds to beats

                    int tweakedDuration = convertedDuration > 1 ? convertedDuration - 1 : convertedDuration;
                    if (s.isBeginOfLine)
                    {
                        track.beginTime += currentBeat / 100;
                        currentBeat += tweakedDuration;
                        continue;
                    }
                    if (s.syllable.empty()) {
                        currentBeat += tweakedDuration;
                        continue;
                    }

                    Note note;
                    note.type = Note::Type::NORMAL;
                    note.begin = currentBeat / 100;
                    note.end = (currentBeat + tweakedDuration) / 100;
                    note.syllable = s.syllable;
                    note.note = 30;
                    note.notePrev = note.note;

                    track.notes.push_back(note);
                    currentBeat += tweakedDuration;
                }
                track.endTime = currentBeat / 100;

                // Add a "sleep" note at the end of the line
                if (!track.notes.empty() && track.notes.back().type != Note::Type::SLEEP) {
                    Note newLineNote;
                    newLineNote.type = Note::Type::SLEEP;
                    newLineNote.begin = currentBeat / 100;
					track.notes.push_back(newLineNote);
                }
            }
        }
    }
}


double AssSongParser::timeToSeconds(const std::string& timeStr) {
    int h = 0, m = 0, s = 0, cs = 0;
    int count = sscanf(timeStr.c_str(), "%d:%d:%d.%d", &h, &m, &s, &cs);
    if (count < 4) cs = 0; // Ensure cs is always valid. 10 cs = 100 ms.
    auto result = (h * 3600) + (m * 60) + s + (cs * 10 / 1000.0);
    return result;
}

int AssSongParser::timeToBeat(double seconds) {
    double beatsPerSecond = 100;
    return static_cast<int>(seconds * beatsPerSecond);
}
// Helper function to check for overlap between two time intervals
bool AssSongParser::checkOverlap(const VocalTrack& track, const double& startTimeStr, const double& endTimeStr) {
    // Check if the given time interval overlaps any existing entry in the track
    for (const auto& note : track.notes) {
        if ((startTimeStr < note.end) && (endTimeStr > note.begin)) {
            return true; // Overlap detected
        }
    }
    return false;
}
