/**
 * @file window_blocks.cpp
 * @brief What the window does with the shell's marks and its directory:
 *        copying or re-running one command, and keeping the panes for the
 *        next start.
 */

#include "window.h"

#include "layout_store.h"
#include "utf8.h"

#include <algorithm>
#include <fstream>
#include <sstream>
#include <vector>

namespace wbshterm {

	namespace blocks_detail {

		static const char kLineDiscard = '\x15';

	}  // namespace blocks_detail

	// Scrolled back, the command whose prompt is at the top of the view is
	// the one being read; at the bottom, the last one that ran.
	const CommandBlock* TerminalWindow::currentBlock() const {
		const Screen& screen = focused().screen();
		const TerminalView& view = focused().view();
		const int bottom_top = screen.totalRows() - screen.rows();
		if (view.topRow(screen) < bottom_top) return screen.blockAt(view.topRow(screen));

		const std::vector<CommandBlock>& blocks = screen.commandBlocks();
		for (auto block = blocks.rbegin(); block != blocks.rend(); ++block) {
			if (block->finished && block->output_row >= 0) return &*block;
		}

		return nullptr;
	}

	void TerminalWindow::copyBlockOutput(const CommandBlock& block) {
		if (block.output_row < 0) return;

		focused().view().selectBlockOutput(block, focused().screen());
		copySelection();
		::InvalidateRect(window_, nullptr, FALSE);
	}

	void TerminalWindow::selectBlock(const CommandBlock& block) {
		focused().view().selectBlockOutput(block, focused().screen());
		::InvalidateRect(window_, nullptr, FALSE);
	}

	// The line being typed is cleared first, and the command goes in the
	// way a paste does, so a multi-line one arrives whole.
	void TerminalWindow::rerunBlock(const CommandBlock& block) {
		if (block.command.empty() || !focused().screen().atPrompt()) {
			::MessageBeep(MB_OK);
			return;
		}

		const std::string command = block.command;
		const std::string bytes = std::string(1, blocks_detail::kLineDiscard)
			+ encodePaste(command, currentModes()) + "\r";
		focused().view().scrollToBottom(focused().screen());
		sendBytes(bytes.data(), bytes.size());
	}

	void TerminalWindow::copyCommandOutput() {
		const CommandBlock* block = currentBlock();
		if (block != nullptr) copyBlockOutput(*block);
	}

	void TerminalWindow::rerunCommand() {
		const CommandBlock* block = currentBlock();
		if (block != nullptr) rerunBlock(*block);
	}

	void TerminalWindow::saveLayout() const {
		if (!config_.shell.restore_session || tabs_.empty()) return;

		const std::wstring path = layoutFilePath(config_path_);
		if (path.empty()) return;

		std::vector<TabToSave> tabs;
		for (std::size_t index = 0; index < tabs_.count(); ++index) {
			tabs.push_back({ tabs_.at(index).panes.focused(), tabs_.at(index).look });
		}

		std::ofstream file(path, std::ios::binary | std::ios::trunc);
		file << sessionText(tabs, tabs_.activeIndex());
	}

	bool TerminalWindow::loadLayout(SavedSession& out_session) const {
		if (!config_.shell.restore_session) return false;

		const std::wstring path = layoutFilePath(config_path_);
		std::ifstream file(path, std::ios::binary);
		if (path.empty() || !file) return false;

		std::ostringstream text;
		text << file.rdbuf();
		return parseSession(text.str(), out_session);
	}

	TabStart TerminalWindow::savedTabStart(const SavedSession& saved, std::size_t index) const {
		TabStart start;
		start.directory = nativeDirectory(firstSavedPane(saved.tabs[index]).directory);
		if (profileKnown(saved.looks[index].profile)) start.profile = saved.looks[index].profile;

		return start;
	}

	bool TerminalWindow::splitIntoDirectory(SplitAxis axis, const std::string& directory) {
		directory_hint_ = nativeDirectory(directory);

		auto added = std::make_unique<Pane>();
		Pane* fresh = added.get();
		panes().splitFocused(axis, std::move(added));
		layoutPanes();

		std::string error;
		if (startPane(*fresh, error)) return true;

		panes().close(panes().focused());
		layoutPanes();
		return false;
	}

	// A split keeps the old pane first, so a saved branch is rebuilt by
	// splitting off its second half, then filling in each half on its own.
	void TerminalWindow::rebuildSplits(const SavedPane& node, PaneNode* leaf) {
		if (node.leaf || leaf == nullptr || !node.first || !node.second) return;

		panes().focusOn(leaf);
		const std::string& directory = firstSavedPane(*node.second).directory;
		if (!splitIntoDirectory(node.axis, directory)) return;

		PaneNode* second = panes().focused();
		PaneNode* branch = second->parent();
		branch->setRatio(node.ratio);
		rebuildSplits(*node.second, second);
		rebuildSplits(*node.first, branch->first());
	}

	// Splits only exist in pane mode, so a restored layout of more than
	// one pane comes back with it on.
	void TerminalWindow::restoreSplits(const SavedPane& root) {
		if (root.leaf) return;

		const Pane* original = panes().focused()->pane();
		rebuildSplits(root, panes().focused());
		for (PaneNode* leaf : panes().leaves()) {
			if (leaf->pane() == original) panes().focusOn(leaf);
		}

		tmuxAttach();
		commitGridSizes();
		syncTitle();
	}

	// The program of a saved profile may be gone by now; that must not keep
	// the window from opening, so the first tab then runs the usual shell.
	bool TerminalWindow::openFirstTabs(const WindowStart& start, std::string& out_error) {
		SavedSession saved;
		const bool restoring = !start.asked_for && !drop_down_ && loadLayout(saved);
		if (!restoring) return openTab(start.tab, 0, out_error);

		TabStart first = savedTabStart(saved, 0);
		if (!openTab(first, 0, out_error)) {
			if (first.profile.empty()) return false;

			discardTab(0);
			first.profile.clear();
			if (!openTab(first, 0, out_error)) return false;
		}

		restoreSession(saved);
		return true;
	}

	// The first tab is already open in its first pane's directory; every
	// other one opens after it, and the tab that was shown is shown again.
	void TerminalWindow::restoreSession(const SavedSession& saved) {
		tabs_.active().look = saved.looks.front();
		restoreSplits(saved.tabs.front());

		for (std::size_t index = 1; index < saved.tabs.size(); ++index) {
			std::string error;
			if (!openTab(savedTabStart(saved, index), tabs_.count(), error)) continue;

			tabs_.active().look = saved.looks[index];
			restoreSplits(saved.tabs[index]);
		}

		activateTab(std::min(saved.active, tabs_.count() - 1));
		showActiveTab();
	}

} /* namespace wbshterm */
