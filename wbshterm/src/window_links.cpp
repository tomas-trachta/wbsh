/**
 * @file window_links.cpp
 * @brief Ctrl and the mouse on a link: the underline and the hand while it is
 *        pointed at, and what a click opens.
 */

#include "window.h"

#include "file_links.h"
#include "screen_links.h"
#include "utf8.h"

#include <shellapi.h>

#include <cstdlib>
#include <string>

namespace wbshterm {

	namespace links_window_detail {

		static bool pathExists(const std::string& path, bool& out_directory) {
			const DWORD attributes = ::GetFileAttributesW(widenUtf8(path).c_str());
			if (attributes == INVALID_FILE_ATTRIBUTES) return false;

			out_directory = (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
			return true;
		}

		static std::wstring backslashed(const std::string& path) {
			std::wstring wide = widenUtf8(path);
			for (wchar_t& letter : wide) {
				if (letter == L'/') letter = L'\\';
			}

			return wide;
		}

		static std::string homeDirectory() {
			wchar_t* profile = nullptr;
			std::size_t length = 0;
			if (_wdupenv_s(&profile, &length, L"USERPROFILE") != 0 || profile == nullptr) {
				return std::string();
			}

			std::string home = narrowUtf16(profile);
			std::free(profile);
			for (char& letter : home) {
				if (letter == '\\') letter = '/';
			}

			return home;
		}

		// The editor runs through cmd, as typing it would: `code` is a
		// batch file, and CreateProcess alone cannot start one.
		static void runEditor(const std::string& command) {
			std::wstring line = L"cmd.exe /d /c " + widenUtf8(command);
			STARTUPINFOW startup{};
			startup.cb = sizeof(startup);
			PROCESS_INFORMATION process{};
			if (!::CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE,
					CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process)) {
				return;
			}

			::CloseHandle(process.hThread);
			::CloseHandle(process.hProcess);
		}

		// A program or script is shown in Explorer rather than run: a click
		// on text a command printed must never start anything.
		static void showFile(const std::string& path, bool directory) {
			const std::wstring native = backslashed(path);
			if (directory || !linkRunsSomething(path)) {
				::ShellExecuteW(nullptr, L"open", native.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
				return;
			}

			const std::wstring select = L"/select,\"" + native + L"\"";
			::ShellExecuteW(nullptr, L"open", L"explorer.exe", select.c_str(), nullptr,
				SW_SHOWNORMAL);
		}

		static bool linkKeyHeld() {
			return modifiersFollowLinks((::GetKeyState(VK_CONTROL) & 0x8000) != 0,
				(::GetKeyState(VK_MENU) & 0x8000) != 0);
		}

		// A network drive can take seconds to answer, too long to wait for
		// while the pointer only passes over a path.
		static bool onLocalDrive(const std::string& path) {
			if (path.size() < 3 || path[1] != ':' || path[2] != '/') return false;

			const wchar_t root[] = { static_cast<wchar_t>(path[0]), L':', L'\\', L'\0' };
			const UINT type = ::GetDriveTypeW(root);
			return type == DRIVE_FIXED || type == DRIVE_REMOVABLE || type == DRIVE_RAMDISK;
		}

		static bool samePlace(const GridPoint& left, const GridPoint& right) {
			return left.row == right.row && left.column == right.column;
		}

		static bool sameLink(const HoveredLink& left, const HoveredLink& right) {
			return left.pane == right.pane && samePlace(left.first, right.first)
				&& samePlace(left.last, right.last);
		}

	} /* namespace links_window_detail */

	static std::string pathOf(const ScreenLink& link, const Screen& screen) {
		return resolveLinkPath(link.file.path, screen.workingDirectory(),
			links_window_detail::homeDirectory());
	}

	// Ctrl+click follows a link; a plain click still selects.
	bool TerminalWindow::openLinkAt(const PaneNode& leaf, const GridPoint& point) {
		if (!links_window_detail::linkKeyHeld()) return false;

		const Screen& screen = leaf.pane()->screen();
		ScreenLink link;
		if (findUrlOnScreen(screen, point, link)) {
			::ShellExecuteW(nullptr, L"open", widenUtf8(link.url).c_str(), nullptr, nullptr,
				SW_SHOWNORMAL);
			return true;
		}

		if (!findPathOnScreen(screen, point, link)) return false;

		const std::string path = pathOf(link, screen);
		const bool allowed = config_.links.network_paths || !isNetworkPath(path);
		return allowed && openPath(link.file, path);
	}

	// The file goes to the configured editor at its line when there is
	// one, else to whatever Windows opens it with.
	bool TerminalWindow::openPath(const FileLink& file, const std::string& path) const {
		bool directory = false;
		if (!links_window_detail::pathExists(path, directory)) return false;

		if (!directory && !config_.shell.editor.empty()) {
			links_window_detail::runEditor(editorCommandFor(config_.shell.editor, path, file));
		} else {
			links_window_detail::showFile(path, directory);
		}

		return true;
	}

	// Output arriving under a resting pointer asks about the same path
	// again and again, so the last answer is kept while Ctrl stays down.
	bool TerminalWindow::hoveredPathExists(const std::string& path) {
		if (path != probed_path_) {
			bool directory = false;
			probed_path_   = path;
			probed_exists_ = links_window_detail::onLocalDrive(path)
				&& links_window_detail::pathExists(path, directory);
		}

		return probed_exists_;
	}

	// Where a click would reach text: not a divider or a scrollbar, not a
	// pane whose program takes the mouse, and not in the middle of a drag.
	PaneNode* TerminalWindow::linkLeafAt(D2D1_POINT_2F point) const {
		if (::GetCapture() != nullptr) return nullptr;

		PaneNode* leaf = textLeafAt(point);
		return leaf != nullptr && !mouseReportsTo(*leaf->pane()) ? leaf : nullptr;
	}

	HoveredLink TerminalWindow::linkUnderPointer() {
		HoveredLink hovered;
		POINT where{};
		if (::GetCursorPos(&where) == 0 || ::WindowFromPoint(where) != window_) return hovered;

		::ScreenToClient(window_, &where);
		const D2D1_POINT_2F at = dipsOf(where);
		const PaneNode* leaf = linkLeafAt(at);
		if (leaf == nullptr) return hovered;

		const Screen& screen = leaf->pane()->screen();
		ScreenLink link;
		const GridPoint point = textPointAt(*leaf, at);
		const bool found = findUrlOnScreen(screen, point, link)
			|| (findPathOnScreen(screen, point, link) && hoveredPathExists(pathOf(link, screen)));
		if (!found) return hovered;

		hovered.pane  = leaf->pane();
		hovered.first = link.first;
		hovered.last  = link.last;
		return hovered;
	}

	// Windows asks for the pointer's shape only when it moves, and pressing
	// Ctrl over a link changes the shape without that.
	void TerminalWindow::refreshLinkHover() {
		const bool wanted = has_focus_ && links_window_detail::linkKeyHeld();
		if (!wanted) probed_path_.clear();

		const HoveredLink now = wanted ? linkUnderPointer() : HoveredLink();
		if (links_window_detail::sameLink(now, hovered_link_)) return;

		hovered_link_ = now;
		::InvalidateRect(window_, nullptr, FALSE);

		POINT where{};
		if (::GetCursorPos(&where) == 0 || ::WindowFromPoint(where) != window_) return;
		::SendMessageW(window_, WM_SETCURSOR, reinterpret_cast<WPARAM>(window_),
			MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
	}

} /* namespace wbshterm */
