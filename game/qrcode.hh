#pragma once

#include <memory>
#include <string>

class Dimensions;
class Texture;
class Window;

/// A QR code holding text as an SVG image, for the webserver. Made like
/// QrCodeImage::drawTopRight().
std::string qrCodeSvg(std::string const& text);

/// A QR code drawn on screen. Only built with QR code support (ENABLE_QRCODE, which defines USE_QRCODE).
class QrCodeImage {
  public:
	QrCodeImage();
	~QrCodeImage();
	/// Draws a QR code holding text, size wide (screen units, like Dimensions), centred on x with its bottom edge at
	/// bottom. The image is only made again when text changes.
	void draw(Window& window, std::string const& text, float x, float bottom, float size);
	/// Draws a QR code holding text against the top right corner, with modules (the small
	/// squares) of this size: a longer text gives a larger code. Digits at the end of text take less room than other characters.
	/// Has less error correction than draw(), to keep a long text readable: nothing damages a code on a screen.
	void drawTopRight(Window& window, std::string const& text, float moduleSize);
	/// Where the code was last drawn, or null if there is none
	Dimensions const* dimensions() const;
	/// Drops the image (e.g. with the GL context it belongs to).
	void reset();

  private:
	bool load(std::string const& text, bool compact);
	std::string m_text;
	std::unique_ptr<Texture> m_texture;
};
