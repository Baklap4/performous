#include "songparser-ass.hh"

#include "attachedpicture.hh"
#include "fs.hh"
#include "log.hh"
#include "songparserutil.hh"

#include <fmt/format.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#include <utility>

/// @file
/// Aegisub (.ass) karaoke with the metadata of a kara.moe repository:
///   lyrics/<id>.ass            the lyrics; {\k20} gives a syllable's duration in hundredths of a second
///   karaokes/<id>.kara.json    title, media file, ids of the tags, ids of the songs this is a version of ("parents")
///   tags/<name>.<id8>.tag.json name and translations of a tag (singer, series, language...); id8: start of its id
///   medias/                    the audio and video
/// There is no pitch information, so every note gets the same tone (like the Soramimi parser).

using namespace SongParserUtil;

namespace {
	constexpr float ASS_TONE = 30.0f;
	constexpr double ASS_SYLLABLE_GAP = 0.01;  ///< Kept between a syllable and the next one
	constexpr double ASS_SAME_START = 0.1;     ///< Lines of an instrumental version may start this much earlier or later

	/// A Dialogue line with karaoke timing
	struct AssLine {
		double begin = 0.0;
		std::string_view style;
		Notes notes;
	};

	/// Parse a number at the start of str; empty if there is none
	std::optional<int> assNumber(std::string_view str) {
		int value = 0;
		if (std::from_chars(str.data(), str.data() + str.size(), value).ec != std::errc{}) return std::nullopt;
		return value;
	}

	/// h:mm:ss.cc in seconds; empty if it is something else
	std::optional<double> assTime(std::string_view str) {
		double seconds = 0.0;
		for (int i = 0; i < 2; ++i) {
			auto const colon = str.find(':');
			auto const value = assNumber(str);
			if (colon == std::string_view::npos || !value) return std::nullopt;
			seconds = (seconds + *value) * 60.0;
			str.remove_prefix(colon + 1);
		}
		auto const whole = assNumber(str);
		if (!whole) return std::nullopt;
		seconds += *whole;
		if (auto const dot = str.find('.'); dot != std::string_view::npos) {
			auto const hundredths = str.substr(dot + 1, 2);
			if (auto const value = assNumber(hundredths)) seconds += *value / (hundredths.size() == 1 ? 10.0 : 100.0);
		}
		return seconds;
	}

	/// The durations of the karaoke tags (\k, \K, \kf, \ko) in an override block, in hundredths of a second
	std::vector<int> assKaraoke(std::string_view block) {
		std::vector<int> durations;
		for (auto pos = block.find('\\'); pos != std::string_view::npos; pos = block.find('\\', pos + 1)) {
			auto tag = block.substr(pos + 1);
			if (tag.empty() || (tag[0] != 'k' && tag[0] != 'K')) continue;
			tag.remove_prefix(1);
			if (!tag.empty() && (tag[0] == 'f' || tag[0] == 'o')) tag.remove_prefix(1);
			if (auto const value = assNumber(tag)) durations.push_back(std::max(0, *value));
		}
		return durations;
	}

	/// The syllables of a line, as notes. Empty if the line has no karaoke timing.
	/// A karaoke tag times the text up to the next one; without text it is a rest, such as {\k90} before the first word.
	Notes assNotes(std::string_view text, double begin) {
		Notes notes;
		bool timed = false;
		int position = 0;  // Of the syllable, since the start of the line. In hundredths, so that no rounding adds up.
		int duration = 0;  // Of the syllable
		std::string syllable;
		auto const finish = [&] {
			if (duration == 0) return;  // The text is kept, and joins the next syllable
			if (!syllable.empty()) {
				Note n;
				n.type = Note::Type::NORMAL;
				n.begin = begin + position / 100.0;
				n.end = begin + (position + duration) / 100.0;
				if (duration > 1) n.end -= ASS_SYLLABLE_GAP;
				n.syllable = std::move(syllable);
				n.note = n.notePrev = ASS_TONE;
				notes.push_back(n);
				syllable.clear();
			}
			position += duration;
		};
		while (!text.empty()) {
			auto const open = text.find('{');
			syllable += text.substr(0, open);
			auto const close = open == std::string_view::npos ? open : text.find('}', open);
			if (close == std::string_view::npos) break;
			for (int const next: assKaraoke(text.substr(open + 1, close - open - 1))) {
				finish();
				duration = next;
				timed = true;
			}
			text.remove_prefix(close + 1);
		}
		if (!timed) return {};
		finish();
		if (!syllable.empty() && !notes.empty()) notes.back().syllable += syllable;
		// Some songs show each syllable on a line of its own at the side of the screen, e.g.
		// https://kara.moe/kara/popipo/6c41d3c8-176c-4bf5-9778-0eb0fd37f4d7
		for (auto& n: notes) {
			for (auto pos = n.syllable.find("\\N"); pos != std::string::npos; pos = n.syllable.find("\\N", pos)) n.syllable.erase(pos, 2);
		}
		notes.erase(std::remove_if(notes.begin(), notes.end(), [](Note const& n) { return n.syllable.empty(); }), notes.end());
		return notes;
	}

