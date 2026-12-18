#pragma once

#include "fs.hh"

#include <string>

/// What a folder is stored on, so that song scanning can match the drive.
namespace storage {
	enum class DriveType {
		Unknown,     ///< Could not be detected, e.g. a network share or a volume spanning several disks
		Rotational,  ///< A spinning hard disk: every extra request makes it seek
		SolidState   ///< An SSD or NVMe drive: it gets faster with more requests in flight
	};

	struct Volume {
		std::string id;  ///< Equal for two folders on the same volume, and only then
		std::string name;  ///< For the log, e.g. "E:\" or "8:1"
		DriveType type = DriveType::Unknown;
	};

	/// The volume an existing folder is on, and what kind of drive that volume is on.
	/// Never throws: on failure the volume gets the folder itself as its id and an unknown type.
	Volume volumeOf(fs::path const& folder);

	char const* toString(DriveType type);
}
