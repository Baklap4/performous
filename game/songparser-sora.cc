#include "songparser-sora.hh"

#include "fs.hh"
#include "libxml++.hh"
#include "log.hh"
#include "songparserutil.hh"
#include "unicode.hh"

#include <fmt/format.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <regex>
#include <set>
#include <stdexcept>

/// @file
/// Soramimi Karaoke (.txt + optional .xml) and LRC / Enhanced LRC parser.
///
/// Soramimi lyrics: per-syllable timestamps [mm:ss:cc], a syllable runs until the next timestamp.
///   [00:02:31]so [00:02:84]FUCK[00:03:25]
/// Lines may start with <FONT COLOR = "#RRGGBB">: every colour is a singer, uncoloured lines are sung by both.
/// An optional sibling .xml lists versions (txt + mp3 pairs) and holds the metadata.
/// LRC uses [mm:ss.xx] (one per line) or Enhanced LRC <mm:ss.xx> word tags, plus [ar:], [ti:], [offset:] headers.
/// There is no pitch information, so every note gets the same tone (like the kara.moe parser).

using namespace SongParserUtil;

namespace {
	constexpr float SORA_TONE = 30.0f;
	constexpr double SORA_LINE_GAP = 0.02;      ///< Gap kept between a clipped line and the next line on the same track
	constexpr double SORA_OPEN_END = 0.5;       ///< Duration of a final syllable that has no closing timestamp
	constexpr double SORA_MIN_DURATION = 0.01;
	constexpr double SORA_FIRST_LEAD = 0.2;     ///< Longest a late first syllable is moved before the second one

