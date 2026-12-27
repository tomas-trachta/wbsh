/**
 * @file selftest_select.cpp
 * @brief Self-test checks for selecting: growing, rectangles, scrolling past
 *        an edge, dropped history, and copy mode's keys.
 */

#include "selftest_internal.h"

#include "config.h"
#include "copy_mode.h"
#include "menu.h"
#include "mouse.h"
#include "view.h"

#include <windows.h>

#include <string>
#include <vector>

namespace wbshterm {

	namespace test {

		static bool samePoint(GridPoint left, GridPoint right) {
			return left.row == right.row && left.column == right.column;
		}

		static std::string pointText(GridPoint point) {
			return std::to_string(point.row) + ":" + std::to_string(point.column);
		}

		static void checkPressMeaning(Report& report) {
			report.check("a click begins a selection, two take a word, three the line",
				selectPressFor(1, false, false) == SelectPress::Begin
					&& selectPressFor(2, false, false) == SelectPress::Word
					&& selectPressFor(3, true, true) == SelectPress::Line, "");
			report.check("Shift grows the selection",
				selectPressFor(1, true, false) == SelectPress::Grow, "");
			report.check("where a program has the mouse, a Shift+drag can still begin one",
				selectPressFor(1, true, true) == SelectPress::GrowOnRelease, "");
		}

		static void checkEdgeScrolling(Report& report) {
			const int inside = edgeScrollLines(50.0f, 10.0f, 200.0f, 16.0f);
			const int above = edgeScrollLines(9.0f, 10.0f, 200.0f, 16.0f);
			const int below = edgeScrollLines(201.0f, 10.0f, 200.0f, 16.0f);
			const int far_above = edgeScrollLines(-40.0f, 10.0f, 200.0f, 16.0f);
			const int endless = edgeScrollLines(-9000.0f, 10.0f, 200.0f, 16.0f);
			report.check("dragging past an edge scrolls towards it",
				inside == 0 && above == 1 && below == -1,
				std::to_string(above) + " " + std::to_string(below));
			report.check("and faster the farther out, up to a limit",
				far_above == 10 && endless == 55,
				std::to_string(far_above) + " " + std::to_string(endless));
		}

		static void checkGrowing(Report& report) {
			Screen screen(20, 3);
			feedToScreen(screen, "alpha beta gamma\r\nsecond line");

			TerminalView view;
			view.selectWord({ 0, 7 }, screen);
			view.growSelection({ 0, 15 });
			const std::string onwards = view.selectedText(screen);
			view.selectWord({ 0, 7 }, screen);
			view.growSelection({ 0, 0 });
			const std::string back = view.selectedText(screen);
			report.check("growing keeps what was selected, on either side",
				onwards == "beta gamma" && back == "alpha beta", onwards + " / " + back);

			view.growSelection({ 0, 6 });
			report.check("a point inside moves the end last moved",
				view.selectedText(screen) == "beta", view.selectedText(screen));

			view.extendSelection({ 1, 5 });
			report.check("and the drag goes on from there",
				view.selecting() && view.selectedText(screen) == "a gamma\r\nsecond",
				view.selectedText(screen));
		}

		static void checkGrowingFromAClick(Report& report) {
			Screen screen(20, 3);
			feedToScreen(screen, "alpha beta gamma");

			TerminalView view;
			view.beginSelection({ 0, 0 });
			view.endSelection();
			view.growSelection({ 0, 4 });
			report.check("with nothing selected it starts at the last click",
				view.selectedText(screen) == "alpha", view.selectedText(screen));

			view.clearSelection();
			view.growSelection({ 0, 9 });
			report.check("and without one a selection begins", !view.hasSelection(), "");
		}

