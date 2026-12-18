#include "attachedpicture.hh"
#include "midiparser.hh"
#include "songparserutil.hh"

#include "unicode.hh"
#include "util.hh"

#include <boost/range/adaptor/reversed.hpp>
#include <fmt/format.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iterator>
#include <limits>
#include <numeric>
#include <regex>
#include <set>
#include <stdexcept>
#include <string>

namespace SongParserUtil {

	void assign (int& var, std::string const& str) {
		try {
			var = std::stoi (str);
		} catch (...) {
			throw std::runtime_error ("\"" + str + "\" is not valid integer value");
		}
	}
	void assign (unsigned& var, std::string const& str) {
		try {
			var = stou(str);
		} catch (...) {
			throw std::runtime_error ("\"" + str + "\" is not valid unsigned integer value");
		}
	}
	void assign (float& var, std::string const& str) {
		try {
			var = sconv<float>(str);  // Locale-independent, accepts ',' as decimal separator
		} catch (...) {
			throw std::runtime_error ("\"" + str + "\" is not valid floating point value");
		}
	}
	void assign (double& var, std::string const& str) {
		try {
			var = sconv<double>(str);  // Locale-independent, accepts ',' as decimal separator
		} catch (...) {
			throw std::runtime_error ("\"" + str + "\" is not valid floating point value");
		}
	}
	void assign (bool& var, std::string const& str) {
		auto lowerStr = UnicodeUtil::toLower(str);
		auto is_yes = lowerStr == "yes" || str == "1";
		auto is_no = lowerStr == "no" || str == "0";
		if (!is_yes && !is_no) { throw std::runtime_error ("Invalid boolean value: " + str); }
		var = is_yes;
	}
	void eraseLast (std::string& s, char ch) {
		if (!s.empty() && (*s.rbegin() == ch)) {s.erase (s.size() - 1); }
	}

	bool getLine(std::istream& stream, std::string& line, unsigned& linenum) {
		++linenum;
		return static_cast<bool>(std::getline(stream, line));
	}

	Song::BPM getBPM(Song const& song, double ts) {
		for (auto& itb : reverse(song.m_bpms)) {
			if (itb.begin <= ts)
				return itb;
		}
		throw std::runtime_error("No BPM definition prior to this note...");
	}

	double tsTime(Song const& song, double ts, double gap) {
		if (song.m_bpms.empty()) {
			if (ts != 0) { throw std::runtime_error("BPM data missing"); }
			return gap;
		}
		for (std::vector<Song::BPM>::const_reverse_iterator it = song.m_bpms.rbegin(); it != song.m_bpms.rend(); ++it) {
			if (it->ts <= ts) { return it->begin + (ts - it->ts) * it->step; }
		}
		throw std::logic_error("INTERNAL ERROR: BPM data invalid");
	}

	void addBPM(Song& song, double ts, float bpm, double gap) {
		if (!((bpm >= 1.0f) && (bpm < 1e12))) { throw std::runtime_error("Invalid BPM value"); }
		if (!song.m_bpms.empty() && (song.m_bpms.back().ts >= ts)) {
			if (song.m_bpms.back().ts < ts) { throw std::runtime_error("Invalid BPM timestamp"); }
			song.m_bpms.pop_back();	// Some ITG songs contain repeated BPM definitions...
		}
		song.m_bpms.push_back(Song::BPM(tsTime(song, ts, gap), ts, bpm));
	}

