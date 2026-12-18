#include "common.hh"

#include "game/filefacts.hh"
#include "game/songscanner.hh"
#include "game/storage.hh"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// These tests scan small generated folder trees in the system's temporary folder,
// laid out like a song library: <root>/<language>/<artist>/<artist> - <title>/<files>.

namespace {
	/// A folder tree that is removed again when the test ends
	class TempTree {
	public:
		TempTree() {
			std::random_device random;
			m_base = fs::temp_directory_path() / ("performous-songscanner-" + std::to_string(random()));
			fs::create_directories(m_base);
		}
		~TempTree() {
			std::error_code ec;
			fs::remove_all(m_base, ec);
		}
		TempTree(TempTree const&) = delete;
		TempTree& operator=(TempTree const&) = delete;

		fs::path const& base() const { return m_base; }

		fs::path addFile(fs::path const& relative) {
			fs::path const file = m_base / relative;
			fs::create_directories(file.parent_path());
			fs::ofstream(file) << "#TITLE:test\n";
			return file;
		}

		/// A library root with languages x artists x songs, each song a txt and an mp3
		std::vector<fs::path> addLibrary(std::string const& root, int languages, int artists, int songs) {
			std::vector<fs::path> files;
			for (int l = 0; l < languages; ++l)
				for (int a = 0; a < artists; ++a)
					for (int s = 0; s < songs; ++s) {
						std::string const artist = "Artist " + std::to_string(a);
						fs::path const song = fs::path(root) / ("Language " + std::to_string(l)) / artist / (artist + " - Song " + std::to_string(s));
						files.push_back(addFile(song / "song.txt"));
						files.push_back(addFile(song / "song.mp3"));
					}
			return files;
		}

	private:
		fs::path m_base;
	};

	using Found = std::vector<std::pair<std::size_t, fs::path>>;

	Found scan(std::vector<fs::path> const& roots, SongScanner::Options options, std::atomic<bool> const& keepGoing) {
		std::mutex mutex;
		Found found;
		SongScanner(keepGoing, options).scan(roots, [&](std::size_t root, fs::path const& file, FileFacts const&) {
			std::lock_guard<std::mutex> l(mutex);
			found.emplace_back(root, file);
		});
		std::sort(found.begin(), found.end());
		return found;
	}

	Found scan(std::vector<fs::path> const& roots, unsigned threads) {
		std::atomic<bool> keepGoing{true};
		SongScanner::Options options;
		options.threadsPerVolume = threads;
		return scan(roots, options, keepGoing);
	}

	Found expected(std::vector<std::vector<fs::path>> const& filesPerRoot) {
		Found found;
		for (std::size_t root = 0; root < filesPerRoot.size(); ++root)
			for (auto const& file: filesPerRoot[root])
				found.emplace_back(root, file);
		std::sort(found.begin(), found.end());
		return found;
	}
}

TEST(UnitTest_SongScanner, finds_every_file_once_with_one_thread) {
	TempTree tree;
	auto const files = tree.addLibrary("Library", 3, 4, 2);
	EXPECT_EQ(scan({tree.base() / "Library"}, 1), expected({files}));
}

TEST(UnitTest_SongScanner, finds_every_file_once_with_several_threads) {
	TempTree tree;
	auto const files = tree.addLibrary("Library", 3, 4, 2);
	EXPECT_EQ(scan({tree.base() / "Library"}, 6), expected({files}));
}

TEST(UnitTest_SongScanner, reports_the_root_each_file_was_found_under) {
	TempTree tree;
	auto const english = tree.addLibrary("English", 1, 3, 2);
	auto const dutch = tree.addLibrary("Dutch", 1, 2, 3);
	EXPECT_EQ(scan({tree.base() / "English", tree.base() / "Dutch"}, 4), expected({english, dutch}));
}

TEST(UnitTest_SongScanner, picks_threads_by_drive_type) {
	EXPECT_EQ(SongScanner::threadsFor(storage::DriveType::Rotational, 0), 1u);
	EXPECT_EQ(SongScanner::threadsFor(storage::DriveType::Unknown, 0), 1u);
	EXPECT_THAT(SongScanner::threadsFor(storage::DriveType::SolidState, 0), Ge(2u));
	EXPECT_THAT(SongScanner::threadsFor(storage::DriveType::SolidState, 0), Le(8u));
}

TEST(UnitTest_SongScanner, configured_threads_apply_to_every_drive_type) {
	EXPECT_EQ(SongScanner::threadsFor(storage::DriveType::Rotational, 4), 4u);
	EXPECT_EQ(SongScanner::threadsFor(storage::DriveType::Unknown, 4), 4u);
	EXPECT_EQ(SongScanner::threadsFor(storage::DriveType::SolidState, 1), 1u);
}

