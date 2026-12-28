#pragma once

/**
 * @file view.h
 * @brief What the window is looking at: scroll position and selection.
 */

#include "screen.h"

#include <cstdint>
#include <string>

namespace wbshterm {

	/** A cell in the scrollback-plus-grid coordinate space. */
	struct GridPoint {
		int row    = 0;
		int column = 0;
	};

	enum class SelectionShape {
		Text,    ///< from one point to the other in reading order
		Block,   ///< the rectangle between the two
	};

	/** The cell a selection was begun on and the one it has reached. */
	struct Selection {
		GridPoint      anchor;
		GridPoint      focus;
		SelectionShape shape = SelectionShape::Text;
	};

	/** Whether double click and copy mode take the cell as part of a word. */
	bool isWordCell(const Screen& screen, int row, int column);

	/**
	 * @brief View state, kept apart from the terminal state it looks at.
	 *
	 * Positions are absolute rows, so scrolling never moves a selection
	 * and new output never drags it: the anchor stays on the text it was
	 * put on until the line falls out of scrollback.
	 */
	class TerminalView {
	public:
		/** Keeps the visible text still while new lines arrive underneath. */
		void followOutput(const Screen& screen);

		void scrollBy(int lines, const Screen& screen);
		void scrollToBottom(const Screen& screen);

		/**
		 * @brief Back to the bottom with nothing selected, as typing has it.
		 *
		 * @return Whether that changed what the window shows.
		 */
		bool returnToTyping(const Screen& screen);

		/** Where the view rests: blank rows under the text stay out of sight. */
		int restOffset(const Screen& screen) const;

		/** Puts @p absolute_row at the top of the window, as far as it can. */
		void scrollToRow(int absolute_row, const Screen& screen);

		/** Scrolls only when the rows are out of sight, and then shows some text above them. */
		void reveal(int first_row, int last_row, const Screen& screen);

		/** Scrolls by no more than it takes to have @p absolute_row in the window. */
		void keepInSight(int absolute_row, const Screen& screen);

		/** Pinned, the view holds still under new output even at the bottom. */
		void pin(bool pinned) { pinned_ = pinned; }

		/**
		 * @brief The command before or after the one at the top of the window.
		 *
		 * @return The row to scroll to, or -1 when there is no such command.
		 */
		int neighbouringCommandRow(const Screen& screen, bool backwards) const;

		/** Selects the output of @p block, for copying it in one go. */
		void selectBlockOutput(const CommandBlock& block, const Screen& screen);
		int scrollOffset() const { return scroll_offset_; }

		/** Absolute row shown at the top of the window. */
		int topRow(const Screen& screen) const;

		/** Whether any row in sight holds text that blinks. */
		bool showsBlinkingText(const Screen& screen) const;

		void beginSelection(GridPoint point, SelectionShape shape = SelectionShape::Text);
		void extendSelection(GridPoint point);

		/**
		 * @brief Takes @p point into the selection, and drags on from there.
		 *
		 * Outside it the far end stays, so nothing selected is lost; of a
		 * rectangle it is the corner it was begun on that stays. With nothing
		 * selected it starts at the last click, if there was one.
		 */
		void growSelection(GridPoint point);

		/** Selects exactly this, a single cell included. */
		void select(const Selection& selection);
		const Selection& selection() const { return selection_; }

		void selectWord(GridPoint point, const Screen& screen);
		void selectLine(GridPoint point, const Screen& screen);
		void clearSelection();

		bool selecting() const { return selecting_; }
		void endSelection() { selecting_ = false; }
		bool hasSelection() const { return has_selection_; }
		bool isSelected(int absolute_row, int column) const;

		std::string selectedText(const Screen& screen) const;

		/** The selection's ends in reading order, the last cell included. */
		GridPoint selectionStart() const;
		GridPoint selectionEnd() const;

	private:
		int maxScrollOffset(const Screen& screen) const;
		void moveSelectionUp(int rows);
		bool blockHolds(int absolute_row, int column) const;
		std::string blockText(const Screen& screen) const;

		int  scroll_offset_ = 0;
		int  last_total_    = 0;
		int  last_rest_     = 0;
		bool selecting_     = false;
		bool has_selection_ = false;
		bool has_anchor_    = false;
		bool pinned_        = false;

		Selection     selection_;
		std::uint64_t last_forgotten_ = 0;
	};

} /* namespace wbshterm */
