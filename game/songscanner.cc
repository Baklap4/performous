#include "songscanner.hh"

#include "log.hh"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <iterator>
#include <list>
#include <mutex>
#include <optional>
#include <system_error>
#include <thread>

namespace {
	using ScanClock = std::chrono::steady_clock;

	/// How far the scan of one root is. Each root is on one volume, so only that volume's queue changes it, under its lock.
	struct RootProgress {
		std::size_t pending = 0;  ///< Folders of the root queued or being scanned
		bool started = false;
		bool finished = false;
		ScanClock::time_point start{};
		ScanClock::time_point end{};
	};

	struct Folder {
		fs::path path;
		std::size_t root = 0;
		unsigned depth = 0;  ///< 0 for a root itself
	};

	/// The folders of one volume still to be scanned. A stack, so that a single worker walks the
	/// folders depth first in the order they are listed, the same order as a recursive walk.
	class FolderQueue {
	  public:
		/// Where to keep track of the roots, indexed by root. Set before anything is pushed.
		void track(std::vector<RootProgress>& progress) { m_progress = &progress; }

		void push(std::vector<Folder>&& folders) {
			if (folders.empty())
				return;
			{
				std::lock_guard<std::mutex> l(m_mutex);
				for (auto const& folder: folders)
					++(*m_progress)[folder.root].pending;
				// Reversed, so that the first one listed comes off the stack first
				std::move(folders.rbegin(), folders.rend(), std::back_inserter(m_folders));
			}
			m_changed.notify_all();
		}

		/// The next folder to scan, or nothing once all are done or the scan was stopped.
		/// Every folder returned must be followed by a call to done().
		std::optional<Folder> pop(std::atomic<bool> const& keepGoing) {
			std::unique_lock<std::mutex> l(m_mutex);
			while (true) {
				if (!keepGoing)
					return std::nullopt;
				if (!m_folders.empty()) {
					Folder folder = std::move(m_folders.back());
					m_folders.pop_back();
					++m_busy;
					auto& progress = (*m_progress)[folder.root];
					if (!progress.started) {
						progress.started = true;
						progress.start = ScanClock::now();
					}
					return folder;
				}
				if (m_busy == 0)
					return std::nullopt;  // Nobody is scanning, so no folders can be added any more
				// Wake up now and then to notice a stop, which comes without a notification
				m_changed.wait_for(l, std::chrono::milliseconds(100));
			}
		}

		/// After the folder's subfolders have been pushed, so that its root isn't taken as finished too early
		void done(Folder const& folder) {
			{
				std::lock_guard<std::mutex> l(m_mutex);
				--m_busy;
				auto& progress = (*m_progress)[folder.root];
				if (--progress.pending == 0) {
					progress.finished = true;
					progress.end = ScanClock::now();
				}
			}
			m_changed.notify_all();
		}

	  private:
		std::mutex m_mutex;
		std::condition_variable m_changed;
		std::vector<Folder> m_folders;
		unsigned m_busy = 0;
		std::vector<RootProgress>* m_progress = nullptr;
	};

	struct VolumeWork {
		storage::Volume volume;
		std::vector<std::size_t> roots;
		unsigned threads = 0;
		FolderQueue queue;
	};
}

SongScanner::SongScanner(std::atomic<bool> const& keepGoing, Options options)
	: m_keepGoing(keepGoing), m_options(options) {}

SongScanner::SongScanner(std::atomic<bool> const& keepGoing)
	: SongScanner(keepGoing, Options{}) {}

unsigned SongScanner::threadsFor(storage::DriveType type, unsigned configured) {
	if (configured > 0)
		return configured;
	if (type != storage::DriveType::SolidState)
		return 1;  // A spinning disk, or one we can't tell: scan one folder at a time, as before
	unsigned const cores = std::thread::hardware_concurrency();  // 0 when unknown
	return std::clamp(cores, 2u, 8u);
}

