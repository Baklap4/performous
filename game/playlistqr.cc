#include "playlistqr.hh"

#include "configuration.hh"
#include "log.hh"
#include "playlistlink.hh"
#include "song.hh"

#include <chrono>
#include <mutex>
#include <utility>
#include <vector>

namespace {
	std::mutex publishedMutex;
	std::string publishedLink;
	Time publishedAt;

	void publish(std::string const& link) {
		std::lock_guard<std::mutex> l(publishedMutex);
		publishedLink = link;
		publishedAt = Clock::now();
	}
}

std::string PlaylistQr::currentLink() {
	std::lock_guard<std::mutex> l(publishedMutex);
	// It is made again every ten seconds; changing screens and loading a song may take a while
	return Clock::now() - publishedAt < std::chrono::seconds(30) ? publishedLink : std::string();
}

void PlaylistQr::reset() {
	m_songs.clear();
	m_link.clear();
	m_outdated = true;
	m_discard = m_job.valid();
	m_image.reset();
}

void PlaylistQr::draw(Window& window, PlayList const& playlist, double start, std::shared_ptr<Song> const& current) {
	if (m_job.valid() && m_job.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
		try {
			std::string link = m_job.get();
			if (!m_discard) {
				m_link = std::move(link);
				publish(m_link);
			}
		} catch (std::exception const& e) {
			SpdLogger::error(LogSystem::IMAGE, "Making the playlist's QR code failed, exception={}", e.what());
		}
		m_discard = false;
	}
	auto songs = playlist.getList();
	if (current) songs.insert(songs.begin(), current);
	if (songs.empty() || playlistlink::pageAddress(config["game/playlist_qr_url"].s()).empty()) {
		publish({});
		if (!m_songs.empty()) reset();
		return;
	}
	if (songs != m_songs || Clock::now() - m_started > std::chrono::seconds(10)) m_outdated = true;
	if (m_outdated && !m_job.valid()) update(std::move(songs), start);
	// 1/640 of the screen's width is 3 pixels in full HD
	m_image.drawTopRight(window, m_link, 1.0f / 640.0f);
}

void PlaylistQr::update(PlayList::SongList songs, double start) {
	m_songs = songs;
	m_outdated = false;
	m_started = Clock::now();
	std::string const page = playlistlink::pageAddress(config["game/playlist_qr_url"].s());
	std::string const event = config["game/event_name"].s();
	double const pause = config["game/playlist_screen_timeout"].ui();
	m_job = std::async(std::launch::async, [this, page, event, pause, start, started = m_started, songs = std::move(songs)] {
		std::map<std::shared_ptr<Song>, double> durations;
		for (auto const& song: songs) {
			// Asked once per song, also when its file cannot be read
			auto const known = m_durations.find(song);
			durations[song] = known != m_durations.end() ? known->second : song->getDurationSeconds();
		}
		m_durations = std::move(durations);
		std::vector<playlistlink::Entry> entries;
		entries.reserve(songs.size());
		for (auto const& song: songs) {
			entries.push_back({ m_durations[song], song->artist, song->title });
		}
		return playlistlink::make(page, event, start - Seconds(Clock::now() - started).count(), pause, entries);
	});
}
