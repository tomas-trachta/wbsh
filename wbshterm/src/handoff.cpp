/**
 * @file handoff.cpp
 * @brief Finding a running window and sending it an open request.
 */

#include "handoff.h"

#include <dwmapi.h>

#include <iterator>
#include <string>
#include <vector>

#pragma comment(lib, "dwmapi.lib")

namespace wbshterm {

	namespace handoff_detail {

		static const UINT  kAnswerWaitMs    = 2000;
		static const DWORD kLongestRequest  = 256 * 1024;

		static bool isElevated() {
			HANDLE token = nullptr;
			if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token)) return false;

			TOKEN_ELEVATION elevation{};
			DWORD size = 0;
			const BOOL read = ::GetTokenInformation(token, TokenElevation, &elevation,
				sizeof(elevation), &size);
			::CloseHandle(token);
			return read != FALSE && elevation.TokenIsElevated != 0;
		}

		// A window on another virtual desktop is cloaked; a tab there would
		// open out of sight.
		static bool isCloaked(HWND window) {
			DWORD cloaked = 0;
			const HRESULT read = ::DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked,
				sizeof(cloaked));
			return SUCCEEDED(read) && cloaked != 0;
		}

		static BOOL CALLBACK collectWindow(HWND window, LPARAM lparam) {
			wchar_t name[64] = {};
			::GetClassNameW(window, name, static_cast<int>(std::size(name)));
			if (std::wstring(name) != kTerminalWindowClass) return TRUE;

			const bool usable = ::IsWindowVisible(window) != 0 && ::IsWindowEnabled(window) != 0
				&& !isCloaked(window);
			if (usable) reinterpret_cast<std::vector<HWND>*>(lparam)->push_back(window);
			return TRUE;
		}

		static bool sendTo(HWND window, std::string text) {
			DWORD process = 0;
			::GetWindowThreadProcessId(window, &process);
			::AllowSetForegroundWindow(process);

			COPYDATASTRUCT data{};
			data.dwData = kHandoffMark;
			data.cbData = static_cast<DWORD>(text.size());
			data.lpData = text.data();

			DWORD_PTR answer = 0;
			const LRESULT sent = ::SendMessageTimeoutW(window, WM_COPYDATA, 0,
				reinterpret_cast<LPARAM>(&data), SMTO_ABORTIFHUNG, kAnswerWaitMs, &answer);
			return sent != 0 && answer == TRUE;
		}

	} /* namespace handoff_detail */

	// EnumWindows goes from the top of the desktop down, which is from the
	// window used last to the one used longest ago.
	bool openInRunningWindow(const OpenRequest& request) {
		if (handoff_detail::isElevated()) return false;

		std::vector<HWND> windows;
		::EnumWindows(&handoff_detail::collectWindow, reinterpret_cast<LPARAM>(&windows));

		const std::string text = openRequestText(request);
		for (const HWND window : windows) {
			if (handoff_detail::sendTo(window, text)) return true;
		}

		return false;
	}

	bool requestFromCopyData(LPARAM lparam, OpenRequest& out_request) {
		const auto* data = reinterpret_cast<const COPYDATASTRUCT*>(lparam);
		if (data == nullptr || data->lpData == nullptr) return false;
		if (data->dwData != kHandoffMark) return false;
		if (data->cbData > handoff_detail::kLongestRequest) return false;

		const std::string text(static_cast<const char*>(data->lpData), data->cbData);
		return parseOpenRequest(text, out_request);
	}

} /* namespace wbshterm */
