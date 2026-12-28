/**
 * @file view.cpp
 * @brief Scroll arithmetic, selection ordering, and text extraction.
 */

#include "view.h"

#include <algorithm>
#include <limits>

namespace wbshterm {

	static bool isWordCharacter(char32_t code) {
		if (code >= U'0' && code <= U'9') return true;
		if (code >= U'A' && code <= U'Z') return true;
		if (code >= U'a' && code <= U'z') return true;
		return code == U'_' || code == U'-' || code == U'.' || code == U'/' || code >= 0x80;
	}

	bool isWordCell(const Screen& screen, int row, int column) {
		return isWordCharacter(screen.baseCodeOf(screen.cellAt(row, column)));
	}

	static std::string rowText(const Screen& screen, int row, int first, int last) {
		std::string line;
		const int end = std::min(last, screen.columns() - 1);
		for (int column = first; column <= end; ++column) {
			screen.appendCellText(line, screen.cellAt(row, column));
		}

		return line;
	}

	static void trimTrailingBlanks(std::string& line) {
		while (!line.empty() && line.back() == ' ') line.pop_back();
	}

	static bool pointBefore(const GridPoint& left, const GridPoint& right) {
		if (left.row != right.row) return left.row < right.row;
		return left.column < right.column;
	}

	int TerminalView::maxScrollOffset(const Screen& screen) const {
		return std::max(0, screen.totalRows() - screen.rows());
	}

	// A grown grid is laid out from the top, the way the console repaints
	// it, which leaves blank rows under the text while history sits just
	// above the window. Resting the view on the last row of text shows
	// that history where the blanks would be.
	int TerminalView::restOffset(const Screen& screen) const {
		if (screen.onAltScreen()) return 0;
		return std::min(screen.rows() - screen.contentRowCount(), maxScrollOffset(screen));
	}

	// New lines push the grid down; holding the offset steady would slide
	// the text the reader is looking at, so grow it by as much as arrived.
	// A view at rest stays at rest, following the text as it fills the
	// grid. History can also vanish under the view, when the shell clears
	// it, and then the offset is pulled back into the rows that remain.
	void TerminalView::followOutput(const Screen& screen) {
		const int total = screen.totalRows();
		const int grown = total - last_total_;
		const bool resting = !pinned_ && scroll_offset_ <= last_rest_;
		moveSelectionUp(static_cast<int>(screen.forgottenRows() - last_forgotten_));
		last_forgotten_ = screen.forgottenRows();
		last_total_ = total;
		last_rest_  = restOffset(screen);

		if (resting) scroll_offset_ = last_rest_;
		else if (grown > 0) scroll_offset_ += grown;

		scroll_offset_ = std::min(scroll_offset_, maxScrollOffset(screen));
	}

	// Rows dropped from history renumber every row that is left.
	void TerminalView::moveSelectionUp(int rows) {
		if (rows == 0) return;

		selection_.anchor.row -= rows;
		selection_.focus.row  -= rows;
		if (selection_.anchor.row < 0 || selection_.focus.row < 0) clearSelection();
	}

	void TerminalView::scrollBy(int lines, const Screen& screen) {
		if (screen.onAltScreen()) {
			scroll_offset_ = 0;
			return;
		}

		scroll_offset_ = std::min(std::max(scroll_offset_ + lines, 0), maxScrollOffset(screen));
	}

	void TerminalView::scrollToBottom(const Screen& screen) {
		last_rest_    = restOffset(screen);
		scroll_offset_ = last_rest_;
	}

	bool TerminalView::returnToTyping(const Screen& screen) {
		const int  top_before   = topRow(screen);
		const bool was_selected = hasSelection();

		scrollToBottom(screen);
		clearSelection();
		return was_selected || topRow(screen) != top_before;
	}

	void TerminalView::scrollToRow(int absolute_row, const Screen& screen) {
		const int bottom_top = screen.totalRows() - screen.rows();
		scroll_offset_ = std::min(std::max(bottom_top - absolute_row, 0), maxScrollOffset(screen));
	}

	// The top row counts as out of sight: the search box lies over its end.
	void TerminalView::reveal(int first_row, int last_row, const Screen& screen) {
		const int top = topRow(screen);
		if (first_row > top && last_row < top + screen.rows()) return;

		scrollToRow(first_row - screen.rows() / 3, screen);
	}

	void TerminalView::keepInSight(int absolute_row, const Screen& screen) {
		const int top = topRow(screen);
		if (absolute_row < top) scrollToRow(absolute_row, screen);

		const int below = absolute_row - (top + screen.rows() - 1);
		if (below > 0) scrollToRow(top + below, screen);
	}

	// Jumping moves between prompts, which is what a reader means by "the
	// previous command" -- the line they typed, with its output below it.
	int TerminalView::neighbouringCommandRow(const Screen& screen, bool backwards) const {
		const std::vector<CommandBlock>& blocks = screen.commandBlocks();
		const int here = topRow(screen);

		if (backwards) {
			int best = -1;
			for (const CommandBlock& block : blocks) {
				if (block.prompt_row < here) best = block.prompt_row;
			}

			return best;
		}

		for (const CommandBlock& block : blocks) {
			if (block.prompt_row > here) return block.prompt_row;
		}

		return -1;
	}

