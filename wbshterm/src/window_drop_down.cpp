/**
 * @file window_drop_down.cpp
 * @brief The window as a drop-down: coming and going, and handing the focus back.
 */

#include "window.h"

#include <dwmapi.h>

namespace wbshterm {

	namespace window_drop_detail {

		static const unsigned long long kBlindMs = 140;

		static bool animationsAllowed() {
			BOOL allowed = TRUE;
			::SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &allowed, 0);
			return allowed != FALSE;
		}

		// Uncovered like a blind, where it will stay. Slid down from above
		// the screen it would for a moment be on a monitor there, which may
		// have another scale, and Windows would resize it on the way.
		static void uncover(HWND window, int width, int part) {
			::SetWindowRgn(window, ::CreateRectRgn(0, 0, width, part), TRUE);
			::UpdateWindow(window);
		}

	} /* namespace window_drop_detail */

	HWND TerminalWindow::createDropDownWindow() {
		const RECT work_area = dropDownWorkArea(config_.dropdown.monitor);
		const RECT bounds = dropDownBounds(work_area, config_.dropdown.height);
		return ::CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, kDropDownWindowClass, L"wbsh",
			WS_POPUP | WS_CLIPCHILDREN, bounds.left, bounds.top, bounds.right - bounds.left,
			bounds.bottom - bounds.top, nullptr, nullptr, ::GetModuleHandleW(nullptr), this);
	}

	// Set twice: arriving on a monitor with another scale resizes the
	// window as Windows sees fit.
	void TerminalWindow::placeDropDown(const RECT& work_area) {
		const RECT bounds = dropDownBounds(work_area, config_.dropdown.height);
		for (int pass = 0; pass < 2; ++pass) {
			::SetWindowPos(window_, HWND_TOPMOST, bounds.left, bounds.top,
				bounds.right - bounds.left, bounds.bottom - bounds.top, SWP_NOACTIVATE);
		}
	}

	void TerminalWindow::toggleDropDown() {
		const bool visible = ::IsWindowVisible(window_) != 0;
		switch (dropDownStepFor(visible, ::GetForegroundWindow() == window_)) {
		case DropDownStep::Show:  showDropDown(); return;
		case DropDownStep::Focus: ::SetForegroundWindow(window_); return;
		case DropDownStep::Hide:
		default:                  hideDropDown(true); return;
		}
	}

	void TerminalWindow::showDropDown() {
		focus_before_drop_ = ::GetForegroundWindow();

		placeDropDown(dropDownWorkArea(config_.dropdown.monitor));
		commitGridSizes();
		if (window_drop_detail::animationsAllowed()) window_drop_detail::uncover(window_, 0, 0);

		::ShowWindow(window_, SW_SHOW);
		::SetForegroundWindow(window_);
		moveBlind(true);
		::SetWindowRgn(window_, nullptr, TRUE);
	}

	void TerminalWindow::hideDropDown(bool hand_back_focus) {
		if (::IsWindowVisible(window_) == 0) return;

		moveBlind(false);
		::ShowWindow(window_, SW_HIDE);

		const bool wanted = hand_back_focus && focus_before_drop_ != window_
			&& ::IsWindow(focus_before_drop_) != 0;
		if (wanted) ::SetForegroundWindow(focus_before_drop_);
	}

	// Short enough to do in one go: a timer ticks too coarsely for it, and
	// nothing the shell sends meanwhile is lost.
	void TerminalWindow::moveBlind(bool down) {
		if (!window_drop_detail::animationsAllowed()) return;

		RECT bounds{};
		::GetWindowRect(window_, &bounds);
		const int width  = bounds.right - bounds.left;
		const int height = bounds.bottom - bounds.top;

		const unsigned long long begun = ::GetTickCount64();
		unsigned long long elapsed = 0;
		while (elapsed < window_drop_detail::kBlindMs) {
			const int part = uncoveredPart(height, elapsed, window_drop_detail::kBlindMs);
			window_drop_detail::uncover(window_, width, down ? part : height - part);
			if (FAILED(::DwmFlush())) return;

			elapsed = ::GetTickCount64() - begun;
		}
	}

	// A question or a menu of its own takes the focus too, and is no reason
	// to go; neither is a focus that has come back meanwhile.
	void TerminalWindow::dropDownLostFocus() {
		if (!drop_down_ || !config_.dropdown.hide_on_focus_loss) return;

		::PostMessageW(window_, kMessageDropDown,
			static_cast<WPARAM>(DropDownOrder::HideUnfocused), 0);
	}

	void TerminalWindow::hideIfUnfocused() {
		DWORD process = 0;
		const HWND front = ::GetForegroundWindow();
		if (front != nullptr) ::GetWindowThreadProcessId(front, &process);
		if (process == ::GetCurrentProcessId()) return;

		hideDropDown(false);
	}

	void TerminalWindow::obeyDropDownOrder(WPARAM order) {
		if (!drop_down_) return;

		if (order == static_cast<WPARAM>(DropDownOrder::HideUnfocused)) hideIfUnfocused();
		else toggleDropDown();
	}

	bool TerminalWindow::hotkeyMessageTaken(UINT message, WPARAM wparam) {
		if (message != kMessageDropDown && message != WM_HOTKEY) return false;

		if (message == kMessageDropDown) obeyDropDownOrder(wparam);
		else if (wparam == static_cast<WPARAM>(kHotkeyDropDown)) toggleDropDown();
		else openAnotherWindow();
		return true;
	}

	void TerminalWindow::followDisplayChange() {
		if (full_screen_) coverMonitor();
		if (!drop_down_ || ::IsWindowVisible(window_) == 0) return;

		placeDropDown(workAreaAround(window_));
	}

} /* namespace wbshterm */
