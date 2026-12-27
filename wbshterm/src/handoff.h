#pragma once

/**
 * @file handoff.h
 * @brief Having a window that is already open open a tab.
 */

#include "profile.h"

#include <windows.h>

namespace wbshterm {

	inline constexpr wchar_t   kTerminalWindowClass[] = L"wbshtermWindow";
	inline constexpr ULONG_PTR kHandoffMark = 0x57425348;

	/**
	 * @brief Asks the open windows, the last used first, until one takes @p request.
	 *
	 * False when none did and the caller has to open a window itself. An
	 * elevated process never asks: the tab would quietly not be elevated.
	 */
	bool openInRunningWindow(const OpenRequest& request);

	/** Reads the request out of a WM_COPYDATA; false when it carries none. */
	bool requestFromCopyData(LPARAM lparam, OpenRequest& out_request);

} /* namespace wbshterm */