// As before the scanner: a folder listed twice, or inside another listed folder, has its songs found twice
TEST(UnitTest_SongScanner, scans_a_folder_listed_twice_twice) {
	TempTree tree;
	auto const files = tree.addLibrary("Library", 1, 2, 1);
	EXPECT_EQ(scan({tree.base() / "Library", tree.base() / "Library"}, 3), expected({files, files}));
}

TEST(UnitTest_SongScanner, stops_descending_at_the_maximum_depth) {
	TempTree tree;
	auto const top = tree.addFile("Root/top.txt");
	auto const one = tree.addFile("Root/a/one.txt");
	auto const two = tree.addFile("Root/a/b/two.txt");
	tree.addFile("Root/a/b/c/three.txt");
	std::atomic<bool> keepGoing{true};
	SongScanner::Options options;
	options.maxDepth = 2;
	options.threadsPerVolume = 2;
	EXPECT_EQ(scan({tree.base() / "Root"}, options, keepGoing), expected({{top, one, two}}));
}

TEST(UnitTest_SongScanner, finds_nothing_once_stopped) {
	TempTree tree;
	tree.addLibrary("Library", 2, 2, 2);
	std::atomic<bool> keepGoing{false};
	EXPECT_THAT(scan({tree.base() / "Library"}, SongScanner::Options{}, keepGoing), IsEmpty());
}

TEST(UnitTest_SongScanner, stops_while_scanning) {
	TempTree tree;
	auto const files = tree.addLibrary("Library", 4, 4, 4);
	std::atomic<bool> keepGoing{true};
	std::atomic<std::size_t> handled{0};
	SongScanner::Options options;
	options.threadsPerVolume = 4;
	SongScanner(keepGoing, options).scan({tree.base() / "Library"}, [&](std::size_t, fs::path const&, FileFacts const&) {
		if (++handled == 10)
			keepGoing = false;
	});
	EXPECT_THAT(handled.load(), Lt(files.size()));
}

TEST(UnitTest_SongScanner, survives_a_root_that_is_gone) {
	TempTree tree;
	auto const files = tree.addLibrary("Library", 1, 2, 1);
	EXPECT_EQ(scan({tree.base() / "Missing", tree.base() / "Library"}, 2), expected({{}, files}));
}

TEST(UnitTest_SongScanner, reports_every_root_as_finished_in_order) {
	TempTree tree;
	tree.addLibrary("English", 2, 2, 2);
	tree.addLibrary("Dutch", 1, 2, 1);
	std::atomic<bool> keepGoing{true};
	SongScanner::Options options;
	options.threadsPerVolume = 3;
	auto const reports = SongScanner(keepGoing, options).scan({tree.base() / "English", tree.base() / "Dutch"}, [](std::size_t, fs::path const&, FileFacts const&) {});
	ASSERT_EQ(reports.size(), 2u);
	for (auto const& report: reports) {
		EXPECT_TRUE(report.finished);
		EXPECT_EQ(report.threads, 3u);
		EXPECT_THAT(report.start, Ge(0.0));
		EXPECT_THAT(report.end, Ge(report.start));
		EXPECT_FALSE(report.volume.id.empty());
	}
	EXPECT_EQ(reports[0].volume.id, reports[1].volume.id);
}

TEST(UnitTest_SongScanner, reports_a_root_ends_after_its_last_file) {
	TempTree tree;
	tree.addLibrary("Library", 2, 2, 1);
	std::atomic<bool> keepGoing{true};
	SongScanner::Options options;
	options.threadsPerVolume = 1;
	auto const reports = SongScanner(keepGoing, options).scan({tree.base() / "Library"}, [](std::size_t, fs::path const&, FileFacts const&) {
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	});
	ASSERT_EQ(reports.size(), 1u);
	EXPECT_TRUE(reports[0].finished);
	EXPECT_THAT(reports[0].end - reports[0].start, Ge(8 * 0.005 * 0.9));  // 8 files of at least 5 ms each
}

TEST(UnitTest_SongScanner, reports_a_stopped_scan_as_unfinished) {
	TempTree tree;
	tree.addLibrary("Library", 2, 2, 2);
	std::atomic<bool> keepGoing{false};
	auto const reports = SongScanner(keepGoing).scan({tree.base() / "Library"}, [](std::size_t, fs::path const&, FileFacts const&) {});
	ASSERT_EQ(reports.size(), 1u);
	EXPECT_FALSE(reports[0].finished);
}

