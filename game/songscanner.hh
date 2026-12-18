#pragma once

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
	/// Called for every file found, with the index of the root it was found under.
	/// Called from the worker threads, so possibly several times at once.
	using FileHandler = std::function<void(std::size_t root, fs::path const& file)>;

	/// keepGoing is checked between files: once false, the scan stops as soon as it can.
	SongScanner(std::atomic<bool> const& keepGoing, Options options);
	// Not a default argument: GCC can't use Options' member initializers inside SongScanner itself
	explicit SongScanner(std::atomic<bool> const& keepGoing);

	/// Scans all roots and returns when every file has been handled, or the scan has been stopped.
	void scan(std::vector<fs::path> const& roots, FileHandler const& onFile) const;

	/// How many workers scan one volume.
	static unsigned threadsFor(storage::DriveType type, unsigned configured);

  private:
	std::atomic<bool> const& m_keepGoing;
	Options m_options;
};
