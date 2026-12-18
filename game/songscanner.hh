#pragma once

#include "filefacts.hh"
#include "fs.hh"
#include "storage.hh"

#include <atomic>
#include <cstddef>
#include <functional>
#include <vector>

/// Walks the song folders looking for files, matching the work to the drives they are on.
///
/// Folders are grouped by volume, and every volume is scanned at the same time as the others.
/// Within a volume the folders are handed out one at a time to that volume's workers: one on a
/// spinning disk, so its head doesn't jump between folders, and several on a solid state drive,
/// which only reaches its speed with several requests in flight. That splits the work no matter
/// whether the configuration lists one folder per drive or one per language.
class SongScanner {
  public:
	struct Options {
		unsigned threadsPerVolume = 0;  ///< 0 picks by drive type; any other number is used on every drive
		unsigned maxDepth = 10;  ///< How many folder levels to descend below a root, against cyclic symlinks
	};
	/// Called for every file found, with the index of the root it was found under, and the listing of the file's
	/// folder: checks of the file and the files next to it can be answered from that, without a disk access each.
	/// Called from the worker threads, so possibly several times at once.
	using FileHandler = std::function<void(std::size_t root, fs::path const& file, FileFacts const& folder)>;

	/// keepGoing is checked between files: once false, the scan stops as soon as it can.
	SongScanner(std::atomic<bool> const& keepGoing, Options options);
	// Not a default argument: GCC can't use Options' member initializers inside SongScanner itself
	explicit SongScanner(std::atomic<bool> const& keepGoing);

	/// How the scan of one root went, for the log
	struct RootReport {
		storage::Volume volume;  ///< The volume the root is on
		unsigned threads = 0;  ///< How many threads scanned that volume
		bool finished = false;  ///< False if the scan was stopped before all of the root was scanned
		double start = 0.0;  ///< Seconds after the scan began, when the first folder of the root was taken up
		double end = 0.0;  ///< Seconds after the scan began, when the last folder of the root was done
	};

	/// Scans all roots and returns when every file has been handled, or the scan has been stopped.
	/// Returns one report per root, in the same order.
	std::vector<RootReport> scan(std::vector<fs::path> const& roots, FileHandler const& onFile) const;

	/// How many workers scan one volume.
	static unsigned threadsFor(storage::DriveType type, unsigned configured);

  private:
	std::atomic<bool> const& m_keepGoing;
	Options m_options;
};
