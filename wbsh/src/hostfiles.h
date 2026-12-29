#pragma once

/**
 * @file hostfiles.h
 * @brief What wbsh.exe and wbshterm.exe look for beside themselves: the
 *        bundled pseudoconsole and the util folders. Compiled into both.
 */

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif /* WIN32_LEAN_AND_MEAN */
#include <windows.h>

#include <string>
#include <vector>

namespace wbsh {

	struct ConsoleApi {
		HRESULT (WINAPI *create)(COORD, HANDLE, HANDLE, DWORD, HPCON*) = nullptr;
		HRESULT (WINAPI *resize)(HPCON, COORD) = nullptr;
		void    (WINAPI *close)(HPCON) = nullptr;
	};

	/** The conpty.dll beside the executable, or without one Windows' own. */
	const ConsoleApi& consoleApi();

	/** The folder of this executable, ending in a backslash. */
	std::wstring executableFolder();

	/** Every folder utils load from, in order; not all of them need exist. */
	std::vector<std::wstring> utilFolders();

} /* namespace wbsh */
