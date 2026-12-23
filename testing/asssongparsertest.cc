#include "common.hh"

#include "game/configuration.hh"
#include "game/fs.hh"
#include "game/song.hh"

#include <fmt/format.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <fstream>
#include <string>
#include <vector>

/// Songs in a small kara.moe repository: the metadata comes from its .kara.json and .tag.json files.

namespace {
	std::string const SONG = "11111111-0000-0000-0000-000000000000";
	std::string const OFF_VOCAL = "22222222-0000-0000-0000-000000000000";

	std::string dialogue(std::string const& start, std::string const& style, std::string const& text) {
		return fmt::format("Dialogue: 0,{},0:09:00.00,{},,0,0,0,fx,{}\n", start, style, text);
	}
	std::string ass(std::string const& dialogues) { return "[Script Info]\n[Events]\n" + dialogues; }

	class UnitTest_AssSongParser : public testing::Test {
	protected:
		fs::path root;
		Config savedConfig;

		void SetUp() override {
			savedConfig.swap(config);
			ConfigItem ignored(ConfigItem::StringList{"The"});  // Song collation reads this
			ignored.setType("string_list");
			config["game/sorting_ignore"] = ignored;
			root = fs::temp_directory_path() / "performous_ass_test" / testing::UnitTest::GetInstance()->current_test_info()->name();
			fs::remove_all(root);
			for (auto const* folder: { "lyrics", "karaokes", "tags", "medias" }) fs::create_directories(root / folder);
			tag("Off Vocal", "aaaaaaaa");
		}
		void TearDown() override {
			std::error_code ec;
			fs::remove_all(root, ec);
			config.swap(savedConfig);
		}

		void write(fs::path const& file, std::string const& content) { std::ofstream(root / file, std::ios::binary) << content; }
		void tag(std::string const& name, std::string const& id, std::string const& i18n = "{}") {
			write(fs::path("tags") / (name + "." + id + ".tag.json"), fmt::format(R"({{"tag":{{"name":"{}","tid":"{}-0","i18n":{}}}}})", name, id, i18n));
		}
		/// Add a song; tags is the content of the "tags" object, more is added to "data"
		fs::path song(std::string const& id, std::string const& tags, std::string const& lyrics, std::string const& more = {}, int duration = 90) {
			write(fs::path("karaokes") / (id + ".kara.json"), fmt::format(
				R"({{"medias":[{{"filename":"{0}.mp4","duration":{3}}}],"data":{{"titles":{{"eng":"Title"}},"titles_default_language":"eng","tags":{{{1}}}{2}}}}})", id, tags, more, duration));
			write(fs::path("medias") / (id + ".mp4"), "x");
			write(fs::path("lyrics") / (id + ".ass"), lyrics);
			return root / "lyrics" / (id + ".ass");
		}
		Song load(fs::path const& file) { return Song(file.parent_path(), file); }
		static std::vector<std::string> notes(Song& s, std::string const& track = TrackName::VOCAL_LEAD) {
			std::vector<std::string> ret;
			for (auto const& n: s.getVocalTrack(track).notes) {
				ret.push_back(n.type == Note::Type::SLEEP ? std::string("-") : fmt::format("{:.2f}-{:.2f} {}", n.begin, n.end, n.syllable));
			}
			return ret;
		}
	};

	std::string const LINE = ass(dialogue("0:00:01.00", "Main", "{\\k20}la {\\k30}la"));
}

TEST_F(UnitTest_AssSongParser, finds_tags_with_dots_in_their_name) {
	tag("will.i.am", "bbbbbbbb");
	tag("S.H.E. Made It", "cccccccc");
	Song const s = load(song(SONG, R"("singers":["bbbbbbbb-0"],"authors":["cccccccc-0"])", LINE));
	EXPECT_EQ("will.i.am", s.artist);
	EXPECT_EQ("S.H.E. Made It", s.creator);
}

TEST_F(UnitTest_AssSongParser, shows_one_artist_but_all_series) {
	tag("One", "bbbbbbbb");
	tag("Two", "cccccccc", R"({"eng":"Second"})");
	Song const s = load(song(SONG, R"("singers":["bbbbbbbb-0","cccccccc-0"],"series":["bbbbbbbb-0","cccccccc-0"])", LINE));
	EXPECT_EQ("One", s.artist);  // The first, also if only a later one has a translation
	EXPECT_EQ("One, Two", s.tags);
}

