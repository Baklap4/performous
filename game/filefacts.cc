#include "filefacts.hh"

#include <algorithm>
#include <system_error>

namespace {
	bool byName(fs::directory_entry const& a, fs::directory_entry const& b) {
		return a.path().filename() < b.path().filename();
	}

	std::int64_t toInt(fs::file_time_type time) {
		return static_cast<std::int64_t>(time.time_since_epoch().count());  // As ::lastWriteTime: .count() can be __int128 (macOS)
	}
}

FileFacts::FileFacts(fs::path folder, std::vector<fs::directory_entry> entries)
	: m_folder(std::move(folder)), m_entries(std::move(entries)) {
	std::sort(m_entries.begin(), m_entries.end(), byName);
}

FileFacts const& FileFacts::fileSystem() {
	static FileFacts const facts;
	return facts;
}

fs::directory_entry const* FileFacts::find(fs::path const& path) const {
	if (m_entries.empty() || path.parent_path() != m_folder)
		return nullptr;
	auto const name = path.filename();
	auto const it = std::lower_bound(m_entries.begin(), m_entries.end(), name,
		[](fs::directory_entry const& entry, fs::path const& n) { return entry.path().filename() < n; });
	if (it == m_entries.end() || it->path().filename() != name)
		return nullptr;
	return &*it;
}

bool FileFacts::exists(fs::path const& path) const {
	if (find(path))
		return true;
	std::error_code ec;
	return fs::exists(path, ec);
}

bool FileFacts::isRegularFile(fs::path const& path) const {
	std::error_code ec;
	if (auto const entry = find(path))
		return entry->is_regular_file(ec);
	return fs::is_regular_file(path, ec);
}

std::int64_t FileFacts::lastWriteTime(fs::path const& path) const {
	std::error_code ec;
	if (auto const entry = find(path)) {
		auto const time = entry->last_write_time(ec);
		if (!ec)
			return toInt(time);
	}
	return ::lastWriteTime(path);
}