	const std::regex soraTimestamp(R"(\[(\d{1,3}):(\d{2})(?:[.:](\d{1,3}))?\])");
	const std::regex soraEnhancedTimestamp(R"(<(\d{1,3}:\d{2}(?:[.:]\d{1,3})?)>)");
	// Some files write "#FF A0 7A", and one closes the tag twice: <font color="#8e7cc3">>[02:40:88]She's
	const std::regex soraFontOpen(R"(^\s*<font\s+color\s*=\s*"?\s*#?([0-9a-f ]{6,11}?)\s*"?\s*>(?:\s*>)*)", std::regex::icase);
	// A tag that lost its closing '>', such as <font color="#8e7cc3"[02:55:68]For (Hazbin Hotel - Ready For This)
	const std::regex soraFontOpenUnclosed(R"(^\s*<font\s+color\s*=\s*"\s*#?([0-9a-f]{6})\s*")", std::regex::icase);
	const std::regex soraFontClose(R"(</font\s*>)", std::regex::icase);
	const std::regex soraHeaderTag(R"(^\s*\[([a-z#]+):([^\]]*)\]\s*$)", std::regex::icase);
	const std::regex soraFirstLine(
		R"(^\s*(<font[^>]*>\s*)?)"                       // Optional colour tag
		R"((\[\d{1,3}:\d{2}([.:]\d{1,3})?\]|\[[a-z#]+:))", // A timestamp or an LRC header tag
		std::regex::icase);

	struct SoraSegment {
		double time;
		std::string text;  ///< Text following the timestamp (may be empty)
	};

	struct SoraLine {
		int color = -1;    ///< Index into the colour list, -1 when uncoloured
		std::vector<SoraSegment> segments;
		double begin() const { return segments.front().time; }
	};

	struct SoraFile {
		std::vector<std::string> colors;  ///< Distinct colours in order of appearance
		std::vector<SoraLine> lines;
		std::map<std::string, std::string> tags;  ///< LRC header tags, lowercase key
		unsigned untimedLines = 0;
	};

	std::string soraTrim(std::string const& s) {
		auto b = s.find_first_not_of(" \t\r\n");
		if (b == std::string::npos) return {};
		auto e = s.find_last_not_of(" \t\r\n");
		return s.substr(b, e - b + 1);
	}

	std::string soraAttr(xmlpp::Element const& elem, std::string const& name) {
		xmlpp::Attribute const* a = elem.get_attribute(name);
		return a ? std::string(a->get_value()) : std::string();
	}

	std::string toLowerAscii(std::string s) {
		std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return s;
	}

	double soraTime(std::smatch const& m, double offset) {
		double t = std::stoi(m[1].str()) * 60.0 + std::stoi(m[2].str());
		if (m[3].matched) {
			std::string frac = m[3].str();
			t += std::stoi(frac) / std::pow(10.0, static_cast<double>(frac.size()));
		}
		return t - offset;
	}

	bool soraIsUTF8(std::string const& s) {
		for (size_t i = 0; i < s.size();) {
			auto const c = static_cast<unsigned char>(s[i]);
			size_t len = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 0;
			if (len == 0 || i + len > s.size()) return false;
			for (size_t j = 1; j < len; ++j) if ((static_cast<unsigned char>(s[i + j]) >> 6) != 0x2) return false;
			i += len;
		}
		return true;
	}

	/// Soramimi Karaoke Maker writes ANSI (Windows-1252). Use UTF-8 only when the file has a BOM or is valid UTF-8;
	/// automatic detection misreads short files whose only non-ASCII character is a curly quote.
	std::string soraLoadText(fs::path const& file) {
		std::ifstream f(file, std::ios::binary);
		std::stringstream ss;
		ss << f.rdbuf();
		std::string raw = ss.str();
		if (raw.rfind("\xEF\xBB\xBF", 0) == 0) return raw.substr(3);
		if (raw.rfind("\xFF\xFE", 0) == 0 || raw.rfind("\xFE\xFF", 0) == 0) return UnicodeUtil::convertToUTF8(raw, file.string());
		if (soraIsUTF8(raw)) return raw;
		return UnicodeUtil::convertToUTF8From(raw, "windows-1252");
	}

	/// Repair typing slips around timestamps, each seen in the Soramimi library:
	/// [<font color="#0066CC">01:15:04] (tag inside the bracket), [[02:35:48] (doubled bracket), [01:07:9*3] (stray *),
	/// sin01:07:16] (missing bracket), ze!][04:37:15] (stray bracket) and control characters. Line is without colour tag.
	std::string soraRepair(std::string line) {
		static const std::regex control(R"([\x00-\x08\x0b-\x1f\x7f])");
		static const std::regex doubled(R"(\[+(?=\[\d{1,3}:\d{2}))");
		static const std::regex star(R"((\[[\d:.]*)\*+([\d:.*]*\]))");
		static const std::regex missing(R"((^|[^\[\d:])(\d{1,3}:\d{2}[.:]\d{2}\]))");
		static const std::regex stray(R"(([^\d\s])\](?=\[\d{1,3}:\d{2}))");
		line = std::regex_replace(line, control, "");
		line = std::regex_replace(line, doubled, "");
		for (int i = 0; i < 3; ++i) line = std::regex_replace(line, star, "$1$2");
		line = std::regex_replace(line, missing, "$1[$2");
		line = std::regex_replace(line, stray, "$1");
		return line;
	}

	/// Read the whole file (already converted to UTF-8) into lines, colours and header tags.
	SoraFile soraRead(std::string const& data) {
		SoraFile file;
		std::istringstream in(data);
		std::string raw;
		std::vector<std::pair<std::string, std::string>> pending;  // colour, line text; parsed once [offset:] is known
		while (std::getline(in, raw)) {
			std::string line = soraTrim(raw);
			if (line.empty()) continue;
			std::smatch m;
			if (std::regex_match(line, m, soraHeaderTag)) {
				file.tags[toLowerAscii(m[1].str())] = soraTrim(m[2].str());
				continue;
			}
			static const std::regex tagInBracket(R"(^\[\s*(<font[^>]*>))", std::regex::icase);
			line = std::regex_replace(line, tagInBracket, "$1[");
			std::string color;
			if (std::regex_search(line, m, soraFontOpen) || std::regex_search(line, m, soraFontOpenUnclosed)) {
				color = toLowerAscii(m[1].str());
				color.erase(std::remove(color.begin(), color.end(), ' '), color.end());
				line = m.suffix().str();
			}
			line = std::regex_replace(line, soraFontClose, "");
			line = std::regex_replace(line, soraEnhancedTimestamp, "[$1]");  // Enhanced LRC <mm:ss.xx> -> [mm:ss.xx]
			pending.emplace_back(color, soraRepair(line));
		}

		double offset = 0.0;
		if (auto it = file.tags.find("offset"); it != file.tags.end()) {
			try { offset = std::stod(it->second) / 1000.0; } catch (...) {}  // LRC: positive offset shows lyrics sooner
		}

		for (auto const& [color, text]: pending) {
			SoraLine line;
			auto begin = text.cbegin();
			std::smatch m;
			std::string lead;
			while (std::regex_search(begin, text.cend(), m, soraTimestamp)) {
				if (!line.segments.empty()) line.segments.back().text += m.prefix().str();
				else lead = m.prefix().str();  // Untimed text before the first timestamp joins the first syllable
				line.segments.push_back({ soraTime(m, offset), lead });
				begin = m.suffix().first;
			}
			if (line.segments.empty()) { ++file.untimedLines; continue; }
			line.segments.back().text += std::string(begin, text.cend());
			if (!color.empty()) {
				auto it = std::find(file.colors.begin(), file.colors.end(), color);
				line.color = static_cast<int>(it - file.colors.begin());
				if (it == file.colors.end()) file.colors.push_back(color);
			}
			file.lines.push_back(std::move(line));
		}
		return file;
	}

	/// For a file without singer colours: which lines go to the second singer. A line goes there when it is sung at
	/// the same moment as the singer 1 line before it (most of that line is still to come when it starts) and the
	/// second singer is free. A line that only overlaps a little stays with singer 1.
	std::vector<bool> soraSecondSinger(SoraFile const& file) {
		std::vector<bool> second(file.lines.size(), false);
		auto syllables = [](SoraLine const& line) {
			std::vector<double> begins;
			for (auto const& seg: line.segments) if (seg.text.find_first_not_of(" \t") != std::string::npos) begins.push_back(seg.time);
			return begins;
		};
		auto endOf = [](SoraLine const& line) {
			double end = line.segments.front().time;
			for (auto const& seg: line.segments) end = std::max(end, seg.time);
			return end;
		};
		std::vector<size_t> order;
		std::vector<std::vector<double>> begins(file.lines.size());
		for (size_t i = 0; i < file.lines.size(); ++i) {
			begins[i] = syllables(file.lines[i]);
			if (!begins[i].empty()) order.push_back(i);
		}
		std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return begins[a].front() < begins[b].front(); });
		std::optional<size_t> lastP1;
		double p2End = -std::numeric_limits<double>::infinity();
		for (size_t i: order) {
			double const start = begins[i].front();
			if (lastP1) {
				auto const& prev = begins[*lastP1];
				auto late = std::count_if(prev.begin(), prev.end(), [&](double t) { return t + SORA_MIN_DURATION > start - SORA_LINE_GAP; });
				if (late * 2 >= static_cast<long>(prev.size()) && p2End <= start - SORA_LINE_GAP) {
					second[i] = true;
					p2End = endOf(file.lines[i]);
					continue;
				}
			}
			lastP1 = i;
		}
		return second;
	}

	/// Soramimi names karaoke versions "...(Karaoke version).txt", "...(Instrumental).txt" and the like.
	bool soraIsKaraokeName(fs::path const& file) {
		static const std::regex karaokeName(R"(karaoke|instrumental|off.?vocal|\binst\b|backing)", std::regex::icase);
		return std::regex_search(file.filename().string(), karaokeName);
	}

