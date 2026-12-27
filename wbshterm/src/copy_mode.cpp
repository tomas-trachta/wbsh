/**
 * @file copy_mode.cpp
 * @brief Moving the copy-mode cursor by cells, words, rows and pages.
 */

#include "copy_mode.h"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif /* WIN32_LEAN_AND_MEAN */
#include <windows.h>

#include <algorithm>

namespace wbshterm {

	namespace copy_detail {

		static bool isTail(const Screen& screen, GridPoint point) {
			return (screen.cellAt(point.row, point.column).attributes & kAttrWideTail) != 0;
		}

		static bool isBlank(const Screen& screen, int row, int column) {
			const char32_t code = screen.baseCodeOf(screen.cellAt(row, column));
			return code == U' ' || code == 0;
		}

		static int lastTextColumn(const Screen& screen, int row) {
			int column = screen.columns() - 1;
			while (column > 0 && isBlank(screen, row, column)) --column;
			return column;
		}

		static bool stepForward(const Screen& screen, GridPoint& point) {
			if (point.column + 1 < screen.columns()) {
				++point.column;
				return true;
			}

			if (point.row + 1 >= screen.totalRows()) return false;

			point = { point.row + 1, 0 };
			return true;
		}

		static bool stepBack(const Screen& screen, GridPoint& point) {
			if (point.column > 0) {
				--point.column;
				return true;
			}

			if (point.row == 0) return false;

			point = { point.row - 1, screen.columns() - 1 };
			return true;
		}

		static bool wordHolds(const Screen& screen, GridPoint point) {
			return isWordCell(screen, point.row, point.column);
		}

		static bool startsLine(const Screen& screen, GridPoint point) {
			return point.column == 0 && (point.row == 0 || !screen.rowWraps(point.row - 1));
		}

		static GridPoint nextWord(const Screen& screen, GridPoint from) {
			GridPoint at = from;
			bool in_word = wordHolds(screen, at);
			while (stepForward(screen, at)) {
				if (startsLine(screen, at)) in_word = false;

				const bool word = wordHolds(screen, at);
				if (word && !in_word) return at;
				in_word = word;
			}

			return from;
		}

		static GridPoint previousWord(const Screen& screen, GridPoint from) {
			GridPoint at = from;
			do {
				if (!stepBack(screen, at)) return at;
			} while (!wordHolds(screen, at));

			while (!startsLine(screen, at)) {
				GridPoint before = at;
				if (!stepBack(screen, before) || !wordHolds(screen, before)) break;
				at = before;
			}

			return at;
		}

		static GridPoint moved(const Screen& screen, GridPoint from, CopyMove how) {
			const int page = std::max(1, screen.rows() - 1);
			const int last_row = screen.totalRows() - 1;

			switch (how) {
			case CopyMove::Left:      return { from.row, from.column - 1 };
			case CopyMove::Right:     return { from.row, from.column + 1 };
			case CopyMove::Up:        return { from.row - 1, from.column };
			case CopyMove::Down:      return { from.row + 1, from.column };
			case CopyMove::PageUp:    return { from.row - page, from.column };
			case CopyMove::PageDown:  return { from.row + page, from.column };
			case CopyMove::RowStart:  return { from.row, 0 };
			case CopyMove::RowEnd:    return { from.row, lastTextColumn(screen, from.row) };
			case CopyMove::WordLeft:  return previousWord(screen, from);
			case CopyMove::WordRight: return nextWord(screen, from);
			case CopyMove::Top:       return { 0, 0 };
			case CopyMove::Bottom:    return { last_row, 0 };
			default:                  return from;
			}
		}

		static GridPoint clamped(const Screen& screen, GridPoint point) {
			return { std::clamp(point.row, 0, std::max(0, screen.totalRows() - 1)),
				std::clamp(point.column, 0, screen.columns() - 1) };
		}

