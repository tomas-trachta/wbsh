/**
 * @file window_profiles.cpp
 * @brief Tabs with a shell, folder and theme of their own, opened here or by request.
 */

#include "window.h"

#include "handoff.h"
#include "utf8.h"

#include <shellapi.h>

#include <string>
#include <utility>
#include <vector>

namespace wbshterm {

	namespace window_profile_detail {

		static bool samePath(const std::wstring& left, const std::wstring& right) {
			return ::CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_EQUAL;
		}

		static std::vector<std::wstring> ownArguments() {
			int count = 0;
			wchar_t** arguments = ::CommandLineToArgvW(::GetCommandLineW(), &count);
			if (arguments == nullptr) return std::vector<std::wstring>();

			const std::vector<std::wstring> own(arguments, arguments + count);
			::LocalFree(arguments);
			return own;
		}

	} /* namespace window_profile_detail */

	bool TerminalWindow::profileKnown(const std::string& name) const {
		return name.empty() || findProfile(config_.profiles, name) != nullptr;
	}

	const Profile* TerminalWindow::profileOf(const Tab& tab) const {
		return tab.look.profile.empty() ? nullptr : findProfile(config_.profiles, tab.look.profile);
	}

	// A profile without a command is the window's own shell, dressed
	// differently. A split runs what its tab runs.
	std::wstring TerminalWindow::tabCommandLine() const {
		const Profile* profile = tabs_.empty() ? nullptr : profileOf(tabs_.active());
		return profile == nullptr || profile->command.empty()
			? command_line_
			: expandedCommand(profile->command);
	}

	std::wstring TerminalWindow::startDirectory(const TabStart& start) const {
		if (!start.directory.empty()) return start.directory;

		const Profile* profile = start.profile.empty()
			? nullptr
			: findProfile(config_.profiles, start.profile);
		return profile == nullptr ? std::wstring() : expandedDirectory(profile->directory);
	}

	void TerminalWindow::dressTab(Tab& tab, const std::string& name) const {
		tab.look.profile = name;

		const Profile* profile = profileOf(tab);
		if (profile != nullptr) tab.look.name = profile->title;
		readTabTheme(tab);
	}

	void TerminalWindow::readTabTheme(Tab& tab) const {
		const Profile* profile = profileOf(tab);
		tab.themed = profile != nullptr && !profile->theme.empty()
			&& findTheme(themesDirectory(config_path_), profile->theme, tab.palette);
	}

	void TerminalWindow::readEveryTabTheme() {
		for (std::size_t index = 0; index < tabs_.count(); ++index) readTabTheme(tabs_.at(index));
	}

	const Palette& TerminalWindow::basePalette() const {
		const bool themed = !tabs_.empty() && tabs_.active().themed;
		return themed ? tabs_.active().palette : config_.palette;
	}

	void TerminalWindow::applyLook() {
		Config shown = config_;
		shown.palette = basePalette();
		renderer_.applyConfig(shown);
		aimPalettes();
	}

	// A script that is painting colours starts over from the new ones by
	// itself, on its next frame.
	void TerminalWindow::followTabTheme() {
		if (palette_scripted_ || samePalette(renderer_.palette(), basePalette())) {
			aimPalettes();
			return;
		}

		applyLook();
	}

	// Programs that ask for the colours get the ones their own tab has,
	// shown or not.
	void TerminalWindow::aimPalettes() {
		for (std::size_t index = 0; index < tabs_.count(); ++index) {
			const Tab& tab = tabs_.at(index);
			const Palette* palette = tab.themed ? &tab.palette : &config_.palette;
			if (index == tabs_.activeIndex()) palette = &renderer_.palette();

			for (PaneNode* leaf : tab.panes.leaves()) leaf->pane()->screen().setPalette(palette);
		}
	}

	bool TerminalWindow::openProfile(const std::string& name) {
		if (!config_.tabs.enabled || findProfile(config_.profiles, name) == nullptr) return false;

		TabStart start;
		start.profile = name;
		return openTabOrSay(start);
	}

	bool TerminalWindow::openTabOrSay(const TabStart& start) {
		std::string error;
		const bool opened = openTab(start, tabs_.count(), error);
		showActiveTab();
		if (opened) return true;

		const std::wstring message = L"The tab could not be opened.\n\n" + widenUtf8(error);
		::MessageBoxW(window_, message.c_str(), L"wbshterm", MB_ICONERROR | MB_OK);
		return false;
	}

	bool TerminalWindow::handoffMessageTaken(UINT message, LPARAM lparam, LRESULT& out_answer) {
		if (message != WM_COPYDATA && message != kMessageOpenTab) return false;

		out_answer = 0;
		if (message == WM_COPYDATA) out_answer = acceptHandoff(lparam) ? TRUE : FALSE;
		else openHandedTabs();
		return true;
	}

	// The process that asked waits for the answer, so the tab is opened
	// only after it has one.
	bool TerminalWindow::acceptHandoff(LPARAM lparam) {
		OpenRequest request;
		if (!requestFromCopyData(lparam, request)) return false;
		if (!config_.tabs.enabled || session_ending_ || tabs_.empty()) return false;
		if (!window_profile_detail::samePath(request.config_path, config_path_)) return false;
		if (!profileKnown(request.tab.profile)) return false;

		handed_tabs_.push_back(request.tab);
		return ::PostMessageW(window_, kMessageOpenTab, 0, 0) != FALSE;
	}

	void TerminalWindow::openHandedTabs() {
		const std::vector<TabStart> starts = std::exchange(handed_tabs_, std::vector<TabStart>());
		if (starts.empty()) return;

		if (::IsIconic(window_) != 0) ::ShowWindow(window_, SW_RESTORE);
		::SetForegroundWindow(window_);
		for (const TabStart& start : starts) openTabOrSay(start);
	}

	// What this window was told to open is not what the next one is for.
	void TerminalWindow::openAnotherWindow() const {
		wchar_t path[MAX_PATH] = {};
		if (::GetModuleFileNameW(nullptr, path, MAX_PATH) == 0) return;

		std::wstring command_line = commandLineForNewWindow(
			window_profile_detail::ownArguments());
		STARTUPINFOW startup{};
		startup.cb = sizeof(startup);
		PROCESS_INFORMATION process{};
		if (::CreateProcessW(path, command_line.data(), nullptr, nullptr, FALSE, 0, nullptr,
				nullptr, &startup, &process) == 0) {
			return;
		}

		::CloseHandle(process.hThread);
		::CloseHandle(process.hProcess);
	}

} /* namespace wbshterm */
