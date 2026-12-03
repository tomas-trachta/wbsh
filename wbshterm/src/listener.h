#pragma once

/**
 * @file listener.h
 * @brief `wbshterm --listen`: the new-window key while no window is open.
 */

#include <string>

namespace wbshterm {

	struct ListenerRequest {
		std::wstring config_path;
		/** Appended to the executable's quoted path for every window opened. */
		std::wstring window_arguments;
	};

	/**
	 * @brief Holds the new-window key and opens a window each time it is pressed.
	 *
	 * Explorer takes about three seconds to answer a shortcut's own key, so
	 * the installer starts this at sign-in instead. It shows nothing,
	 * follows the config file's new_window setting, and runs until the
	 * session ends or its hidden window is sent WM_CLOSE, which is how the
	 * installer stops it. A second listener in the same session returns at
	 * once.
	 */
	int runListener(const ListenerRequest& request);

} /* namespace wbshterm */