		static void checkRectangle(Report& report) {
			Screen screen(20, 4);
			feedToScreen(screen, "aa 11 x\r\nbb\r\ncc 33 z");

			TerminalView view;
			view.beginSelection({ 2, 4 }, SelectionShape::Block);
			view.extendSelection({ 0, 3 });
			const std::string text = view.selectedText(screen);
			report.check("a rectangle takes its columns from each row, blanks trimmed",
				text == "11\r\n\r\n33", text);
			report.check("and nothing beside them",
				view.isSelected(1, 3) && !view.isSelected(1, 5) && !view.isSelected(1, 2)
					&& !view.isSelected(3, 3), "");

			view.growSelection({ 1, 7 });
			report.check("growing a rectangle keeps the corner it was begun on",
				samePoint(view.selection().anchor, { 2, 4 }) && view.isSelected(2, 6), "");

			Screen wrapped(4, 3);
			feedToScreen(wrapped, "abcdefgh");
			view.beginSelection({ 0, 0 }, SelectionShape::Block);
			view.extendSelection({ 1, 1 });
			report.check("a wrapped line is two rows of a rectangle",
				view.selectedText(wrapped) == "ab\r\nef", view.selectedText(wrapped));
		}

		static void checkSelectionFollowsDroppedRows(Report& report) {
			Screen screen(12, 2);
			screen.setScrollbackLimit(0);
			screen.setHistoryDiskLimit(100000);
			TerminalView view;
			for (int line = 0; line < 6000; ++line) {
				feedToScreen(screen, "row " + std::to_string(line) + "\r\n");
				view.followOutput(screen);
			}

			const int row = screen.totalRows() - 2;
			view.selectLine({ row, 0 }, screen);
			const std::string before = view.selectedText(screen);
			const std::uint64_t forgotten = screen.forgottenRows();
			for (int line = 6000; line < 6200; ++line) {
				feedToScreen(screen, "row " + std::to_string(line) + "\r\n");
				view.followOutput(screen);
			}

			report.check("a selection stays on its text while old rows are dropped",
				screen.forgottenRows() > forgotten && view.selectedText(screen) == before,
				before + " / " + view.selectedText(screen));

			feedToScreen(screen, "\x1b[H\x1b[2J\x1b[3J");
			view.followOutput(screen);
			report.check("and ends with it", !view.hasSelection(), view.selectedText(screen));
		}

		static void checkPinnedView(Report& report) {
			Screen screen(20, 3);
			TerminalView view;
			feedToScreen(screen, "one\r\ntwo\r\nthree\r\nfour\r\nfive");
			view.followOutput(screen);
			const int top = view.topRow(screen);

			view.pin(true);
			feedToScreen(screen, "\r\nsix\r\nseven");
			view.followOutput(screen);
			const int held = view.topRow(screen);
			view.pin(false);
			view.scrollToBottom(screen);
			feedToScreen(screen, "\r\neight");
			view.followOutput(screen);
			report.check("a pinned view holds still under output, then follows it again",
				held == top && view.topRow(screen) == top + 3,
				std::to_string(held) + " " + std::to_string(view.topRow(screen)));
		}

		/** A pane's grid, view and copy mode, driven by keys. */
		struct CopyFixture {
			Screen       screen;
			TerminalView view;
			CopyMode     mode;

			CopyFixture(int columns, int rows, const std::string& text) : screen(columns, rows) {
				feedToScreen(screen, text);
				view.followOutput(screen);
				view.pin(true);
				mode.enter(screen, view);
			}

			CopyStep press(unsigned int key, bool shift = false, bool control = false) {
				KeyPress press;
				press.virtual_key = key;
				press.shift       = shift;
				press.control     = control;
				return mode.pressKey(press, screen, view);
			}

			CopyStep type(const std::string& characters) {
				CopyStep step = CopyStep::Ignored;
				for (const char letter : characters) {
					step = mode.typeCharacter(static_cast<unsigned char>(letter), screen, view);
				}

				return step;
			}

			std::string selected() const { return view.selectedText(screen); }
		};

