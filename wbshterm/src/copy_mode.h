#pragma once

/**
 * @file copy_mode.h
 * @brief Selecting with the keyboard: a cursor of its own that walks the text.
 */

#include "keymap.h"
#include "screen.h"
#include "view.h"

#include <cstddef>
#include <cstdint>
#include <string>

namespace wbshterm {

	/** What a key came to in copy mode. */
	enum class CopyStep {
		Ignored,   ///< not one of the mode's; the window may have a use for it
		Taken,
		Copy,      ///< copy what is selected and leave
		Leave,
	};

	enum class CopyMark {
		None,
		Text,
		Lines,
		Block,
	};

	enum class CopyMove {
		Left,
		Right,
		Up,
		Down,
		PageUp,
		PageDown,
		RowStart,
		RowEnd,
		WordLeft,
		WordRight,
		Top,
		Bottom,
	};

	/**
	 * @brief The cursor and the mark of a pane being selected in.
	 *
	 * Arrows move and Shift with them selects, as in an editor; v, V, r, y,
	 * hjkl, w, b, 0, $, g and G do what they do in vi and tmux. Rows are
	 * absolute, so output arriving underneath moves nothing.
	 */
	class CopyMode {
	public:
		/** Starts at the view's selection, else at the cursor, else in sight. */
		void enter(const Screen& screen, const TerminalView& view);
		void leave() { active_ = false; }

		bool active() const { return active_; }
		GridPoint cursor() const { return cursor_; }
		CopyMark mark() const { return mark_; }

		CopyStep pressKey(const KeyPress& press, const Screen& screen, TerminalView& view);
		CopyStep typeCharacter(char32_t character, const Screen& screen, TerminalView& view);

		/** Keeps the cursor on its text when history is dropped or the grid changes. */
		void followScreen(const Screen& screen, TerminalView& view);

		/** What the corner of the pane says, with the keys when @p cells has room. */
		std::wstring caption(std::size_t cells) const;

	private:
		void toggleMark(CopyMark mark, TerminalView& view, const Screen& screen);
		void move(CopyMove how, const Screen& screen, TerminalView& view);
		void showSelection(const Screen& screen, TerminalView& view) const;
		CopyStep finish() const;

		bool          active_    = false;
		GridPoint     cursor_;
		GridPoint     anchor_;
		CopyMark      mark_      = CopyMark::None;
		bool          by_shift_  = false;
		std::uint64_t forgotten_ = 0;
		int           columns_   = 0;
	};

} /* namespace wbshterm */