	void TerminalView::selectBlockOutput(const CommandBlock& block, const Screen& screen) {
		if (block.output_row < 0) return;

		const int last = block.end_row > block.output_row
			? block.end_row - 1
			: block.output_row;

		select({ { block.output_row, 0 }, { last, screen.columns() - 1 } });
	}

	int TerminalView::topRow(const Screen& screen) const {
		const int bottom_top = screen.totalRows() - screen.rows();
		return std::max(0, bottom_top - scroll_offset_);
	}

	bool TerminalView::showsBlinkingText(const Screen& screen) const {
		const int top = topRow(screen);
		for (int row = 0; row < screen.rows(); ++row) {
			if (screen.rowBlinks(top + row)) return true;
		}

		return false;
	}

	void TerminalView::beginSelection(GridPoint point, SelectionShape shape) {
		selection_     = { point, point, shape };
		selecting_     = true;
		has_selection_ = false;
		has_anchor_    = true;
	}

	void TerminalView::extendSelection(GridPoint point) {
		selection_.focus = point;
		has_selection_ = selection_.anchor.row != point.row
			|| selection_.anchor.column != point.column;
	}

	void TerminalView::growSelection(GridPoint point) {
		if (!has_anchor_) {
			beginSelection(point);
			return;
		}

		const GridPoint first = selectionStart();
		const GridPoint last  = selectionEnd();
		const bool in_rows = selection_.shape == SelectionShape::Text;
		if (in_rows && pointBefore(point, first)) selection_.anchor = last;
		else if (in_rows && pointBefore(last, point)) selection_.anchor = first;

		selecting_ = true;
		extendSelection(point);
	}

	void TerminalView::select(const Selection& selection) {
		selection_     = selection;
		selecting_     = false;
		has_selection_ = true;
		has_anchor_    = true;
	}

	void TerminalView::selectWord(GridPoint point, const Screen& screen) {
		int first = point.column;
		int last  = point.column;

		while (first > 0 && isWordCell(screen, point.row, first - 1)) --first;
		while (last + 1 < screen.columns()
			&& isWordCell(screen, point.row, last + 1)) {
			++last;
		}

		select({ { point.row, first }, { point.row, last } });
		has_selection_ = isWordCell(screen, point.row, point.column);
	}

	void TerminalView::selectLine(GridPoint point, const Screen& screen) {
		select({ { point.row, 0 }, { point.row, screen.columns() - 1 } });
	}

	void TerminalView::clearSelection() {
		selecting_     = false;
		has_selection_ = false;
		has_anchor_    = false;
	}

	GridPoint TerminalView::selectionStart() const {
		return pointBefore(selection_.anchor, selection_.focus)
			? selection_.anchor
			: selection_.focus;
	}

	GridPoint TerminalView::selectionEnd() const {
		return pointBefore(selection_.anchor, selection_.focus)
			? selection_.focus
			: selection_.anchor;
	}

	bool TerminalView::blockHolds(int absolute_row, int column) const {
		const GridPoint& anchor = selection_.anchor;
		const GridPoint& focus  = selection_.focus;
		return absolute_row >= std::min(anchor.row, focus.row)
			&& absolute_row <= std::max(anchor.row, focus.row)
			&& column >= std::min(anchor.column, focus.column)
			&& column <= std::max(anchor.column, focus.column);
	}

	std::string TerminalView::blockText(const Screen& screen) const {
		const int first = std::min(selection_.anchor.column, selection_.focus.column);
		const int last  = std::max(selection_.anchor.column, selection_.focus.column);
		const int first_row = selectionStart().row;

		std::string text;
		for (int row = first_row; row <= selectionEnd().row; ++row) {
			std::string line = rowText(screen, row, first, last);
			trimTrailingBlanks(line);
			if (row != first_row) text += "\r\n";
			text += line;
		}

		return text;
	}

	bool TerminalView::isSelected(int absolute_row, int column) const {
		if (!has_selection_) return false;
		if (selection_.shape == SelectionShape::Block) return blockHolds(absolute_row, column);

		const GridPoint start = selectionStart();
		const GridPoint end   = selectionEnd();
		if (absolute_row < start.row || absolute_row > end.row) return false;

		const int first = absolute_row == start.row ? start.column : 0;
		const int last  = absolute_row == end.row
			? end.column
			: std::numeric_limits<int>::max();
		return column >= first && column <= last;
	}

	std::string TerminalView::selectedText(const Screen& screen) const {
		if (!has_selection_) return std::string();
		if (selection_.shape == SelectionShape::Block) return blockText(screen);

		const GridPoint start = selectionStart();
		const GridPoint end   = selectionEnd();

		std::string text;
		for (int row = start.row; row <= end.row; ++row) {
			const int first = row == start.row ? start.column : 0;
			const int last  = row == end.row ? end.column : screen.columns() - 1;
			const bool joins_next = row != end.row && screen.rowWraps(row);

			std::string line = rowText(screen, row, first, last);
			if (!joins_next) trimTrailingBlanks(line);

			text += line;
			if (row != end.row && !joins_next) text += "\r\n";
		}

		return text;
	}

} /* namespace wbshterm */
