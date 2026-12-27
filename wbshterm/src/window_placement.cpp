/**
 * @file window_placement.cpp
 * @brief Full screen, and opening where the last window was closed.
 */

#include "window.h"

#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace wbshterm {

	namespace window_place_detail {

		static const int kStepDips   = 32;
		static const int kMostWindows = 64;

		static BOOL CALLBACK addWorkArea(HMONITOR monitor, HDC, LPRECT, LPARAM areas) {
			MONITORINFO info{};
			info.cbSize = sizeof(info);
			if (::GetMonitorInfoW(monitor, &info) != 0) {
				reinterpret_cast<std::vector<RECT>*>(areas)->push_back(info.rcWork);
			}

			return TRUE;
		}

		static std::vector<RECT> workAreas() {
			std::vector<RECT> areas;
			::EnumDisplayMonitors(nullptr, nullptr, &addWorkArea,
				reinterpret_cast<LPARAM>(&areas));
			return areas;
		}

		static std::vector<RECT> otherWindows(HWND window) {
			wchar_t class_name[64] = {};
			::GetClassNameW(window, class_name, static_cast<int>(std::size(class_name)));

			std::vector<RECT> bounds;
			HWND other = nullptr;
			for (int found = 0; found < kMostWindows; ++found) {
				other = ::FindWindowExW(nullptr, other, class_name, nullptr);
				if (other == nullptr) break;
				if (other == window || ::IsWindowVisible(other) == 0) continue;

				RECT area{};
				if (::GetWindowRect(other, &area) != 0) bounds.push_back(area);
			}

			return bounds;
		}

		// WINDOWPLACEMENT counts from the work area's corner, not the
		// monitor's, which differ with the taskbar at the top or left.
		static RECT screenBounds(const WINDOWPLACEMENT& placement) {
			RECT bounds = placement.rcNormalPosition;

			MONITORINFO info{};
			info.cbSize = sizeof(info);
			const HMONITOR monitor = ::MonitorFromRect(&bounds, MONITOR_DEFAULTTONEAREST);
			if (::GetMonitorInfoW(monitor, &info) == 0) return bounds;

			::OffsetRect(&bounds, info.rcWork.left - info.rcMonitor.left,
				info.rcWork.top - info.rcMonitor.top);
			return bounds;
		}

		static bool opensMaximized(const WINDOWPLACEMENT& placement) {
			if (placement.showCmd == SW_SHOWMAXIMIZED) return true;

			return placement.showCmd == SW_SHOWMINIMIZED
				&& (placement.flags & WPF_RESTORETOMAXIMIZED) != 0;
		}

		static void moveTo(HWND window, const RECT& bounds) {
			::SetWindowPos(window, nullptr, bounds.left, bounds.top, bounds.right - bounds.left,
				bounds.bottom - bounds.top, SWP_NOZORDER | SWP_NOACTIVATE);
		}

	} /* namespace window_place_detail */

	void TerminalWindow::toggleFullScreen() {
		if (drop_down_) return;

		if (full_screen_) leaveFullScreen();
		else enterFullScreen();

		onResize();
	}

	// The taskbar stays in front of a window that is still maximised, so
	// that state is dropped here and comes back with the placement.
	void TerminalWindow::enterFullScreen() {
		windowed_.length = sizeof(windowed_);
		if (::GetWindowPlacement(window_, &windowed_) == 0) return;

		windowed_style_ = ::GetWindowLongPtrW(window_, GWL_STYLE);
		full_screen_    = true;
		::SetWindowLongPtrW(window_, GWL_STYLE, fullScreenStyle(windowed_style_));
		coverMonitor();
	}

	void TerminalWindow::leaveFullScreen() {
		full_screen_ = false;
		::SetWindowLongPtrW(window_, GWL_STYLE,
			windowed_style_ & ~static_cast<LONG_PTR>(WS_MAXIMIZE));
		::SetWindowPlacement(window_, &windowed_);
		::SetWindowPos(window_, nullptr, 0, 0, 0, 0,
			SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
	}

	void TerminalWindow::coverMonitor() {
		MONITORINFO info{};
		info.cbSize = sizeof(info);
		const HMONITOR monitor = ::MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST);
		if (::GetMonitorInfoW(monitor, &info) == 0) return;

		const RECT& all = info.rcMonitor;
		::SetWindowPos(window_, HWND_TOP, all.left, all.top, all.right - all.left,
			all.bottom - all.top, SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
	}

	bool TerminalWindow::fullScreenKeyTaken(const KeyPress& press) {
		KeyPress binding;
		if (!parseKeyBinding(config_.keyboard.full_screen, binding)) return false;
		if (!sameKey(press, binding)) return false;

		if (!press.repeat) toggleFullScreen();
		return true;
	}

	bool TerminalWindow::loadPlace(WindowPlace& out_place) const {
		if (!config_.window.remember) return false;

		const std::wstring path = placeFilePath(config_path_);
		std::ifstream file(path, std::ios::binary);
		if (path.empty() || !file) return false;

		std::ostringstream text;
		text << file.rdbuf();
		return parsePlace(text.str(), out_place);
	}

	void TerminalWindow::savePlace() const {
		const std::wstring path = placeFilePath(config_path_);
		if (!config_.window.remember || path.empty()) return;

		WINDOWPLACEMENT placement = windowed_;
		placement.length = sizeof(placement);
		if (!full_screen_ && ::GetWindowPlacement(window_, &placement) == 0) return;

		WindowPlace place;
		place.bounds    = window_place_detail::screenBounds(placement);
		place.dpi       = static_cast<int>(dpi_);
		place.columns   = config_.window.columns;
		place.rows      = config_.window.rows;
		place.maximized = window_place_detail::opensMaximized(placement);

		std::ofstream file(path, std::ios::binary | std::ios::trunc);
		file << placeText(place);
	}

	// Moved first and sized after: the DPI the size has to be scaled to is
	// only known once the window is on the monitor it will stay on.
	void TerminalWindow::restorePlace() {
		WindowPlace saved;
		if (!loadPlace(saved)) return;

		const std::vector<RECT> areas = window_place_detail::workAreas();
		const RECT corner = reachableBounds(saved.bounds, areas);
		::SetWindowPos(window_, nullptr, corner.left, corner.top, 0, 0,
			SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);

		RECT bounds{};
		::GetWindowRect(window_, &bounds);

		const int dpi = static_cast<int>(::GetDpiForWindow(window_));
		const bool same_grid = saved.columns == config_.window.columns
			&& saved.rows == config_.window.rows;
		if (same_grid) bounds = rescaled(corner, saved.dpi, dpi);

		const int step = ::MulDiv(window_place_detail::kStepDips, dpi, USER_DEFAULT_SCREEN_DPI);
		const std::vector<RECT> taken = window_place_detail::otherWindows(window_);
		window_place_detail::moveTo(window_,
			reachableBounds(steppedAside(bounds, taken, step), areas));
		open_maximized_ = saved.maximized;
	}

	void TerminalWindow::rememberWindow() const {
		if (drop_down_) return;

		saveLayout();
		savePlace();
	}

	// Saved at the question already: the shells are told to go at the same
	// time, and a tab whose shell has gone is no longer there to save.
	void TerminalWindow::noteSessionEnd(bool ending) {
		if (ending && !session_ending_) rememberWindow();

		session_ending_ = ending;
	}

} /* namespace wbshterm */
