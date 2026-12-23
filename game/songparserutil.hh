#pragma once

#include "song.hh"

#include <functional>
#include <istream>
#include <string>
#include <vector>

namespace SongParserUtil {
	const std::string DUET_P2 = "Duet singer";	// FIXME
	const std::string DUET_BOTH = "Both singers";	// FIXME
	/// Parse an int from string and assign it to a variable
	void assign(int& var, std::string const& str);
	/// Parse an unsigned int from string and assign it to a variable
	void assign(unsigned& var, std::string const& str);
	/// Parse a double from string and assign it to a variable
	void assign(double& var, std::string const& str);
	/// Parse a float from string and assign it to a variable
	void assign(float& var, std::string const& str);
	/// Parse a boolean from string and assign it to a variable
	void assign(bool& var, std::string const& str);
	/// Erase last character if it matches
	void eraseLast(std::string& s, char ch = ' ');

	/// Read a line, tracking the line number for error reporting
	bool getLine(std::istream& stream, std::string& line, unsigned& linenum);
	/// Find the BPM in effect at the given timestamp
	Song::BPM getBPM(Song const& song, double ts);
	/// Convert a timestamp (beats) into time (seconds); gap is the fallback offset used before any BPM is defined
	double tsTime(Song const& song, double ts, double gap);
	/// Append a BPM change at the given timestamp
	void addBPM(Song& song, double ts, float bpm, double gap);
	/// Auto-detect cover/background/video/audio files that weren't specified explicitly
	void guessFiles(Song& song);
	/// Merge per-singer vocal tracks into a combined "Together" track
	void vocalsTogether(Song& song);
	/// Who sings a lyric line, as decided by assignSingers()
	enum class SingerTarget { P1, P2, BOTH };
	/// A lyric line as input for assignSingers()
	struct SingerLine {
		double begin;  ///< Start of the first syllable, in seconds
		double end;    ///< Start of the last syllable, in seconds: the line is busy until then
		int voice;     ///< Who sings it (a colour, a style...), numbered from 0; -1 for a line everyone sings
	};
	/// Distribute lyric lines over the two singers Performous can show at once.
	/// - Up to two voices: voice 0 is singer 1, voice 1 singer 2.
	/// - More voices: whole voices are shared out, so each player keeps following the same voices. The biggest voice
	///   is singer 1; each next voice goes to the singer where it clashes least with the voices already there. On a
	///   tie it goes opposite the voices it takes turns with, then to the singer with fewer lines. A voice of one or
	///   two lines is not a part of its own: in a song with only one real part it stays with singer 1 unless it
	///   clashes there.
	///   A line that still clashes with its singer's previous line moves to the other singer if that one is free.
	/// Lines with voice -1 are for both singers.
	std::vector<SingerTarget> assignSingers(std::vector<SingerLine> const& lines);
	/// Without a cover file, use the picture inside the song's audio file (if any) as the cover, and also as the
	/// background if there is no file for that either
	void useAttachedPicture(Song& song);
	/// Add lyric lines without pitch (each the notes of one line, never empty) to a track, in time order and with a line
	/// break after each. A line that overlaps the next one keeps all its syllables: the next line then shows only when
	/// this one ends, so its first syllables are not lit. A syllable that only lingers into the next line ends there.
	void addLyricLines(VocalTrack& track, std::vector<Notes> lines, float tone);
	/// Build the DUET_BOTH track from VOCAL_LEAD and DUET_P2
	void buildDuetTrack(Song& song);
	/// Post-process notes after parsing: merge duet tracks, fix overlaps/empty sentences, compute score, add beat markers
	void finalize(Song& song, unsigned tsPerBeat, unsigned tsEnd, double gap);

	/// Shared two-pass load control flow: header-only pass on first load, full notes pass once the
	/// header is already known. Also handles guessFiles, BPM recompute, and the MIDI header hook.
	/// midiHeader: the format keeps its tracks in a MIDI file (INI), so read them from midifilename in the header pass.
	/// guess: auto-detect missing files in the song folder; off for formats that keep many songs in one folder (ASS).
	void parseSong(Song& song, std::function<void(Song&)> const& parseHeader, std::function<void(Song&)> const& parseNotes, bool midiHeader = false, bool guess = true);
}


