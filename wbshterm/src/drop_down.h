#pragma once

/**
 * @file drop_down.h
 * @brief The drop-down terminal: one window that comes down from the top.
 */

#include "config.h"

#include <windows.h>

namespace wbshterm {

	inline constexpr wchar_t kDropDownWindowClass[] = L"wbshtermDropDown";

	/** Sent to the drop-down window; wParam is a DropDownOrder. */
	inline constexpr UINT kMessageDropDown = WM_APP + 6;

	enum class DropDownOrder : WPARAM {
		Toggle,
		HideUnfocused,   ///< hide, if the focus has not come back by now
	};

	enum class DropDownStep {
		Show,
		Focus,
		Hide,
	};

	/** What the key does: a window in sight behind others is brought to the front first. */
	DropDownStep dropDownStepFor(bool visible, bool in_front);

	/** The full width of @p work_area, and @p height_percent of its height, 10 to 100. */
	RECT dropDownBounds(const RECT& work_area, int height_percent);

	/** The work area of the monitor the setting means right now. */
	RECT dropDownWorkArea(DropDownMonitor monitor);

	/** The work area of the monitor @p window is on. */
	RECT workAreaAround(HWND window);

	/** How much of @p height has come into sight, fast at first. */
	int uncoveredPart(int height, unsigned long long elapsed_ms, unsigned long long duration_ms);

	/** True when a drop-down is running, which has then been told to show or hide. */
	bool toggleRunningDropDown();

	/**
	 * @brief Claims to be the session's one drop-down for as long as it lives.
	 *
	 * Taken before the window exists, so two started at once are not two.
	 */
	class DropDownClaim {
	public:
		DropDownClaim();
		~DropDownClaim();

		DropDownClaim(const DropDownClaim&)            = delete;
		DropDownClaim& operator=(const DropDownClaim&) = delete;

		bool held() const { return mutex_ != nullptr; }

	private:
		HANDLE mutex_ = nullptr;
	};

} /* namespace wbshterm */