	/// All timestamps of a lyrics file, as written
	std::vector<std::string> soraStamps(fs::path const& file) {
		std::string const text = soraLoadText(file);
		std::vector<std::string> out;
		for (auto it = std::sregex_iterator(text.begin(), text.end(), soraTimestamp); it != std::sregex_iterator(); ++it) out.push_back(it->str());
		return out;
	}

	/// The audio file next to a karaoke .txt, with the same name, or empty
	fs::path soraKaraokeAudio(fs::path const& txt) {
		for (auto const& ext: { ".mp3", ".ogg", ".opus", ".m4a", ".aac", ".flac", ".wav" }) {
			fs::path candidate = txt;
			candidate.replace_extension(ext);
			if (fs::is_regular_file(candidate)) return candidate;
		}
		return {};
	}

	/// The song a karaoke .txt is the instrumental of: among the other versions in the folder with exactly the same
	/// timestamps, the one named most like the karaoke version without its "Karaoke" part. So "Golden(Karaoke ver)"
	/// belongs to "Golden", not to "Golden(Acapella ver)". Empty when no version has the same timing.
	fs::path soraKaraokeOwner(fs::path const& karaoke) {
		static const std::regex karaokeWords(R"((karaoke|instrumental|off.?vocal|\binst\b|backing)( version| ver)?)", std::regex::icase);
		auto plain = [](std::string const& s) {
			std::string out;
			for (unsigned char c: s) if (std::isalnum(c)) out += static_cast<char>(std::tolower(c));
			return out;
		};
		std::string const base = plain(std::regex_replace(karaoke.stem().string(), karaokeWords, ""));
		std::vector<std::string> stamps;
		fs::path best;
		size_t bestPrefix = 0, bestDiff = 0;
		std::vector<fs::path> versions;
		for (auto const& entry: fs::directory_iterator(karaoke.parent_path(), fs::directory_options::skip_permission_denied)) {
			auto const& p = entry.path();
			if (entry.is_regular_file() && toLowerAscii(p.extension().string()) == ".txt" && !soraIsKaraokeName(p)) versions.push_back(p);
		}
		std::sort(versions.begin(), versions.end());
		for (auto const& p: versions) {
			if (stamps.empty()) stamps = soraStamps(karaoke);
			if (soraStamps(p) != stamps) continue;
			std::string const name = plain(p.stem().string());
			size_t prefix = 0;
			while (prefix < name.size() && prefix < base.size() && name[prefix] == base[prefix]) ++prefix;
			size_t const diff = name.size() > base.size() ? name.size() - base.size() : base.size() - name.size();
			if (best.empty() || prefix > bestPrefix || (prefix == bestPrefix && diff < bestDiff)) { best = p; bestPrefix = prefix; bestDiff = diff; }
		}
		return best;
	}

	/// For a song's .txt: the audio of the karaoke version in the same folder that belongs to it, or empty.
	fs::path soraFindInstrumental(fs::path const& txt) {
		std::vector<fs::path> candidates;
		for (auto const& entry: fs::directory_iterator(txt.parent_path(), fs::directory_options::skip_permission_denied)) {
			auto const& p = entry.path();
			if (entry.is_regular_file() && p != txt && toLowerAscii(p.extension().string()) == ".txt" && soraIsKaraokeName(p)) candidates.push_back(p);
		}
		std::sort(candidates.begin(), candidates.end());
		for (auto const& p: candidates) {
			fs::path const audio = soraKaraokeAudio(p);
			if (!audio.empty() && soraKaraokeOwner(p) == txt) return audio;
		}
		return {};
	}

