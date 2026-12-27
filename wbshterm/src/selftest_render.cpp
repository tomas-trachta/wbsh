/**
 * @file selftest_render.cpp
 * @brief The drawing checks: grids painted into a bitmap in memory and read
 *        back pixel by pixel.
 */

#include "selftest_internal.h"

#include "render.h"
#include "view.h"

#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace wbshterm {

	namespace test {

		using Microsoft::WRL::ComPtr;

		static const UINT kPictureWidth  = 320;
		static const UINT kPictureHeight = 120;

		/** A grey palette, so any colour in the picture came from smoothing. */
		static Config greyConfig(TextAntialias antialias) {
			Config config;
			config.font.family        = L"Consolas";
			config.font.antialias     = antialias;
			config.window.padding     = 0;
			config.palette.background = 0x202020;
			config.palette.foreground = 0xE0E0E0;
			config.palette.cursor     = 0xC0C0C0;
			config.palette.selection  = 0x505050;
			return config;
		}

		/** A renderer and the bitmap it keeps painting, as a window keeps its own. */
		class Picture {
		public:
			bool create(const Config& config) {
				::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

				std::string error;
				ComPtr<IWICImagingFactory> factory;
				if (!renderer.create(config, error)) return false;
				if (FAILED(::CoCreateInstance(CLSID_WICImagingFactory, nullptr,
						CLSCTX_INPROC_SERVER, IID_PPV_ARGS(factory.GetAddressOf())))) {
					return false;
				}

				if (FAILED(factory->CreateBitmap(kPictureWidth, kPictureHeight,
						GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad,
						bitmap_.GetAddressOf()))) {
					return false;
				}

				const D2D1_RENDER_TARGET_PROPERTIES properties = D2D1::RenderTargetProperties(
					D2D1_RENDER_TARGET_TYPE_DEFAULT,
					D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
					96.0f, 96.0f);
				return SUCCEEDED(renderer.factory()->CreateWicBitmapRenderTarget(bitmap_.Get(),
					properties, target_.GetAddressOf()));
			}

			std::vector<std::uint32_t> paint(Screen& screen, const TerminalView& view) {
				PaneCanvas canvas;
				canvas.target = target_.Get();
				canvas.bounds = D2D1::RectF(0.0f, 0.0f, static_cast<float>(kPictureWidth),
					static_cast<float>(kPictureHeight));
				canvas.screen = &screen;
				canvas.view   = &view;

				target_->BeginDraw();
				renderer.draw(canvas);
				renderer.drawSearchHits(canvas, hits);
				renderer.drawCopyMode(canvas, copy_mode);
				if (underline) renderer.drawLinkUnderline(canvas, { 1, 1 }, { 2, 3 });
				if (FAILED(target_->EndDraw())) return {};

				screen.clearDirty();
				return pixels();
			}

			Renderer renderer;
			bool     underline = false;
			std::vector<SearchHit> hits;
			CopyMode copy_mode;

		private:
			std::vector<std::uint32_t> pixels() const {
				std::vector<std::uint32_t> copy(kPictureWidth * kPictureHeight);
				const UINT stride = kPictureWidth * 4;
				bitmap_->CopyPixels(nullptr, stride, stride * kPictureHeight,
					reinterpret_cast<BYTE*>(copy.data()));
				return copy;
			}

			ComPtr<IWICBitmap>        bitmap_;
			ComPtr<ID2D1RenderTarget> target_;
		};

		static bool isGrey(std::uint32_t pixel) {
			const std::uint32_t blue = pixel & 0xFF;
			return ((pixel >> 8) & 0xFF) == blue && ((pixel >> 16) & 0xFF) == blue;
		}

		static std::size_t colouredPixels(const std::vector<std::uint32_t>& pixels) {
			return static_cast<std::size_t>(std::count_if(pixels.begin(), pixels.end(),
				[](std::uint32_t pixel) { return !isGrey(pixel); }));
		}

		static bool everyPixelOpaque(const std::vector<std::uint32_t>& pixels) {
			return !pixels.empty() && std::all_of(pixels.begin(), pixels.end(),
				[](std::uint32_t pixel) { return (pixel >> 24) == 0xFF; });
		}

		static const char* const kMixedRows =
			"plain Wavy text\r\n"
			"\x1b[48;2;64;64;64mon a background\x1b[0m\r\n"
			"\x1b[7mreversed\x1b[0m and \x1b[2mdim\x1b[0m\r\n"
			"\x1b[1mbold\x1b[0m \x1b[3mitalic\x1b[0m \x1b[4munder\x1b[0m\r\n";

		static void checkTextModeFollowsTheSetting(Report& report) {
			const D2D1_TEXT_ANTIALIAS_MODE cleartype = D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE;
			const D2D1_TEXT_ANTIALIAS_MODE grayscale = D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE;

			report.check("text is smoothed the way Windows is set to",
				textModeFor(TextAntialias::Auto, true) == cleartype
					&& textModeFor(TextAntialias::Auto, false) == grayscale, "");
			report.check("a named smoothing wins over Windows",
				textModeFor(TextAntialias::ClearType, false) == cleartype
					&& textModeFor(TextAntialias::Grayscale, true) == grayscale, "");
		}

		static std::vector<std::uint32_t> paintedOnce(TextAntialias antialias) {
			Picture picture;
			if (!picture.create(greyConfig(antialias))) return {};

			Screen screen(30, 6);
			feedToScreen(screen, kMixedRows);
			TerminalView view;
			view.followOutput(screen);
			return picture.paint(screen, view);
		}

		static void checkGridIsDrawnWithClearType(Report& report) {
			const std::vector<std::uint32_t> sharp = paintedOnce(TextAntialias::ClearType);
			const std::vector<std::uint32_t> soft  = paintedOnce(TextAntialias::Grayscale);

			report.check("the grid's text is smoothed per subpixel with ClearType",
				colouredPixels(sharp) > 100, std::to_string(colouredPixels(sharp)));
			report.check("and without colour in grayscale",
				!soft.empty() && colouredPixels(soft) == 0,
				std::to_string(colouredPixels(soft)));
			report.check("ClearType leaves every pixel of the picture opaque",
				everyPixelOpaque(sharp), "");
		}

		static std::vector<std::uint32_t> paintedFresh(Screen& screen, const TerminalView& view) {
			Picture picture;
			if (!picture.create(greyConfig(TextAntialias::ClearType))) return {};
			return picture.paint(screen, view);
		}

		static void checkDamagedRowsMatchAFullRedraw(Report& report) {
			Picture picture;
			if (!picture.create(greyConfig(TextAntialias::ClearType))) {
				report.check("a picture can be painted in memory", false, "");
				return;
			}

			Screen screen(30, 6);
			TerminalView view;
			feedToScreen(screen, kMixedRows);
			view.followOutput(screen);
			picture.paint(screen, view);

			feedToScreen(screen, "\x1b[2;4HWWWW\x1b[3;1H\x1b[45mmagenta\x1b[0m");
			const std::vector<std::uint32_t> patched = picture.paint(screen, view);
			report.check("a row drawn again alone looks as it does in a full redraw",
				!patched.empty() && patched == paintedFresh(screen, view), "");

			view.beginSelection({ 0, 2 });
			view.extendSelection({ 1, 6 });
			const std::vector<std::uint32_t> selected = picture.paint(screen, view);
			report.check("so does a selection", selected == paintedFresh(screen, view), "");

			view.clearSelection();
			report.check("and the rows it leaves behind",
				picture.paint(screen, view) == patched, "");
		}

		static std::size_t inkedPixels(const std::string& bytes, bool blinking_shown) {
			Picture picture;
			if (!picture.create(greyConfig(TextAntialias::Grayscale))) return 0;

			Screen screen(30, 6);
			TerminalView view;
			feedToScreen(screen, "\x1b[?25l" + bytes);
			view.followOutput(screen);
			picture.renderer.setBlinkingTextShown(blinking_shown);

			const std::vector<std::uint32_t> pixels = picture.paint(screen, view);
			return static_cast<std::size_t>(std::count_if(pixels.begin(), pixels.end(),
				[](std::uint32_t pixel) { return (pixel & 0xFFFFFF) != 0x202020; }));
		}

		static void checkLinesThroughAndOverText(Report& report) {
			const std::size_t plain = inkedPixels("Hello", true);
			report.check("struck-out text has a line through it",
				inkedPixels("\x1b[9mHello", true) > plain, "");
			report.check("overlined text has a line above it",
				inkedPixels("\x1b[53mHello", true) > plain, "");
			report.check("the lines cross blanks as well",
				inkedPixels("\x1b[9m     ", true) > 0 && inkedPixels("\x1b[53m     ", true) > 0,
				"");
		}

		static void checkHiddenPhaseOfBlinkingText(Report& report) {
			report.check("blinking text is gone in the hidden phase, lines and all",
				inkedPixels("\x1b[5;9;4mHello", true) > 0
					&& inkedPixels("\x1b[5;9;4mHello", false) == 0, "");
			report.check("text that does not blink stays",
				inkedPixels("Hello", false) == inkedPixels("Hello", true), "");
		}

		static void checkBlinkRepaintsItsRows(Report& report) {
			Picture picture;
			if (!picture.create(greyConfig(TextAntialias::ClearType))) {
				report.check("a picture for blinking text can be painted", false, "");
				return;
			}

			Screen screen(30, 6);
			TerminalView view;
			feedToScreen(screen, "still\r\n\x1b[5mon and off\x1b[0m\r\nstill");
			view.followOutput(screen);

			const std::vector<std::uint32_t> shown = picture.paint(screen, view);
			picture.renderer.setBlinkingTextShown(false);
			const std::vector<std::uint32_t> hidden = picture.paint(screen, view);
			picture.renderer.setBlinkingTextShown(true);
			const std::vector<std::uint32_t> again = picture.paint(screen, view);

			report.check("blinking text goes and comes back with no new output",
				!shown.empty() && shown != hidden && shown == again, "");
		}

		static bool rowsMatch(const std::vector<std::uint32_t>& left,
				const std::vector<std::uint32_t>& right, float from, float to) {
			const auto first = static_cast<std::ptrdiff_t>(from) * kPictureWidth;
			const auto last  = static_cast<std::ptrdiff_t>(to) * kPictureWidth;
			return std::equal(left.begin() + first, left.begin() + last, right.begin() + first);
		}

		static void checkPointedLinkIsUnderlined(Report& report) {
			Picture picture;
			if (!picture.create(greyConfig(TextAntialias::ClearType))) {
				report.check("a picture for links can be painted", false, "");
				return;
			}

			Screen screen(30, 6);
			TerminalView view;
			feedToScreen(screen, "one\r\ntwo\r\nthree\r\nfour");
			view.followOutput(screen);

			const std::vector<std::uint32_t> plain = picture.paint(screen, view);
			picture.underline = true;
			const std::vector<std::uint32_t> pointed = picture.paint(screen, view);
			picture.underline = false;

			const float height = picture.renderer.metrics().height;
			report.check("the link pointed at is underlined on each of its rows",
				!rowsMatch(plain, pointed, height, 2 * height)
					&& !rowsMatch(plain, pointed, 2 * height, 3 * height), "");
			report.check("and nothing above or below it changes",
				rowsMatch(plain, pointed, 0, height)
					&& rowsMatch(plain, pointed, 3 * height + 1, 5 * height), "");
			report.check("moving off it leaves no trace",
				!plain.empty() && picture.paint(screen, view) == plain, "");
		}

		static void checkSearchHitsAreTinted(Report& report) {
			Picture picture;
			if (!picture.create(greyConfig(TextAntialias::Grayscale))) {
				report.check("a picture for search matches can be painted", false, "");
				return;
			}

			Screen screen(30, 6);
			TerminalView view;
			feedToScreen(screen, "one two\r\none\r\nthree");
			view.followOutput(screen);

			const std::vector<std::uint32_t> plain = picture.paint(screen, view);
			picture.hits = { { 0, 0, 0, 2 }, { 1, 0, 1, 2 } };
			const std::vector<std::uint32_t> tinted = picture.paint(screen, view);
			view.beginSelection({ 1, 0 });
			view.extendSelection({ 1, 2 });
			const std::vector<std::uint32_t> selected = picture.paint(screen, view);
			picture.hits.clear();
			const std::vector<std::uint32_t> selection_only = picture.paint(screen, view);
			const float height = picture.renderer.metrics().height;

			report.check("search matches are tinted",
				colouredPixels(plain) == 0 && colouredPixels(tinted) > 500,
				std::to_string(colouredPixels(tinted)));
			report.check("the one the search is at keeps the selection's colour",
				rowsMatch(selected, selection_only, height + 1, 2 * height)
					&& rowsMatch(selected, tinted, 0, height),
				std::to_string(colouredPixels(selected)) + " of "
					+ std::to_string(colouredPixels(tinted)));

			view.clearSelection();
			report.check("closing the box leaves no tint behind",
				!plain.empty() && picture.paint(screen, view) == plain, "");
		}

		static void checkCopyModeIsDrawn(Report& report) {
			Picture picture;
			if (!picture.create(greyConfig(TextAntialias::Grayscale))) {
				report.check("a picture for copy mode can be painted", false, "");
				return;
			}

			Screen screen(30, 6);
			TerminalView view;
			feedToScreen(screen, "one\r\ntwo\r\nthree\r\nfour");
			view.followOutput(screen);

			const std::vector<std::uint32_t> plain = picture.paint(screen, view);
			picture.copy_mode.enter(screen, view);
			const std::vector<std::uint32_t> active = picture.paint(screen, view);
			picture.copy_mode.leave();

			const float height = picture.renderer.metrics().height;
			report.check("copy mode shows its name in the corner and its cursor",
				!rowsMatch(plain, active, 0, height)
					&& !rowsMatch(plain, active, 3 * height, 4 * height)
					&& rowsMatch(plain, active, height + 1, 3 * height - 1), "");
			report.check("leaving it leaves no trace",
				!plain.empty() && picture.paint(screen, view) == plain, "");
		}

	} /* namespace test */

	void runRenderChecks(test::Report& report) {
		test::checkTextModeFollowsTheSetting(report);
		test::checkGridIsDrawnWithClearType(report);
		test::checkDamagedRowsMatchAFullRedraw(report);
		test::checkLinesThroughAndOverText(report);
		test::checkHiddenPhaseOfBlinkingText(report);
		test::checkBlinkRepaintsItsRows(report);
		test::checkPointedLinkIsUnderlined(report);
		test::checkSearchHitsAreTinted(report);
		test::checkCopyModeIsDrawn(report);
	}

} /* namespace wbshterm */