std::vector<SongScanner::RootReport> SongScanner::scan(std::vector<fs::path> const& roots, FileHandler const& onFile) const {
	auto const scanStart = ScanClock::now();
	std::vector<RootProgress> progress(roots.size());
	// std::list, because a FolderQueue can't be moved
	std::list<VolumeWork> volumes;
	for (std::size_t root = 0; root < roots.size(); ++root) {
		storage::Volume volume = storage::volumeOf(roots[root]);
		auto it = std::find_if(volumes.begin(), volumes.end(), [&](VolumeWork const& v) { return v.volume.id == volume.id; });
		if (it == volumes.end()) {
			volumes.emplace_back();
			it = std::prev(volumes.end());
			it->volume = std::move(volume);
		}
		it->roots.push_back(root);
	}

	auto const scanFolder = [&](Folder const& folder, FolderQueue& queue) {
		std::vector<Folder> subfolders;
		std::vector<fs::directory_entry> entries;
		try {
			for (auto const& entry: fs::directory_iterator(folder.path)) {
				if (!m_keepGoing)
					return;
				entries.push_back(entry);
			}
		} catch (std::exception const& e) {
			// Keep the files and folders listed so far: one unreadable folder shouldn't hide the rest
			SpdLogger::error(LogSystem::SONGS, "Error accessing {}. Exception={}", folder.path, e.what());
		}
		std::vector<fs::path> files;
		for (auto const& entry: entries) {
			std::error_code ec;
			if (entry.is_directory(ec)) {  // Follows symlinks, as the recursive walk before did
				if (folder.depth < m_options.maxDepth)
					subfolders.push_back(Folder{entry.path(), folder.root, folder.depth + 1});
				else
					SpdLogger::info(LogSystem::SONGS, ">>> Not scanning for songs on {}, maximum depth reached (possibly due to cyclic symlinks.)", entry.path());
			} else if (!ec) {
				files.push_back(entry.path());
			}
		}
		// The handler may ask about any file in the folder: a song file refers to its audio, cover and video
		FileFacts const facts(folder.path, std::move(entries));
		for (auto const& file: files) {
			if (!m_keepGoing)
				return;
			try {
				onFile(folder.root, file, facts);
			} catch (std::exception const& e) {
				SpdLogger::error(LogSystem::SONGS, "Error loading {}. Exception={}", file, e.what());
			}
		}
		queue.push(std::move(subfolders));
	};

	auto const work = [&](FolderQueue& queue) {
		while (auto folder = queue.pop(m_keepGoing)) {
			scanFolder(*folder, queue);
			queue.done(*folder);
		}
	};

	std::vector<std::thread> workers;
	std::vector<FolderQueue*> withoutWorkers;
	for (auto& volume: volumes) {
		std::vector<Folder> rootFolders;
		for (std::size_t root: volume.roots)
			rootFolders.push_back(Folder{roots[root], root, 0});
		volume.queue.track(progress);
		volume.queue.push(std::move(rootFolders));
		unsigned const threads = threadsFor(volume.volume.type, m_options.threadsPerVolume);
		SpdLogger::info(LogSystem::SONGS, "Scanning {} song folder(s) on volume={} ({}) with {} thread(s).",
			volume.roots.size(), volume.volume.name, storage::toString(volume.volume.type), threads);
		unsigned started = 0;
		try {
			for (; started < threads; ++started)
				workers.emplace_back(work, std::ref(volume.queue));
		} catch (std::system_error const& e) {
			SpdLogger::warn(LogSystem::SONGS, "Could only start {} of {} song scanning thread(s). Exception={}", started, threads, e.what());
		}
		if (started == 0)
			withoutWorkers.push_back(&volume.queue);
		volume.threads = std::max(started, 1u);  // Without a thread of its own, the calling thread scans it
	}
	for (FolderQueue* queue: withoutWorkers)
		work(*queue);  // Slower than with a thread of its own, but the songs still get found
	for (auto& worker: workers)
		worker.join();

	auto const seconds = [&](ScanClock::time_point t) { return std::chrono::duration<double>(t - scanStart).count(); };
	std::vector<RootReport> reports(roots.size());
	for (auto const& volume: volumes) {
		for (std::size_t root: volume.roots) {
			auto& report = reports[root];
			report.volume = volume.volume;
			report.threads = volume.threads;
			report.finished = m_keepGoing && progress[root].finished;
			if (progress[root].started)
				report.start = seconds(progress[root].start);
			if (progress[root].finished)
				report.end = seconds(progress[root].end);
		}
	}
	return reports;
}
