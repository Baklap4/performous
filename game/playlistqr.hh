#pragma once

#include "chrono.hh"
#include "playlist.hh"
#include "qrcode.hh"

#include <future>
#include <map>
#include <memory>
#include <string>

class Window;

/// A QR code in the top right corner with the playlist in it (see playlistlink.hh), for the visitors' phones.
/// Only built with QR code support (USE_QRCODE).
class PlaylistQr {
  public:
	/// Draws the code, if there are songs and a page to show them (game/playlist_qr_url). It is made again when the
	/// songs change, and every ten seconds to keep the times right.
	/// @param start seconds until the first song starts, negative if it is playing now
	/// @param current the song being sung, which comes before the playlist, if any
	void draw(Window& window, PlayList const& playlist, double start, std::shared_ptr<Song> const& current = nullptr);
	/// Where the code is on the screen, or null if there is none
	Dimensions const* dimensions() const { return m_image.dimensions(); }
	/// Forgets the code (e.g. when leaving the screen: its times are wrong by the next visit)
	void reset();
	/// The link in the code that was last made, for the webserver (any thread). Empty if it is too old, as its times
	/// are then wrong, or if there is no playlist.
	static std::string currentLink();

  private:
	void update(PlayList::SongList songs, double start);

	PlayList::SongList m_songs;  ///< In the code shown, or in the one being made
	std::map<std::shared_ptr<Song>, double> m_durations;  ///< Only used by m_job
	std::string m_link;
	Time m_started{};  ///< When m_job was last started
	bool m_outdated = true;  ///< Make a new code as soon as possible
	bool m_discard = false;  ///< What m_job is making is no longer wanted
	QrCodeImage m_image;
	std::future<std::string> m_job;  ///< Makes the link: a song's length may have to be read from its file. Last: its destructor waits.
};
