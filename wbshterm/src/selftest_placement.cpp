/**
 * @file selftest_placement.cpp
 * @brief Self-test checks for the remembered window: the file, a screen that
 *        has gone, windows on top of each other, and the full-screen key.
 */

#include "selftest_internal.h"

#include "config.h"
#include "keymap.h"
#include "menu.h"
#include "placement.h"

#include <string>
#include <vector>

namespace wbshterm {

	namespace test {

		static const RECT kPrimary = { 0, 0, 1920, 1040 };
		static const RECT kOnTheLeft = { -1280, 0, 0, 1024 };

		static bool sameArea(const RECT& left, const RECT& right) {
			return ::EqualRect(&left, &right) != 0;
		}

		static std::string areaText(const RECT& area) {
			return std::to_string(area.left) + "," + std::to_string(area.top) + " "
				+ std::to_string(area.right) + "," + std::to_string(area.bottom);
		}

		static bool within(const RECT& inner, const RECT& outer) {
			return inner.left >= outer.left && inner.top >= outer.top
				&& inner.right <= outer.right && inner.bottom <= outer.bottom;
		}

		static void checkPlaceRoundTrips(Report& report) {
			WindowPlace place;
			place.bounds    = { -1200, 40, -200, 740 };
			place.dpi       = 144;
			place.columns   = 120;
			place.rows      = 35;
			place.maximized = true;

			WindowPlace read;
			const std::string text = placeText(place);
			const bool parsed = parsePlace(text, read);
			report.check("a window's place reads back as written",
				parsed && sameArea(read.bounds, place.bounds) && read.dpi == 144
					&& read.columns == 120 && read.rows == 35 && read.maximized, text);
			report.check("the file sits beside the config",
				placeFilePath(L"C:\\conf\\wbshterm.conf") == L"C:\\conf\\window.txt"
					&& placeFilePath(L"").empty(), "");
		}

		static void checkBrokenPlaceIsRefused(Report& report) {
			WindowPlace kept;
			kept.columns = 7;

			const std::string whole = placeText({ { 0, 0, 800, 600 }, 96, 100, 30, false });
			const bool cut = parsePlace(whole.substr(0, whole.size() - 3), kept);
			const bool other = parsePlace("wbshterm-window 9\n" + whole, kept);
			const bool empty = parsePlace(placeText({ { 5, 5, 5, 5 }, 96, 100, 30, false }), kept);
			const bool no_dpi = parsePlace(placeText({ { 0, 0, 800, 600 }, 0, 1, 1, false }), kept);
			report.check("a place cut short, of another version or of no size is refused",
				!cut && !other && !empty && !no_dpi && !parsePlace("", kept), "");
			report.check("and leaves what was there alone", kept.columns == 7, "");
		}

		static void checkGoneMonitor(Report& report) {
			const RECT left_window = { -1200, 40, -200, 740 };
			const RECT kept = reachableBounds(left_window, { kPrimary, kOnTheLeft });
			report.check("a window on a second screen stays there", sameArea(kept, left_window),
				areaText(kept));

			const RECT moved = reachableBounds(left_window, { kPrimary });
			report.check("with that screen gone it moves into the one that is left",
				within(moved, kPrimary) && moved.right - moved.left == 1000
					&& moved.bottom - moved.top == 700, areaText(moved));

			const RECT huge = reachableBounds({ 5000, 5000, 9000, 8000 }, { kPrimary });
			report.check("one larger than the screen is cut to it", sameArea(huge, kPrimary),
				areaText(huge));
		}

		static void checkReachableEdge(Report& report) {
			const RECT hanging = { 1700, 900, 2700, 1600 };
			report.check("a window hanging off the screen is left as it was put",
				sameArea(reachableBounds(hanging, { kPrimary }), hanging), "");

			const RECT above = reachableBounds({ 100, -300, 900, 400 }, { kPrimary });
			report.check("one whose top edge is out of reach comes down",
				above.top == 0 && above.left == 100, areaText(above));

			const RECT behind = reachableBounds({ 100, 1035, 900, 1700 }, { kPrimary });
			report.check("so does one that would sit behind the taskbar",
				within(behind, kPrimary), areaText(behind));

			const RECT untouched = { 1, 2, 3, 4 };
			report.check("no screens at all changes nothing",
				sameArea(reachableBounds(untouched, {}), untouched), "");
		}

