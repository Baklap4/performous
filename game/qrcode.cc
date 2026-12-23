#include "qrcode.hh"

#include "image.hh"
#include "log.hh"
#include "texture.hh"

#include <qrcodegen.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

QrCodeImage::QrCodeImage() = default;
QrCodeImage::~QrCodeImage() = default;

void QrCodeImage::reset() {
	m_text.clear();
	m_texture.reset();
}

namespace {
	constexpr int quiet = 4;  ///< Modules of white border that scanners need

	/// One pixel per module, dark on white, with the white border around it.
	Bitmap qrBitmap(qrcodegen::QrCode const& qr) {
		int const modules = qr.getSize();
		unsigned const side = static_cast<unsigned>(modules + 2 * quiet);
		Bitmap bitmap;
		bitmap.fmt = pix::Format::CHAR_RGBA;
		bitmap.resize(side, side);
		auto* pixel = bitmap.data();
		for (int y = -quiet; y < modules + quiet; ++y) {
			for (int x = -quiet; x < modules + quiet; ++x) {
				unsigned char const value = qr.getModule(x, y) ? 0 : 255;  // getModule is false outside the code
				*pixel++ = value;
				*pixel++ = value;
				*pixel++ = value;
				*pixel++ = 255;
			}
		}
		return bitmap;
	}

	/// The digits at the end go in a segment of their own, which stores them in 3.33 bits each instead of 8
	qrcodegen::QrCode compactQr(std::string const& text) {
		using namespace qrcodegen;
		auto const digits = text.find_last_not_of("0123456789") + 1;  // 0 if there are only digits
		std::vector<QrSegment> const segments{
			QrSegment::makeBytes(std::vector<std::uint8_t>(text.begin(), text.begin() + static_cast<std::ptrdiff_t>(digits))),
			QrSegment::makeNumeric(text.c_str() + digits)
		};
		return QrCode::encodeSegments(segments, QrCode::Ecc::LOW);
	}
}

std::string qrCodeSvg(std::string const& text) {
	auto const qr = compactQr(text);
	int const modules = qr.getSize();
	std::string const side = std::to_string(modules + 2 * quiet);
	std::string svg = "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 " + side + " " + side + "\" shape-rendering=\"crispEdges\">"
		"<rect width=\"100%\" height=\"100%\" fill=\"#fff\"/><path d=\"";
	for (int y = 0; y < modules; ++y) {
		for (int x = 0; x < modules; ++x) {
			if (!qr.getModule(x, y)) continue;
			int const start = x;
			while (qr.getModule(x + 1, y)) ++x;  // getModule is false outside the code
			std::string const width = std::to_string(x + 1 - start);
			svg += "M" + std::to_string(start + quiet) + " " + std::to_string(y + quiet) + "h" + width + "v1h-" + width + "z";
		}
	}
	return svg + "\"/></svg>";
}

Dimensions const* QrCodeImage::dimensions() const {
	return m_texture ? &m_texture->dimensions : nullptr;
}

bool QrCodeImage::load(std::string const& text, bool compact) {
	if (text.empty()) return false;
	if (text != m_text) {
		m_text = text;
		m_texture.reset();
		try {
			auto texture = std::make_unique<Texture>();
			// As text: nearest-neighbour magnification keeps the modules sharp when scaled up
			texture->load(qrBitmap(compact ? compactQr(text) : qrcodegen::QrCode::encodeText(text.c_str(), qrcodegen::QrCode::Ecc::MEDIUM)), true);
			m_texture = std::move(texture);
		} catch (std::exception const& e) {
			SpdLogger::error(LogSystem::IMAGE, "QR code for \"{}\" failed, exception={}", text, e.what());
		}
	}
	return m_texture != nullptr;
}

void QrCodeImage::draw(Window& window, std::string const& text, float x, float bottom, float size) {
	if (!load(text, false)) return;
	m_texture->dimensions.fixedWidth(size).middle(x).bottom(bottom);
	m_texture->draw(window);
}

void QrCodeImage::drawTopRight(Window& window, std::string const& text, float moduleSize) {
	if (!load(text, true)) return;
	m_texture->dimensions.fixedWidth(m_texture->width() * moduleSize).right(0.5f).screenTop(0.0f);
	m_texture->draw(window);
}