	/// Guess the language from the lyrics, as Soramimi files do not say. Most songs are Japanese in romaji, whose words
	/// are built from romaji syllables and full of particles; Chinese pinyin and Korean romanization have their own
	/// letter patterns; other languages are told apart by their most common words. Empty when unsure.
	std::string soraGuessLanguage(SoraFile const& file) {
		static const std::map<std::string, std::set<std::string>> common = {
			{ "Japanese", { "wa", "wo", "no", "ni", "ga", "de", "to", "mo", "ka", "kara", "made", "yo", "ne", "na", "desu", "masu", "shite", "kimi",
				"boku", "watashi", "anata", "ore", "koto", "mono", "naka", "sora", "yume", "kokoro", "ai", "itsumo", "zutto", "mada", "sou", "dake",
				"nai", "nara", "te", "tte", "kedo" } },
			{ "English", { "the", "you", "and", "my", "is", "in", "it", "of", "that", "your", "all", "be", "for", "we", "this", "love", "just", "like",
				"can", "what", "dont", "im", "know", "when", "with", "are", "but", "will", "every", "never" } },
			{ "Dutch", { "de", "het", "een", "en", "ik", "je", "jij", "niet", "is", "dat", "van", "met", "op", "mijn", "maar", "wat", "zo", "nog",
				"wel", "er", "ook", "naar", "als", "bij" } },
			{ "German", { "der", "die", "das", "und", "ich", "du", "nicht", "ist", "ein", "eine", "mit", "mein", "dich", "mich", "wir", "sie", "es",
				"auf", "zu" } },
			{ "French", { "le", "les", "et", "je", "une", "des", "est", "pas", "que", "qui", "mon", "moi", "toi", "dans", "pour", "sur", "tu",
				"comme", "rien", "petit", "oui", "cest", "jour", "vie", "amour", "nous", "vous", "elle", "avec", "tout", "mais" } },
			{ "Spanish", { "el", "los", "las", "yo", "que", "en", "una", "es", "por", "con", "para", "pero", "como" } },
			{ "Latin", { "et", "in", "est", "non", "ad", "cum", "sed", "qui", "quae", "quod", "ut", "deus", "dei", "dona", "nobis", "pacem", "eius",
				"meus", "mea", "sum", "sunt", "per", "pro", "ex", "ab", "nos", "vos", "ave", "domine", "gloria", "sanctus", "mundi", "lux", "vita",
				"caelum", "terra", "requiem", "eis", "tuam", "tua", "illius", "quam", "esse", "kyrie", "eleison", "virgo", "fons", "sancta",
				"maria", "gratia", "plena" } },
			{ "Italian", { "il", "che", "di", "un", "una", "per", "non", "sono", "mi", "ti", "con", "del", "della", "io", "ma", "come", "quel",
				"dolce", "amore", "cuore", "sei", "mio", "mia", "tutto" } },
			{ "Polish", { "nie", "sie", "na", "jest", "ja", "ty", "jak", "co", "mnie", "juz", "tak", "moc", "ze", "mam", "czy", "tylko", "bo" } },
			{ "Chinese", { "de", "wo", "ni", "ta", "shi", "bu", "zai", "le", "wei", "xin", "yi", "ge", "zhe", "ren", "shang", "women", "nimen",
				"meiyou", "yige", "ai", "zhi", "jiu", "dou", "hui", "yao", "shuo", "xiang", "qu", "lai", "zhong" } },
		};
		static const std::set<std::string> filler = { "la", "na", "oh", "ah", "yeah", "hey", "ooh", "uh", "woah", "wo", "whoa", "ha", "lala", "nana" };
		static const std::regex pinyin(R"(^(?:(?:zh|ch|sh|[bpmfdtnlgkhjqxrzcsyw])?(?:iang|iong|uang|ang|eng|ing|ong|ian|iao|uai|uan|ai|ei|ao|ou|an|en|in|un|ia|ie|iu|ua|uo|ui|ue|er|a|o|e|i|u|v))+$)");
		static const std::regex pinyinOnly(R"([qx]|zh|ng$|ao|uang|ian)");  // Never or rarely in romaji
		auto isRomaji = [](std::string const& w) {
			static const std::string single = "kgsztdnhbpmyrwfjvc", vowels = "aiueo";
			static const std::set<std::string> pairs = { "sh", "ch", "ts", "ky", "gy", "ny", "hy", "by", "py", "my", "ry" };
			size_t i = 0;
			while (i < w.size()) {
				auto vowelAt = [&](size_t k) { return k < w.size() && vowels.find(w[k]) != std::string::npos; };
				if (i + 2 < w.size() && pairs.count(w.substr(i, 2)) && vowelAt(i + 2)) i += 3;
				else if (single.find(w[i]) != std::string::npos && vowelAt(i + 1)) i += 2;
				else if (vowelAt(i) || w[i] == 'n' || w[i] == '-') i += 1;
				else return false;
			}
			return true;
		};
		// Words from the lyrics (lowercase letters only, apostrophes dropped), the first 300 are plenty
		std::vector<std::string> words;
		std::vector<bool> capitals;  // Written in capitals: in Japanese songs, Soramimi writes the English parts so
		for (auto const& line: file.lines) {
			std::string text, word;
			for (auto const& seg: line.segments) text += seg.text;  // Syllables join into words
			bool upper = true;
			for (unsigned char c: text + " ") {
				if (c == '\'') continue;
				if (std::isalpha(c) && c < 0x80) { upper = upper && std::isupper(c); word += static_cast<char>(std::tolower(c)); continue; }
				if (!word.empty() && !filler.count(word)) { words.push_back(word); capitals.push_back(upper && word.size() > 1); }
				word.clear();
				upper = true;
			}
			if (words.size() >= 300) break;
		}
		if (words.empty()) return {};
		double const n = static_cast<double>(words.size());
		std::map<std::string, double> score;
		for (auto const& [lang, set]: common) score[lang] = static_cast<double>(std::count_if(words.begin(), words.end(), [&](std::string const& w) { return set.count(w) > 0; })) / n;
		double romaji = 0, chinese = 0, korean = 0;
		for (auto const& w: words) {
			bool const r = isRomaji(w);
			romaji += r;
			if (std::regex_search(w, pinyinOnly) && std::regex_match(w, pinyin)) ++chinese;
			if (!r && (w.find("eo") != std::string::npos || w.find("eu") != std::string::npos)) ++korean;
		}
		romaji /= n; chinese /= n; korean /= n;
		if (romaji >= 0.7 && score["Japanese"] >= 0.08 && chinese < 0.28 && korean < 0.1) return "Japanese";
		if (chinese >= 0.28 && score["Chinese"] >= 0.05) return "Chinese";
		if (korean >= 0.1) return "Korean";
		std::string best;
		for (auto const& [lang, value]: score) if (lang != "Chinese" && (best.empty() || value > score[best])) best = lang;
		if (score[best] >= 0.15) return best;
		if (romaji >= 0.6) return "Japanese";
		// Japanese mixed with English: the language with more words. Words in capitals and common English words count
		// as English, other romaji words as Japanese.
		static const std::set<std::string> english = { "the", "you", "and", "my", "is", "in", "it", "of", "that", "your", "all", "be", "for",
			"we", "this", "love", "just", "like", "can", "what", "dont", "im", "know", "when", "with", "are", "but", "will", "every", "never",
			"me", "to", "a", "i", "so", "do", "go", "no", "on", "up", "out", "down" };
		double jp = 0, en = 0;
		for (size_t i = 0; i < words.size(); ++i) {
			if (capitals[i] || english.count(words[i])) ++en;
			else if (isRomaji(words[i])) ++jp;
		}
		jp /= n; en /= n;
		if (jp >= 0.15 && en >= 0.15) return jp >= en ? "Japanese" : "English";
		if (jp < 0.2 && en >= 0.15) return "English";
		if (jp >= 0.45) return "Japanese";
		// Every song gets a language: the best match among the common words, else Japanese or English, whichever has
		// more words (sung sounds and invented languages, as in Ar Tonelico, end up here)
		if (score[best] >= 0.05) return best;
		return jp >= en ? "Japanese" : "English";
	}