		static void checkWindowsStepAside(Report& report) {
			const RECT wanted = { 100, 100, 900, 700 };
			const RECT second = { 132, 132, 700, 500 };
			const RECT far_away = { 600, 100, 900, 700 };

			const RECT alone = steppedAside(wanted, { far_away }, 32);
			report.check("a window opens where the last one was", sameArea(alone, wanted), "");

			const RECT third = steppedAside(wanted, { second, wanted, far_away }, 32);
			report.check("but not exactly on top of one still open",
				sameArea(third, { 164, 164, 964, 764 }), areaText(third));
		}

		static void checkRescaling(Report& report) {
			const RECT scaled = rescaled({ 10, 20, 810, 620 }, 96, 144);
			report.check("a size taken at 100% is as large at 150%",
				sameArea(scaled, { 10, 20, 1210, 920 }), areaText(scaled));
		}

		static void checkFullScreenStyle(Report& report) {
			const LONG_PTR windowed = WS_OVERLAPPEDWINDOW | WS_VISIBLE | WS_CLIPCHILDREN
				| WS_MAXIMIZE;
			report.check("full screen drops the frame and the maximised state, nothing else",
				fullScreenStyle(windowed) == (WS_VISIBLE | WS_CLIPCHILDREN), "");
		}

		static bool startsFullScreen(const Config& config, unsigned int key, bool control) {
			KeyPress press;
			press.virtual_key = key;
			press.control     = control;

			KeyPress binding;
			return parseKeyBinding(config.keyboard.full_screen, binding) && sameKey(press, binding);
		}

		static void checkFullScreenKey(Report& report) {
			Config config;
			report.check("F11 is full screen, Ctrl+F11 is the program's",
				startsFullScreen(config, VK_F11, false) && !startsFullScreen(config, VK_F11, true),
				config.keyboard.full_screen);

			config.keyboard.full_screen = "";
			report.check("an empty setting gives F11 to the programs",
				!startsFullScreen(config, VK_F11, false), "");
		}

		static UINT menuStateOf(const Config& config, const MenuLists& lists,
				const std::wstring& label) {
			HMENU menu = buildTerminalMenu(config, lists, false, false);

			UINT state = static_cast<UINT>(-1);
			for (int at = 0; at < ::GetMenuItemCount(menu); ++at) {
				wchar_t text[64] = {};
				::GetMenuStringW(menu, static_cast<UINT>(at), text,
					static_cast<int>(std::size(text)), MF_BYPOSITION);
				if (label != text) continue;

				state = ::GetMenuState(menu, static_cast<UINT>(at), MF_BYPOSITION);
			}

			::DestroyMenu(menu);
			return state;
		}

		static void checkFullScreenInTheMenu(Report& report) {
			Config config;
			MenuLists lists;
			const UINT windowed = menuStateOf(config, lists, L"Full screen\tF11");
			lists.full_screen = true;
			const UINT full = menuStateOf(config, lists, L"Full screen\tF11");
			report.check("the menu offers full screen, ticked while it is on",
				windowed == MF_UNCHECKED && (full & MF_CHECKED) != 0, "");

			config.keyboard.full_screen = "ctrl+f11";
			report.check("and names the key that is set",
				menuStateOf(config, lists, L"Full screen\tctrl+f11") != static_cast<UINT>(-1), "");
		}

	} /* namespace test */

	void runPlacementChecks(test::Report& report) {
		test::checkPlaceRoundTrips(report);
		test::checkBrokenPlaceIsRefused(report);
		test::checkGoneMonitor(report);
		test::checkReachableEdge(report);
		test::checkWindowsStepAside(report);
		test::checkRescaling(report);
		test::checkFullScreenStyle(report);
		test::checkFullScreenKey(report);
		test::checkFullScreenInTheMenu(report);
	}

} /* namespace wbshterm */
