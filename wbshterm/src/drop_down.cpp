/**
 * @file drop_down.cpp
 * @brief Where the drop-down goes, how far down it is, and finding a running one.
 */

#include "drop_down.h"

#include <algorithm>

namespace wbshterm {

	namespace drop_down_detail {

		static const wchar_t kMutexName[]  = L"Local\\wbshtermDropDown";
		static const int     kLeastPercent = 10;

		static HMONITOR monitorFor(DropDownMonitor monitor) {
			const POINT origin = { 0, 0 };
			if (monitor == DropDownMonitor::Primary) {
				return ::MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
			}

			const HWND front = ::GetForegroundWindow();
			if (monitor == DropDownMonitor::Focus && front != nullptr) {
				return ::MonitorFromWindow(front, MONITOR_DEFAULTTOPRIMARY);
			}

			POINT pointer = origin;
			::GetCursorPos(&pointer);
			return ::MonitorFromPoint(pointer, MONITOR_DEFAULTTONEAREST);
		}

		static RECT workAreaOf(HMONITOR monitor) {
			MONITORINFO info{};
			info.cbSize = sizeof(info);
			::GetMonitorInfoW(monitor, &info);
			return info.rcWork;
		}

	} /* namespace drop_down_detail */

	DropDownStep dropDownStepFor(bool visible, bool in_front) {
		if (!visible) return DropDownStep::Show;

		return in_front ? DropDownStep::Hide : DropDownStep::Focus;
	}

	RECT dropDownBounds(const RECT& work_area, int height_percent) {
		const int percent = std::min(
			std::max(height_percent, drop_down_detail::kLeastPercent), 100);

		RECT bounds = work_area;
		bounds.bottom = bounds.top + ::MulDiv(work_area.bottom - work_area.top, percent, 100);
		return bounds;
	}

	RECT dropDownWorkArea(DropDownMonitor monitor) {
		return drop_down_detail::workAreaOf(drop_down_detail::monitorFor(monitor));
	}

	RECT workAreaAround(HWND window) {
		return drop_down_detail::workAreaOf(
			::MonitorFromWindow(window, MONITOR_DEFAULTTOPRIMARY));
	}

	int uncoveredPart(int height, unsigned long long elapsed_ms, unsigned long long duration_ms) {
		if (elapsed_ms >= duration_ms) return height;

		const double left = 1.0 - static_cast<double>(elapsed_ms)
			/ static_cast<double>(duration_ms);
		return static_cast<int>(static_cast<double>(height) * (1.0 - left * left * left));
	}

	bool toggleRunningDropDown() {
		const HWND window = ::FindWindowW(kDropDownWindowClass, nullptr);
		if (window == nullptr) return false;

		DWORD process = 0;
		::GetWindowThreadProcessId(window, &process);
		::AllowSetForegroundWindow(process);
		return ::PostMessageW(window, kMessageDropDown,
			static_cast<WPARAM>(DropDownOrder::Toggle), 0) != 0;
	}

	DropDownClaim::DropDownClaim() {
		mutex_ = ::CreateMutexW(nullptr, FALSE, drop_down_detail::kMutexName);
		if (mutex_ == nullptr || ::GetLastError() != ERROR_ALREADY_EXISTS) return;

		::CloseHandle(mutex_);
		mutex_ = nullptr;
	}

	DropDownClaim::~DropDownClaim() {
		if (mutex_ != nullptr) ::CloseHandle(mutex_);
	}

} /* namespace wbshterm */