		// A wide character fills two cells and the cursor rests on the
		// first, except that moving right has to get past the second.
		static GridPoint offTail(const Screen& screen, GridPoint point, CopyMove how) {
			if (!isTail(screen, point)) return point;

			const bool onwards = how == CopyMove::Right && point.column + 1 < screen.columns();
			return { point.row, onwards ? point.column + 1 : std::max(0, point.column - 1) };
		}

		static bool moveForKey(const KeyPress& press, CopyMove& out_move) {
			switch (press.virtual_key) {
			case VK_LEFT:
				out_move = press.control ? CopyMove::WordLeft : CopyMove::Left;
				return true;
			case VK_RIGHT:
				out_move = press.control ? CopyMove::WordRight : CopyMove::Right;
				return true;
			case VK_HOME:
				out_move = press.control ? CopyMove::Top : CopyMove::RowStart;
				return true;
			case VK_END:
				out_move = press.control ? CopyMove::Bottom : CopyMove::RowEnd;
				return true;
			case VK_UP:    out_move = CopyMove::Up; return !press.control;
			case VK_DOWN:  out_move = CopyMove::Down; return !press.control;
			case VK_PRIOR: out_move = CopyMove::PageUp; return !press.control;
			case VK_NEXT:  out_move = CopyMove::PageDown; return !press.control;
			default:       return false;
			}
		}

		static bool moveForCharacter(char32_t character, CopyMove& out_move) {
			switch (character) {
			case U'h': out_move = CopyMove::Left; return true;
			case U'l': out_move = CopyMove::Right; return true;
			case U'k': out_move = CopyMove::Up; return true;
			case U'j': out_move = CopyMove::Down; return true;
			case U'b': out_move = CopyMove::WordLeft; return true;
			case U'w': out_move = CopyMove::WordRight; return true;
			case U'0': out_move = CopyMove::RowStart; return true;
			case U'$': out_move = CopyMove::RowEnd; return true;
			case U'g': out_move = CopyMove::Top; return true;
			case U'G': out_move = CopyMove::Bottom; return true;
			default:   return false;
			}
		}

		static bool copyKey(const KeyPress& press) {
			if (press.virtual_key == VK_RETURN) return true;
			return press.control && (press.virtual_key == 'C' || press.virtual_key == VK_INSERT);
		}

		static GridPoint startingPoint(const Screen& screen, const TerminalView& view) {
			const int top = view.topRow(screen);
			const int bottom = top + screen.rows() - 1;
			const GridPoint cursor = { screen.scrollbackRows() + screen.cursor().row,
				screen.cursor().column };
			return cursor.row >= top && cursor.row <= bottom ? cursor : GridPoint{ bottom, 0 };
		}

	} /* namespace copy_detail */

	void CopyMode::enter(const Screen& screen, const TerminalView& view) {
		active_    = true;
		by_shift_  = false;
		forgotten_ = screen.forgottenRows();
		columns_   = screen.columns();
		mark_      = CopyMark::None;
		cursor_    = copy_detail::clamped(screen, copy_detail::startingPoint(screen, view));
		if (!view.hasSelection()) return;

		const Selection& selected = view.selection();
		mark_   = selected.shape == SelectionShape::Block ? CopyMark::Block : CopyMark::Text;
		anchor_ = copy_detail::clamped(screen, selected.anchor);
		cursor_ = copy_detail::clamped(screen, selected.focus);
	}

	CopyStep CopyMode::finish() const {
		return mark_ == CopyMark::None ? CopyStep::Leave : CopyStep::Copy;
	}