	/// A line without karaoke timing, as a single note. Empty if it shows no text.
	Notes assWholeLine(std::string_view text, double begin, double end) {
		if (text.find("\\p1") != std::string_view::npos) return {};  // A drawing
		std::string shown;
		while (!text.empty()) {
			auto const open = text.find('{');
			shown += text.substr(0, open);
			auto const close = text.find('}', open == std::string_view::npos ? text.size() : open);
			text = close == std::string_view::npos ? std::string_view() : text.substr(close + 1);
		}
		if (end <= begin || shown.find_first_not_of(' ') == std::string::npos) return {};
		Note n;
		n.type = Note::Type::NORMAL;
		n.begin = begin;
		n.end = end;
		n.syllable = shown;
		n.note = n.notePrev = ASS_TONE;
		return { n };
	}

	/// The lines with karaoke timing, by start time. Lines without (credits, effects) are not sung, so left out, unless
	/// the file has nothing else. The styles refer to data.
	std::vector<AssLine> assRead(std::string_view data) {
		std::vector<AssLine> lines, untimed;
		auto const events = data.find("[Events]");
		if (events == std::string_view::npos) return lines;
		data.remove_prefix(events);
		while (!data.empty()) {
			auto const eol = data.find('\n');
			auto line = data.substr(0, eol);
			data.remove_prefix(eol == std::string_view::npos ? data.size() : eol + 1);
			constexpr std::string_view dialogue = "Dialogue:";
			if (line.substr(0, dialogue.size()) != dialogue) continue;
			if (line.back() == '\r') line.remove_suffix(1);
			// Dialogue: Layer,Start,End,Style,Name,MarginL,MarginR,MarginV,Effect,Text
			std::string_view fields[9];
			bool complete = true;
			for (auto& field: fields) {
				auto const comma = line.find(',');
				if (comma == std::string_view::npos) { complete = false; break; }
				field = line.substr(0, comma);
				line.remove_prefix(comma + 1);
			}
			auto const begin = complete ? assTime(fields[1]) : std::nullopt;
			if (!begin) continue;
			if (auto notes = assNotes(line, *begin); !notes.empty()) {
				lines.push_back({ *begin, fields[3], std::move(notes) });
			} else if (lines.empty()) {
				notes = assWholeLine(line, *begin, assTime(fields[2]).value_or(*begin));
				if (!notes.empty()) untimed.push_back({ *begin, fields[3], std::move(notes) });
			}
		}
		if (lines.empty()) lines = std::move(untimed);
		std::stable_sort(lines.begin(), lines.end(), [](AssLine const& a, AssLine const& b) { return a.begin < b.begin; });
		return lines;
	}

	/// The styles, the one with the most lines first; with as many lines, the one that starts first
	std::vector<std::string_view> assStyles(std::vector<AssLine> const& lines) {
		std::vector<std::pair<std::string_view, int>> count;
		for (auto const& line: lines) {
			auto it = std::find_if(count.begin(), count.end(), [&](auto const& c) { return c.first == line.style; });
			if (it == count.end()) it = count.insert(count.end(), { line.style, 0 });
			++it->second;
		}
		std::stable_sort(count.begin(), count.end(), [](auto const& a, auto const& b) { return a.second > b.second; });
		std::vector<std::string_view> styles;
		for (auto const& c: count) styles.push_back(c.first);
		return styles;
	}