	/// Which singer sings each line. The voice of a line comes from the singer colours:
	/// - no colours: voice 0, except lines sung at the same moment as another line (soraSecondSinger), voice 1;
	/// - one colour: uncoloured lines voice 0, coloured lines voice 1 (all voice 0 if every line is coloured);
	/// - two colours: the colour (in order of appearance), uncoloured lines are for everyone;
	/// - three or more colours: the colour, and uncoloured lines are a voice of their own (often the main singer,
	///   such as Charlie in Hazbin Hotel - Ready For This; in group songs it is the chorus, which then has one singer).
	/// SongParserUtil::assignSingers() then maps voices to singers, sharing out three or more voices.
	std::vector<SingerTarget> soraTargets(SoraFile const& file) {
		std::vector<SingerLine> lines;
		std::vector<bool> second;
		if (file.colors.empty()) second = soraSecondSinger(file);
		bool const uncolored = std::any_of(file.lines.begin(), file.lines.end(), [](SoraLine const& l) { return l.color < 0; });
		for (size_t i = 0; i < file.lines.size(); ++i) {
			SoraLine const& line = file.lines[i];
			SingerLine l{ line.begin(), line.begin(), 0 };
			bool first = true;
			for (auto const& seg: line.segments) {
				if (seg.text.find_first_not_of(" \t") == std::string::npos) continue;
				if (first) l.begin = seg.time;
				l.end = std::max(first ? seg.time : l.end, seg.time);
				first = false;
			}
			if (file.colors.empty()) l.voice = second[i] ? 1 : 0;
			else if (file.colors.size() == 1) l.voice = (uncolored && line.color == 0) ? 1 : 0;
			else if (line.color >= 0) l.voice = line.color;
			else l.voice = (file.colors.size() == 2) ? -1 : static_cast<int>(file.colors.size());
			lines.push_back(l);
		}
		return SongParserUtil::assignSingers(lines);
	}

	/// Turn one line into notes (without the trailing SLEEP). An open final syllable gets end = NaN.
	/// prevEnd is the last timestamp of the previous line on the same track, NaN if there is none.
	Notes soraLineNotes(SoraLine const& line, double prevEnd) {
		Notes notes;
		auto segs = line.segments;
		// Tapping jitter such as [00:19:03]te[00:19:01]kou: move the late timestamp between its neighbours,
		// then never let time run backwards; a syllable left without duration is glued to the next one.
		for (size_t i = 0; i + 1 < segs.size(); ++i) {
			double const next = segs[i + 1].time;
			if (segs[i].time <= next) continue;
			if (i > 0) {
				if (segs[i - 1].time < next) segs[i].time = (segs[i - 1].time + next) / 2;
			} else if (std::isnan(prevEnd)) {
				segs[i].time = next - SORA_FIRST_LEAD / 2;
			} else if (prevEnd < next) {
				// Between the end of the previous line and the second syllable, but not far before it
				segs[i].time = std::max((prevEnd + next) / 2, next - SORA_FIRST_LEAD);
			} else {
				segs[i].time = next;  // No room before the previous line ends: glued to the next syllable
			}
		}
		for (size_t i = 1; i < segs.size(); ++i) segs[i].time = std::max(segs[i].time, segs[i - 1].time);
		std::string carry;  // Syllable without duration, glued to the next one
		for (size_t i = 0; i < segs.size(); ++i) {
			if (!carry.empty()) { segs[i].text = carry + segs[i].text; carry.clear(); }
			bool const tooShort = i + 1 < segs.size() && segs[i + 1].time - segs[i].time < SORA_MIN_DURATION;
			if (tooShort && (segs[i + 1].time <= segs[i].time || i + 2 < segs.size())) { carry = segs[i].text; continue; }
			std::string const& text = segs[i].text;
			if (text.find_first_not_of(" \t") == std::string::npos) {
				// A gap. Keep word separation if the previous syllable did not end with a space.
				if (!text.empty() && !notes.empty() && notes.back().syllable.back() != ' ') notes.back().syllable += ' ';
				continue;
			}
			Note n;
			n.type = Note::Type::NORMAL;
			n.begin = segs[i].time;
			n.end = (i + 1 < segs.size()) ? segs[i + 1].time : std::nan("");
			n.syllable = text;
			n.note = n.notePrev = SORA_TONE;
			notes.push_back(n);
		}
		return notes;
	}
}

SoraSongParser::SoraSongParser(std::string) {}  // Reads the file itself: its charset is detected differently (see soraLoadText)

void SoraSongParser::parse(Song& song) {
	try {
		SongParserUtil::parseSong(song,
			[this](Song& s) { soraParseMetadata(s); },
			[this](Song& s) { soraParse(s); SongParserUtil::finalize(s, 0, 0, 0.0); });
	}
	catch (SongParserException&) {
		throw;
	}
	catch (std::exception& e) {
		throw SongParserException(song, fmt::format("Caught exception={}", e.what()), 0, false);
	}
}

bool SoraSongParser::check(std::string const& data) {
	// Most of the first lines must be timed; a speaker label or title line may come first.
	static const std::regex timed(R"(\[\d{1,3}:\d{2}([.:]\d{1,3})?\])");
	std::istringstream in(data);
	std::string line;
	unsigned lines = 0, hits = 0;
	while (lines < 10 && std::getline(in, line)) {
		if (soraTrim(line).empty()) continue;
		++lines;
		if (std::regex_search(line, soraFirstLine) || std::regex_search(line, timed)) ++hits;
	}
	return hits > 0 && hits * 2 > lines;
}

