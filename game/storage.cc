#include "storage.hh"

#include <boost/predef/os.h>

#include <system_error>

#if BOOST_OS_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>
#elif BOOST_OS_MACOS
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/storage/IOStorageDeviceCharacteristics.h>
#include <sys/mount.h>
#include <sys/stat.h>
#else
#include <sys/stat.h>
#include <sys/sysmacros.h>
#endif

namespace storage {
namespace {
	Volume unknownVolume(fs::path const& folder) {
		Volume volume;
		volume.id = folder.string();
		volume.name = folder.string();
		return volume;
	}

#if BOOST_OS_WINDOWS
	std::string narrow(std::wstring const& text) {
		return fs::path(text).string();
	}

	/// Asks the volume whether reading from it incurs a seek penalty, which only spinning disks do.
	/// Works without administrator rights: the handle is opened without read or write access.
	DriveType seekPenaltyType(std::wstring const& volumeGuidPath) {
		std::wstring device = volumeGuidPath;
		if (!device.empty() && device.back() == L'\\')
			device.pop_back();  // "\\?\Volume{...}\" names the root folder, "\\?\Volume{...}" the device
		HANDLE handle = CreateFileW(device.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
		if (handle == INVALID_HANDLE_VALUE)
			return DriveType::Unknown;
		STORAGE_PROPERTY_QUERY query{};
		query.PropertyId = StorageDeviceSeekPenaltyProperty;
		query.QueryType = PropertyStandardQuery;
		DEVICE_SEEK_PENALTY_DESCRIPTOR descriptor{};
		DWORD returned = 0;
		BOOL const ok = DeviceIoControl(handle, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query), &descriptor, sizeof(descriptor), &returned, nullptr);
		CloseHandle(handle);
		// Fails on volumes spanning several disks (Storage Spaces, dynamic disks): leave those unknown
		if (!ok || returned < sizeof(descriptor))
			return DriveType::Unknown;
		return descriptor.IncursSeekPenalty ? DriveType::Rotational : DriveType::SolidState;
	}

	Volume detect(fs::path const& folder) {
		std::wstring const absolute = fs::absolute(folder).wstring();
		wchar_t mountPoint[MAX_PATH + 1] = {};
		if (!GetVolumePathNameW(absolute.c_str(), mountPoint, MAX_PATH + 1))
			return unknownVolume(folder);
		Volume volume;
		volume.name = narrow(mountPoint);  // "E:\", a mount folder, or "\\server\share\"
		volume.id = volume.name;
		wchar_t guidPath[64] = {};  // "\\?\Volume{GUID}\" is 49 characters
		if (GetDriveTypeW(mountPoint) == DRIVE_REMOTE || !GetVolumeNameForVolumeMountPointW(mountPoint, guidPath, 64))
			return volume;  // Network shares have no volume GUID, and their drives can't be asked
		volume.id = narrow(guidPath);  // The same for every drive letter or folder the volume is mounted on
		volume.type = seekPenaltyType(guidPath);
		return volume;
	}

#elif BOOST_OS_MACOS
	/// Walks up from the disk the volume is mounted from to the physical device, which says whether it is solid state.
	/// For APFS this passes through the container to the physical store, so it reports the real drive.
	DriveType mediumType(char const* bsdName) {
		CFMutableDictionaryRef matching = IOBSDNameMatching(MACH_PORT_NULL, 0, bsdName);
		if (!matching)
			return DriveType::Unknown;
		io_service_t service = IOServiceGetMatchingService(MACH_PORT_NULL, matching);  // Consumes matching
		if (!service)
			return DriveType::Unknown;
		CFTypeRef characteristics = IORegistryEntrySearchCFProperty(service, kIOServicePlane,
			CFSTR(kIOPropertyDeviceCharacteristicsKey), kCFAllocatorDefault,
			kIORegistryIterateRecursively | kIORegistryIterateParents);
		IOObjectRelease(service);
		if (!characteristics)
			return DriveType::Unknown;
		DriveType type = DriveType::Unknown;
		if (CFGetTypeID(characteristics) == CFDictionaryGetTypeID()) {
			auto const medium = CFDictionaryGetValue(static_cast<CFDictionaryRef>(characteristics), CFSTR(kIOPropertyMediumTypeKey));
			if (medium && CFGetTypeID(medium) == CFStringGetTypeID()) {
				auto const name = static_cast<CFStringRef>(medium);
				if (CFStringCompare(name, CFSTR(kIOPropertyMediumTypeSolidStateKey), 0) == kCFCompareEqualTo)
					type = DriveType::SolidState;
				else if (CFStringCompare(name, CFSTR(kIOPropertyMediumTypeRotationalKey), 0) == kCFCompareEqualTo)
					type = DriveType::Rotational;
			}
		}
		CFRelease(characteristics);
		return type;
	}

	Volume detect(fs::path const& folder) {
		struct stat info{};
		struct statfs mount{};
		if (stat(folder.c_str(), &info) != 0 || statfs(folder.c_str(), &mount) != 0)
			return unknownVolume(folder);
		Volume volume;
		volume.id = std::to_string(info.st_dev);
		volume.name = mount.f_mntonname;
		std::string_view const device = mount.f_mntfromname;  // "/dev/disk3s1", or "//user@server/share"
		std::string_view const prefix = "/dev/";
		if (device.substr(0, prefix.size()) == prefix)
			volume.type = mediumType(std::string(device.substr(prefix.size())).c_str());
		return volume;
	}

#else
	/// Linux: the kernel says per block device whether it is rotational. A partition has no queue of its own:
	/// the flag is on the disk it is part of. Filesystems without one block device (btrfs, NFS, tmpfs) stay unknown.
	DriveType rotationalFlag(dev_t device) {
		std::error_code ec;
		fs::path const link = "/sys/dev/block/" + std::to_string(major(device)) + ":" + std::to_string(minor(device));
		fs::path sysfs = fs::canonical(link, ec);
		if (ec)
			return DriveType::Unknown;
		if (fs::exists(sysfs / "partition", ec))
			sysfs = sysfs.parent_path();
		fs::ifstream file(sysfs / "queue" / "rotational");
		int rotational = -1;
		if (!(file >> rotational))
			return DriveType::Unknown;
		return rotational == 1 ? DriveType::Rotational : rotational == 0 ? DriveType::SolidState : DriveType::Unknown;
	}

	Volume detect(fs::path const& folder) {
		struct stat info{};
		if (stat(folder.c_str(), &info) != 0)
			return unknownVolume(folder);
		Volume volume;
		volume.id = std::to_string(major(info.st_dev)) + ":" + std::to_string(minor(info.st_dev));
		volume.name = volume.id;
		volume.type = rotationalFlag(info.st_dev);
		return volume;
	}
#endif
}

Volume volumeOf(fs::path const& folder) {
	try {
		return detect(folder);
	} catch (std::exception const&) {
		return unknownVolume(folder);
	}
}

char const* toString(DriveType type) {
	switch (type) {
		case DriveType::Rotational: return "hard disk";
		case DriveType::SolidState: return "solid state";
		case DriveType::Unknown: break;
	}
	return "unknown drive type";
}
}
