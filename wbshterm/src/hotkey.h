#pragma once

/**
 * @file hotkey.h
 * @brief One system-wide key, asked for until it is free.
 */

#include <windows.h>

#include <string>

namespace wbshterm {

	/**
	 * @brief Holds the key a setting names, for the window it is given to.
	 *
	 * Another program, or another wbshterm, may have the key first; every
	 * follow() asks again, so calling it on a timer takes the key over
	 * once it is let go.
	 */
	class Hotkey {
	public:
		explicit Hotkey(int id) : id_(id) {}

		/** WM_HOTKEY with the id goes to @p window. An empty binding holds nothing. */
		void follow(HWND window, const std::string& binding);
		void release();

	private:
		int         id_;
		HWND        window_ = nullptr;   ///< null while the key is not held
		std::string binding_;
	};

} /* namespace wbshterm */