	/// Which singer sings each line: every style is a voice
	std::vector<SingerTarget> assTargets(std::vector<AssLine> const& lines, std::vector<std::string_view> const& styles) {
		std::vector<SingerLine> voices;
		for (auto const& line: lines) {
			auto const voice = std::find(styles.begin(), styles.end(), line.style) - styles.begin();
			voices.push_back({ line.notes.front().begin, line.notes.back().begin, static_cast<int>(voice) });
		}
		return assignSingers(voices);
	}

	std::string readText(fs::path const& file) {
		std::ifstream f(file, std::ios::binary);
		if (!f.is_open()) throw std::runtime_error("Can't open file: " + toUtf8(file));
		return std::string(std::istreambuf_iterator<char>(f), {});
	}

	/// The value of a key, or null if json is not an object or does not have it
	nlohmann::json const& child(nlohmann::json const& json, char const* key) {
		static nlohmann::json const null;
		auto const it = json.find(key);
		return it == json.end() ? null : *it;
	}
	std::string stringOr(nlohmann::json const& json, std::string const& fallback = {}) {
		return json.is_string() ? json.get<std::string>() : fallback;
	}

	struct KaraTag {
		std::string name;
		std::map<std::string, std::string> i18n;  ///< Name by language code
		std::vector<std::string> aliases;
	};

	/// The tags of a kara.moe repository, and which song is the instrumental version of which. Everything is read from
	/// disk once: many thousands of songs share the same tags.
	class KaraRepository {
	public:
		explicit KaraRepository(fs::path const& root): m_root(root), m_time(folderTime()) {
			std::error_code ec;
			for (auto const& entry: fs::directory_iterator(root / "tags", fs::directory_options::skip_permission_denied, ec)) {
				// <name>.<id8>.tag.json, and the name may hold dots itself: "will.i.am.1234abcd.tag.json"
				std::string const file = toUtf8(entry.path().filename());
				constexpr std::string_view suffix = ".tag.json";
				if (file.size() < suffix.size() + 9 || file.compare(file.size() - suffix.size(), suffix.size(), suffix) != 0) continue;
				auto const id = file.size() - suffix.size() - 8;
				if (file[id - 1] != '.') continue;
				m_tagFiles[file.substr(id, 8)] = file;
				if (file.compare(0, id - 1, "Off Vocal") == 0) m_offVocal = file.substr(id, 8);
			}
			findInstrumentals();
		}

		/// False once files were added to or removed from the repository
		bool isCurrent() const { return m_time == folderTime(); }

		/// The contents of a song's .kara.json
		nlohmann::json kara(std::string const& id) const { return nlohmann::json::parse(readText(karaFile(id))); }

		/// The song's tags of one kind, such as "singers", in the order of the .kara.json
		std::vector<KaraTag const*> tags(nlohmann::json const& kara, char const* kind) {
			std::vector<KaraTag const*> ret;
			for (auto const& id: child(child(child(kara, "data"), "tags"), kind)) {
				if (auto const* t = tag(stringOr(id))) ret.push_back(t);
			}
			return ret;
		}

		/// The song's audio or video file; empty if the .kara.json names none
		fs::path media(nlohmann::json const& kara) const {
			auto const& medias = child(kara, "medias");
			if (!medias.is_array() || medias.empty()) return {};
			std::string const file = stringOr(child(medias.front(), "filename"));
			return file.empty() ? fs::path() : m_root / "medias" / fromUtf8(file);
		}

		/// The media file of the song's instrumental version; empty if it has none
		fs::path instrumental(std::string const& id) const {
			auto const it = m_instrumentals.find(id);
			return it == m_instrumentals.end() ? fs::path() : it->second.media;
		}
		/// The song that uses this one as its instrumental version; empty if none does
		std::string instrumentalOf(std::string const& id) const {
			auto const it = m_instrumentalOf.find(id);
			return it == m_instrumentalOf.end() ? std::string() : it->second;
		}

	private:
		struct Instrumental {
			std::string id;
			fs::path media;
			double difference;  ///< Largest difference between the start of a line here and in the song
		};