	CopyStep CopyMode::pressKey(const KeyPress& press, const Screen& screen,
			TerminalView& view) {
		if (press.alt) return CopyStep::Ignored;
		if (copy_detail::copyKey(press)) return finish();

		if (press.virtual_key == VK_ESCAPE) {
			if (mark_ == CopyMark::None) return CopyStep::Leave;

			toggleMark(mark_, view, screen);
			return CopyStep::Taken;
		}

		if (press.control && !press.shift && press.virtual_key == 'V') {
			toggleMark(CopyMark::Block, view, screen);
			return CopyStep::Taken;
		}

		CopyMove how = CopyMove::Left;
		if (!copy_detail::moveForKey(press, how)) return CopyStep::Ignored;

		if (press.shift && mark_ == CopyMark::None) {
			toggleMark(CopyMark::Text, view, screen);
			by_shift_ = true;
		} else if (!press.shift && by_shift_) {
			mark_     = CopyMark::None;
			by_shift_ = false;
		}

		move(how, screen, view);
		return CopyStep::Taken;
	}

	CopyStep CopyMode::typeCharacter(char32_t character, const Screen& screen,
			TerminalView& view) {
		switch (character) {
		case U' ':
		case U'v': toggleMark(CopyMark::Text, view, screen); return CopyStep::Taken;
		case U'V': toggleMark(CopyMark::Lines, view, screen); return CopyStep::Taken;
		case U'r': toggleMark(CopyMark::Block, view, screen); return CopyStep::Taken;
		case U'y': return finish();
		case U'q': return CopyStep::Leave;
		default:   break;
		}

		CopyMove how = CopyMove::Left;
		if (!copy_detail::moveForCharacter(character, how)) return CopyStep::Ignored;

		by_shift_ = false;
		move(how, screen, view);
		return CopyStep::Taken;
	}

	// The same key again ends the selection, and another one changes its
	// shape without moving where it began.
	void CopyMode::toggleMark(CopyMark mark, TerminalView& view, const Screen& screen) {
		if (mark_ == CopyMark::None) anchor_ = cursor_;

		mark_     = mark_ == mark ? CopyMark::None : mark;
		by_shift_ = false;
		showSelection(screen, view);
	}

	void CopyMode::move(CopyMove how, const Screen& screen, TerminalView& view) {
		cursor_ = copy_detail::clamped(screen, copy_detail::moved(screen, cursor_, how));
		cursor_ = copy_detail::offTail(screen, cursor_, how);
		view.keepInSight(cursor_.row, screen);
		showSelection(screen, view);
	}

	void CopyMode::showSelection(const Screen& screen, TerminalView& view) const {
		if (mark_ == CopyMark::None) {
			view.clearSelection();
			return;
		}

		if (mark_ != CopyMark::Lines) {
			const bool block = mark_ == CopyMark::Block;
			view.select({ anchor_, cursor_, block ? SelectionShape::Block : SelectionShape::Text });
			return;
		}

		const int first = std::min(anchor_.row, cursor_.row);
		const int last = std::max(anchor_.row, cursor_.row);
		view.select({ { first, 0 }, { last, screen.columns() - 1 }, SelectionShape::Text });
	}

	void CopyMode::followScreen(const Screen& screen, TerminalView& view) {
		const int gone = static_cast<int>(screen.forgottenRows() - forgotten_);
		const bool rewrapped = columns_ != screen.columns();
		const bool lost = mark_ != CopyMark::None && (rewrapped || anchor_.row < gone);
		forgotten_ = screen.forgottenRows();
		columns_   = screen.columns();

		cursor_ = copy_detail::clamped(screen, { cursor_.row - gone, cursor_.column });
		anchor_.row -= gone;
		if (!lost) return;

		mark_     = CopyMark::None;
		by_shift_ = false;
		view.clearSelection();
	}

	std::wstring CopyMode::caption(std::size_t cells) const {
		static const wchar_t* const kNames[] = {
			L"copy mode", L"copy mode: text", L"copy mode: lines", L"copy mode: block",
		};
		static const std::wstring kKeys = L"  (Shift+arrows select, Enter copies, Esc ends)";

		const std::wstring name = kNames[static_cast<int>(mark_)];
		return name.size() + kKeys.size() <= cells ? name + kKeys : name;
	}

} /* namespace wbshterm */