		static void checkCopyModeSelects(Report& report) {
			CopyFixture pane(20, 4, "alpha beta\r\ngamma");
			report.check("copy mode starts at the cursor",
				samePoint(pane.mode.cursor(), { 1, 5 }), pointText(pane.mode.cursor()));

			pane.press(VK_HOME);
			pane.press(VK_RIGHT, true);
			pane.press(VK_RIGHT, true);
			const std::string held = pane.selected();
			pane.press(VK_LEFT);
			report.check("Shift with an arrow selects, an arrow alone lets go",
				held == "gam" && !pane.view.hasSelection(), held);

			pane.type("0kv");
			const std::string one = pane.selected();
			pane.type("w");
			report.check("v selects from the cell it is pressed on",
				one == "a" && pane.selected() == "alpha b", one + " / " + pane.selected());

			const CopyStep copied = pane.type("y");
			report.check("y copies", copied == CopyStep::Copy, "");
		}

		static void checkCopyModeShapes(Report& report) {
			CopyFixture pane(20, 4, "aa 11 x\r\nbb 22 y\r\ncc 33 z");
			pane.press(VK_HOME, false, true);
			pane.type("wrjl");
			const std::string block = pane.selected();
			pane.type("V");
			const std::string lines = pane.selected();
			pane.type("V");
			report.check("r takes a rectangle", block == "11\r\n22", block);
			report.check("V whole lines, and once more nothing",
				lines == "aa 11 x\r\nbb 22 y" && !pane.view.hasSelection(), lines);
		}

		static void checkCopyModeEnds(Report& report) {
			CopyFixture pane(20, 4, "alpha");
			report.check("Enter with nothing selected leaves",
				pane.press(VK_RETURN) == CopyStep::Leave && pane.type("q") == CopyStep::Leave, "");

			pane.press(VK_LEFT, true);
			const CopyStep first = pane.press(VK_ESCAPE);
			const bool let_go = !pane.view.hasSelection();
			report.check("Escape lets go of the selection first, then leaves",
				first == CopyStep::Taken && let_go && pane.press(VK_ESCAPE) == CopyStep::Leave, "");

			pane.press(VK_LEFT, true);
			report.check("the copy keys copy, Enter too",
				pane.press('C', true, true) == CopyStep::Copy
					&& pane.press('C', false, true) == CopyStep::Copy
					&& pane.press(VK_RETURN) == CopyStep::Copy, "");
		}

		static void checkCopyModeScrolls(Report& report) {
			std::string text;
			for (int line = 0; line < 30; ++line) text += "line " + std::to_string(line) + "\r\n";

			CopyFixture pane(20, 5, text);
			const int rest = pane.view.topRow(pane.screen);
			pane.press(VK_UP);
			pane.press(VK_UP);
			const bool still = pane.view.topRow(pane.screen) == rest;
			for (int step = 0; step < 4; ++step) pane.press(VK_UP);
			report.check("the view scrolls only when the cursor leaves it",
				still && pane.view.topRow(pane.screen) == pane.mode.cursor().row
					&& pane.mode.cursor().row == rest - 2, pointText(pane.mode.cursor()));

			pane.type("g");
			pane.press(VK_END, true, true);
			const std::string all = pane.selected();
			report.check("the whole session can be selected",
				all.rfind("line 0\r\nline 1\r\n", 0) == 0
					&& all.find("line 29") != std::string::npos, std::to_string(all.size()));
		}

		static void checkCopyModeWords(Report& report) {
			CopyFixture pane(8, 5, "one two-three four\r\nfive");
			pane.type("g");
			std::string stops;
			for (int step = 0; step < 5; ++step) {
				pane.type("w");
				stops += pointText(pane.mode.cursor()) + " ";
			}

			report.check("words are walked over wrapped rows and stop at the last one",
				stops == "0:4 1:6 3:0 3:0 3:0 ", stops);

			pane.press(VK_LEFT, false, true);
			const GridPoint four = pane.mode.cursor();
			pane.press(VK_LEFT, false, true);
			report.check("and back again", samePoint(four, { 1, 6 })
				&& samePoint(pane.mode.cursor(), { 0, 4 }), pointText(pane.mode.cursor()));
		}

