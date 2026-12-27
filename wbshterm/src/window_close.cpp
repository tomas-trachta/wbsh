/**
 * @file window_close.cpp
 * @brief Closing panes, tabs and the window, and asking first when that
 *        would end a running command.
 */

#include "window.h"

#include <string>
#include <vector>

namespace wbshterm {

	namespace close_detail {

		static bool agreesTo(HWND owner, const std::wstring& question) {
			const UINT style = MB_OKCANCEL | MB_ICONWARNING | MB_DEFBUTTON2;
			return ::MessageBoxW(owner, question.c_str(), L"wbshterm", style) == IDOK;
		}

	} /* namespace close_detail */

	void TerminalWindow::closeFocused() {
		CloseRequest request;
		request.scope = CloseScope::Pane;
		request.pane  = &focused();
		requestClose(request);
	}

	void TerminalWindow::closeTabs(CloseScope scope, std::size_t index) {
		if (index >= tabs_.count()) return;

		CloseRequest request;
		request.scope = scope;
		request.tab   = &tabs_.at(index);
		requestClose(request);
	}

	// Empty when nothing would be lost, and when there is no one to ask:
	// Windows is shutting down, or the setting says not to.
	std::vector<std::string> TerminalWindow::commandsLostTo(const CloseRequest& request) const {
		std::vector<std::string> commands;
		if (!config_.tabs.confirm_close || session_ending_) return commands;

		for (const Pane* pane : panesClosedBy(request, tabs_)) {
			if (pane->busy()) commands.push_back(pane->screen().runningCommand());
		}

		return commands;
	}

	bool TerminalWindow::closeMessageTaken(UINT message, WPARAM wparam) {
		switch (message) {
		case WM_CLOSE:         requestClose(CloseRequest()); return true;
		case kMessageAskClose: askToClose(); return true;
		case WM_ENDSESSION:    noteSessionEnd(wparam != FALSE); return true;
		default:               break;
		}

		if (message == WM_QUERYENDSESSION) noteSessionEnd(true);
		return false;
	}

	// The question waits for the message loop. Asked for by a key, its
	// character is still queued and has to be swallowed first; asked for by
	// a script, its binding is still running in the Lua state that a config
	// reload would close under the dialog's own message loop.
	void TerminalWindow::requestClose(const CloseRequest& request) {
		if (commandsLostTo(request).empty()) {
			carryOutClose(request);
			return;
		}

		if (close_asked_) return;

		close_asked_   = true;
		close_request_ = request;
		::PostMessageW(window_, kMessageAskClose, 0, 0);
	}

	// Output goes on arriving while the question is up, so the command, its
	// tab or the whole window may be gone by the time it is answered.
	void TerminalWindow::askToClose() {
		const CloseRequest request = resolveClose(close_request_, tabs_);
		const std::vector<std::string> commands = commandsLostTo(request);

		if (!commands.empty() && ::IsIconic(window_) != 0) ::ShowWindow(window_, SW_RESTORE);
		const bool agreed = commands.empty()
			|| close_detail::agreesTo(window_, closeQuestion(request.scope, commands));

		close_asked_ = false;
		if (agreed && ::IsWindow(window_) != 0) carryOutClose(request);
	}

	// The last tab is not taken out: the window closes around it, so the
	// session file can still name it.
	void TerminalWindow::carryOutClose(const CloseRequest& request) {
		const CloseRequest resolved = resolveClose(request, tabs_);
		if (resolved.scope == CloseScope::Window) {
			::DestroyWindow(window_);
			return;
		}

		if (resolved.scope == CloseScope::Pane) {
			discardPane(resolved.pane);
			return;
		}

		discardTabs(resolved);
		showActiveTab();
	}

	void TerminalWindow::discardPane(const Pane* pane) {
		const std::size_t index = tabHolding(pane, tabs_);
		if (index == tabs_.count()) return;

		PaneTree& tree = tabs_.at(index).panes;
		for (PaneNode* leaf : tree.leaves()) {
			if (leaf->pane() != pane) continue;

			const Screen* closing = &pane->screen();
			if (tree.close(leaf)) renderer_.forgetGrid(closing);
			break;
		}

		showActiveTab();
	}

	void TerminalWindow::discardTabs(const CloseRequest& request) {
		for (std::size_t index = tabs_.count(); index-- > 0;) {
			const std::size_t asked = tabs_.indexOf(request.tab);
			if (asked == tabs_.count()) return;

			if (closesTab(request.scope, index, asked)) discardTab(index);
		}
	}

	// The retained grids go first, while their screens still exist; the
	// shells stop as the tab is destroyed. A drag in progress ends, since
	// the place it started from may no longer hold the same tab.
	void TerminalWindow::discardTab(std::size_t index) {
		if (index >= tabs_.count()) return;
		if (index == tabs_.activeIndex()) leaveShownTab();

		endTabDrag();

		for (PaneNode* leaf : tabs_.at(index).panes.leaves()) {
			renderer_.forgetGrid(&leaf->pane()->screen());
		}

		tabs_.remove(index);
	}

} /* namespace wbshterm */