		fs::path karaFile(std::string const& id) const { return m_root / "karaokes" / fromUtf8(id + ".kara.json"); }
		std::vector<std::int64_t> folderTime() const {
			return { lastWriteTime(m_root / "tags"), lastWriteTime(m_root / "karaokes"), lastWriteTime(m_root / "lyrics"), lastWriteTime(m_root / "medias") };
		}

		KaraTag const* tag(std::string const& id) {
			std::string const key = id.substr(0, 8);
			if (auto const it = m_tags.find(key); it != m_tags.end()) return &it->second;
			auto const file = m_tagFiles.find(key);
			if (file == m_tagFiles.end()) return nullptr;
			auto const json = nlohmann::json::parse(readText(m_root / "tags" / fromUtf8(file->second)));
			auto const& data = child(json, "tag");
			KaraTag ret;
			ret.name = stringOr(child(data, "name"));
			auto const& i18n = child(data, "i18n");
			if (i18n.is_object()) for (auto const& [language, name]: i18n.items()) ret.i18n[language] = stringOr(name);
			for (auto const& alias: child(data, "aliases")) ret.aliases.push_back(stringOr(alias));
			return &m_tags.emplace(key, std::move(ret)).first->second;
		}

		/// Start of every sung line of a song
		std::vector<double> lineStarts(std::string const& id) const {
			fs::path const file = m_root / "lyrics" / fromUtf8(id + ".ass");
			if (!fs::is_regular_file(file)) return {};
			std::vector<double> starts;
			std::string const text = readText(file);
			for (auto const& line: assRead(text)) starts.push_back(line.begin);
			return starts;
		}

		/// An "Off Vocal" version whose lines start at the same moments as those of the song it is a version of (its
		/// parent) is that song's instrumental. Others, such as the short version of a full song, stay songs of their own.
		void findInstrumentals() {
			if (m_offVocal.empty()) return;
			std::vector<std::string> ids;
			std::error_code ec;
			for (auto const& entry: fs::directory_iterator(m_root / "karaokes", fs::directory_options::skip_permission_denied, ec)) {
				std::string const file = toUtf8(entry.path().filename());
				constexpr std::string_view suffix = ".kara.json";
				if (file.size() <= suffix.size() || file.compare(file.size() - suffix.size(), suffix.size(), suffix) != 0) continue;
				ids.push_back(file.substr(0, file.size() - suffix.size()));
			}
			std::sort(ids.begin(), ids.end());
			for (auto const& id: ids) {
				try {
					addInstrumental(id);
				} catch (std::exception const& e) {
					SpdLogger::notice(LogSystem::SONGPARSER, "kara.moe: could not check if {} is an instrumental version: {}", id, e.what());
				}
			}
			for (auto const& [song, instrumental]: m_instrumentals) m_instrumentalOf[instrumental.id] = song;
		}

		void addInstrumental(std::string const& id) {
			std::string const text = readText(karaFile(id));
			if (text.find(m_offVocal) == std::string::npos) return;  // Saves parsing the many other songs
			auto const kara = nlohmann::json::parse(text);
			if (!isOffVocal(kara)) return;
			fs::path const file = media(kara);
			if (file.empty() || !fs::is_regular_file(file)) return;
			auto const starts = lineStarts(id);
			if (starts.empty()) return;
			for (auto const& entry: child(child(kara, "data"), "parents")) {
				std::string const parent = stringOr(entry);
				if (parent.empty() || !fs::is_regular_file(karaFile(parent))) continue;
				auto const parentKara = this->kara(parent);
				auto const parentMedia = media(parentKara);
				if (isOffVocal(parentKara) || parentMedia.empty() || !fs::is_regular_file(parentMedia)) continue;
				auto const parentStarts = lineStarts(parent);
				if (parentStarts.size() != starts.size()) continue;
				double difference = 0.0;
				for (size_t i = 0; i < starts.size(); ++i) difference = std::max(difference, std::abs(starts[i] - parentStarts[i]));
				if (difference > ASS_SAME_START) continue;
				auto const it = m_instrumentals.find(parent);
				if (it == m_instrumentals.end() || difference < it->second.difference) m_instrumentals[parent] = { id, file, difference };
				return;
			}
		}