bool SoraSongParser::soraParseXml(Song& song) {
	// Find a sibling .xml that lists this .txt as one of its versions. A .txt that no version names still
	// takes the song metadata when the folder holds exactly one song .xml; its title comes from the file name.
	auto const txtName = toLowerAscii(song.filename.filename().string());
	auto apply = [&](xmlpp::Element const& root, xmlpp::Element const* version) {
		auto attr = [&](std::string const& name) { return soraTrim(soraAttr(root, name)); };
		std::string const category = attr("category");
		if (version) {
			std::string const versionName = soraTrim(soraAttr(*version, "name"));
			song.title = attr("name");
			if (!versionName.empty() && song.title.find(versionName) == std::string::npos) song.title += " (" + versionName + ")";
		} else {
			// Soramimi names files "Category_Name(Version).txt"
			std::string title = song.filename.stem().string();
			if (title.size() > category.size() && toLowerAscii(title.substr(0, category.size() + 1)) == toLowerAscii(category + "_")) title = title.substr(category.size() + 1);
			auto paren = title.find('(');
			if (paren != std::string::npos && paren > 0 && title[paren - 1] != ' ') title.insert(paren, " ");
			song.title = soraTrim(title);
		}
		song.artist = attr("artist").empty() ? category : attr("artist");
		std::vector<std::string> tags;
		for (auto const& t: { attr("series"), attr("album") }) {
			if (!t.empty() && t != song.artist && std::find(tags.begin(), tags.end(), t) == tags.end()) tags.push_back(t);
		}
		song.tags.clear();
		for (auto const& t: tags) song.tags += (song.tags.empty() ? "" : ", ") + t;
		std::string const comment = attr("comment");
		std::string const versionComment = version ? soraTrim(soraAttr(*version, "comment")) : std::string();
		song.comment = comment.empty() ? versionComment : comment;
		std::string const mp3 = version ? soraTrim(soraAttr(*version, "mp3")) : std::string();
		if (!mp3.empty() && fs::is_regular_file(song.path / mp3)) song.music[TrackName::BGMUSIC] = song.path / mp3;
	};

	std::vector<std::unique_ptr<xmlpp::DomParser>> songXmls;
	for (auto const& entry: fs::directory_iterator(song.path, fs::directory_options::skip_permission_denied)) {
		if (!entry.is_regular_file() || toLowerAscii(entry.path().extension().string()) != ".xml") continue;
		try {
			std::ifstream f(entry.path(), std::ios::binary);
			std::stringstream rawStream;
			rawStream << f.rdbuf();
			std::string const raw = rawStream.str();
			// Soramimi declares Windows-1252 or shift_jis. Convert with ICU using the declared encoding,
			// so libxml2 does not need iconv and short texts are not misdetected.
			std::string xml;
			static const std::regex declRegex(R"x(encoding\s*=\s*"([^"]*)")x");
			std::smatch decl;
			std::string const head = raw.substr(0, 200);
			if (std::regex_search(head, decl, declRegex) && toLowerAscii(decl[1].str()) != "utf-8") {
				xml = UnicodeUtil::convertToUTF8From(raw, decl[1].str());
			} else {
				xml = UnicodeUtil::convertToUTF8(raw, entry.path().string());
			}
			xml = std::regex_replace(xml, declRegex, "encoding=\"UTF-8\"", std::regex_constants::format_first_only);
			auto dom = std::make_unique<xmlpp::DomParser>();
			dom->set_substitute_entities();
			dom->parse_memory(xml);
			auto const* root = dom->get_document()->get_root_node();
			if (!root || root->get_name() != "song") continue;
			for (auto const* node: root->get_children("version")) {
				auto const* version = dynamic_cast<xmlpp::Element const*>(node);
				if (!version || toLowerAscii(soraAttr(*version, "txt")) != txtName) continue;
				apply(*root, version);
				return true;
			}
			songXmls.push_back(std::move(dom));
		} catch (std::exception const& e) {
			SpdLogger::notice(LogSystem::SONGPARSER, "Soramimi: could not read {}: {}", entry.path(), e.what());
		}
	}
	if (songXmls.size() == 1) {
		SpdLogger::notice(LogSystem::SONGPARSER, "Soramimi: {} is not listed in the folder's .xml, title taken from the file name.", song.filename);
		apply(*songXmls.front()->get_document()->get_root_node(), nullptr);
		return true;
	}
	return false;
}

void SoraSongParser::soraParseMetadata(Song& song) {
	SoraFile file = soraRead(soraLoadText(song.filename));
	if (file.lines.empty()) throw std::runtime_error("No timed lyrics found");

	auto const stem = song.filename.stem().string();
	if (!soraParseXml(song)) {
		// "Artist - Title" or Soramimi's "Category_Title"; otherwise the folder above the song folder is the artist.
		auto dash = stem.find(" - ");
		auto underscore = stem.find('_');
		if (dash != std::string::npos) {
			song.artist = soraTrim(stem.substr(0, dash));
			song.title = soraTrim(stem.substr(dash + 3));
		} else if (underscore != std::string::npos) {
			song.artist = soraTrim(stem.substr(0, underscore));
			song.title = soraTrim(stem.substr(underscore + 1));
		} else {
			// e.g. "daddy.txt" in "Kaguya-sama - DADDY! DADDY! DO! [Masayuki Suzuki]": the folder says more
			std::string folder = song.path.filename().string();
			std::smatch fm;
			static const std::regex folderRegex(R"(^(.+?) - (.+?)(?: \[(.+)\])?$)");
			if (std::regex_match(folder, fm, folderRegex)) {
				song.title = soraTrim(fm[2].str());
				song.artist = fm[3].matched ? soraTrim(fm[3].str()) : soraTrim(fm[1].str());
				if (fm[3].matched) song.tags = soraTrim(fm[1].str());
			} else {
				song.artist = song.path.parent_path().filename().string();
				song.title = folder.empty() ? stem : folder;
			}
		}
	}
	// LRC header tags win over guesses
	if (auto it = file.tags.find("ar"); it != file.tags.end() && !it->second.empty()) song.artist = it->second;
	if (auto it = file.tags.find("ti"); it != file.tags.end() && !it->second.empty()) song.title = it->second;
	if (auto it = file.tags.find("by"); it != file.tags.end() && !it->second.empty()) song.creator = it->second;
	if (auto it = file.tags.find("al"); it != file.tags.end() && !it->second.empty() && song.tags.empty()) song.tags = it->second;

	// Audio: from the .xml, else the file with the same name, else the only audio file in the folder.
	// Set here so guessFiles() cannot pick the wrong version's mp3 when several versions share a folder.
	if (song.music[TrackName::BGMUSIC].empty()) {
		static const std::vector<std::string> audioExt = { ".mp3", ".ogg", ".opus", ".m4a", ".aac", ".flac", ".wav" };
		std::vector<fs::path> audioFiles;
		for (auto const& entry: fs::directory_iterator(song.path, fs::directory_options::skip_permission_denied)) {
			if (!entry.is_regular_file()) continue;
			auto ext = toLowerAscii(entry.path().extension().string());
			if (std::find(audioExt.begin(), audioExt.end(), ext) == audioExt.end()) continue;
			if (entry.path().stem().string() == stem) { song.music[TrackName::BGMUSIC] = entry.path(); break; }
			audioFiles.push_back(entry.path());
		}
		if (song.music[TrackName::BGMUSIC].empty() && audioFiles.size() == 1) song.music[TrackName::BGMUSIC] = audioFiles.front();
	}

	// Instrumental: a karaoke version in the same folder with exactly the same timestamps becomes this song's
	// instrumental track, so the "mute vocals" option switches to it. That karaoke version is then not listed as a
	// song of its own, as with UltraStar songs that name an instrumental. Versions with other timing stay separate.
	if (!soraIsKaraokeName(song.filename)) {
		auto const audio = soraFindInstrumental(song.filename);
		if (!audio.empty()) song.music[TrackName::INSTRUMENTAL] = audio;
	} else if (!soraKaraokeAudio(song.filename).empty()) {
		fs::path const owner = soraKaraokeOwner(song.filename);
		// Hidden only when that song really uses this file: with two karaoke versions (such as "without Kumiko" and
		// "without Kosuke") a song takes one, and the other stays a song of its own.
		if (!owner.empty() && soraFindInstrumental(owner) == soraKaraokeAudio(song.filename)) {
			throw SongParserException(song, fmt::format("Soramimi: {} is the instrumental of {}, so not listed as a song of its own.",
				song.filename.filename().string(), owner.filename().string()), 0, false);
		}
	}

	// Images: many folders hold one picture. Use it as cover and as background; with two, the one named after the
	// song is the cover and the other the background. (guessFiles() would use a single picture only once.)
	{
		std::vector<fs::path> images;
		for (auto const& entry: fs::directory_iterator(song.path, fs::directory_options::skip_permission_denied)) {
			auto const ext = toLowerAscii(entry.path().extension().string());
			if (entry.is_regular_file() && (ext == ".jpg" || ext == ".jpeg" || ext == ".png" || ext == ".webp")) images.push_back(entry.path());
		}
		std::sort(images.begin(), images.end());
		if (!images.empty()) {
			auto plain = [](std::string const& s) {
				std::string out;
				for (unsigned char c: s) if (std::isalnum(c)) out += static_cast<char>(std::tolower(c));
				return out;
			};
			std::string const title = plain(song.title);
			auto cover = images.front();
			for (auto const& img: images) {
				std::string const name = plain(img.stem().string());
				if (name.size() >= 4 && !title.empty() && (name.find(title) != std::string::npos || title.find(name) != std::string::npos)) { cover = img; break; }
			}
			auto background = cover;
			for (auto const& img: images) if (img != cover) { background = img; break; }
			if (song.cover.empty()) song.cover = cover;
			if (song.background.empty()) song.background = background;
		}
	}

	// Language: named in the title or file name, such as "Let it go (Polish)" or "Blazing Heart(Korean version)",
	// otherwise guessed from the lyrics
	if (song.language.empty()) {
		static const std::regex named(R"([\(\[][^\)\]]*\b(english|japanese|chinese|mandarin|korean|dutch|german|french|spanish|italian|polish|latin|russian|portuguese)\b[^\)\]]*[\)\]])", std::regex::icase);
		std::smatch lm;
		std::string const stemName = song.filename.stem().string();
		if (std::regex_search(song.title, lm, named) || std::regex_search(stemName, lm, named)) {
			std::string lang = toLowerAscii(lm[1].str());
			if (lang == "mandarin") lang = "chinese";
			lang[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(lang[0])));
			song.language = lang;
		} else {
			song.language = soraGuessLanguage(file);
		}
	}
	song.providedBy = "Soramimi";
	if (song.title.empty()) throw std::runtime_error("Required header title missing");
	if (song.artist.empty()) throw std::runtime_error("Required header artist missing");
	if (song.music[TrackName::BGMUSIC].empty() || !fs::exists(song.music[TrackName::BGMUSIC])) {
		song.loadStatus = Song::LoadStatus::PARSERERROR;
		SpdLogger::error(LogSystem::SONGPARSER, "Soramimi: no audio file found for {}", song.filename);
	}
	if (file.untimedLines > 0) {
		SpdLogger::notice(LogSystem::SONGPARSER, "Soramimi: {} skipped {} line(s) without timestamps.", song.filename, file.untimedLines);
	}

	// Dummy tracks so the song browser shows duets before the notes are loaded
	song.insertVocalTrack(TrackName::VOCAL_LEAD, VocalTrack(TrackName::VOCAL_LEAD));
	auto const targets = soraTargets(file);
	if (std::any_of(targets.begin(), targets.end(), [](SingerTarget t) { return t != SingerTarget::P1; }))
		song.insertVocalTrack(DUET_P2, VocalTrack(DUET_P2));

	// The song's own audio is the full mix and the karaoke version the instrumental; there is no separate vocals file.
	auto instrumental = song.music.find(TrackName::INSTRUMENTAL);
	song.supportsInstrumental = instrumental != song.music.end() && !instrumental->second.empty() && fs::exists(instrumental->second);
}

void SoraSongParser::soraParse(Song& song) {
	SoraFile file = soraRead(soraLoadText(song.filename));
	if (file.lines.empty()) throw std::runtime_error("No timed lyrics found");

	// Times are stored in seconds; a fine BPM grid only matters for finalize()'s overlap fixes.
	song.m_bpms.clear();
	addBPM(song, 0, 1500, 0.0);

	auto const targets = soraTargets(file);
	bool const duet = std::any_of(targets.begin(), targets.end(), [](SingerTarget t) { return t != SingerTarget::P1; });
	auto targetOf = [&](SoraLine const& line) { return targets[static_cast<size_t>(&line - file.lines.data())]; };

	// Distribute lines over the tracks. A "both" line is left out of a track where it would collide
	// with that singer's own line, so overlapping parts stay readable.
	std::vector<SoraLine const*> p1, p2;
	auto endOf = [](SoraLine const& l) { return l.segments.back().time; };
	auto collides = [&](SoraLine const& line, SingerTarget singer) {
		for (auto const& other: file.lines) {
			if (&other == &line || targetOf(other) != singer) continue;
			if (line.begin() < endOf(other) - SORA_LINE_GAP && other.begin() < endOf(line) - SORA_LINE_GAP) return true;
		}
		return false;
	};
	for (auto const& line: file.lines) {
		switch (targetOf(line)) {
			case SingerTarget::P1: p1.push_back(&line); break;
			case SingerTarget::P2: p2.push_back(&line); break;
			case SingerTarget::BOTH: {
				bool toP1 = !collides(line, SingerTarget::P1), toP2 = !collides(line, SingerTarget::P2);
				if (!toP1 && !toP2) toP1 = true;  // Overlaps both singers: singer 1, overlapping
				if (toP1) p1.push_back(&line);
				if (toP2) p2.push_back(&line);
				break;
			}
		}
	}

	// Build notes per track, in time order. A line that overlaps the next one keeps all its syllables, as in the
	// ASS parser: the next line then shows only when this one ends, so its first syllables are not lit.
	// Lines sung at the same moment already went to the second singer (soraSecondSinger), so this is a smaller overlap.
	// TODO: the ASS parser has the same problem for lines of one style and could use the same approach.
	auto build = [&](std::vector<SoraLine const*> const& lines, VocalTrack& track) {
		// Notes first: jitter fixes can move a line's first syllable, so sort by the notes, not the raw stamps.
		std::vector<std::pair<SoraLine const*, Notes>> parsed;
		double prevEnd = std::nan("");
		for (auto const* line: lines) {
			Notes notes = soraLineNotes(*line, prevEnd);
			prevEnd = std::max_element(line->segments.begin(), line->segments.end(), [](auto const& a, auto const& b) { return a.time < b.time; })->time;
			if (!notes.empty()) parsed.emplace_back(line, std::move(notes));
		}
		std::stable_sort(parsed.begin(), parsed.end(), [](auto const& a, auto const& b) { return a.second.front().begin < b.second.front().begin; });
		Notes& out = track.notes;
		for (size_t i = 0; i < parsed.size(); ++i) {
			Notes& notes = parsed[i].second;
			double const next = (i + 1 < parsed.size()) ? parsed[i + 1].second.front().begin - SORA_LINE_GAP : std::numeric_limits<double>::infinity();
			for (auto& n: notes) {
				// An open final syllable has no end in the file: guess one
				if (std::isnan(n.end)) n.end = n.begin + SORA_OPEN_END;
				// A syllable that starts before the next line ends there, so a lingering end does not delay that line
				if (n.begin + SORA_MIN_DURATION <= next) n.end = std::min(n.end, next);
				n.end = std::max(n.end, n.begin + SORA_MIN_DURATION);
			}
			if (notes.back().begin + SORA_MIN_DURATION > next) {
				SpdLogger::debug(LogSystem::SONGPARSER, "Soramimi: {} line at {}s overlaps the next line; it starts only when this one ends.",
					song.filename, parsed[i].first->begin());
			}
			out.insert(out.end(), notes.begin(), notes.end());
			Note sleep;
			sleep.type = Note::Type::SLEEP;
			sleep.begin = sleep.end = out.back().end;
			sleep.note = sleep.notePrev = SORA_TONE;
			out.push_back(sleep);
		}
		track.noteMin = track.noteMax = SORA_TONE;
	};

	song.vocalTracks.clear();
	song.insertVocalTrack(TrackName::VOCAL_LEAD, VocalTrack(duet ? "Singer 1" : TrackName::VOCAL_LEAD));
	build(p1, song.getVocalTrack(TrackName::VOCAL_LEAD));
	if (duet) {
		song.insertVocalTrack(DUET_P2, VocalTrack("Singer 2"));
		build(p2, song.getVocalTrack(DUET_P2));
		if (song.getVocalTrack(DUET_P2).notes.empty()) song.eraseVocalTrack(DUET_P2);
		else buildDuetTrack(song);
	}
}