		static void checkCopyModeWideText(Report& report) {
			CopyFixture pane(10, 2, "a\xE6\xBC\xA2" "b");
			pane.press(VK_HOME);
			pane.press(VK_RIGHT);
			pane.press(VK_RIGHT);
			const GridPoint after = pane.mode.cursor();
			pane.press(VK_LEFT);
			report.check("a wide character is one step either way",
				samePoint(after, { 0, 3 }) && samePoint(pane.mode.cursor(), { 0, 1 }),
				pointText(after) + " " + pointText(pane.mode.cursor()));
		}

		static void checkCopyModeFollowsTheGrid(Report& report) {
			CopyFixture pane(20, 3, "one\r\ntwo\r\nthree\r\nfour\r\nfive");
			pane.type("gv");
			feedToScreen(pane.screen, "\r\nsix");
			pane.view.followOutput(pane.screen);
			pane.mode.followScreen(pane.screen, pane.view);
			report.check("output moves neither cursor nor selection",
				samePoint(pane.mode.cursor(), { 0, 0 }) && pane.selected() == "o",
				pane.selected());

			feedToScreen(pane.screen, "\x1b[H\x1b[2J\x1b[3J");
			pane.view.followOutput(pane.screen);
			pane.mode.followScreen(pane.screen, pane.view);
			report.check("cleared history takes the selection with it",
				pane.mode.mark() == CopyMark::None && !pane.view.hasSelection()
					&& pane.mode.cursor().row < pane.screen.totalRows(), "");
		}

		static void checkCopyModeStartsAtTheSelection(Report& report) {
			Screen screen(20, 3);
			feedToScreen(screen, "alpha beta gamma");
			TerminalView view;
			view.selectWord({ 0, 7 }, screen);

			CopyMode mode;
			mode.enter(screen, view);
			mode.typeCharacter(U'w', screen, view);
			report.check("copy mode goes on with what the mouse or a search selected",
				view.selectedText(screen) == "beta g", view.selectedText(screen));
		}

		static void checkCopyModeLeavesOtherKeys(Report& report) {
			CopyFixture pane(20, 3, "alpha");
			KeyPress alt;
			alt.virtual_key = VK_LEFT;
			alt.alt         = true;
			report.check("keys the mode has no use for are passed on",
				pane.press('T', false, true) == CopyStep::Ignored
					&& pane.press('X') == CopyStep::Ignored && pane.type("x") == CopyStep::Ignored
					&& pane.press(VK_UP, true, true) == CopyStep::Ignored
					&& pane.mode.pressKey(alt, pane.screen, pane.view) == CopyStep::Ignored, "");
			report.check("the corner names the keys only where they fit",
				pane.mode.caption(80).find(L"Enter copies") != std::wstring::npos
					&& pane.mode.caption(20) == L"copy mode", "");
		}

		static void checkCopyModeInTheMenu(Report& report) {
			Config config;
			const MenuLists lists;
			HMENU menu = buildTerminalMenu(config, lists, false, false);

			bool offered = false;
			for (int at = 0; at < ::GetMenuItemCount(menu); ++at) {
				const int command = static_cast<int>(::GetMenuItemID(menu, at));
				offered = offered || menuChoiceFor(command, lists).action == MenuAction::CopyMode;
			}

			::DestroyMenu(menu);
			report.check("the menu offers copy mode", offered, "");
		}

	} /* namespace test */

	void runSelectionChecks(test::Report& report) {
		test::checkPressMeaning(report);
		test::checkEdgeScrolling(report);
		test::checkGrowing(report);
		test::checkGrowingFromAClick(report);
		test::checkRectangle(report);
		test::checkSelectionFollowsDroppedRows(report);
		test::checkPinnedView(report);
		test::checkCopyModeSelects(report);
		test::checkCopyModeShapes(report);
		test::checkCopyModeEnds(report);
		test::checkCopyModeScrolls(report);
		test::checkCopyModeWords(report);
		test::checkCopyModeWideText(report);
		test::checkCopyModeFollowsTheGrid(report);
		test::checkCopyModeStartsAtTheSelection(report);
		test::checkCopyModeLeavesOtherKeys(report);
		test::checkCopyModeInTheMenu(report);
	}

} /* namespace wbshterm */
