#pragma once

/**
 * @file placement.h
 * @brief Where a window goes: written down when one closes, and moved to
 *        where it can be reached when the next one opens.
 */

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif /* WIN32_LEAN_AND_MEAN */
#include <windows.h>

#include <string>
#include <vector>

namespace wbshterm {

	/**
	 * @brief A closed window's place, in screen pixels at @p dpi.
	 *
	 * @p bounds is the size it had when neither maximised nor full screen.
	 * @p columns and @p rows are what the config asked for at the time, so
	 * that a change to them is not overruled by what was remembered.
	 */
	struct WindowPlace {
		RECT bounds{};
		int  dpi       = USER_DEFAULT_SCREEN_DPI;
		int  columns   = 0;
		int  rows      = 0;
		bool maximized = false;
	};

	std::string placeText(const WindowPlace& place);

	/** False for a file this version did not write, or a window of no size. */
	bool parsePlace(const std::string& text, WindowPlace& out_place);

	/** window.txt beside the config file. */
	std::wstring placeFilePath(const std::wstring& config_path);

	/**
	 * @brief @p bounds as they are when the top edge can be grabbed in one of
	 *        @p work_areas, else moved into the nearest one and cut to fit.
	 */
	RECT reachableBounds(const RECT& bounds, const std::vector<RECT>& work_areas);

	/** @p bounds moved by @p step until no window in @p taken has the same corner. */
	RECT steppedAside(const RECT& bounds, const std::vector<RECT>& taken, int step);

	/** The same corner, with the size scaled from one DPI to another. */
	RECT rescaled(const RECT& bounds, int from_dpi, int to_dpi);

	/** @p style without a frame, and without the maximised state it may carry. */
	LONG_PTR fullScreenStyle(LONG_PTR style);

} /* namespace wbshterm */
