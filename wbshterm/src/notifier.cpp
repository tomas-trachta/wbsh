/**
 * @file notifier.cpp
 * @brief Notifications, the flashing taskbar button and its progress bar.
 */

#include "notifier.h"

#include "utf8.h"

#include <shellapi.h>

#include <cwchar>
#include <iterator>

namespace wbshterm {

	namespace notifier_detail {

		static const unsigned long long kBetweenNoticesMs = 2000;
		static const UINT kIconId = 1;

		static NOTIFYICONDATAW iconData(HWND window) {
			NOTIFYICONDATAW data{};
			data.cbSize = sizeof(data);
			data.hWnd   = window;
			data.uID    = kIconId;
			return data;
		}

		static void fillNotice(NOTIFYICONDATAW& data, const Notice& notice) {
			const std::string& body = notice.body.empty() ? notice.title : notice.body;
			const std::string title = notice.body.empty() ? std::string() : notice.title;

			data.uFlags |= NIF_INFO;
			data.dwInfoFlags = NIIF_NONE | NIIF_RESPECT_QUIET_TIME;
			wcscpy_s(data.szInfo,
				cutToFit(widenUtf8(body), std::size(data.szInfo)).c_str());
			wcscpy_s(data.szInfoTitle,
				cutToFit(widenUtf8(title), std::size(data.szInfoTitle)).c_str());
		}

		static bool addIcon(HWND window, UINT message) {
			NOTIFYICONDATAW data = iconData(window);
			data.uFlags           = NIF_MESSAGE | NIF_ICON | NIF_TIP;
			data.uCallbackMessage = message;
			data.hIcon = ::LoadIconW(::GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1));
			wcscpy_s(data.szTip, L"wbshterm");
			if (::Shell_NotifyIconW(NIM_ADD, &data) == FALSE) return false;

			data.uVersion = NOTIFYICON_VERSION_4;
			::Shell_NotifyIconW(NIM_SETVERSION, &data);
			return true;
		}

		static TBPFLAG flagFor(ProgressState state) {
			switch (state) {
			case ProgressState::Normal: return TBPF_NORMAL;
			case ProgressState::Error:  return TBPF_ERROR;
			case ProgressState::Busy:   return TBPF_INDETERMINATE;
			case ProgressState::Paused: return TBPF_PAUSED;
			case ProgressState::None:
			default:                    return TBPF_NOPROGRESS;
			}
		}

		// An error or a pause before any percentage would be an empty bar,
		// which nobody sees.
		static ULONGLONG barLength(const Progress& progress) {
			const bool stopped = progress.state == ProgressState::Error
				|| progress.state == ProgressState::Paused;
			return stopped && progress.percent == 0
				? 100
				: static_cast<ULONGLONG>(progress.percent);
		}

	} /* namespace notifier_detail */

	bool NoticeLimit::allows(unsigned long long now_ms) {
		if (used_ && now_ms - last_ms_ < notifier_detail::kBetweenNoticesMs) return false;

		used_    = true;
		last_ms_ = now_ms;
		return true;
	}

	std::wstring cutToFit(const std::wstring& text, std::size_t capacity) {
		if (text.size() < capacity) return text;

		std::size_t length = capacity - 2;
		const bool splits = text[length - 1] >= 0xD800 && text[length - 1] <= 0xDBFF;
		if (splits) --length;
		return text.substr(0, length) + L"\u2026";
	}

	void Notifier::show(HWND window, UINT message, const Notice& notice) {
		if (!limit_.allows(::GetTickCount64())) return;
		if (window_ == nullptr && !notifier_detail::addIcon(window, message)) return;

		window_ = window;
		NOTIFYICONDATAW data = notifier_detail::iconData(window);
		notifier_detail::fillNotice(data, notice);
		::Shell_NotifyIconW(NIM_MODIFY, &data);
	}

	void Notifier::hide() {
		if (window_ == nullptr) return;

		NOTIFYICONDATAW data = notifier_detail::iconData(window_);
		::Shell_NotifyIconW(NIM_DELETE, &data);
		window_ = nullptr;
	}

	bool Notifier::clicked(LPARAM lparam) {
		switch (LOWORD(lparam)) {
		case NIN_BALLOONUSERCLICK:
		case NIN_SELECT:
		case NIN_KEYSELECT:
			hide();
			return true;
		case NIN_BALLOONHIDE:
		case NIN_BALLOONTIMEOUT:
			hide();
			return false;
		default:
			return false;
		}
	}

	bool TaskbarButton::connect() {
		if (taskbar_) return true;

		const HRESULT made = ::CoCreateInstance(CLSID_TaskbarList, nullptr, CLSCTX_INPROC_SERVER,
			IID_PPV_ARGS(taskbar_.GetAddressOf()));
		if (SUCCEEDED(made) && SUCCEEDED(taskbar_->HrInit())) return true;

		taskbar_.Reset();
		return false;
	}

	// The length first: setting it turns an indeterminate bar into a
	// plain one, so the state has the last word.
	void TaskbarButton::showProgress(HWND window, const Progress& progress) {
		if (progress == shown_ || !connect()) return;

		const bool measured = progress.state != ProgressState::None
			&& progress.state != ProgressState::Busy;
		if (measured) {
			taskbar_->SetProgressValue(window, notifier_detail::barLength(progress), 100);
		}

		taskbar_->SetProgressState(window, notifier_detail::flagFor(progress.state));
		shown_ = progress;
	}

	void TaskbarButton::flash(HWND window) {
		static const UINT kFlashes = 3;

		FLASHWINFO info{};
		info.cbSize  = sizeof(info);
		info.hwnd    = window;
		info.dwFlags = FLASHW_TRAY;
		info.uCount  = kFlashes;
		::FlashWindowEx(&info);
	}

} /* namespace wbshterm */
