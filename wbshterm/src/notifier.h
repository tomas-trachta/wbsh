#pragma once

/**
 * @file notifier.h
 * @brief The parts of Windows that show attention: notifications and the taskbar button.
 */

#include "attention.h"

#include <windows.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <string>

namespace wbshterm {

	/** Lets one notice through at a time, so a flood of them cannot bury the user. */
	class NoticeLimit {
	public:
		bool allows(unsigned long long now_ms);

	private:
		unsigned long long last_ms_ = 0;
		bool               used_    = false;
	};

	/** @p text cut to fit @p capacity units with its end, never inside a surrogate pair. */
	std::wstring cutToFit(const std::wstring& text, std::size_t capacity);

	/**
	 * @brief Windows notifications, through an icon in the notification area.
	 *
	 * A program without a shortcut of its own in the Start menu cannot raise
	 * a toast, but the balloon of a notification icon is shown as one. The
	 * icon is there only as long as its notice.
	 */
	class Notifier {
	public:
		~Notifier() { hide(); }

		/** The icon's messages come to @p window as @p message. */
		void show(HWND window, UINT message, const Notice& notice);
		void hide();

		/** Takes the icon's message; true when the user clicked the notice. */
		bool clicked(LPARAM lparam);

	private:
		NoticeLimit limit_;
		HWND        window_ = nullptr;   ///< null while there is no icon
	};

	class TaskbarButton {
	public:
		void showProgress(HWND window, const Progress& progress);
		static void flash(HWND window);

	private:
		bool connect();

		Microsoft::WRL::ComPtr<ITaskbarList3> taskbar_;
		Progress shown_;
	};

} /* namespace wbshterm */