TEST_F(UnitTest_AssSongParser, title_and_artist_are_in_the_default_language) {
	tag("Miku Hatsune", "bbbbbbbb", R"({"eng":"Miku Hatsune","jpn":"初音ミク","qro":"Hatsune Miku"})");
	auto const shown = [&](std::string const& titles) {
		auto const file = song(SONG, "", LINE);
		write(fs::path("karaokes") / (SONG + ".kara.json"), fmt::format(
			R"({{"medias":[{{"filename":"{}.mp4"}}],"data":{{"titles":{{"eng":"Queen","jpn":"嬢王","qro":"Jouou"}}{},"tags":{{"singers":["bbbbbbbb-0"]}}}}}})", SONG, titles));
		Song const s = load(file);
		return s.artist + " - " + s.title;
	};
	EXPECT_EQ("Hatsune Miku - Jouou", shown(R"(,"titles_default_language":"qro")"));
	EXPECT_EQ("Miku Hatsune - Queen", shown(R"(,"titles_default_language":"eng")"));
	EXPECT_EQ("初音ミク - 嬢王", shown(R"(,"titles_default_language":"jpn")"));
	EXPECT_EQ("Miku Hatsune - Queen", shown(""));
}

TEST_F(UnitTest_AssSongParser, shows_the_band_but_finds_every_name) {
	tag("The Band", "bbbbbbbb", R"({"jpn":"バンド"})");
	tag("Singer", "cccccccc");
	write("tags/Series.dddddddd.tag.json", R"({"tag":{"name":"Shingeki no Kyojin","i18n":{"eng":"Attack on Titan"},"aliases":["SnK"]}})");
	Song const s = load(song(SONG, R"("singers":["cccccccc-0"],"singergroups":["bbbbbbbb-0"],"series":["dddddddd-0"])", LINE, R"(,"titles_aliases":["Nickname"])"));
	EXPECT_EQ("The Band", s.artist);
	EXPECT_EQ("Shingeki no Kyojin", s.tags);
	EXPECT_EQ("Title\nNickname\nThe Band\nバンド\nSinger\nShingeki no Kyojin\nAttack on Titan\nSnK", s.otherNames);
	EXPECT_THAT(s.strFull(), testing::HasSubstr("Attack on Titan"));
	EXPECT_EQ(s.otherNames, Song(s.toCacheJson()).otherNames);
}

TEST_F(UnitTest_AssSongParser, version_tag_without_series) {
	tag("Alternative", "bbbbbbbb");
	EXPECT_EQ("Alternative", load(song(SONG, R"("versions":["bbbbbbbb-0"])", LINE)).tags);
}

TEST_F(UnitTest_AssSongParser, marks_tv_versions_instead_of_full_ones) {
	tag("OP", "bbbbbbbb");
	tag("MV", "cccccccc");
	tag("TV Series", "dddddddd");
	tag("Movie", "eeeeeeee");
	tag("Video Game", "88888888");
	tag("Animation", "ffffffff");
	tag("Full", "99999999");
	auto const title = [&](std::string const& tags, int duration = 90) { return load(song(SONG, tags, LINE, {}, duration)).title; };
	std::string const tvSeries = R"("songtypes":["bbbbbbbb-0"],"families":["ffffffff-0"],"origins":["dddddddd-0"])";
	EXPECT_EQ("Title (TV)", title(tvSeries));
	EXPECT_EQ("Title (TV)", title(R"("songtypes":["bbbbbbbb-0"],"families":["ffffffff-0"])"));
	EXPECT_EQ("Title", title(tvSeries, 240));
	EXPECT_EQ("Title", title(tvSeries + R"(,"versions":["99999999-0"])"));
	std::string const movie = R"("songtypes":["bbbbbbbb-0"],"families":["ffffffff-0"],"origins":["eeeeeeee-0"])";
	EXPECT_EQ("Title (TV)", title(movie));
	EXPECT_EQ("Title", title(movie, 240));
	EXPECT_EQ("Title", title(R"("songtypes":["bbbbbbbb-0"],"families":["ffffffff-0"],"origins":["88888888-0"])"));
	EXPECT_EQ("Title", title(R"("songtypes":["cccccccc-0"],"families":["ffffffff-0"],"origins":["dddddddd-0"])"));
	EXPECT_EQ("Title", title(R"("versions":["99999999-0"])"));
}

TEST_F(UnitTest_AssSongParser, shows_versions_in_title_or_tags) {
	tag("Cover", "bbbbbbbb");
	tag("Short", "cccccccc");
	tag("Metal", "dddddddd");
	tag("Dance", "eeeeeeee");
	tag("Non-Latin", "ffffffff");
	tag("OP", "99999999");
	tag("TV Series", "88888888");
	Song const s = load(song(SONG, R"("versions":["eeeeeeee-0","cccccccc-0","bbbbbbbb-0","ffffffff-0","dddddddd-0"])", LINE));
	EXPECT_EQ("Title (Cover) (Metal) (Short)", s.title);
	EXPECT_EQ("Dance, Non-Latin", s.tags);
	EXPECT_EQ("Title (TV)", load(song(SONG, R"("versions":["cccccccc-0"],"songtypes":["99999999-0"],"origins":["88888888-0"])", LINE)).title);
}