		bool isOffVocal(nlohmann::json const& kara) const {
			auto const& versions = child(child(child(kara, "data"), "tags"), "versions");
			return std::any_of(versions.begin(), versions.end(), [&](auto const& v) { return stringOr(v).substr(0, 8) == m_offVocal; });
		}

		fs::path m_root;
		std::vector<std::int64_t> m_time;
		std::string m_offVocal;  ///< Id (first 8 characters) of the tag "Off Vocal"
		std::unordered_map<std::string, std::string> m_tagFiles;  ///< File name by the first 8 characters of the id
		std::unordered_map<std::string, KaraTag> m_tags;  ///< The tags read so far, by the same key
		std::unordered_map<std::string, Instrumental> m_instrumentals;  ///< By the song it belongs to
		std::unordered_map<std::string, std::string> m_instrumentalOf;  ///< The song, by the instrumental's id
	};

	/// Protects the repositories: songs are parsed by the song loader, but reloaded from the sing screen
	std::mutex repositoryMutex;

	/// The repository in a folder, read on first use and again after its files changed. Call with repositoryMutex locked.
	KaraRepository& karaRepository(fs::path const& root) {
		static std::map<fs::path, KaraRepository> repositories;
		auto it = repositories.find(root);
		if (it != repositories.end() && !it->second.isCurrent()) {
			repositories.erase(it);
			it = repositories.end();
		}
		if (it == repositories.end()) it = repositories.emplace(root, KaraRepository(root)).first;
		return it->second;
	}

	/// The title in the song's default language, else in English, else in any language
	std::string karaTitle(nlohmann::json const& data) {
		auto const& titles = child(data, "titles");
		if (!titles.is_object()) return {};
		std::string const language = stringOr(child(data, "titles_default_language"));
		std::string title = stringOr(child(titles, language.c_str()));
		if (title.empty()) title = stringOr(child(titles, "eng"));
		for (auto it = titles.begin(); title.empty() && it != titles.end(); ++it) title = stringOr(*it);
		return title;
	}

	/// The kind of song, with its number if the series has several: "OP 2", "ED", "Insert", "Character Song"
	std::string karaSongType(KaraTag const& tag, nlohmann::json const& order) {
		bool const insert = tag.name == "IN";
		if (insert || tag.name == "OP" || tag.name == "ED") {
			return (insert ? "Insert" : tag.name) + (order.is_number_integer() ? fmt::format(" {}", order.get<int>()) : "");
		}
		if (tag.name == "MV" || tag.name == "AMV" || tag.name == "PV" || tag.name == "CM") return tag.name;
		auto const it = tag.i18n.find("eng");  // The others have less common abbreviations, such as CS and IS
		return it == tag.i18n.end() || it->second.empty() ? tag.name : it->second;
	}

	/// Whether this is the short version of a song that opens or ends a series or movie. kara.moe marks an opening or
	/// ending only if it is the full version, and not even always then, so the duration has to tell.
	bool karaIsTvSize(KaraRepository& repository, nlohmann::json const& kara) {
		constexpr double maxDuration = 150.0;  // Most take about 90 seconds; a longer one is a complete song
		auto const has = [&](char const* kind, std::initializer_list<std::string_view> names) {
			auto const tags = repository.tags(kara, kind);
			return std::any_of(tags.begin(), tags.end(), [&](auto const* tag) { return std::find(names.begin(), names.end(), tag->name) != names.end(); });
		};
		if (!has("songtypes", { "OP", "ED" })) return false;
		// Some series have no origin, or only that of a web or video release
		if (!has("origins", { "TV Series", "Movie" }) && (!has("families", { "Animation" }) || has("origins", { "Video Game", "Visual Novel" }))) return false;
		auto const& medias = child(kara, "medias");
		auto const& duration = medias.is_array() && !medias.empty() ? child(medias.front(), "duration") : medias;
		return duration.is_number() && duration.get<double>() <= maxDuration;
	}

