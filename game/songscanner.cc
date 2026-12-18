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
	struct Folder {
		fs::path path;
		std::size_t root = 0;
		unsigned depth = 0;  ///< 0 for a root itself
	};

	/// The folders of one volume still to be scanned. A stack, so that a single worker walks the
	/// folders depth first in the order they are listed, the same order as a recursive walk.
	class FolderQueue {
	  public:
		void push(std::vector<Folder>&& folders) {
			if (folders.empty())
				return;
			{
				std::lock_guard<std::mutex> l(m_mutex);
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
					return folder;
				}
				if (m_busy == 0)
					return std::nullopt;  // Nobody is scanning, so no folders can be added any more
				// Wake up now and then to notice a stop, which comes without a notification
				m_changed.wait_for(l, std::chrono::milliseconds(100));
			}
		}

		void done() {
			{
				std::lock_guard<std::mutex> l(m_mutex);
				--m_busy;
			}
			m_changed.notify_all();
		}

	  private:
		std::mutex m_mutex;
		std::condition_variable m_changed;
		std::vector<Folder> m_folders;
		unsigned m_busy = 0;
	};

	struct VolumeWork {
		storage::Volume volume;
		std::vector<std::size_t> roots;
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

void SongScanner::scan(std::vector<fs::path> const& roots, FileHandler const& onFile) const {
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
		try {
			for (auto const& entry: fs::directory_iterator(folder.path)) {
				if (!m_keepGoing)
					return;
				std::error_code ec;
				if (entry.is_directory(ec)) {  // Follows symlinks, as the recursive walk before did
					if (folder.depth < m_options.maxDepth)
						subfolders.push_back(Folder{entry.path(), folder.root, folder.depth + 1});
					else
						SpdLogger::info(LogSystem::SONGS, ">>> Not scanning for songs on {}, maximum depth reached (possibly due to cyclic symlinks.)", entry.path());
				} else if (!ec) {
					try {
						onFile(folder.root, entry.path());
					} catch (std::exception const& e) {
						SpdLogger::error(LogSystem::SONGS, "Error loading {}. Exception={}", entry.path(), e.what());
					}
				}
			}
		} catch (std::exception const& e) {
			// Keep the files and folders listed so far: one unreadable folder shouldn't hide the rest
			SpdLogger::error(LogSystem::SONGS, "Error accessing {}. Exception={}", folder.path, e.what());
		}
		queue.push(std::move(subfolders));
	};

	auto const work = [&](FolderQueue& queue) {
		while (auto folder = queue.pop(m_keepGoing)) {
			scanFolder(*folder, queue);
			queue.done();
		}
	};

	std::vector<std::thread> workers;
	std::vector<FolderQueue*> withoutWorkers;
	for (auto& volume: volumes) {
		std::vector<Folder> rootFolders;
		for (std::size_t root: volume.roots)
			rootFolders.push_back(Folder{roots[root], root, 0});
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
	}
	for (FolderQueue* queue: withoutWorkers)
		work(*queue);  // Slower than with a thread of its own, but the songs still get found
	for (auto& worker: workers)
		worker.join();
}