TEST_F(UnitTest_AssSongParser, tags_show_the_kind_of_song) {
	tag("OP", "bbbbbbbb");
	tag("IN", "cccccccc", R"({"eng":"Insert Song"})");
	tag("CS", "dddddddd", R"({"eng":"Character Song"})");
	tag("Series", "eeeeeeee");
	EXPECT_EQ("Series, OP 2", load(song(SONG, R"("songtypes":["bbbbbbbb-0"],"series":["eeeeeeee-0"])", LINE, R"(,"songorder":2)")).tags);
	EXPECT_EQ("Insert, Character Song", load(song(SONG, R"("songtypes":["cccccccc-0","dddddddd-0"])", LINE)).tags);
}

TEST_F(UnitTest_AssSongParser, language_creator_and_genre) {
	tag("und", "bbbbbbbb", R"({"eng":"Undefined language"})");
	tag("jpn", "cccccccc", R"({"eng":"Japanese"})");
	tag("eng", "dddddddd", R"({"eng":"English"})");
	tag("First", "eeeeeeee");
	tag("Second", "ffffffff");
	tag("Animation", "99999999");
	tag("Mecha", "88888888");
	tag("West", "77777777");
	Song const s = load(song(SONG, R"("langs":["cccccccc-0","dddddddd-0"],"authors":["eeeeeeee-0","ffffffff-0"],"families":["99999999-0"],"genres":["88888888-0"])", LINE));
	EXPECT_EQ("Japanese", s.language);
	EXPECT_EQ("First", s.creator);
	EXPECT_EQ("Anime, Mecha", s.genre);
	Song const other = load(song(SONG, R"("langs":["bbbbbbbb-0"],"families":["99999999-0"],"collections":["77777777-0"])", LINE));
	EXPECT_EQ("", other.language);
	EXPECT_EQ("Animation", other.genre);
}

TEST_F(UnitTest_AssSongParser, shows_features_and_warnings) {
	tag("Remix", "bbbbbbbb");
	tag("Creditless", "cccccccc");
	tag("Humor", "dddddddd");
	tag("epilepsy", "eeeeeeee");
	Song const s = load(song(SONG, R"("misc":["bbbbbbbb-0","dddddddd-0","cccccccc-0"],"warnings":["eeeeeeee-0"])", LINE));
	EXPECT_EQ("Title (Remix)", s.title);
	EXPECT_EQ("Creditless, Humor, Epilepsy", s.tags);
}

TEST_F(UnitTest_AssSongParser, cache_notices_changed_metadata) {
	auto const file = song(SONG, "", LINE);
	auto const changes = [&](fs::path const& changed) {
		Song const cached(load(file).toCacheJson());
		EXPECT_TRUE(cached.cacheIsCurrent());
		fs::last_write_time(root / changed, fs::last_write_time(root / changed) - std::chrono::hours(1));
		return !cached.cacheIsCurrent();
	};
	EXPECT_TRUE(changes(fs::path("karaokes") / (SONG + ".kara.json")));
	EXPECT_TRUE(changes("karaokes"));
	EXPECT_TRUE(changes("tags"));
}

TEST_F(UnitTest_AssSongParser, sees_tags_added_later) {
	auto const file = song(SONG, R"("singers":["bbbbbbbb-0"])", LINE);
	EXPECT_EQ("N/A", load(file).artist);
	fs::last_write_time(root / "tags", fs::last_write_time(root / "tags") - std::chrono::hours(1));
	tag("Singer", "bbbbbbbb");
	EXPECT_EQ("Singer", load(file).artist);
}

TEST_F(UnitTest_AssSongParser, off_vocal_version_with_the_same_timing_is_the_instrumental) {
	auto const file = song(SONG, "", LINE);
	auto const offVocal = song(OFF_VOCAL, R"("versions":["aaaaaaaa-0"])", LINE, fmt::format(R"(,"parents":["{}"])", SONG));
	Song s = load(file);
	EXPECT_TRUE(s.supportsInstrumental);
	EXPECT_EQ(OFF_VOCAL + ".mp4", s.music[TrackName::INSTRUMENTAL].filename().string());
	EXPECT_EQ(SONG + ".mp4", s.music[TrackName::BGMUSIC].filename().string());
	EXPECT_THROW(load(offVocal), SongParserException);
}