	/// One name for the artist, as a song can have a long row of singers: the first, in the language of the title. Few
	/// tags have a name in every language; their own name then is the usual one, in Latin script.
	std::string karaArtist(std::vector<KaraTag const*> const& tags, std::string const& language) {
		for (auto const* tag: tags) {
			if (auto const it = tag->i18n.find(language); it != tag->i18n.end() && !it->second.empty()) return it->second;
			if (!tag->name.empty()) return tag->name;
		}
		return {};
	}

	/// "Anime" if it is one, and the genres of kara.moe, such as "Idol" and "Mecha"
	std::string karaGenre(KaraRepository& repository, nlohmann::json const& kara) {
		auto const has = [&](char const* kind, std::string_view name) {
			auto const tags = repository.tags(kara, kind);
			return std::any_of(tags.begin(), tags.end(), [&](auto const* tag) { return tag->name == name; });
		};
		std::string genre;
		if (has("families", "Animation")) genre = has("collections", "West") ? "Animation" : "Anime";
		for (auto const* tag: repository.tags(kara, "genres")) genre += (genre.empty() ? "" : ", ") + tag->name;
		return genre;
	}

	/// Every name of the song and of all its artists and series, one per line, so that a search also finds those not shown
	std::string karaOtherNames(KaraRepository& repository, nlohmann::json const& kara) {
		std::string names;
		std::set<std::string> seen{ "" };
		auto const add = [&](std::string const& name) {
			if (seen.insert(name).second) names += (names.empty() ? "" : "\n") + name;
		};
		auto const& data = child(kara, "data");
		for (auto const& title: child(data, "titles")) add(stringOr(title));
		for (auto const& title: child(data, "titles_aliases")) add(stringOr(title));
		for (auto const* kind: { "singergroups", "singers", "franchises", "series" }) {
			for (auto const* tag: repository.tags(kara, kind)) {
				add(tag->name);
				for (auto const& [language, name]: tag->i18n) add(name);
				for (auto const& alias: tag->aliases) add(alias);
			}
		}
		return names;
	}
}

AssSongParser::AssSongParser(std::string content): m_content(std::move(content)) {}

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