	void guessFiles(Song& song) {
		// List of fields containing filenames, and auto-matching regexps, in order of priority
		const std::vector<std::pair<fs::path*, char const*> > fields = {
			{ &song.cover, R"((cover|album|label|banner|bn|\[co\])\.(png|jpeg|jpg|webp|svg)$)" },
			{ &song.background, R"((background|bg|\[bg\])\.(png|jpeg|jpg|webp|svg)$)" },
			{ &song.cover, R"(\.(png|jpeg|jpg|webp|svg)$)" },
			{ &song.background, R"(\.(png|jpeg|jpg|webp|svg)$)" },
			{ &song.video, R"(\.(avi|mpg|mpeg|flv|mov|mp4|mkv|m4v|webm)$)" },
			{ &song.midifilename, R"(^notes\.mid$)" },
			{ &song.midifilename, R"(\.mid$)" },
			{ &song.music[TrackName::PREVIEW], R"(^preview\.(mp3|m4a|ogg|opus|aac)$)" },
			{ &song.music[TrackName::GUITAR], R"(^guitar\.(mp3|m4a|ogg|opus|aac)$)" },
			{ &song.music[TrackName::BASS], R"(^(bass|rhythm)\.(mp3|m4a|ogg|opus|aac)$)" },
			{ &song.music[TrackName::DRUMS], R"(^drums(_1)?\.(mp3|m4a|ogg|opus|aac)$)" },
			{ &song.music[TrackName::DRUMS_SNARE], R"(^drums_2\.(mp3|m4a|ogg|opus|aac)$)" },
			{ &song.music[TrackName::DRUMS_CYMBALS], R"(^drums_3\.(mp3|m4a|ogg|opus|aac)$)" },
			{ &song.music[TrackName::DRUMS_TOMS], R"(^drums_4\.(mp3|m4a|ogg|opus|aac)$)" },
			{ &song.music[TrackName::KEYBOARD], R"(^key(board|s)\.(mp3|m4a|ogg|opus|aac)$)" },
			{ &song.music[TrackName::GUITAR_COOP], R"(^guitar_coop\.(mp3|m4a|ogg|opus|aac)$)"},
			{ &song.music[TrackName::GUITAR_RHYTHM], R"(^guitar_rhythm\.(mp3|m4a|ogg|opus|aac)$)"},
			{ &song.music[TrackName::VOCAL_LEAD], R"(^vocals_1\.(mp3|m4a|ogg|opus|aac)$)" },
			{ &song.music[TrackName::VOCAL_LEAD], R"(^vocals\.(mp3|m4a|ogg|opus|aac)$)" },
			{ &song.music[TrackName::VOCAL_BACKING], R"(^vocals_2\.(mp3|m4a|ogg|opus|aac)$)" },
			{ &song.music[TrackName::BGMUSIC], R"(^song(s)?\.(mp3|m4a|ogg|opus|aac)$)" },
			{ &song.music[TrackName::BGMUSIC], R"(\.(mp3|m4a|ogg|opus|aac)$)" },
		};

		std::string logMissing, logFound;

		// Run checks, remove bogus values and construct regexps
		bool missing = false;
		for (auto const& p : fields) {
			const fs::path& file = *p.first;
			if (file.empty()) {
				missing = true;
			} else if (!song.fileFacts().isRegularFile(file)) {
				fmt::format_to(std::back_inserter(logMissing), "\n    {}{}", SpdLogger::newLineDec, file.filename());
				missing = true;
			}
		}

		if (!missing) {
			return;	// All OK!
		}
		// Try matching all files in song folder with any field
		std::set<fs::path> files(fs::directory_iterator{ song.path }, fs::directory_iterator{});
		for (unsigned i = 0; i < fields.size(); ++i) {
			fs::path& field = *fields[i].first;
			if (field.empty()) {
				auto const regexp = std::regex(fields[i].second, std::regex_constants::icase);
				for (fs::path const& f : files) {
					std::string name = f.filename().string();  // File basename
					if (!regex_search(name, regexp)) {
						continue;  // No match for current file
					}
					field = f;
					fmt::format_to(std::back_inserter(logFound), "\n    {}{}", SpdLogger::newLineDec, f.filename());
				}
			}
			files.erase(field);  // Remove from available options
		}
		song.music[TrackName::PREVIEW].clear();  // We don't currently support preview tracks (TODO: proper handling in audio.cc).

		if (logFound.empty() && logMissing.empty()) {
			return;
		}
		if (!logMissing.empty()) {
			logMissing.insert(0, fmt::format("SongParser, processing song={} - {}({}).\n  {}Missing files:", song.artist, song.title, song.filename, SpdLogger::newLineDec));
			SpdLogger::notice(LogSystem::SONGPARSER, logMissing);
		}
		if (!logFound.empty()) {
			logFound.insert(0, fmt::format("SongParser, processing song={} - {}({}).\n  {}Autodetected files:", song.artist, song.title, song.filename, SpdLogger::newLineDec));
			SpdLogger::debug(LogSystem::SONGPARSER, logFound);
		}
	}

	void useAttachedPicture(Song& song) {
		if (!song.cover.empty() && fs::is_regular_file(song.cover)) return;
		auto const audio = song.music.find(TrackName::BGMUSIC);
		if (audio == song.music.end() || !isAudioFile(audio->second) || !hasAttachedPicture(audio->second)) return;
		song.cover = audio->second;
		if (song.background.empty() || !fs::is_regular_file(song.background)) song.background = audio->second;
	}

