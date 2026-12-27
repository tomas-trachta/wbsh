/**
 * @file window_select.cpp
 * @brief Selecting text: the mouse with its modifiers, scrolling past the
 *        edge, and copy mode.
 */

#include "window.h"

#include <string>

namespace wbshterm {

	namespace select_detail {

		static const float kEdgeSlop = 2.0f;

		static bool keyHeld(int virtual_key) {
			return (::GetKeyState(virtual_key) & 0x8000) != 0;
		}

	} /* namespace select_detail */

	// AltGr counts as Alt here: Ctrl opens links, but only without Alt.
	void TerminalWindow::pressForSelection(PaneNode& leaf, GridPoint point) {
		endCopyMode();

		TerminalView& view = leaf.pane()->view();
		const Screen& screen = leaf.pane()->screen();
		const SelectionShape shape = select_detail::keyHeld(VK_MENU)
			? SelectionShape::Block
			: SelectionShape::Text;
		const bool program_has_mouse = screen.mouseModes().tracking != MouseTracking::kOff;

		select_pane_    = leaf.pane();
		selection_kept_ = view.hasSelection();
		selection_before_ = view.selection();
		select_press_ = selectPressFor(clickCountAt(point), select_detail::keyHeld(VK_SHIFT),
			program_has_mouse);

		switch (select_press_) {
		case SelectPress::Word: view.selectWord(point, screen); break;
		case SelectPress::Line: view.selectLine(point, screen); break;
		case SelectPress::Grow: view.growSelection(point); break;
		case SelectPress::Begin:
		case SelectPress::GrowOnRelease:
		case SelectPress::None:
		default:
			view.beginSelection(point, shape);
			break;
		}

		::SetCapture(window_);
		::InvalidateRect(window_, nullptr, FALSE);
	}

	void TerminalWindow::dragSelection() {
		Pane& pane = focused();
		if (!pane.view().selecting()) return;

		pane.view().extendSelection(textPointAt(*panes().focused(), pointerDips()));
		if (linesPastEdge() != 0) armSelectTimer();
		::InvalidateRect(window_, nullptr, FALSE);
	}

	void TerminalWindow::releaseSelection() {
		disarmSelectTimer();
		const SelectPress press = select_press_;
		select_press_ = SelectPress::None;
		if (press == SelectPress::None || select_pane_ != &focused()) return;

		TerminalView& view = focused().view();
		const bool clicked_only = press == SelectPress::GrowOnRelease && !view.hasSelection();

		if (clicked_only && selection_kept_) {
			view.select(selection_before_);
			view.growSelection(textPointAt(*panes().focused(), pointerDips()));
			::InvalidateRect(window_, nullptr, FALSE);
		}

		view.endSelection();
		accessibility_.selectionChanged();
		if (config_.selection.copy_on_select && view.hasSelection()) copySelection();
	}

	D2D1_POINT_2F TerminalWindow::pointerDips() const {
		POINT where{};
		::GetCursorPos(&where);
		::ScreenToClient(window_, &where);
		return dipsOf(where);
	}

	int TerminalWindow::linesPastEdge() const {
		const D2D1_RECT_F& bounds = panes().focused()->bounds();
		return edgeScrollLines(pointerDips().y, bounds.top + select_detail::kEdgeSlop,
			bounds.bottom - select_detail::kEdgeSlop, renderer_.metrics().height);
	}

	// Moving the pointer must not start the wait over, or a hand that
	// never quite rests would keep the text from scrolling.
	void TerminalWindow::armSelectTimer() {
		if (select_timer_armed_) return;

		select_timer_armed_ = true;
		::SetTimer(window_, kTimerSelect, kSelectScrollMs, nullptr);
	}

	void TerminalWindow::disarmSelectTimer() {
		if (!select_timer_armed_) return;

		select_timer_armed_ = false;
		::KillTimer(window_, kTimerSelect);
	}

	void TerminalWindow::onSelectTick() {
		const bool dragging = panes().focused() != nullptr && ::GetCapture() == window_
			&& focused().view().selecting();
		const int lines = dragging ? linesPastEdge() : 0;
		if (lines == 0) {
			disarmSelectTimer();
			return;
		}

		focused().view().scrollBy(lines, focused().screen());
		settleHistory(focused());
		dragSelection();
	}

	// A key held after it has copied must not go on to interrupt: the
	// selection is gone by the second press the keyboard repeats.
	bool TerminalWindow::controlCCopies(const KeyPress& press) {
		const bool control_c = press.control && !press.shift && !press.alt
			&& press.virtual_key == 'C';
		if (!control_c) return false;
		if (press.repeat && control_c_copied_) return true;

		control_c_copied_ = config_.selection.ctrl_c_copies && focused().view().hasSelection();
		if (!control_c_copied_) return false;

		copySelection();
		focused().view().clearSelection();
		::InvalidateRect(window_, nullptr, FALSE);
		return true;
	}

	void TerminalWindow::copyMode() {
		if (copy_mode_.active()) {
			leaveCopyMode();
			return;
		}

		if (focused().picker().active()) return;

		search_.close();
		prefix_pending_ = false;
		copy_pane_      = &focused();
		focused().view().pin(true);
		copy_mode_.enter(focused().screen(), focused().view());
		::InvalidateRect(window_, nullptr, FALSE);
	}

	// The view and the selection stay as they are: a click or a search
	// goes on from there.
	void TerminalWindow::endCopyMode() {
		if (!copy_mode_.active()) return;

		copy_mode_.leave();
		Pane* pane = livePane(copy_pane_);
		copy_pane_ = nullptr;
		if (pane != nullptr) pane->view().pin(false);

		::InvalidateRect(window_, nullptr, FALSE);
	}

	void TerminalWindow::leaveCopyMode() {
		if (!copy_mode_.active()) return;

		endCopyMode();
		focused().view().clearSelection();
		focused().view().scrollToBottom(focused().screen());
		settleHistory(focused());
	}

	void TerminalWindow::followCopyMode() {
		if (!copy_mode_.active()) return;

		if (panes().focused() == nullptr || copy_pane_ != &focused()) {
			endCopyMode();
			return;
		}

		copy_mode_.followScreen(focused().screen(), focused().view());
	}

	void TerminalWindow::takeCopyStep(CopyStep step) {
		if (step == CopyStep::Ignored) return;
		if (step == CopyStep::Copy) copySelection();
		if (step != CopyStep::Taken) leaveCopyMode();

		settleHistory(focused());
		accessibility_.selectionChanged();
		::InvalidateRect(window_, nullptr, FALSE);
	}

	// A key the mode has no use for may still be the window's, or make a
	// character that the mode does know.
	bool TerminalWindow::copyModeTakesKey(const KeyPress& press) {
		const CopyStep step = copy_mode_.pressKey(press, focused().screen(), focused().view());
		takeCopyStep(step);
		if (step != CopyStep::Ignored) return true;

		return fullScreenKeyTaken(press) || tabKeyTaken(press) || handleViewShortcut(press);
	}

} /* namespace wbshterm */
