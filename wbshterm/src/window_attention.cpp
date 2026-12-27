/**
 * @file window_attention.cpp
 * @brief Telling the user about a pane they are not looking at.
 */

#include "window.h"

#include <string>
#include <vector>

namespace wbshterm {

	void TerminalWindow::reactToNews(std::size_t index, Pane& pane) {
		const PaneNews news = pane.takeNews();
		if (!news.rang && !news.has_notice && !news.command_ended) return;

		Onlooker onlooker;
		onlooker.window_focused = has_focus_;
		onlooker.tab_shown      = index == tabs_.activeIndex();
		const Reaction reaction = reactionTo(news, onlooker, config_.attention,
			tabNames()[index]);

		if (reaction.mark != TabMark::None) markTab(index, reaction.mark);
		if (reaction.flash) TaskbarButton::flash(window_);
		if (!reaction.notify) return;

		notified_tab_ = &tabs_.at(index);
		notifier_.show(window_, kMessageNotice, reaction.notice);
	}

	void TerminalWindow::markTab(std::size_t index, TabMark mark) {
		if (tabs_.at(index).mark == mark) return;

		tabs_.at(index).mark = mark;
		::InvalidateRect(window_, nullptr, FALSE);
	}

	void TerminalWindow::syncTaskbarProgress() {
		std::vector<Progress> all;
		if (config_.attention.taskbar_progress) {
			for (const PaneNode* leaf : everyLeaf()) all.push_back(leaf->pane()->progress());
		}

		taskbar_.showProgress(window_, combinedProgress(all));
	}

	void TerminalWindow::onNoticeMessage(LPARAM lparam) {
		if (!notifier_.clicked(lparam)) return;

		if (drop_down_ && ::IsWindowVisible(window_) == 0) showDropDown();
		if (::IsIconic(window_) != 0) ::ShowWindow(window_, SW_RESTORE);
		::SetForegroundWindow(window_);
		activateTab(tabs_.indexOf(notified_tab_));
	}

} /* namespace wbshterm */