	void vocalsTogether(Song& song) {
		auto togetherIt = song.vocalTracks.find("Together");
		if (togetherIt == song.vocalTracks.end()) { return; }
		Notes& together = togetherIt->second.notes;
		if (!together.empty()) { return; }
		Notes notes;
		// Collect usable vocal tracks
		struct TrackInfo {
			typedef Notes::const_iterator It;
			It it, end;
			TrackInfo(It begin, It end) :
				it(begin), end(end) {}
		};
		std::vector<TrackInfo> tracks;
		for (auto& nt : song.vocalTracks) {
			togetherIt->second.noteMin = std::min(togetherIt->second.noteMin, nt.second.noteMin);
			togetherIt->second.noteMax = std::max(togetherIt->second.noteMax, nt.second.noteMax);

			Notes& n = nt.second.notes;
			if (!n.empty()) { tracks.push_back(TrackInfo(n.begin(), n.end())); }
		}
		if (tracks.empty()) { return; }
		// Combine notes
		// FIXME: This should do combining on sentence level rather than note-by-note
		TrackInfo* trk = &tracks.front();
		while (trk) {
			Note const& n = *trk->it;
			notes.push_back(n);
			++trk->it;
			trk = nullptr;
			// Iterate all tracks past the processed note and find the new earliest track
			for (TrackInfo& trk2 : tracks) {
				// Skip until a sentence that begins after the note ended
				while (trk2.it != trk2.end && trk2.it->begin < n.end) { ++trk2.it; }
				if (trk2.it == trk2.end) { continue; }
				if (!trk || (trk2.it->begin < trk->it->begin)) { trk = &trk2; }
			}
		}
		together.swap(notes);
	}

