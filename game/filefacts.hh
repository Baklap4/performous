#pragma once

#include "fs.hh"

#include <cstdint>
#include <vector>

/// Answers whether a file exists and when it was last written: from a folder listing that is already at hand when it
/// has the answer, and from the file system otherwise.
///
/// On Windows, listing a folder already returns every file's type and last write time, so answering from the listing
/// saves one disk access per file asked about; on a hard disk with scattered files, each of those is a seek. Elsewhere
/// a listing only knows the types, and asking it for a time asks the file system, as without it.
///
/// A file that is not in the listing is looked up on the file system rather than taken as missing: file names in song
/// files may differ in case from the names on disk, which Windows and macOS file systems still find.
///
/// The folder itself is always looked up on the file system: on NTFS, a folder's entry in its parent's listing keeps
/// its old time when files are added to or removed from it, so it would miss exactly the changes the song cache
/// watches for. Listing the folder has just read the folder's own record, so this costs no seek.
class FileFacts {
  public:
	/// Without a listing: every question goes to the file system.
	FileFacts() = default;
	/// A listing of folder: its entries, as iterating it gives them.
	FileFacts(fs::path folder, std::vector<fs::directory_entry> entries);

	bool exists(fs::path const& path) const;
	bool isRegularFile(fs::path const& path) const;
	/// The same value as ::lastWriteTime(path), and 0 if the file is missing.
	std::int64_t lastWriteTime(fs::path const& path) const;

	/// Asks the file system for everything.
	static FileFacts const& fileSystem();

  private:
	fs::directory_entry const* find(fs::path const& path) const;

	fs::path m_folder;
	std::vector<fs::directory_entry> m_entries;  ///< Sorted by file name
};