TEST_F(UnitTest_AssSongParser, off_vocal_version_with_other_timing_stays_a_song) {
	auto const file = song(SONG, "", LINE);
	auto const offVocal = song(OFF_VOCAL, R"("versions":["aaaaaaaa-0"])", ass(dialogue("0:00:02.00", "Main", "{\\k20}la {\\k30}la")),
		fmt::format(R"(,"parents":["{}"])", SONG));
	EXPECT_FALSE(load(file).supportsInstrumental);
	EXPECT_EQ("Title (Instrumental)", load(offVocal).title);
}

TEST_F(UnitTest_AssSongParser, off_vocal_version_of_a_song_without_media_stays_a_song) {
	song(SONG, "", LINE);
	fs::remove(root / "medias" / (SONG + ".mp4"));
	EXPECT_NO_THROW(load(song(OFF_VOCAL, R"("versions":["aaaaaaaa-0"])", LINE, fmt::format(R"(,"parents":["{}"])", SONG))));
}

TEST_F(UnitTest_AssSongParser, syllable_times) {
	Song s = load(song(SONG, "", ass(dialogue("0:00:01.00", "Main", "{\\k50\\fad(1,2)}{\\k10}a{\\K10}b{\\kf10}c{\\k10\\k10}d{\\ko0}e{\\k10}f{\\b1}g{\\k10}{\\k10}h"))));
	s.loadNotes(false);
	EXPECT_THAT(notes(s), ElementsAre("1.50-1.59 a", "1.60-1.69 b", "1.70-1.79 c", "1.90-1.99 d", "2.00-2.09 efg", "2.20-2.29 h", "-"));
}

TEST_F(UnitTest_AssSongParser, two_styles_are_a_duet) {
	Song s = load(song(SONG, "", ass(
		dialogue("0:00:03.00", "Main", "{\\k20}c{\\k20}c") + dialogue("0:00:02.00", "Choir", "{\\k20}b{\\k20}b") +
		dialogue("0:00:01.00", "Main", "{\\k20}a{\\k20}a") + dialogue("0:00:00.00", "Credits", "{\\pos(1,1)}By me"))));
	EXPECT_TRUE(s.hasDuet());  // Known before the notes are loaded
	s.loadNotes(false);
	EXPECT_EQ("Main", s.getVocalTrack(TrackName::VOCAL_LEAD).name);
	EXPECT_THAT(notes(s), ElementsAre("1.00-1.19 a", "1.20-1.39 a", "-", "3.00-3.19 c", "3.20-3.39 c", "-"));
	EXPECT_THAT(notes(s, "Duet singer"), ElementsAre("2.00-2.19 b", "2.20-2.39 b", "-"));
	EXPECT_THAT(notes(s, "Both singers"), ElementsAre("1.00-1.19 a", "1.20-1.39 a", "-", "2.00-2.19 b", "2.20-2.39 b", "-", "3.00-3.19 c", "3.20-3.39 c", "-"));
}

TEST_F(UnitTest_AssSongParser, third_style_goes_to_the_singer_who_is_free) {
	std::string lines;
	for (int i = 1; i <= 4; ++i) lines += dialogue(fmt::format("0:00:0{}.00", i), "A", "{\\k20}a{\\k20}a");
	for (int i = 1; i <= 3; ++i) lines += dialogue(fmt::format("0:00:0{}.10", i), "C", "{\\k20}c{\\k20}c");
	Song s = load(song(SONG, "", ass(lines + dialogue("0:00:08.00", "B", "{\\k20}b"))));
	s.loadNotes(false);
	for (auto const& n: s.getVocalTrack(TrackName::VOCAL_LEAD).notes) EXPECT_NE("c", n.syllable);
	EXPECT_EQ("Singer 1", s.getVocalTrack(TrackName::VOCAL_LEAD).name);
}

TEST_F(UnitTest_AssSongParser, line_that_lingers_ends_where_the_next_begins) {
	Song s = load(song(SONG, "", ass(dialogue("0:00:01.00", "Main", "{\\k200}a") + dialogue("0:00:02.00", "Main", "{\\k20}b"))));
	s.loadNotes(false);
	EXPECT_THAT(notes(s), ElementsAre("1.00-1.98 a", "-", "2.00-2.19 b", "-"));
}

TEST_F(UnitTest_AssSongParser, lyrics_without_karaoke_timing) {
	Song s = load(song(SONG, "", ass("Dialogue: 0,0:00:01.00,0:00:02.00,Main,,0,0,0,,{\\pos(1,1)}Hello {\\b1}you\r\n")));
	s.loadNotes(false);
	EXPECT_THAT(notes(s), ElementsAre("1.00-2.00 Hello you", "-"));
}