TEST(UnitTest_SongScanner, gives_the_handler_the_listing_of_the_files_folder) {
	TempTree tree;
	auto const files = tree.addLibrary("Library", 2, 2, 1);
	std::atomic<bool> keepGoing{true};
	SongScanner::Options options;
	options.threadsPerVolume = 2;
	std::mutex mutex;
	std::size_t checked = 0;
	SongScanner(keepGoing, options).scan({tree.base() / "Library"}, [&](std::size_t, fs::path const& file, FileFacts const& folder) {
		// The song file, the other file next to it, and the folder itself, all as the file system has them
		auto const sibling = file.parent_path() / (file.extension() == ".txt" ? "song.mp3" : "song.txt");
		std::lock_guard<std::mutex> l(mutex);
		EXPECT_TRUE(folder.isRegularFile(file));
		EXPECT_TRUE(folder.exists(sibling));
		EXPECT_EQ(folder.lastWriteTime(file), lastWriteTime(file));
		EXPECT_EQ(folder.lastWriteTime(sibling), lastWriteTime(sibling));
		EXPECT_EQ(folder.lastWriteTime(file.parent_path()), lastWriteTime(file.parent_path()));
		++checked;
	});
	EXPECT_EQ(checked, files.size());
}

namespace {
	FileFacts listing(fs::path const& folder) {
		std::vector<fs::directory_entry> entries(fs::directory_iterator(folder), fs::directory_iterator{});
		return FileFacts(folder, std::move(entries));
	}
}

TEST(UnitTest_FileFacts, answers_like_the_file_system_for_files_in_the_listing) {
	TempTree tree;
	auto const txt = tree.addFile("Song/song.txt");
	auto const mp3 = tree.addFile("Song/song.mp3");
	fs::create_directories(tree.base() / "Song" / "Sub");
	auto const facts = listing(tree.base() / "Song");
	for (auto const& file: {txt, mp3}) {
		EXPECT_TRUE(facts.exists(file));
		EXPECT_TRUE(facts.isRegularFile(file));
		EXPECT_EQ(facts.lastWriteTime(file), lastWriteTime(file));
	}
	EXPECT_TRUE(facts.exists(tree.base() / "Song" / "Sub"));
	EXPECT_FALSE(facts.isRegularFile(tree.base() / "Song" / "Sub"));
}

TEST(UnitTest_FileFacts, asks_the_file_system_about_files_not_in_the_listing) {
	TempTree tree;
	tree.addFile("Song/song.txt");
	auto const facts = listing(tree.base() / "Song");
	auto const later = tree.addFile("Song/added-after-listing.mp3");  // e.g. a name in another case on Windows
	auto const elsewhere = tree.addFile("Other/song.mp3");
	EXPECT_TRUE(facts.isRegularFile(later));
	EXPECT_EQ(facts.lastWriteTime(later), lastWriteTime(later));
	EXPECT_TRUE(facts.isRegularFile(elsewhere));
	EXPECT_EQ(facts.lastWriteTime(elsewhere), lastWriteTime(elsewhere));
	auto const missing = tree.base() / "Song" / "missing.mp3";
	EXPECT_FALSE(facts.exists(missing));
	EXPECT_FALSE(facts.isRegularFile(missing));
	EXPECT_EQ(facts.lastWriteTime(missing), 0);
}

// On NTFS a folder's entry in its parent's listing keeps its old time when its files change: the folder's own counts
TEST(UnitTest_FileFacts, takes_the_folders_time_from_the_folder_itself) {
	TempTree tree;
	tree.addFile("Song/song.txt");
	fs::last_write_time(tree.base() / "Song", fs::last_write_time(tree.base() / "Song") - std::chrono::hours(1));
	tree.addFile("Song/cover.jpg");  // Changes the folder's time
	auto const facts = listing(tree.base() / "Song");
	EXPECT_EQ(facts.lastWriteTime(tree.base() / "Song"), lastWriteTime(tree.base() / "Song"));
}

TEST(UnitTest_FileFacts, without_a_listing_asks_the_file_system) {
	TempTree tree;
	auto const txt = tree.addFile("Song/song.txt");
	EXPECT_TRUE(FileFacts::fileSystem().isRegularFile(txt));
	EXPECT_EQ(FileFacts::fileSystem().lastWriteTime(txt), lastWriteTime(txt));
	EXPECT_FALSE(FileFacts::fileSystem().exists(tree.base() / "missing"));
}

TEST(UnitTest_Storage, folders_on_one_volume_share_it) {
	TempTree tree;
	tree.addFile("a/x.txt");
	tree.addFile("b/y.txt");
	auto const a = storage::volumeOf(tree.base() / "a");
	auto const b = storage::volumeOf(tree.base() / "b");
	EXPECT_FALSE(a.id.empty());
	EXPECT_EQ(a.id, b.id);
	EXPECT_EQ(a.type, b.type);
}

TEST(UnitTest_Storage, a_missing_folder_is_unknown) {
	TempTree tree;
	auto const volume = storage::volumeOf(tree.base() / "does" / "not" / "exist");
	EXPECT_FALSE(volume.id.empty());
	EXPECT_FALSE(volume.name.empty());
}