void AssSongParser::assParseMetadata(Song& song) {
	std::string const id = toUtf8(song.filename.stem());
	{
		std::lock_guard<std::mutex> l(repositoryMutex);
		auto& repository = karaRepository(song.filename.parent_path().parent_path());

		if (std::string const owner = repository.instrumentalOf(id); !owner.empty()) {
			throw SongParserException(song, fmt::format("kara.moe: {} is the instrumental of {}, so not listed as a song of its own.", id, owner), 0, false);
		}

		auto const kara = repository.kara(id);
		auto const& data = child(kara, "data");

		song.title = karaTitle(data);
		if (song.title.empty()) throw std::runtime_error("Required header title missing");
		std::set<std::string> versions;
		for (auto const* tag: repository.tags(kara, "versions")) versions.insert(tag->name);
		std::set<std::string> features;
		for (auto const* tag: repository.tags(kara, "misc")) features.insert(tag->name);
		// Versions that sound different are in the title; those that only look different are in the tags, below
		std::string const title = toLower(song.title);
		if (versions.count("Cover")) song.title += " (Cover)";
		if (versions.count("Acoustic") && title.find("acoustic") == std::string::npos) song.title += " (Acoustic)";
		if (versions.count("Metal") && title.find("metal") == std::string::npos) song.title += " (Metal)";  // Not after "Animetal Vers."
		if (features.count("Remix") && title.find("remix") == std::string::npos) song.title += " (Remix)";
		if (!versions.count("Full") && karaIsTvSize(repository, kara)) song.title += " (TV)";
		else if (versions.count("Short")) song.title += " (Short)";
		if (versions.count("Off Vocal")) song.title += " (Instrumental)";

		std::string const language = stringOr(child(data, "titles_default_language"), "eng");  // As in karaTitle()
		song.artist.clear();
		for (auto const* kind: { "singergroups", "singers", "franchises", "series" }) {
			song.artist = karaArtist(repository.tags(kara, kind), language);
			if (!song.artist.empty()) break;
		}
		if (song.artist.empty()) {
			song.artist = "N/A";
			SpdLogger::notice(LogSystem::SONGPARSER, "ASS Parser ({}) -- Artist not found for title={}.", song.filename, song.title);
		}

		song.language.clear();
		for (auto const* tag: repository.tags(kara, "langs")) {  // The first is the main one
			if (tag->name == "und") continue;  // "Undefined language"
			if (auto const it = tag->i18n.find("eng"); it != tag->i18n.end()) { song.language = it->second; break; }
		}
		auto const authors = repository.tags(kara, "authors");
		song.creator = authors.empty() ? std::string() : authors.front()->name;
		song.genre = karaGenre(repository, kara);

		song.tags.clear();
		auto const addTag = [&song](std::string const& name) {
			if (!name.empty()) song.tags += (song.tags.empty() ? "" : ", ") + name;
		};
		for (auto const* tag: repository.tags(kara, "series")) addTag(tag->name);
		for (auto const* tag: repository.tags(kara, "songtypes")) addTag(karaSongType(*tag, child(data, "songorder")));
		for (auto const* version: { "Alternative", "Dance", "Non-Latin" }) if (versions.count(version)) addTag(version);
		for (auto const* feature: { "Creditless", "Parody", "Humor" }) if (features.count(feature)) addTag(feature);
		for (auto const* tag: repository.tags(kara, "warnings")) addTag(tag->name == "epilepsy" ? "Epilepsy" : tag->name);

		if (auto const& year = child(data, "year"); year.is_number_integer()) song.year = year.get<int>();
		song.providedBy = "Kara.Moe";
		song.otherNames = karaOtherNames(repository, kara);

		fs::path const media = repository.media(kara);
		song.music[TrackName::BGMUSIC] = media;
		// An audio file has no video; parseSong() uses the picture inside it, as kara.moe does
		if (!isAudioFile(media)) song.video = media;
		// The song's own audio is the full mix and the "Off Vocal" version the instrumental; there is no separate vocals file.
		fs::path const instrumental = repository.instrumental(id);
		if (!instrumental.empty()) song.music[TrackName::INSTRUMENTAL] = instrumental;
		song.supportsInstrumental = !instrumental.empty();
	}

	auto const& media = song.music[TrackName::BGMUSIC];
	if (media.empty() || !fs::exists(media)) {
		song.loadStatus = Song::LoadStatus::PARSERERROR;
		SpdLogger::error(LogSystem::SONGPARSER, "ASS Parser ({}) -- Required song file is not available at path={}", song.filename, media);
	}

	// Dummy tracks so the song browser shows duets before the notes are loaded
	auto const lines = assRead(m_content);
	auto const targets = assTargets(lines, assStyles(lines));
	song.insertVocalTrack(TrackName::VOCAL_LEAD, VocalTrack(TrackName::VOCAL_LEAD));
	if (std::find(targets.begin(), targets.end(), SingerTarget::P2) != targets.end()) song.insertVocalTrack(DUET_P2, VocalTrack(DUET_P2));
}

void AssSongParser::assParse(Song& song) {
	auto lines = assRead(m_content);
	if (lines.empty()) throw std::runtime_error("No lyrics found");

	// Times are stored in seconds; a fine BPM grid only matters for finalize()'s overlap fixes.
	song.m_bpms.clear();
	addBPM(song, 0, 1500, 0.0);

	auto const styles = assStyles(lines);
	auto const targets = assTargets(lines, styles);
	std::vector<Notes> p1, p2;
	for (size_t i = 0; i < lines.size(); ++i) (targets[i] == SingerTarget::P2 ? p2 : p1).push_back(std::move(lines[i].notes));

	// With one or two styles, a singer is a style; more are shared out over the singers
	bool const shared = styles.size() > 2;
	song.vocalTracks.clear();
	song.insertVocalTrack(TrackName::VOCAL_LEAD, VocalTrack(shared && !p2.empty() ? "Singer 1" : std::string(styles[0])));
	addLyricLines(song.getVocalTrack(TrackName::VOCAL_LEAD), std::move(p1), ASS_TONE);
	if (!p2.empty()) {
		song.insertVocalTrack(DUET_P2, VocalTrack(shared ? "Singer 2" : std::string(styles[1])));
		addLyricLines(song.getVocalTrack(DUET_P2), std::move(p2), ASS_TONE);
		buildDuetTrack(song);
	}
}