	std::vector<SingerTarget> assignSingers(std::vector<SingerLine> const& lines) {
		std::vector<SingerTarget> targets(lines.size(), SingerTarget::BOTH);
		int const voices = std::accumulate(lines.begin(), lines.end(), 0, [](int n, SingerLine const& l) { return std::max(n, l.voice + 1); });
		if (voices <= 2) {
			for (size_t i = 0; i < lines.size(); ++i) {
				if (lines[i].voice == 0) targets[i] = SingerTarget::P1;
				else if (lines[i].voice == 1) targets[i] = SingerTarget::P2;
			}
			return targets;
		}
		// A line is busy until its last syllable has started (plus a small margin), so a closing timestamp that lingers
		// into the next line does not count as singing at the same time.
		constexpr double margin = 0.03;
		constexpr int minPartLines = 3;  // A voice with fewer lines is not a part of its own
		auto const clash = [&](SingerLine const& a, SingerLine const& b) {
			return std::max(a.begin, b.begin) < std::min(a.end, b.end) + margin;
		};

		// Whole voices first: the biggest voice is singer 1; every next voice, biggest first, goes to the singer where
		// it clashes least with the voices already there. On a tie it goes opposite the voices it takes turns with, so
		// voices that alternate also alternate on screen; then to the singer with fewer lines.
		std::vector<int> count(static_cast<size_t>(voices), 0);
		for (auto const& l: lines) if (l.voice >= 0) ++count[static_cast<size_t>(l.voice)];
		std::vector<std::vector<int>> clashes(static_cast<size_t>(voices), std::vector<int>(static_cast<size_t>(voices), 0));
		std::vector<size_t> byTime;
		for (size_t i = 0; i < lines.size(); ++i) if (lines[i].voice >= 0) byTime.push_back(i);
		std::stable_sort(byTime.begin(), byTime.end(), [&](size_t a, size_t b) { return lines[a].begin < lines[b].begin; });
		for (size_t i = 0; i < byTime.size(); ++i) {
			SingerLine const& line = lines[byTime[i]];
			// Later lines start later still, so none clashes after the first that starts when this one has ended
			for (size_t j = i + 1; j < byTime.size() && lines[byTime[j]].begin < line.end + margin; ++j) {
				int const a = line.voice, b = lines[byTime[j]].voice;
				if (a == b || !clash(line, lines[byTime[j]])) continue;
				++clashes[static_cast<size_t>(a)][static_cast<size_t>(b)];
				++clashes[static_cast<size_t>(b)][static_cast<size_t>(a)];
			}
		}
		// How often a line of one voice directly follows a line of another
		std::vector<std::vector<int>> turns(static_cast<size_t>(voices), std::vector<int>(static_cast<size_t>(voices), 0));
		for (size_t k = 1; k < byTime.size(); ++k) {
			int const a = lines[byTime[k - 1]].voice, b = lines[byTime[k]].voice;
			if (a == b) continue;
			++turns[static_cast<size_t>(a)][static_cast<size_t>(b)];
			++turns[static_cast<size_t>(b)][static_cast<size_t>(a)];
		}
		std::vector<int> byCount;
		for (int v = 0; v < voices; ++v) if (count[static_cast<size_t>(v)] > 0) byCount.push_back(v);
		std::stable_sort(byCount.begin(), byCount.end(), [&](int a, int b) { return count[static_cast<size_t>(a)] > count[static_cast<size_t>(b)]; });
		std::vector<int> singerOf(static_cast<size_t>(voices), 0);
		int singerLines[2] = { 0, 0 };
		std::vector<int> placed;
		// A song with two real parts is a duet anyway, so a small voice may go to singer 2 as well. With only one real
		// part it stays with singer 1, so a line or two do not turn the song into a duet.
		bool const duet = std::count_if(count.begin(), count.end(), [&](int c) { return c >= minPartLines; }) >= 2;
		for (int v: byCount) {
			int cost[2] = { 0, 0 }, turn[2] = { 0, 0 };
			for (int w: placed) {
				cost[singerOf[static_cast<size_t>(w)]] += clashes[static_cast<size_t>(v)][static_cast<size_t>(w)];
				turn[singerOf[static_cast<size_t>(w)]] += turns[static_cast<size_t>(v)][static_cast<size_t>(w)];
			}
			bool const small = count[static_cast<size_t>(v)] < minPartLines;
			int singer = 0;
			if (placed.empty()) singer = 0;
			else if (cost[0] != cost[1]) singer = (cost[1] < cost[0]) ? 1 : 0;
			else if (small && !duet) singer = 0;
			else if (turn[0] != turn[1]) singer = (turn[0] > turn[1]) ? 1 : 0;
			else singer = (singerLines[1] < singerLines[0]) ? 1 : 0;
			singerOf[static_cast<size_t>(v)] = singer;
			singerLines[singer] += count[static_cast<size_t>(v)];
			placed.push_back(v);
		}

		// Then single lines: one that still clashes with its singer's previous line moves to the other singer if free.
		std::vector<size_t> order(lines.size());
		std::iota(order.begin(), order.end(), size_t{0});
		std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return lines[a].begin < lines[b].begin; });
		double busyUntil[2] = { -std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity() };
		for (size_t i: order) {
			SingerLine const& line = lines[i];
			if (line.voice < 0) continue;  // Everyone sings it
			int singer = singerOf[static_cast<size_t>(line.voice)];
			auto const isFree = [&](int s) { return busyUntil[s] + margin <= line.begin; };
			if (!isFree(singer) && isFree(1 - singer)) singer = 1 - singer;
			targets[i] = (singer == 0) ? SingerTarget::P1 : SingerTarget::P2;
			busyUntil[singer] = std::max(busyUntil[singer], line.end);
		}
		return targets;
	}

	void addLyricLines(VocalTrack& track, std::vector<Notes> lines, float tone) {
		constexpr double lineGap = 0.02;  // Kept between a clipped line and the next one
		constexpr double minDuration = 0.01;
		std::stable_sort(lines.begin(), lines.end(), [](Notes const& a, Notes const& b) { return a.front().begin < b.front().begin; });
		for (size_t i = 0; i < lines.size(); ++i) {
			Notes& notes = lines[i];
			double const next = (i + 1 < lines.size()) ? lines[i + 1].front().begin - lineGap : std::numeric_limits<double>::infinity();
			for (auto& n: notes) {
				if (n.begin + minDuration <= next) n.end = std::min(n.end, next);
				n.end = std::max(n.end, n.begin + minDuration);
			}
			track.notes.insert(track.notes.end(), notes.begin(), notes.end());
			Note sleep;
			sleep.type = Note::Type::SLEEP;
			sleep.begin = sleep.end = track.notes.back().end;
			sleep.note = sleep.notePrev = tone;
			track.notes.push_back(sleep);
		}
		track.noteMin = track.noteMax = tone;
	}

	void buildDuetTrack(Song& song) {
		bool skip;
		Notes s1, s2, merged, finalDuet;
		s1 = song.getVocalTrack(TrackName::VOCAL_LEAD).notes;
		s2 = song.getVocalTrack(SongParserUtil::DUET_P2).notes;
		std::merge(s1.begin(), s1.end(), s2.begin(), s2.end(), std::back_inserter(merged), Note::ltBegin);
		VocalTracks const& tracks = song.vocalTracks;
		std::string duetName = tracks.at(TrackName::VOCAL_LEAD).name + " & " + tracks.at(SongParserUtil::DUET_P2).name;
		song.insertVocalTrack(SongParserUtil::DUET_BOTH, duetName);
		VocalTrack& duetTrack = song.getVocalTrack(SongParserUtil::DUET_BOTH);
		Notes& duetNotes = duetTrack.notes;
		duetNotes.clear();

		for (auto currentNote: merged) {
			skip = false;
			if (!finalDuet.empty()) {
				if (currentNote.type == Note::Type::SLEEP) {
					auto prevToLast = ++(finalDuet.rbegin());
					if (finalDuet.size() >= 2 && prevToLast->type == Note::Type::SLEEP) {
						SpdLogger::info(LogSystem::SONGPARSER, "SongParser ({}) -- Phrase formed by a single syllable is most likely our fault, We'll skip the break.", song.filename);
						skip = true;
					}
				}
				else {
					if (Note::overlapping(finalDuet.back(),currentNote)) {
						SpdLogger::info(LogSystem::SONGPARSER, "SongParser ({}) -- Will try to fix overlap (most likely between both singers) with a linebreak.", song.filename);
						Note lineBreak = Note();
						lineBreak.type = Note::Type::SLEEP;
						double beatDur = getBPM(song, finalDuet.back().begin).step;
						double newEnd = (currentNote.begin - 2*beatDur);
						lineBreak.begin = lineBreak.end = newEnd;
						if (finalDuet.back().type != Note::Type::SLEEP) {
							finalDuet.back().end = newEnd;
							if (currentNote.type == Note::Type::SLEEP) { skip = true; }
							if (!skip) { finalDuet.push_back(lineBreak); }
						}
					}
				}
			}
			if (!skip) { finalDuet.push_back(currentNote); }
		}
		auto finalNote = std::unique(finalDuet.begin(), finalDuet.end(), Note::equal);
		finalDuet.erase(finalNote, finalDuet.end());
		duetNotes.swap(finalDuet);
		duetTrack.noteMin = std::min(song.getVocalTrack(TrackName::VOCAL_LEAD).noteMin, song.getVocalTrack(SongParserUtil::DUET_P2).noteMin);
		duetTrack.noteMax = std::max(song.getVocalTrack(TrackName::VOCAL_LEAD).noteMax, song.getVocalTrack(SongParserUtil::DUET_P2).noteMax);
	}

	void finalize(Song& song, unsigned tsPerBeat, unsigned tsEnd, double gap) {
		vocalsTogether(song);
		std::string fixUpMsg;
		for (auto& nt : song.vocalTracks) {
			VocalTrack& vocal = nt.second;
			// Remove empty sentences
			{
				Note::Type lastType = Note::Type::NORMAL;

				for (auto itn = vocal.notes.begin(); itn != vocal.notes.end();) {
					if (itn->type == Note::Type::SLEEP) { itn->end = itn->begin; ++itn; continue; }
					auto next = (itn + 1);

					// Try to fix overlapping syllables.
					if (next != vocal.notes.end() && Note::overlapping(*itn, *next)) {
						double beatDur = getBPM(song, itn->begin).step;
						double newEnd = (next->begin - beatDur);
						fmt::format_to(std::back_inserter(fixUpMsg), "Overlapping notes=({}, {}). After changing duration, end={}, length={}", itn->syllable, next->syllable, newEnd, newEnd - itn->begin);
						if ((newEnd - itn->begin) >= beatDur) {
							itn->end = newEnd;
						}
						else if (next->type != Note::Type::SLEEP) {
							fmt::format_to(std::back_inserter(fixUpMsg), "\n{}Resulting note too short, will combine them instead.", SpdLogger::newLineDec);
							fmt::format_to(std::back_inserter(itn->syllable), "-{}", next->syllable);
							itn->end = next->end;
							vocal.notes.erase(next);
						}
						else {
							next->begin = next->end = itn->end;
						}
					}
					Note::Type type = itn->type;
					if (type == Note::Type::SLEEP && lastType == Note::Type::SLEEP) {
						itn = vocal.notes.erase(itn);
						fmt::format_to(std::back_inserter(fixUpMsg), "\n{}Discarding empty sentence at position={}", SpdLogger::newLineDec, itn->begin);
					}
					else {
						++itn;
					}
					lastType = type;
				}
			}
			// Adjust negative notes
			if (vocal.noteMin <= 0) {
				float shift = (1.0f - std::floor(vocal.noteMin / 12.0f)) * 12.0f;
				vocal.noteMin += shift;
				vocal.noteMax += shift;
				fmt::format_to(std::back_inserter(fixUpMsg), "\n{}Negative notes found, minimum pitch={}. Will transpose the entire song by {} octaves to compensate.", SpdLogger::newLineDec, vocal.noteMin - shift, shift / 12);
				for (auto& elem : vocal.notes) {
					elem.note += shift;
					elem.notePrev += shift;
				}
			}
			// Set begin/end times
			if (!vocal.notes.empty()) {
				vocal.beginTime = vocal.notes.front().begin;
				vocal.endTime = vocal.notes.back().end;
			}
			else {
				vocal.beginTime = vocal.endTime = 0.0;
			}
			// Find where the lyrics lines begin, for skipping the instrumental breaks
			vocal.findLineBegins();
			// Compute maximum score
			double max_score = 0.0;
			for (auto& note : vocal.notes) { max_score += note.maxScore(); }
			vocal.m_scoreFactor = 1.0 / max_score;
		}
		if (!fixUpMsg.empty()) {
			fixUpMsg.insert(0, fmt::format("SongParser, processing song={} - {}({}).", song.artist, song.title, song.filename));
			SpdLogger::debug(LogSystem::SONGPARSER, fixUpMsg);
		}
		if (tsPerBeat) {
			// Add song beat markers
			for (unsigned ts = 0; ts < tsEnd; ts += tsPerBeat) { song.beats.push_back(tsTime(song, static_cast<double>(ts), gap)); }
		}
	}

	void parseSong(Song& song, std::function<void(Song&)> const& parseHeader, std::function<void(Song&)> const& parseNotes, bool midiHeader, bool guess) {
		bool headerAlreadyParsed = song.loadStatus == Song::LoadStatus::HEADER;
		auto t4 = std::chrono::steady_clock::now();
		if (!headerAlreadyParsed) parseHeader(song);
		auto t5 = std::chrono::steady_clock::now();
		if (guess) guessFiles(song);
		if (!headerAlreadyParsed) useAttachedPicture(song);
		auto t5End = std::chrono::steady_clock::now();

		if (headerAlreadyParsed) {
			if (!song.m_bpms.empty()) {
				// The initial gap is already baked into the cached BPM entry's begin time; recover it from
				// there instead of relying on it having been re-parsed from the file on this fresh instance.
				double gap = song.m_bpms.front().begin;
				float bpm = static_cast<float>(15.0 / song.m_bpms.front().step);
				song.m_bpms.clear();
				addBPM(song, 0, bpm, gap);
			}
			parseNotes(song);
			song.loadStatus = Song::LoadStatus::FULL;
			return;
		}
		// Only for formats whose tracks are in the MIDI file. guessFiles picks up any *.mid in the folder, and for
		// other formats one is a stray (e.g. UltraSinger writes one next to its TXT): its tracks would replace the
		// song's own vocals and its tempo the song's BPM.
		if (midiHeader && !song.midifilename.empty()) {
			MidiParser::parseHeader(song);
		}
		auto t7End = std::chrono::steady_clock::now();
		if (song.loadStatus != Song::LoadStatus::PARSERERROR) {
			song.loadStatus = Song::LoadStatus::HEADER;
		}
		SpdLogger::notice(LogSystem::SONGS, "{}: Header parse took {}ms\nGuessFiles took {}ms\nMidiParse took {}ms",
			song.filename,
			std::chrono::duration<double, std::milli>(t5 - t4).count(),
			std::chrono::duration<double, std::milli>(t5End - t5).count(),
			std::chrono::duration<double, std::milli>(t7End - t5End).count()
		);
	}
}
