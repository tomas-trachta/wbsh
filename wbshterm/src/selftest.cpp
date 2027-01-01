/**
 * @file selftest.cpp
 * @brief Golden grid checks plus a live round trip through the pty.
 */

#include "selftest.h"

#include "selftest_internal.h"

#include "charwidth.h"
#include "config.h"
#include "fetch.h"
#include "font.h"
#include "history.h"
#include "keymap.h"
#include "menu.h"
#include "pane_tree.h"
#include "picker.h"
#include "script.h"
#include "scrollbar.h"
#include "search.h"
#include "titlebar.h"
#include "view.h"
#include "session.h"
#include "sysinfo.h"
#include "utf8.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <thread>

namespace wbshterm {

	namespace test {

		void Report::check(const std::string& name, bool passed, const std::string& detail) {
			text_ += passed ? "ok   " : "FAIL ";
			text_ += name;
			text_ += "\n";

			if (passed) return;

			++failures_;
			if (detail.empty()) return;

			text_ += "     ";
			text_ += detail;
			text_ += "\n";
		}

		std::string feedToScreen(Screen& screen, const std::string& bytes) {
			VtParser parser(screen);
			parser.consume(bytes.data(), bytes.size());
			return screen.toText();
		}

		static std::size_t countOccurrences(const std::string& haystack,
				const std::string& needle) {
			std::size_t count = 0;
			for (std::size_t at = haystack.find(needle); at != std::string::npos;
					at = haystack.find(needle, at + needle.size())) {
				++count;
			}

			return count;
		}

		std::string firstLine(const std::string& text) {
			const std::size_t end = text.find('\n');
			return end == std::string::npos ? text : text.substr(0, end);
		}

		static void checkPlainText(Report& report) {
			Screen screen(20, 3);
			const std::string grid = feedToScreen(screen, "hello");
			report.check("plain text lands in row 0", firstLine(grid) == "hello", firstLine(grid));
		}

		static void checkCursorMotion(Report& report) {
			Screen screen(20, 3);
			const std::string grid = feedToScreen(screen, "abc\x1b[2;5Hxy");
			report.check("CUP moves the cursor", firstLine(grid) == "abc"
				&& grid.find("\n    xy\n") != std::string::npos, grid);
		}

		static void checkEraseInLine(Report& report) {
			Screen screen(10, 2);
			const std::string grid = feedToScreen(screen, "abcdef\x1b[4G\x1b[K");
			report.check("EL clears from the cursor", firstLine(grid) == "abc", firstLine(grid));
		}

		static void checkShiftInTakesACell(Report& report) {
			Screen screen(10, 2);
			const std::string grid = feedToScreen(screen, "\x1b[1;3H\x0f\x08s");
			report.check("SI takes a cell the way conhost's buffer does",
				firstLine(grid) == "  s", firstLine(grid));
		}

		static void checkShiftInIsZeroWidthWithoutGlyphs(Report& report) {
			Screen screen(10, 2);
			screen.setControlGlyphs(false);
			const std::string grid = feedToScreen(screen, "\x1b[1;3H\x0f\x08s");
			report.check("SI is zero width once control glyphs are off",
				firstLine(grid) == " s", firstLine(grid));
		}

		static void checkWrapAndScroll(Report& report) {
			Screen screen(4, 2);
			const std::string grid = feedToScreen(screen, "aaaabbbbcccc");
			report.check("wrapping scrolls the grid", grid == "bbbb\ncccc\n", grid);
		}

		static void checkSgrColors(Report& report) {
			Screen screen(10, 1);
			feedToScreen(screen, "\x1b[31mR\x1b[1;32mG\x1b[0mP");

			const bool red_is_red = screen.cell(0, 0).foreground == (kPaletteColor | 1u);
			const bool green_is_bold = (screen.cell(0, 1).attributes & kAttrBold) != 0
				&& screen.cell(0, 1).foreground == (kPaletteColor | 2u);
			const bool reset_clears = screen.cell(0, 2).foreground == kDefaultColor
				&& screen.cell(0, 2).attributes == kAttrNone;

			report.check("SGR keeps indexed colours as palette slots",
				red_is_red && green_is_bold, "");
			report.check("SGR 0 resets the pen", reset_clears, "");
		}

		static void checkTruecolorAndOsc(Report& report) {
			Screen screen(10, 1);
			feedToScreen(screen, "\x1b]0;my title\a\x1b[38;2;10;20;30mX");

			report.check("OSC 0 sets the title", screen.title() == "my title", screen.title());
			report.check("SGR 38;2 sets rgb", screen.cell(0, 0).foreground == 0x0A141E, "");
		}

		static void checkUtf8(Report& report) {
			Screen screen(10, 1);
			feedToScreen(screen, "a\xC3\xA9z");

			const bool decoded = screen.cell(0, 0).code == U'a'
				&& screen.cell(0, 1).code == 0xE9
				&& screen.cell(0, 2).code == U'z';
			report.check("UTF-8 sequences decode to one cell", decoded, "");
		}

		static void checkSplitSequence(Report& report) {
			Screen screen(10, 2);
			VtParser parser(screen);

			const std::string first = "ab\x1b[2;";
			const std::string second = "3Hz";
			parser.consume(first.data(), first.size());
			parser.consume(second.data(), second.size());

			const std::string grid = screen.toText();
			report.check("a sequence split across reads still applies",
				grid == "ab\n  z\n", grid);
		}

		static void checkInsertDelete(Report& report) {
			Screen screen(10, 1);
			const std::string grid = feedToScreen(screen, "abcdef\x1b[3G\x1b[2P");
			report.check("DCH deletes characters", firstLine(grid) == "abef", firstLine(grid));
		}

		class RecordingResponder : public VtResponder {
		public:
			void vtRespond(const std::string& bytes) override { replies += bytes; }

			std::string replies;
		};

		static void checkQueryReplies(Report& report) {
			Screen screen(80, 24);
			RecordingResponder responder;
			screen.setResponder(&responder);

			feedToScreen(screen, "\x1b[c");
			report.check("DA1 is answered", responder.replies == "\x1b[?1;2c", responder.replies);

			responder.replies.clear();
			feedToScreen(screen, "\x1b[>c");
			report.check("DA2 is answered", responder.replies == "\x1b[>0;10;1c",
				responder.replies);

			responder.replies.clear();
			feedToScreen(screen, "\x1b[3;7H\x1b[6n");
			report.check("CPR reports the cursor position",
				responder.replies == "\x1b[3;7R", responder.replies);
		}

		static void checkSynchronizedOutput(Report& report) {
			Screen screen(80, 24);
			RecordingResponder responder;
			screen.setResponder(&responder);

			feedToScreen(screen, "\x1b[?2026h");
			const bool begun = screen.synchronizedOutput();

			feedToScreen(screen, "\x1b[?2026$p");
			const bool reported_set = responder.replies == "\x1b[?2026;1$y";

			responder.replies.clear();
			feedToScreen(screen, "\x1b[?2026l\x1b[?2026$p");
			const bool ended = !screen.synchronizedOutput()
				&& responder.replies == "\x1b[?2026;2$y";

			responder.replies.clear();
			feedToScreen(screen, "\x1b[?9999$p");
			const bool unknown = responder.replies == "\x1b[?9999;0$y";

			report.check("DECSET 2026 marks a frame as mid-update", begun, "");
			report.check("DECRQM reports synchronized output as set", reported_set,
				responder.replies);
			report.check("DECRST 2026 ends the frame and reports reset", ended, "");
			report.check("DECRQM reports an unknown mode as unrecognised", unknown,
				responder.replies);
		}

		static void checkScrollbackKeepsLines(Report& report) {
			Screen screen(10, 2);
			feedToScreen(screen, "one\r\ntwo\r\nthree\r\n");

			const bool kept = screen.scrollbackRows() == 2 && screen.totalRows() == 4;
			const bool oldest_first = screen.cellAt(0, 0).code == U'o'
				&& screen.cellAt(1, 0).code == U't'
				&& screen.cellAt(2, 0).code == U't';

			report.check("lines that scroll off are kept as scrollback", kept,
				std::to_string(screen.scrollbackRows()));
			report.check("scrollback reads oldest first", oldest_first, "");
		}

		static void checkEraseSavedLinesDropsScrollback(Report& report) {
			Screen screen(10, 2);
			feedToScreen(screen, "\x1b]633;A\x07one\r\ntwo\r\nthree\r\n\x1b]633;A\x07");

			TerminalView view;
			view.followOutput(screen);
			view.scrollBy(2, screen);
			const int history_before = screen.scrollbackRows();
			const std::size_t blocks_before = screen.commandBlocks().size();

			feedToScreen(screen, "\x1b[H\x1b[2J\x1b[3J");
			view.followOutput(screen);

			const bool forgotten = history_before == 2 && screen.scrollbackRows() == 0
				&& screen.totalRows() == screen.rows();
			const bool blocks_follow = blocks_before == 2
				&& screen.commandBlocks().size() == 1
				&& screen.commandBlocks().front().prompt_row == 0;

			report.check("ED 3 forgets the scrollback", forgotten,
				std::to_string(screen.scrollbackRows()));
			report.check("ED 3 drops the command blocks that went with it", blocks_follow,
				std::to_string(screen.commandBlocks().size()));
			report.check("a view scrolled into cleared history returns to the bottom",
				view.scrollOffset() == 0, std::to_string(view.scrollOffset()));
		}

		// ConPTY never forwards ED 3, so the shell asks over OSC 1337 as
		// well; both spellings have to end up in the same place.
		static void checkScrollbackClearRequest(Report& report) {
			Screen screen(10, 2);
			feedToScreen(screen, "one\r\ntwo\r\nthree\r\n");
			const int history_before = screen.scrollbackRows();

			feedToScreen(screen, "\x1b]1337;clear;scrollback\a");
			const bool forgotten = history_before == 2 && screen.scrollbackRows() == 0;
			const bool grid_kept = screen.toText().find("three") != std::string::npos;

			report.check("a scrollback clear request forgets the history", forgotten,
				std::to_string(screen.scrollbackRows()));
			report.check("a scrollback clear request leaves the grid alone", grid_kept,
				screen.toText());
		}

		static void checkAltScreenKeepsHistory(Report& report) {
			Screen screen(10, 2);
			feedToScreen(screen, "shell\r\noutput\r\n");
			const int before = screen.scrollbackRows();

			feedToScreen(screen, "\x1b[?1049hfull\r\nscreen\r\nmore\r\n");
			const bool on_alt = screen.onAltScreen();
			const bool no_new_history = screen.scrollbackRows() == before;

			feedToScreen(screen, "\x1b[?1049l");
			const bool restored = !screen.onAltScreen()
				&& screen.toText().find("output") != std::string::npos;

			report.check("the alt screen is a separate grid", on_alt, "");
			report.check("the alt screen records no scrollback", no_new_history, "");
			report.check("leaving the alt screen restores what was under it", restored,
				screen.toText());
		}

		static void checkViewScrolling(Report& report) {
			Screen screen(10, 2);
			feedToScreen(screen, "one\r\ntwo\r\nthree\r\nfour\r\n");

			TerminalView view;
			view.followOutput(screen);
			const bool starts_at_bottom = view.topRow(screen) == screen.totalRows() - screen.rows();

			view.scrollBy(2, screen);
			const bool scrolled = view.topRow(screen) == screen.totalRows() - screen.rows() - 2;

			view.scrollBy(100, screen);
			const bool clamped = view.topRow(screen) == 0;

			view.scrollToBottom(screen);
			const bool returned = view.scrollOffset() == 0;

			report.check("the view starts at the bottom", starts_at_bottom, "");
			report.check("scrolling back moves the top row", scrolled, "");
			report.check("scrolling stops at the oldest line", clamped, "");
			report.check("the view can return to the bottom", returned, "");
		}

		static void checkTypingRepaintsOnlyAChangedView(Report& report) {
			Screen screen(10, 2);
			feedToScreen(screen, "one\r\ntwo\r\nthree\r\nfour\r\n");

			TerminalView view;
			view.followOutput(screen);
			const bool idle = view.returnToTyping(screen);

			view.scrollBy(2, screen);
			const bool scrolled = view.returnToTyping(screen);
			const bool at_bottom = view.scrollOffset() == 0;

			view.beginSelection(GridPoint{ 0, 0 });
			view.extendSelection(GridPoint{ 0, 2 });
			const bool selected = view.returnToTyping(screen);
			const bool cleared = !view.hasSelection();

			report.check("typing at the prompt changes nothing in the view", !idle, "");
			report.check("typing in a scrolled view returns it and says so",
				scrolled && at_bottom, "");
			report.check("typing over a selection drops it and says so",
				selected && cleared, "");
			report.check("the next key changes nothing again", !view.returnToTyping(screen), "");
		}

		static void checkScrolledViewHoldsStill(Report& report) {
			Screen screen(10, 2);
			VtParser parser(screen);
			const std::string first = "one\r\ntwo\r\nthree\r\n";
			parser.consume(first.data(), first.size());

			TerminalView view;
			view.followOutput(screen);
			view.scrollBy(1, screen);
			const int looking_at = view.topRow(screen);

			const std::string more = "four\r\nfive\r\n";
			parser.consume(more.data(), more.size());
			view.followOutput(screen);

			report.check("new output does not slide the text being read",
				view.topRow(screen) == looking_at, std::to_string(view.topRow(screen)));
		}

		static ScrollbarFrame testScrollbarFrame() {
			ScrollbarFrame frame;
			frame.bounds      = D2D1::RectF(0.0f, 0.0f, 300.0f, 220.0f);
			frame.padding     = 10.0f;
			frame.cell_height = 100.0f;
			return frame;
		}

		static void checkScrollbarFollowsTheView(Report& report) {
			Screen screen(10, 2);
			TerminalView view;
			const ScrollbarFrame frame = testScrollbarFrame();

			feedToScreen(screen, "one\r\n");
			view.followOutput(screen);
			const bool absent = !scrollbarShape(frame, screen, view).present;

			feedToScreen(screen, "two\r\nthree\r\n");
			view.followOutput(screen);
			const ScrollbarShape at_bottom = scrollbarShape(frame, screen, view);
			const bool half_high = at_bottom.present
				&& thumbHeight(at_bottom) == 100.0f
				&& at_bottom.thumb.bottom == at_bottom.track.bottom
				&& at_bottom.track.right <= frame.bounds.right;

			view.scrollBy(2, screen);
			const ScrollbarShape at_top = scrollbarShape(frame, screen, view);
			const bool risen = at_top.thumb.top == at_top.track.top;

			const bool round_trip = rowForThumbTop(at_top, at_top.track.top, screen) == 0
				&& rowForThumbTop(at_top, at_top.track.top + 100.0f, screen) == 2
				&& rowForThumbTop(at_top, at_top.track.top + 49.0f, screen) == 1;

			report.check("no scrollbar without history", absent, "");
			report.check("the thumb spans the visible share of the buffer", half_high, "");
			report.check("scrolling to the oldest line lifts the thumb to the top", risen, "");
			report.check("a thumb position maps back to its top row", round_trip, "");
		}

		static void checkGrownGridRestsOnItsText(Report& report) {
			Screen screen(20, 3);
			feedToScreen(screen, "one\r\ntwo\r\nthree\r\nfour\r\n");

			TerminalView view;
			view.followOutput(screen);
			screen.resize(20, 6);
			view.followOutput(screen);

			report.check("a grown grid rests with history over its blank rows",
				view.topRow(screen) == 0, std::to_string(view.topRow(screen)));

			const ScrollbarFrame frame = testScrollbarFrame();
			report.check("no scrollbar while everything fits at rest",
				!scrollbarShape(frame, screen, view).present, "");

			view.scrollBy(1, screen);
			view.scrollToBottom(screen);
			report.check("typing returns the view to rest, not to the blank rows",
				view.topRow(screen) == 0, std::to_string(view.topRow(screen)));

			feedToScreen(screen, "five\r\nsix\r\nseven\r\n");
			view.followOutput(screen);
			report.check("a resting view follows the text as it fills the grid",
				view.topRow(screen) == 2 && view.scrollOffset() == 0,
				std::to_string(view.topRow(screen)));
		}

		static void checkScrollbarHitTesting(Report& report) {
			Screen screen(10, 2);
			TerminalView view;
			const ScrollbarFrame frame = testScrollbarFrame();

			feedToScreen(screen, "one\r\ntwo\r\nthree\r\n");
			view.followOutput(screen);
			const ScrollbarShape shape = scrollbarShape(frame, screen, view);

			const float x = (shape.track.left + shape.track.right) * 0.5f;
			const bool on_thumb = thumbHolds(shape, x, shape.thumb.top + 1.0f);
			const bool on_track = scrollbarHolds(shape, x, shape.track.top + 1.0f)
				&& !thumbHolds(shape, x, shape.track.top + 1.0f);
			const bool beside = !scrollbarHolds(shape, shape.track.left - 20.0f, shape.thumb.top);

			report.check("the thumb takes a press on it", on_thumb, "");
			report.check("the track above the thumb is the bar but not the thumb", on_track, "");
			report.check("text next to the bar is not the bar", beside, "");
		}

		static void checkSelectionText(Report& report) {
			Screen screen(20, 3);
			feedToScreen(screen, "hello world\r\nsecond line\r\n");

			TerminalView view;
			view.beginSelection({ 0, 0 });
			view.extendSelection({ 0, 4 });
			const std::string word = view.selectedText(screen);

			view.beginSelection({ 0, 6 });
			view.extendSelection({ 1, 5 });
			const std::string across = view.selectedText(screen);

			report.check("a selection yields its text", word == "hello", word);
			report.check("a selection spanning rows joins with a newline",
				across == "world\r\nsecond", across);
		}

		static void checkSelectionShape(Report& report) {
			Screen screen(20, 3);
			feedToScreen(screen, "alpha beta gamma\r\n");

			TerminalView view;
			view.selectWord({ 0, 8 }, screen);
			const std::string word = view.selectedText(screen);

			view.selectLine({ 0, 3 }, screen);
			const std::string line = view.selectedText(screen);

			view.beginSelection({ 0, 2 });
			view.extendSelection({ 0, 9 });
			const bool marks_cells = view.isSelected(0, 5) && !view.isSelected(0, 12)
				&& !view.isSelected(1, 5);

			view.clearSelection();

			report.check("double click selects a word", word == "beta", word);
			report.check("triple click selects the line, trimmed",
				line == "alpha beta gamma", line);
			report.check("selection covers the cells between its ends", marks_cells, "");
			report.check("a cleared selection yields nothing",
				view.selectedText(screen).empty(), "");
		}

		static void checkCharacterWidths(Report& report) {
			const bool narrow = characterWidth(U'a') == 1 && characterWidth(U'~') == 1;
			const bool wide = characterWidth(0x4E2D) == 2 && characterWidth(0x1F680) == 2
				&& characterWidth(0xFF21) == 2;
			const bool zero = characterWidth(0x0301) == 0 && characterWidth(0xFE0F) == 0;

			report.check("latin text is one cell wide", narrow, "");
			report.check("CJK and emoji are two cells wide", wide, "");
			report.check("combining marks take no cell", zero, "");
		}

		static void checkWideCharactersTakeTwoCells(Report& report) {
			Screen screen(10, 2);
			feedToScreen(screen, "a\xE4\xB8\xAD" "b");

			const bool lead = (screen.cell(0, 1).attributes & kAttrWide) != 0;
			const bool tail = (screen.cell(0, 2).attributes & kAttrWideTail) != 0;
			const bool after = screen.cell(0, 3).code == U'b';

			report.check("a wide character claims two cells", lead && tail, "");
			report.check("text after a wide character lands past it", after, "");
		}

		static void checkResizeKeepsContent(Report& report) {
			Screen screen(20, 4);
			feedToScreen(screen, "first\r\nsecond\r\nthird\r\n");

			screen.resize(20, 3);
			const std::string shrunk = screen.toText();

			screen.resize(30, 6);
			const std::string grown = screen.toText();

			report.check("shrinking keeps the text that fits",
				shrunk.find("third") != std::string::npos, shrunk);
			report.check("growing keeps the text already there",
				grown.find("second") != std::string::npos
				&& grown.find("third") != std::string::npos, grown);
			report.check("rows pushed off by a resize become scrollback",
				screen.scrollbackRows() > 0, std::to_string(screen.scrollbackRows()));
		}

		static std::string absoluteRowText(const Screen& screen, int row) {
			std::string text;
			for (int column = 0; column < screen.columns(); ++column) {
				const char32_t code = screen.cellAt(row, column).code;
				text.push_back(code < 0x80 ? static_cast<char>(code) : '?');
			}

			while (!text.empty() && text.back() == ' ') text.pop_back();
			return text;
		}

		static std::string everyRowJoined(const Screen& screen) {
			std::string text;
			for (int row = 0; row < screen.totalRows(); ++row) {
				text += absoluteRowText(screen, row);
			}
			return text;
		}

		static std::string rowsContaining(const Screen& screen, const std::string& needle) {
			std::string text;
			for (int row = 0; row < screen.totalRows(); ++row) {
				const std::string line = absoluteRowText(screen, row);
				if (line.find(needle) == std::string::npos) continue;

				text += std::to_string(row) + ": " + line + "\n";
			}

			return text;
		}

		static bool someRowIsExactly(const Screen& screen, const std::string& wanted) {
			for (int row = 0; row < screen.totalRows(); ++row) {
				if (absoluteRowText(screen, row) == wanted) return true;
			}

			return false;
		}

		static std::vector<Cell> cellsOf(const std::string& text) {
			std::vector<Cell> cells;
			for (const char letter : text) {
				Cell cell;
				cell.code = static_cast<char32_t>(letter);
				cells.push_back(cell);
			}

			return cells;
		}

		static std::string storeRowText(const HistoryStore& store, int row) {
			std::string text;
			for (int column = 0; column < store.columns(); ++column) {
				text.push_back(static_cast<char>(store.cellAt(row, column).code));
			}

			while (!text.empty() && text.back() == ' ') text.pop_back();
			return text;
		}

		static void checkHistoryStoreRoundTrip(Report& report) {
			HistoryStore store;
			store.setColumns(10);

			std::vector<std::vector<Cell>> lines;
			lines.push_back(cellsOf("first"));
			lines.push_back(cellsOf("a line longer than ten"));
			lines.push_back(cellsOf("third"));
			const bool stored = store.append(lines);

			report.check("history goes to disk", stored && store.bytesOnDisk() > 0,
				std::to_string(store.bytesOnDisk()));
			report.check("stored lines wrap to the store's width", store.rows() == 5,
				std::to_string(store.rows()));
			report.check("a stored row reads back from disk",
				storeRowText(store, 0) == "first" && storeRowText(store, 1) == "a line lon"
					&& storeRowText(store, 3) == "en" && storeRowText(store, 4) == "third",
				storeRowText(store, 1) + "|" + storeRowText(store, 3));

			store.setColumns(30);
			report.check("a new width recounts the rows without reading the file",
				store.rows() == 3 && storeRowText(store, 1) == "a line longer than ten",
				std::to_string(store.rows()));

			const HistoryLocation where = store.locate(2);
			report.check("a row locates its line and back",
				where.line == 2 && where.offset == 0 && store.rowOf(where) == 2,
				std::to_string(where.line));

			store.releaseCache();
			report.check("released history reads back again", storeRowText(store, 2) == "third",
				storeRowText(store, 2));

			const int dropped = store.dropOldestChunk();
			report.check("dropping the oldest chunk forgets its rows",
				dropped == 3 && store.rows() == 0, std::to_string(dropped));
		}

		static std::vector<std::vector<Cell>> numberedChunk(int first, int count) {
			std::vector<std::vector<Cell>> lines;
			for (int index = first; index < first + count; ++index) {
				lines.push_back(cellsOf("row-" + std::to_string(index)));
			}

			return lines;
		}

		static void appendWithinLimit(HistoryStore& store, int chunk, std::uint64_t limit) {
			store.append(numberedChunk(chunk * 50, 50));
			while (store.bytesOnDisk() > limit) {
				if (store.dropOldestChunk() == 0) break;
			}
		}

		static void checkHistoryFileReusesDroppedSpace(Report& report) {
			HistoryStore store;
			store.setColumns(20);

			const std::uint64_t limit = 20000;
			std::uint64_t largest = 0;
			for (int chunk = 0; chunk < 400; ++chunk) {
				appendWithinLimit(store, chunk, limit);
				largest = std::max(largest, store.fileBytes());
			}

			report.check("the history file stays near its byte limit",
				largest > 0 && largest <= 2 * limit + 4096, std::to_string(largest));
			report.check("history written over freed space reads back",
				storeRowText(store, store.rows() - 1) == "row-19999"
					&& storeRowText(store, store.rows() - 50) == "row-19950",
				storeRowText(store, store.rows() - 1));

			store.clear();
			report.check("clearing history empties the file", store.fileBytes() == 0,
				std::to_string(store.fileBytes()));
		}

		static void feedNumberedLines(Screen& screen, int count) {
			for (int index = 0; index < count; ++index) {
				feedToScreen(screen, "line-" + std::to_string(index) + "\r\n");
			}
		}

		static void checkOldRowsSwapOutToDisk(Report& report) {
			Screen screen(12, 2);
			screen.setScrollbackLimit(0);
			feedNumberedLines(screen, 1100);

			report.check("rows past the limit move to disk a chunk at a time",
				screen.coldRows() == 1024 && screen.scrollbackRows() == 1099,
				std::to_string(screen.coldRows()) + " " + std::to_string(screen.scrollbackRows()));
			report.check("swapped-out rows keep their place in history",
				absoluteRowText(screen, 0) == "line-0"
					&& absoluteRowText(screen, 1023) == "line-1023"
					&& absoluteRowText(screen, 1024) == "line-1024"
					&& absoluteRowText(screen, 1099) == "line-1099",
				absoluteRowText(screen, 0) + "|" + absoluteRowText(screen, 1024));

			screen.resize(5, 2);
			report.check("history on disk rewraps to a narrower width",
				absoluteRowText(screen, 0) == "line-" && absoluteRowText(screen, 1) == "0"
					&& absoluteRowText(screen, 2) == "line-",
				absoluteRowText(screen, 0) + "|" + absoluteRowText(screen, 1));

			screen.resize(12, 2);
			report.check("and back to one row each when widened again",
				screen.coldRows() == 1024 && absoluteRowText(screen, 1023) == "line-1023",
				std::to_string(screen.coldRows()));

			screen.releaseColdHistory();
			report.check("clearing history empties the disk too",
				(feedToScreen(screen, "\x1b[3J"), screen.coldRows() == 0
					&& screen.scrollbackRows() == 0),
				std::to_string(screen.coldRows()));
		}

		static void checkCommandBlocksFollowSwappedRows(Report& report) {
			Screen screen(12, 2);
			screen.setScrollbackLimit(0);
			feedToScreen(screen, "\x1b]633;A\x07$ early\r\n");
			feedNumberedLines(screen, 1100);

			const std::vector<CommandBlock>& blocks = screen.commandBlocks();
			report.check("a command block still points at its prompt on disk",
				blocks.size() == 1 && blocks[0].prompt_row == 0
					&& absoluteRowText(screen, blocks[0].prompt_row) == "$ early",
				blocks.empty() ? "no block" : std::to_string(blocks[0].prompt_row));

			screen.resize(5, 2);
			report.check("and follows it through a rewrap of disk history",
				blocks.size() == 1 && absoluteRowText(screen, blocks[0].prompt_row) == "$ ear",
				blocks.empty() ? "no block" : absoluteRowText(screen, blocks[0].prompt_row));
		}

		static void typeInto(SearchBox& search, const std::string& text) {
			for (const char letter : text) search.typeCharacter(static_cast<wchar_t>(letter));
		}

		static void checkSearchReachesDiskHistory(Report& report) {
			Screen screen(12, 2);
			screen.setScrollbackLimit(0);
			feedNumberedLines(screen, 1100);

			TerminalView view;
			view.followOutput(screen);

			SearchBox search;
			search.open();
			typeInto(search, "LINE-0");

			SearchHit hit;
			const bool found = search.find(screen, view, true, hit);
			report.check("search finds a line that lives on disk, case aside",
				found && hit.row == 0 && hit.column == 0 && hit.end_row == 0 && hit.end_column == 5,
				std::to_string(hit.row));

			search.backspace();
			typeInto(search, "42");
			const bool newest = search.find(screen, view, true, hit) && hit.row == 429;
			const bool older  = search.find(screen, view, true, hit) && hit.row == 428;
			const bool newer  = search.find(screen, view, false, hit) && hit.row == 429;
			report.check("repeated finds walk older, then newer again", newest && older && newer,
				std::to_string(hit.row));

			search.backspace();
			search.backspace();
			typeInto(search, "nowhere");
			const bool missed = !search.find(screen, view, true, hit);
			report.check("a miss says so in the caption",
				missed && search.caption(screen).find(L"no match") != std::wstring::npos, "");
		}

		static void checkSearchCrossesSoftWraps(Report& report) {
			Screen screen(10, 4);
			feedToScreen(screen, "abcdefghijklmnop\r\nshort\r\n");

			TerminalView view;
			view.followOutput(screen);

			SearchBox search;
			search.open();
			typeInto(search, "IJKL");

			SearchHit hit;
			const bool found = search.find(screen, view, true, hit);
			report.check("a match running across a soft wrap is found",
				found && hit.row == 0 && hit.column == 8
					&& hit.end_row == 1 && hit.end_column == 1,
				std::to_string(hit.row) + ":" + std::to_string(hit.column) + "-"
					+ std::to_string(hit.end_row) + ":" + std::to_string(hit.end_column));

			search.backspace();
			search.backspace();
			search.backspace();
			search.backspace();
			typeInto(search, "pshort");
			report.check("a hard line end stops a match", !search.find(screen, view, true, hit),
				"");
		}

		static void checkSearchFoldsCaseBeyondAscii(Report& report) {
			report.check("case folding covers more than ASCII",
				foldCase(U'\u010C') == U'\u010D' && foldCase(U'\u0160') == U'\u0161'
					&& foldCase(U'\u03A3') == U'\u03C3' && foldCase(U'\u03C2') == U'\u03C3'
					&& foldCase(U'Q') == U'q' && foldCase(U'7') == U'7',
				std::to_string(static_cast<unsigned>(foldCase(U'\u010C'))));

			Screen screen(20, 2);
			feedToScreen(screen, "\xC4\x8C" "E\xC5\xA0TINA\r\n");

			TerminalView view;
			view.followOutput(screen);

			SearchBox search;
			search.open();
			search.typeCharacter(U'\u010D');
			typeInto(search, "e");
			search.typeCharacter(U'\u0161');

			SearchHit hit;
			report.check("a search for lowercase Czech finds it in capitals",
				search.find(screen, view, true, hit) && hit.row == 0 && hit.end_column == 2,
				std::to_string(hit.end_column));
		}

		static SearchStep stepUntilDone(SearchBox& search, const Screen& screen,
				const TerminalView& view, SearchHit& hit) {
			SearchStep result = SearchStep::kPending;
			for (int slice = 0; slice < 100000 && result == SearchStep::kPending; ++slice) {
				result = search.step(screen, view, std::chrono::milliseconds(0), hit);
			}

			return result;
		}

		static void checkSearchRunsInSlices(Report& report) {
			Screen screen(12, 2);
			feedNumberedLines(screen, 600);

			TerminalView view;
			view.followOutput(screen);

			SearchBox search;
			search.open();
			typeInto(search, "line-3");
			search.start(screen, view, true);

			SearchHit hit;
			const SearchStep first = search.step(screen, view, std::chrono::milliseconds(0), hit);
			const bool says_so = search.caption(screen).find(L"searching") != std::wstring::npos;
			report.check("a slice with no time left hands back a running search",
				first == SearchStep::kPending && search.searching() && says_so,
				narrowUtf16(search.caption(screen)));

			search.cancel();
			report.check("a cancelled search stops",
				!search.searching()
					&& search.step(screen, view, std::chrono::milliseconds(0), hit)
						== SearchStep::kMissed,
				"");

			search.start(screen, view, true);
			report.check("sliced, the search still lands on the newest match",
				stepUntilDone(search, screen, view, hit) == SearchStep::kFound && hit.row == 399,
				std::to_string(hit.row));
		}

		static void checkSearchFollowsForgottenRows(Report& report) {
			Screen screen(12, 2);
			screen.setScrollbackLimit(0);
			screen.setHistoryDiskLimit(1);
			feedNumberedLines(screen, 1000);

			TerminalView view;
			view.followOutput(screen);

			SearchBox search;
			search.open();
			typeInto(search, "line-1100");
			search.start(screen, view, false);

			SearchHit hit;
			search.step(screen, view, std::chrono::milliseconds(0), hit);
			for (int index = 1000; index < 1200; ++index) {
				feedToScreen(screen, "line-" + std::to_string(index) + "\r\n");
			}

			const SearchStep result = stepUntilDone(search, screen, view, hit);
			report.check("rows dropped from history are counted", screen.forgottenRows() == 1024,
				std::to_string(screen.forgottenRows()));
			report.check("a running search follows rows dropped from history",
				result == SearchStep::kFound && absoluteRowText(screen, hit.row) == "line-1100",
				std::to_string(hit.row));
		}

		static void checkResizeRewrapsLongLines(Report& report) {
			Screen screen(10, 4);
			feedToScreen(screen, "abcdefghijklmnop\r\n");

			screen.resize(20, 4);
			const std::string widened = screen.toText();
			report.check("widening joins a wrapped line back together",
				widened == "abcdefghijklmnop\n\n\n\n", widened);

			screen.resize(6, 4);
			const std::string narrowed = screen.toText();
			report.check("narrowing wraps a long line across rows",
				narrowed == "abcdef\nghijkl\nmnop\n\n", narrowed);
			report.check("the cursor follows its line through a rewrap",
				screen.cursor().row == 3 && screen.cursor().column == 0,
				std::to_string(screen.cursor().row));
		}

		static void checkResizeRewrapsScrollback(Report& report) {
			Screen screen(10, 2);
			feedToScreen(screen, "abcdefghijklmnop\r\nsecond\r\nthird\r\n");

			screen.resize(20, 2);
			report.check("widening rewraps scrollback too",
				screen.scrollbackRows() == 2 && absoluteRowText(screen, 0) == "abcdefghijklmnop"
					&& absoluteRowText(screen, 1) == "second",
				absoluteRowText(screen, 0) + "|" + absoluteRowText(screen, 1));

			screen.resize(4, 2);
			report.check("narrowing pushes what no longer fits into scrollback",
				screen.scrollbackRows() == 7 && absoluteRowText(screen, 4) == "seco"
					&& absoluteRowText(screen, 6) == "thir" && screen.toText() == "d\n\n",
				std::to_string(screen.scrollbackRows()) + " " + screen.toText());

			screen.resize(20, 2);
			report.check("widening rejoins history but never across the console's top row",
				screen.scrollbackRows() == 3 && absoluteRowText(screen, 0) == "abcdefghijklmnop"
					&& absoluteRowText(screen, 1) == "second"
					&& absoluteRowText(screen, 2) == "thir" && screen.toText() == "d\n\n",
				std::to_string(screen.scrollbackRows()) + " " + absoluteRowText(screen, 0));
		}

		static void checkRewrapKeepsWrapsInsideSpaces(Report& report) {
			Screen screen(8, 12);
			feedToScreen(screen, "abc     xyz\r\n");

			screen.resize(20, 12);
			report.check("a line that wrapped inside a run of spaces is joined back",
				firstLine(screen.toText()) == "abc     xyz", screen.toText());

			for (const int columns : { 4, 6, 9, 20 }) screen.resize(columns, 12);
			report.check("a grid line survives a drag through several widths",
				firstLine(screen.toText()) == "abc     xyz", screen.toText());
		}

		static void checkDragKeepsHistoryLinesWhole(Report& report) {
			Screen screen(8, 3);
			feedToScreen(screen, "abc     xyz\r\none\r\ntwo\r\nthree\r\nfour\r\n");

			for (const int columns : { 4, 6, 9, 20 }) screen.resize(columns, 3);
			report.check("a history line survives a drag through several widths",
				absoluteRowText(screen, 0) == "abc     xyz" && absoluteRowText(screen, 1) == "one",
				absoluteRowText(screen, 0) + "|" + absoluteRowText(screen, 1));
		}

		static std::string gridAsRepaint(const Screen& screen) {
			std::string bytes = "\x1b[H";
			for (int row = 0; row < screen.rows(); ++row) {
				std::string text;
				for (int column = 0; column < screen.columns(); ++column) {
					const char32_t code = screen.cell(row, column).code;
					text.push_back(code < 0x80 ? static_cast<char>(code) : '?');
				}

				while (!text.empty() && text.back() == ' ') text.pop_back();
				bytes += text + "\x1b[K";
				if (row + 1 < screen.rows()) bytes += "\r\n";
			}

			return bytes;
		}

		static void checkLineCutAtTheConsoleTopRowRejoins(Report& report) {
			Screen screen(32, 4);
			feedToScreen(screen, "drag-c 1 trach trach   11022336 2026-09-25 21:17 wbsh.pdb\r\n"
				"pad-one\r\npad-two\r\n");

			for (const int columns : { 13, 32, 132 }) {
				screen.resize(columns, 4);
				feedToScreen(screen, gridAsRepaint(screen));
			}

			const std::string cut = rowsContaining(screen, "drag-c");
			feedToScreen(screen, "\r\ntail-one\r\ntail-two\r\ntail-three\r\n");
			screen.resize(120, 4);
			feedToScreen(screen, gridAsRepaint(screen));

			const std::string whole = "drag-c 1 trach trach   11022336 2026-09-25 21:17 wbsh.pdb";
			report.check("a line the console's top row cut in two rejoins once it scrolls off",
				someRowIsExactly(screen, whole),
				"before: " + cut + "after: " + rowsContaining(screen, "drag-c"));
		}

		static void checkGrowingRowsKeepsContentAtTheTop(Report& report) {
			Screen screen(20, 3);
			feedToScreen(screen, "one\r\ntwo\r\nthree\r\nfour\r\n");

			screen.resize(20, 6);
			report.check("growing keeps the grid where the console repaints it",
				screen.toText() == "three\nfour\n\n\n\n\n" && screen.cursor().row == 2
					&& screen.scrollbackRows() == 2,
				screen.toText());
		}

		static void checkResizeMovesCommandBlocks(Report& report) {
			Screen screen(10, 4);
			feedToScreen(screen, "abcdefghijklmnop\r\n\x1b]633;A\x07$ \r\n");

			screen.resize(20, 4);
			const std::vector<CommandBlock>& blocks = screen.commandBlocks();
			report.check("a command block follows its prompt through a rewrap",
				blocks.size() == 1 && blocks[0].prompt_row == 1
					&& absoluteRowText(screen, 1) == "$",
				blocks.empty() ? "no block" : std::to_string(blocks[0].prompt_row));
		}

		static void checkResizeOnAltScreenReflowsThePrimary(Report& report) {
			Screen screen(10, 3);
			feedToScreen(screen, "abc\r\nabcdefghijklmnop\r\n");
			feedToScreen(screen, "\x1b[?1049h");

			screen.resize(20, 3);
			report.check("the alt screen resizes to a blank grid",
				screen.toText() == "\n\n\n", screen.toText());

			feedToScreen(screen, "\x1b[?1049l");
			report.check("leaving the alt screen shows the rewrapped primary",
				firstLine(screen.toText()) == "abcdefghijklmnop", screen.toText());
		}

		static void checkThemesAreAvailable(Report& report) {
			Palette palette;
			const bool found = findBuiltInTheme("dracula", palette);
			const bool coloured = palette.background == 0x282A36 && palette.ansi[1] == 0xFF5555;
			const bool insensitive = findBuiltInTheme("Nord", palette);
			const bool missing = !findBuiltInTheme("no-such-theme", palette);

			report.check("built-in themes load by name", found && coloured, "");
			report.check("theme names ignore case", insensitive, "");
			report.check("an unknown theme is reported, not guessed", missing, "");
			report.check("several themes ship", builtInThemeNames().size() >= 8,
				std::to_string(builtInThemeNames().size()));
		}

		static void checkWindowSettings(Report& report, const Config& defaults,
				const Config& edited) {
			report.check("the remembered place and the full-screen key are configurable",
				defaults.window.remember && !edited.window.remember
					&& defaults.keyboard.full_screen == "f11"
					&& edited.keyboard.full_screen == "ctrl+f11", "");
		}

		static void checkSelectionSettings(Report& report, const SelectionSettings& defaults,
				const SelectionSettings& edited) {
			report.check("copying on select and with Ctrl+C is off until asked for",
				!defaults.copy_on_select && !defaults.ctrl_c_copies
					&& edited.copy_on_select && edited.ctrl_c_copies, "");
		}

		static void checkAttentionSettings(Report& report, const AttentionSettings& defaults,
				const AttentionSettings& edited) {
			const bool all_on = defaults.mark_tabs && defaults.flash_taskbar
				&& defaults.taskbar_progress && defaults.notifications
				&& defaults.long_command == 30;
			const bool all_off = !edited.mark_tabs && !edited.flash_taskbar
				&& !edited.taskbar_progress && !edited.notifications && edited.long_command == 5;
			report.check("each way of asking for attention can be turned off",
				all_on && all_off, "");
		}

		static void writeTestFile(const std::wstring& path, const std::string& text) {
			FILE* file = nullptr;
			if (_wfopen_s(&file, path.c_str(), L"wb") != 0 || file == nullptr) return;

			std::fwrite(text.data(), 1, text.size(), file);
			std::fclose(file);
		}

		static void checkConfigRoundTrip(Report& report, const std::wstring& directory) {
			const std::wstring path = directory + L"wbshterm-test.conf";
			if (!writeDefaultConfig(path)) {
				report.check("the default configuration file is written", false, "");
				return;
			}

			report.check("the default configuration file is written", true, "");

			Config config;
			std::string error;
			const bool loaded = loadConfig(path, config, error);
			report.check("the default file parses", loaded, error);

			writeTestFile(path,
				"[font]\nfamily = Consolas\nsize = 14\nantialias = grayscale\n"
				"[cursor]\nstyle = bar\nblink = false\n"
				"[window]\npadding = 24\nopacity = 0.85\nremember = false\n"
				"[keyboard]\nright_alt = meta\nnew_window = ctrl+shift+n\n"
				"full_screen = ctrl+f11\n"
				"[selection] # copying\ncopy_on_select = true   # at once\n"
				"ctrl_c_copies = true\n"
				"[links]\nnetwork_paths = true\n"
				"[attention]\nmark_tabs = false\nflash_taskbar = false\n"
				"taskbar_progress = false\nnotifications = false\nlong_command = 5\n"
				"[theme]\nname = nord\t# a theme\nforeground = #ABCDEF # text\n");

			Config edited;
			loadConfig(path, edited, error);

			const bool font = edited.font.family == L"Consolas" && edited.font.size == 14.0f;
			const bool cursor = edited.cursor.style == CursorStyle::Bar && !edited.cursor.blink;
			const bool window = edited.window.padding == 24 && edited.window.opacity > 0.84f
				&& edited.window.opacity < 0.86f;
			const bool theme = edited.palette.background == 0x2E3440
				&& edited.palette.foreground == 0xABCDEF;
			const bool keyboard = config.keyboard.right_alt == RightAltRole::AltGr
				&& edited.keyboard.right_alt == RightAltRole::Meta;
			const bool hotkey = config.keyboard.new_window == "ctrl+alt+t"
				&& edited.keyboard.new_window == "ctrl+shift+n";

			report.check("the font is configurable", font, "");
			report.check("text smoothing follows Windows unless the file says otherwise",
				config.font.antialias == TextAntialias::Auto
					&& edited.font.antialias == TextAntialias::Grayscale
					&& antialiasFrom("blurry", TextAntialias::ClearType)
						== TextAntialias::ClearType, "");
			report.check("the right Alt key defaults to AltGr and can be Meta", keyboard, "");
			report.check("the new-window hotkey is Ctrl+Alt+T unless the file says otherwise",
				hotkey, "");
			report.check("the cursor style and blink are configurable", cursor, "");
			report.check("padding and opacity are configurable", window, "");
			report.check("a theme applies and single colours override it", theme, "");
			checkWindowSettings(report, config, edited);
			checkSelectionSettings(report, config.selection, edited.selection);
			checkAttentionSettings(report, config.attention, edited.attention);

			_wremove(path.c_str());
		}

		// Every menu entry has to be reachable: walking the real menu is the
		// only way to know the ids the window will actually receive.
		static MenuChoice choiceFromMenu(HMENU menu, const std::wstring& label,
				const MenuLists& lists) {
			const int count = ::GetMenuItemCount(menu);
			for (int i = 0; i < count; ++i) {
				wchar_t text[128] = {};
				::GetMenuStringW(menu, static_cast<UINT>(i), text, 128, MF_BYPOSITION);

				HMENU child = ::GetSubMenu(menu, i);
				if (child != nullptr) {
					const MenuChoice found = choiceFromMenu(child, label, lists);
					if (found.action != MenuAction::None) return found;
					continue;
				}

				if (label == text) {
					return menuChoiceFor(static_cast<int>(::GetMenuItemID(menu,
						static_cast<UINT>(i))), lists);
				}
			}

			return MenuChoice();
		}

		static MenuLists menuListsFor(const std::vector<std::string>& themes) {
			MenuLists lists;
			lists.themes = themes;
			return lists;
		}

		// A colour written above the theme name must not be swallowed by it:
		static void checkThemeOverridesIgnoreOrder(Report& report,
				const std::wstring& directory) {
			const std::wstring path = directory + L"wbshterm-order.conf";

			FILE* file = nullptr;
			if (_wfopen_s(&file, path.c_str(), L"wb") != 0 || file == nullptr) {
				report.check("overrides work whatever order they are written in", false, "");
				return;
			}

			const char* text = "[theme]\nbackground = #7F0000\nansi1 = #010203\nname = nord\n";
			std::fwrite(text, 1, std::strlen(text), file);
			std::fclose(file);

			Config config;
			std::string error;
			loadConfig(path, config, error);

			const bool kept = config.palette.background == 0x7F0000
				&& config.palette.ansi[1] == 0x010203;
			const bool themed = config.palette.foreground == 0xD8DEE9;

			report.check("overrides work whatever order they are written in", kept, "");
			report.check("the named theme still fills in what was not overridden", themed, "");

			_wremove(path.c_str());
		}

		static bool writeTextFile(const std::wstring& path, const char* text) {
			FILE* file = nullptr;
			if (_wfopen_s(&file, path.c_str(), L"wb") != 0 || file == nullptr) return false;

			std::fwrite(text, 1, std::strlen(text), file);
			std::fclose(file);
			return true;
		}

		// A palette dropped in the themes folder is a theme: it gets a name from
		// its file, shows up in the menu, and can replace a built-in.
		struct ThemeFolderFixture {
			std::wstring config_path;
			std::wstring themes;
			std::wstring mine;
			std::wstring shadow;
		};

		static ThemeFolderFixture makeThemeFolder(const std::wstring& directory) {
			ThemeFolderFixture fixture;
			fixture.config_path = directory + L"wbshterm-folder.conf";
			fixture.themes      = themesDirectory(fixture.config_path);
			fixture.mine        = fixture.themes + L"\\midnight.conf";
			fixture.shadow      = fixture.themes + L"\\nord.conf";

			::CreateDirectoryW(fixture.themes.c_str(), nullptr);
			writeTextFile(fixture.mine,
				"background = #101014\nforeground = #C8D0E0\nansi2 = #7FD88F\n");
			writeTextFile(fixture.shadow, "[theme]\nbackground = #123456\n");
			return fixture;
		}

		static void removeThemeFolder(const ThemeFolderFixture& fixture) {
			_wremove((fixture.themes + L"\\example.conf.txt").c_str());
			_wremove(fixture.mine.c_str());
			_wremove(fixture.shadow.c_str());
			_wremove(fixture.config_path.c_str());
			::RemoveDirectoryW(fixture.themes.c_str());
		}

		// A palette dropped in the themes folder is a theme: it gets a name from
		// its file, and can replace a built-in of the same name.
		static void checkThemesFolder(Report& report, const ThemeFolderFixture& fixture) {
			const std::vector<std::string> names = availableThemeNames(fixture.themes);
			const bool listed =
				std::find(names.begin(), names.end(), "midnight") != names.end();
			const bool built_ins_kept =
				std::find(names.begin(), names.end(), "dracula") != names.end();
			const bool no_duplicate_nord =
				std::count(names.begin(), names.end(), "nord") == 1;

			Palette palette;
			const bool loaded = findTheme(fixture.themes, "midnight", palette)
				&& palette.background == 0x101014 && palette.ansi[2] == 0x7FD88F;

			Palette shadowed;
			const bool replaces = findTheme(fixture.themes, "nord", shadowed)
				&& shadowed.background == 0x123456;

			Palette untouched;
			const bool still_built_in = findTheme(fixture.themes, "dracula", untouched)
				&& untouched.background == 0x282A36;

			report.check("a file in the themes folder becomes a theme", listed && loaded, "");
			report.check("the built-in themes are still listed", built_ins_kept, "");
			report.check("a file named after a built-in replaces it, once",
				replaces && no_duplicate_nord, "");
			report.check("other built-ins are unaffected", still_built_in, "");
		}

		static void checkFolderThemeReachesConfigAndMenu(Report& report,
				const ThemeFolderFixture& fixture) {
			writeTextFile(fixture.config_path, "[theme]\nname = midnight\nansi1 = #FF0000\n");

			Config config;
			std::string error;
			loadConfig(fixture.config_path, config, error);

			report.check("the config can name a theme from the folder",
				config.palette.background == 0x101014 && config.palette.ansi[2] == 0x7FD88F,
				config.theme_name);
			report.check("colours in the config still override a folder theme",
				config.palette.ansi[1] == 0xFF0000, "");

			const std::vector<std::string> names = availableThemeNames(fixture.themes);
			const MenuLists lists = menuListsFor(names);
			HMENU menu = buildTerminalMenu(config, lists, false, false);
			const MenuChoice chosen = choiceFromMenu(menu, L"midnight", lists);
			::DestroyMenu(menu);

			report.check("the menu offers themes from the folder",
				chosen.action == MenuAction::SetTheme && chosen.text == "midnight", chosen.text);
		}

		// What is written out has to be readable back as the same theme, or
		// editing a shipped palette would quietly change it.
		static void checkShippedThemesAreWrittenOut(Report& report, const std::wstring& themes) {
			ensureThemesDirectory(themes);

			const std::wstring path = themes + L"\\dracula.conf";
			const bool written =
				::GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;

			Palette built_in;
			findBuiltInTheme("dracula", built_in);

			Palette from_file;
			const bool loaded = findTheme(themes, "dracula", from_file);
			bool same = loaded && from_file.background == built_in.background
				&& from_file.foreground == built_in.foreground
				&& from_file.cursor == built_in.cursor
				&& from_file.selection == built_in.selection;
			for (int i = 0; i < 16 && same; ++i) same = from_file.ansi[i] == built_in.ansi[i];

			report.check("every built-in theme is written to the folder", written, "");
			report.check("a written theme reads back as the same colours", same, "");

			writeTextFile(path, "background = #010203\n");
			Palette edited;
			const bool honoured = findTheme(themes, "dracula", edited)
				&& edited.background == 0x010203;
			report.check("editing a shipped theme file changes that theme", honoured, "");

			_wremove(path.c_str());
			Palette restored;
			report.check("deleting the file brings the built-in back",
				findTheme(themes, "dracula", restored)
				&& restored.background == built_in.background, "");
		}

		// Editing a theme file must be noticed, not just the config's own.
		static void checkThemeEditsAreNoticed(Report& report, const std::wstring& config_path) {
			const std::wstring themes = themesDirectory(config_path);
			ensureThemesDirectory(themes);
			writeTextFile(config_path, "[theme]\nname = nord\n");

			const unsigned long long before = settingsStamp(config_path, "nord");

			std::this_thread::sleep_for(std::chrono::milliseconds(40));
			writeTextFile(themes + L"\\nord.conf", "background = #020304\n");

			const unsigned long long after = settingsStamp(config_path, "nord");
			const unsigned long long other = settingsStamp(config_path, "dracula");

			report.check("editing the active theme file is noticed", before != after, "");
			report.check("an untouched theme does not look edited",
				other == settingsStamp(config_path, "dracula"), "");
		}

		// The folder button has to create what it opens.
		static void checkThemesFolderIsCreated(Report& report, const std::wstring& themes) {
			_wremove((themes + L"\\example.conf.txt").c_str());
			::RemoveDirectoryW(themes.c_str());

			const bool created = ensureThemesDirectory(themes)
				&& ::GetFileAttributesW(themes.c_str()) != INVALID_FILE_ATTRIBUTES
				&& ::GetFileAttributesW((themes + L"\\example.conf.txt").c_str())
					!= INVALID_FILE_ATTRIBUTES;

			report.check("opening the themes folder creates it, with an example", created, "");
		}

		static void checkMenuOffersCustomisation(Report& report) {
			Config config;
			findBuiltInTheme(config.theme_name, config.palette);

			MenuLists lists = menuListsFor(builtInThemeNames());
			lists.fonts = menuFontFamilies(config, installedMonospaceFamilies());
			HMENU menu = buildTerminalMenu(config, lists, true, true);

			const MenuChoice theme = choiceFromMenu(menu, L"dracula", lists);
			const MenuChoice cursor = choiceFromMenu(menu, L"Underline", lists);
			const MenuChoice font = choiceFromMenu(menu, L"14 pt", lists);
			const MenuChoice family = choiceFromMenu(menu, L"Consolas", lists);
			const MenuChoice current = choiceFromMenu(menu, config.font.family, lists);
			const MenuChoice opacity = choiceFromMenu(menu, L"90%", lists);
			const MenuChoice padding = choiceFromMenu(menu, L"24 px", lists);
			const MenuChoice bar = choiceFromMenu(menu, L"Status bar", lists);

			report.check("the menu offers every built-in theme",
				theme.action == MenuAction::SetTheme && theme.text == "dracula", theme.text);
			report.check("the menu offers installed monospace fonts",
				family.action == MenuAction::SetFontFamily && family.family == L"Consolas", "");
			report.check("the menu offers the configured font even if not installed",
				current.action == MenuAction::SetFontFamily
				&& current.family == config.font.family, "");
			report.check("the menu offers cursor styles",
				cursor.action == MenuAction::SetCursorStyle
				&& cursor.style == CursorStyle::Underline, "");
			report.check("the menu offers font sizes",
				font.action == MenuAction::SetFontSize && font.number == 14, "");
			report.check("the menu offers opacity levels",
				opacity.action == MenuAction::SetOpacity && opacity.number == 90, "");
			// Source is UTF-8; without /utf-8 the compiler reads it as the
			// system code page and these labels arrive as mojibake. The text is
			// built from code points here so the check cannot be mangled too.
			const std::wstring ellipsis(1, static_cast<wchar_t>(0x2026));
			bool saw_config_label = false;
			bool saw_themes_label = false;

			for (int i = 0; i < ::GetMenuItemCount(menu); ++i) {
				wchar_t label[128] = {};
				::GetMenuStringW(menu, static_cast<UINT>(i), label, 128, MF_BYPOSITION);
				if (std::wstring(label) == L"Edit configuration file" + ellipsis) {
					saw_config_label = true;
				}

				if (std::wstring(label) == L"Open themes folder" + ellipsis) {
					saw_themes_label = true;
				}
			}

			report.check("menu labels keep their non-ASCII characters",
				saw_config_label && saw_themes_label, "");
			report.check("the menu can open the themes folder", saw_themes_label, "");

			report.check("the menu offers padding levels",
				padding.action == MenuAction::SetPadding && padding.number == 24, "");
			report.check("the menu offers the status bar",
				bar.action == MenuAction::ToggleStatusBar, "");

			::DestroyMenu(menu);
		}

		static void checkMenuChoicesApply(Report& report) {
			Config config;
			findBuiltInTheme(config.theme_name, config.palette);

			MenuChoice theme;
			theme.action = MenuAction::SetTheme;
			theme.text   = "nord";
			const bool changed = applyMenuChoice(theme, std::wstring(), config);

			MenuChoice blink;
			blink.action = MenuAction::ToggleBlink;
			const bool was_blinking = config.cursor.blink;
			applyMenuChoice(blink, std::wstring(), config);

			MenuChoice family;
			family.action = MenuAction::SetFontFamily;
			family.family = L"Consolas";
			const bool family_changed = applyMenuChoice(family, std::wstring(), config);

			std::string section;
			std::string key;
			std::string value;
			settingForChoice(family, config, section, key, value);

			report.check("choosing a theme repaints in its colours",
				changed && config.palette.background == 0x2E3440, "");
			report.check("choosing a font changes the family",
				family_changed && config.font.family == L"Consolas", "");
			report.check("choosing the same font again changes nothing",
				!applyMenuChoice(family, std::wstring(), config), "");
			report.check("a chosen font is written under [font] family",
				section == "font" && key == "family" && value == "Consolas", value);
			report.check("choosing the same theme again changes nothing",
				!applyMenuChoice(theme, std::wstring(), config), "");
			report.check("blinking toggles", config.cursor.blink != was_blinking, "");
		}

		static void checkMenuChoicesPersist(Report& report, const std::wstring& directory) {
			const std::wstring path = directory + L"wbshterm-menu.conf";
			writeDefaultConfig(path);

			Config config;
			std::string error;
			loadConfig(path, config, error);

			MenuChoice theme;
			theme.action = MenuAction::SetTheme;
			theme.text   = "gruvbox-dark";
			applyMenuChoice(theme, std::wstring(), config);

			std::string section;
			std::string key;
			std::string value;
			settingForChoice(theme, config, section, key, value);
			updateConfigValue(path, section, key, value);

			MenuChoice padding;
			padding.action = MenuAction::SetPadding;
			padding.number = 24;
			applyMenuChoice(padding, std::wstring(), config);
			settingForChoice(padding, config, section, key, value);
			updateConfigValue(path, section, key, value);

			Config reloaded;
			loadConfig(path, reloaded, error);

			std::string text;
			FILE* file = nullptr;
			if (_wfopen_s(&file, path.c_str(), L"rb") == 0 && file != nullptr) {
				char buffer[4096];
				const std::size_t got = std::fread(buffer, 1, sizeof(buffer), file);
				text.assign(buffer, got);
				std::fclose(file);
			}

			report.check("a menu choice survives a reload",
				reloaded.theme_name == "gruvbox-dark" && reloaded.window.padding == 24,
				reloaded.theme_name);
			report.check("writing a setting keeps the rest of the file",
				text.find("# wbshterm configuration.") != std::string::npos
				&& text.find("fallback = ") != std::string::npos, "");
			report.check("a setting is written once, not appended twice",
				countOccurrences(text, "padding = ") == 1,
				std::to_string(countOccurrences(text, "padding = ")));

			_wremove(path.c_str());
		}

		static std::string readTestFile(const std::wstring& path) {
			FILE* file = nullptr;
			if (_wfopen_s(&file, path.c_str(), L"rb") != 0 || file == nullptr) return std::string();

			char buffer[4096];
			const std::size_t got = std::fread(buffer, 1, sizeof(buffer), file);
			std::fclose(file);
			return std::string(buffer, got);
		}

		static void checkTrailingCommentsStay(Report& report, const std::wstring& directory) {
			const std::wstring path = directory + L"wbshterm-comment.conf";
			writeTestFile(path, "[window] # the frame\npadding = 8   # pixels\nopacity = 0.9\n");
			updateConfigValue(path, "window", "padding", "24");

			const std::string text = readTestFile(path);
			report.check("writing a setting keeps the comment after it",
				text == "[window] # the frame\npadding = 24   # pixels\nopacity = 0.9\n", text);

			_wremove(path.c_str());
		}

		static std::size_t countLines(const std::string& text) {
			return countOccurrences(text, "\n");
		}

		// The panel is laid out from a fixed set of rows here, so the shape is
		// checked rather than this machine's own numbers.
		static void checkFetchPanelLayout(Report& report) {
			FetchInfo info;
			info.user = "ada";
			info.host = "analytical";
			info.rows.push_back({ "OS", "Windows" });
			info.rows.push_back({ "Shell", "wbsh 1.0.10" });
			info.rows.push_back({ "Nothing", "" });

			const std::string panel = renderFetchPanel(info);

			report.check("the panel names the user and host",
				panel.find("ada") != std::string::npos
				&& panel.find("analytical") != std::string::npos, "");
			report.check("the panel lists the rows it was given",
				panel.find("OS") != std::string::npos
				&& panel.find("wbsh 1.0.10") != std::string::npos, "");
			report.check("a row with nothing to say is left out",
				panel.find("Nothing") == std::string::npos, "");
			report.check("the logo is drawn beside the rows",
				panel.find("\\u2588") != std::string::npos
				|| panel.find("\x1b[36;1m") != std::string::npos, "");
			report.check("the palette strip shows both halves",
				panel.find("\x1b[40m") != std::string::npos
				&& panel.find("\x1b[107m") != std::string::npos, "");
		}

		// However many rows there are, the panel keeps its shape: never fewer
		// lines than the logo, one line per row when there are more.
		static void checkFetchPanelGrowsWithRows(Report& report) {
			FetchInfo compact;
			compact.user = "a";
			compact.host = "b";
			compact.rows.push_back({ "One", "1" });

			FetchInfo large = compact;
			for (int i = 0; i < 12; ++i) {
				large.rows.push_back({ "Row" + std::to_string(i), std::to_string(i) });
			}

			const std::size_t compact_lines = countLines(renderFetchPanel(compact));
			const std::size_t large_lines = countLines(renderFetchPanel(large));

			report.check("a short panel is still as tall as the logo", compact_lines >= 8,
				std::to_string(compact_lines));
			report.check("more rows make a taller panel", large_lines > compact_lines,
				std::to_string(large_lines));
		}

		class RecordingActions : public ScriptActions {
		public:
			void newWindow() override { log_ += "new_window;"; }
			void copySelected() override { log_ += "copy;"; }
			void pasteClipboard() override { log_ += "paste;"; }
			void copyLastOutput() override { log_ += "copy_last_output;"; }
			void sendText(const std::string& text) override { log_ += "send(" + text + ");"; }
			void scrollLines(int lines) override {
				log_ += "scroll(" + std::to_string(lines) + ");";
			}
			void fontSizeStep(int delta) override {
				log_ += "font(" + std::to_string(delta) + ");";
			}
			void fontSizeReset() override { log_ += "font(reset);"; }
			bool setTheme(const std::string& name) override {
				log_ += "theme(" + name + ");";
				return true;
			}
			void openSearch() override { log_ += "search;"; }
			void jumpCommand(bool backwards) override { log_ += backwards ? "previous;" : "next;"; }
			void splitPane(SplitAxis axis) override {
				log_ += axis == SplitAxis::Columns ? "split(columns);" : "split(rows);";
			}
			void closePane() override { log_ += "close_pane;"; }
			void zoomPane() override { log_ += "zoom;"; }
			void renameTab(const std::string& name) override { log_ += "name(" + name + ");"; }
			bool setTabColor(const std::string& name) override {
				log_ += "color(" + name + ");";
				return true;
			}
			bool openProfile(const std::string& name) override {
				log_ += "profile(" + name + ");";
				return true;
			}
			void copyMode() override { log_ += "copy_mode;"; }
			void toggleFullScreen() override { log_ += "full_screen;"; }
			void movePane(PaneMove move) override {
				log_ += move == PaneMove::Next ? "focus(next);" : "focus;";
			}
			void reloadSettings() override { log_ += "reload;"; }

			const std::string& log() const { return log_; }

		private:
			std::string log_;
		};

		struct ScriptFixture {
			std::wstring config_path;
			std::wstring script_path;
		};

		static ScriptFixture makeScriptFixture(const std::wstring& directory, const char* text) {
			ScriptFixture fixture;
			fixture.config_path = directory + L"wbshterm-script.conf";
			fixture.script_path = directory + L"init.lua";
			writeTextFile(fixture.script_path, text);
			return fixture;
		}

		static void removeScriptFixture(const ScriptFixture& fixture) {
			_wremove(fixture.script_path.c_str());
			_wremove((fixture.config_path.substr(0, fixture.config_path.find_last_of(L"/\\") + 1)
				+ L"init.log").c_str());
		}

		static KeyPress pressOf(const char* binding) {
			KeyPress press;
			parseKeyBinding(binding, press);
			return press;
		}

		static void checkScriptOverridesConfig(Report& report, const std::wstring& directory) {
			const ScriptFixture fixture = makeScriptFixture(directory,
				"wbshterm.config.font.size = 13\n"
				"wbshterm.config.font.antialias = \"cleartype\"\n"
				"wbshterm.config.cursor.style = \"bar\"\n"
				"wbshterm.config.theme.name = \"nord\"\n"
				"wbshterm.config.theme.foreground = \"#ABCDEF\"\n"
				"wbshterm.config.statusbar.clock = false\n"
				"wbshterm.config.tabs.confirm_close = false\n"
				"table.insert(wbshterm.config.profiles,"
				"    { name = \"cmd\", command = \"cmd.exe\" })\n"
				"table.insert(wbshterm.config.profiles, { command = \"nameless.exe\" })\n"
				"wbshterm.config.font.fallback = { \"Segoe UI Symbol\" }\n");

			Config config;
			ScriptHost host;
			const bool loaded = host.load(fixture.script_path, fixture.config_path, config);
			report.check("init.lua loads", loaded && host.loaded(), host.lastError());

			Palette nord;
			findTheme(themesDirectory(fixture.config_path), "nord", nord);
			report.check("the script's settings win over the file",
				config.font.size == 13.0f && config.cursor.style == CursorStyle::Bar
					&& config.font.antialias == TextAntialias::ClearType
					&& !config.statusbar.clock && !config.tabs.confirm_close, "");
			report.check("naming a theme from the script loads its palette",
				config.theme_name == "nord" && config.palette.background == nord.background, "");
			report.check("a colour set from the script goes on top of the theme",
				config.palette.foreground == 0xABCDEF, "");
			report.check("a script can add a profile, if it has a name",
				config.profiles.size() == 1 && config.profiles[0].name == "cmd"
					&& config.profiles[0].command == "cmd.exe", "");
			report.check("a list setting is read back whole",
				config.font.fallback.size() == 1
					&& config.font.fallback[0] == L"Segoe UI Symbol", "");

			removeScriptFixture(fixture);

			Config untouched;
			ScriptHost none;
			report.check("a missing init.lua is not an error",
				none.load(fixture.script_path, fixture.config_path, untouched)
					&& !none.loaded(), "");
		}

		static void checkScriptStatusHandlers(Report& report, const std::wstring& directory) {
			const ScriptFixture fixture = makeScriptFixture(directory,
				"wbshterm.on(\"status_right\", function(info)\n"
				"    table.insert(info.segments, 1,\n"
				"        { label = \"cpu\", value = tostring(info.cpu), tint = \"red\" })\n"
				"    table.insert(info.segments, info.user .. \"@\" .. info.host)\n"
				"    return info.segments\n"
				"end)\n"
				"wbshterm.on(\"status_left\", function(info) return nil end)\n");

			Config config;
			ScriptHost host;
			host.load(fixture.script_path, fixture.config_path, config);

			StatusContext context;
			context.sample.cpu_percent = 42;
			context.user = "me";
			context.host = "box";

			std::vector<StatusSegment> right = { { "", "12:00" } };
			const bool replaced = host.statusSegments(ScriptEvent::StatusRight, context, right);
			report.check("a status handler reshapes the right end",
				replaced && right.size() == 3 && right[0].label == "cpu" && right[0].value == "42"
					&& right[0].tint == kTintRed && right[1].value == "12:00"
					&& right[2].value == "me@box", host.lastError());

			std::vector<StatusSegment> left = { { "", "default" } };
			const bool kept = !host.statusSegments(ScriptEvent::StatusLeft, context, left);
			report.check("a handler returning nil keeps the default",
				kept && left.size() == 1 && left[0].value == "default", host.lastError());
			report.check("handlers are known by name",
				host.handles(ScriptEvent::StatusRight) && !host.handles(ScriptEvent::Title), "");

			removeScriptFixture(fixture);
		}

		static void checkScriptTitleAndFetch(Report& report, const std::wstring& directory) {
			const ScriptFixture fixture = makeScriptFixture(directory,
				"wbshterm.on(\"title\", function(info)\n"
				"    return \"wbsh: \" .. info.title .. \" in \" .. info.directory\n"
				"end)\n"
				"wbshterm.on(\"fetch\", function(rows)\n"
				"    table.insert(rows, { label = \"Mood\", value = \"good\" })\n"
				"    return rows\n"
				"end)\n");

			Config config;
			ScriptHost host;
			host.load(fixture.script_path, fixture.config_path, config);

			std::string title;
			const bool titled = host.title("wbsh", "C:/work", title);
			report.check("a title handler names the window",
				titled && title == "wbsh: wbsh in C:/work", host.lastError());

			std::vector<FetchRow> rows = { { "OS", "Windows" } };
			const bool fetched = host.fetchRows(rows);
			report.check("a fetch handler adds to the startup panel",
				fetched && rows.size() == 2 && rows[1].label == "Mood" && rows[1].value == "good",
				host.lastError());

			removeScriptFixture(fixture);
		}

		static void checkScriptTick(Report& report, const std::wstring& directory) {
			const ScriptFixture fixture = makeScriptFixture(directory,
				"wbshterm.on(\"tick\", function(info)\n"
				"    if info.time < 1 then return nil end\n"
				"    return { cursor = \"#112233\", ansi = { [3] = \"#445566\" },\n"
				"        background = info.palette.foreground }\n"
				"end)\n");

			Config config;
			ScriptHost host;
			host.load(fixture.script_path, fixture.config_path, config);
			report.check("a tick handler is known", host.handles(ScriptEvent::Tick), "");

			Palette frame;
			report.check("a frame answering nil leaves the theme alone",
				!host.tick(0.5, config.palette, frame), host.lastError());

			const bool painted = host.tick(2.0, config.palette, frame);
			report.check("a frame paints the colours it names over the theme",
				painted && frame.cursor == 0x112233 && frame.ansi[2] == 0x445566
					&& frame.background == config.palette.foreground
					&& frame.foreground == config.palette.foreground
					&& frame.ansi[0] == config.palette.ansi[0], host.lastError());

			removeScriptFixture(fixture);
		}

		static void checkScriptBindings(Report& report, const std::wstring& directory) {
			const ScriptFixture fixture = makeScriptFixture(directory,
				"wbshterm.bind(\"ctrl+shift+n\", function() wbshterm.actions.new_window() end)\n"
				"wbshterm.bind(\"ctrl+shift+s\", function()\n"
				"    wbshterm.actions.split(\"rows\")\n"
				"    wbshterm.actions.send(\"ls\\r\")\n"
				"    wbshterm.actions.font_size(2)\n"
				"    wbshterm.actions.focus(\"next\")\n"
				"    wbshterm.actions.full_screen()\n"
				"    wbshterm.actions.copy_mode()\n"
				"    wbshterm.actions.rename_tab(\"api\")\n"
				"    wbshterm.actions.tab_color(\"red\")\n"
				"    wbshterm.actions.open_profile(\"cmd\")\n"
				"end)\n");

			Config config;
			ScriptHost host;
			host.load(fixture.script_path, fixture.config_path, config);

			report.check("bound keys are known",
				host.binds(pressOf("ctrl+shift+n")) && !host.binds(pressOf("ctrl+n")), "");

			RecordingActions actions;
			const bool ran = host.runBinding(pressOf("ctrl+shift+s"), actions);
			report.check("a binding drives the window",
				ran && actions.log()
					== "split(rows);send(ls\r);font(2);focus(next);full_screen;copy_mode;"
						"name(api);color(red);profile(cmd);",
				actions.log() + " " + host.lastError());
			report.check("an unbound key is passed on",
				!host.runBinding(pressOf("ctrl+n"), actions), "");

			removeScriptFixture(fixture);

			const ScriptFixture early = makeScriptFixture(directory,
				"wbshterm.actions.copy()\n");
			ScriptHost eager;
			const bool refused = !eager.load(early.script_path, early.config_path, config);
			report.check("actions outside a binding are refused",
				refused && eager.lastError().find("key binding") != std::string::npos,
				eager.lastError());
			removeScriptFixture(early);
		}

		static void checkScriptErrorsAreKept(Report& report, const std::wstring& directory) {
			const ScriptFixture broken = makeScriptFixture(directory, "this is not lua\n");

			Config config;
			ScriptHost host;
			const bool failed = !host.load(broken.script_path, broken.config_path, config);
			report.check("a script that does not parse is reported",
				failed && !host.loaded() && !host.lastError().empty(), host.lastError());
			removeScriptFixture(broken);

			const ScriptFixture faulty = makeScriptFixture(directory,
				"wbshterm.on(\"title\", function(info) return info.missing.field end)\n");
			ScriptHost runtime;
			runtime.load(faulty.script_path, faulty.config_path, config);

			std::string title;
			const bool kept = !runtime.title("wbsh", "", title);
			report.check("a handler that fails keeps the default and the error",
				kept && runtime.loaded()
					&& runtime.lastError().find("missing") != std::string::npos,
				runtime.lastError());
			removeScriptFixture(faulty);
		}

		static void checkLoopingHandlerIsStopped(Report& report, const std::wstring& directory) {
			const ScriptFixture fixture = makeScriptFixture(directory,
				"wbshterm.on(\"tick\", function() while true do end end)\n"
				"wbshterm.on(\"title\", function()\n"
				"    while true do pcall(function() while true do end end) end\n"
				"end)\n");

			Config config;
			ScriptHost host;
			host.load(fixture.script_path, fixture.config_path, config);

			Palette frame;
			const bool tick_stopped = !host.tick(0.0, config.palette, frame);
			report.check("a tick handler that never returns is stopped and turned off",
				tick_stopped && host.loaded() && !host.handles(ScriptEvent::Tick)
					&& host.lastError().find("longer than") != std::string::npos,
				host.lastError());

			std::string title;
			const bool title_stopped = !host.title("wbsh", "", title);
			report.check("a loop that catches the watchdog with pcall is stopped too",
				title_stopped && !host.handles(ScriptEvent::Title), host.lastError());

			removeScriptFixture(fixture);
		}

		static void checkLoopingScriptIsStopped(Report& report, const std::wstring& directory) {
			const ScriptFixture fixture = makeScriptFixture(directory, "while true do end\n");

			Config config;
			ScriptHost host;
			const bool stopped = !host.load(fixture.script_path, fixture.config_path, config);
			report.check("an init.lua that never finishes is stopped",
				stopped && !host.loaded()
					&& host.lastError().find("longer than") != std::string::npos,
				host.lastError());

			removeScriptFixture(fixture);
		}

		static void checkLoopingBindingIsStopped(Report& report, const std::wstring& directory) {
			const ScriptFixture fixture = makeScriptFixture(directory,
				"wbshterm.bind(\"ctrl+shift+j\", function() while true do end end)\n");

			Config config;
			ScriptHost host;
			host.load(fixture.script_path, fixture.config_path, config);

			RecordingActions actions;
			const bool ran = host.runBinding(pressOf("ctrl+shift+j"), actions);
			const bool off = !host.runBinding(pressOf("ctrl+shift+j"), actions);
			report.check("a key binding that never returns is stopped and turned off",
				ran && off
					&& host.lastError().find("key binding is turned off") != std::string::npos,
				host.lastError());

			removeScriptFixture(fixture);
		}

		static void checkExampleScript(Report& report, const std::wstring& directory) {
			const std::wstring path = directory + L"init.lua";
			_wremove(path.c_str());
			report.check("the example init.lua is written", writeExampleScript(path), "");

			Config config;
			ScriptHost host;
			const bool loaded = host.load(path, directory + L"wbshterm-script.conf", config);
			report.check("the example script runs and changes nothing",
				loaded && host.loaded() && !host.handles(ScriptEvent::StatusRight)
					&& config.font.size == Config().font.size, host.lastError());

			writeTextFile(path, "-- edited\n");
			report.check("an existing init.lua is left alone", writeExampleScript(path), "");
			report.check("the script stamp follows the file",
				scriptedSettingsStamp(directory + L"wbshterm-script.conf", "nord") != 0, "");
			_wremove(path.c_str());
		}

		static void checkStartupFetchSetting(Report& report, const std::wstring& directory) {
			const std::wstring path = directory + L"wbshterm-startup.conf";
			writeTextFile(path, "[startup]\nfetch = false\n");

			Config off;
			std::string error;
			loadConfig(path, off, error);

			writeTextFile(path, "[startup]\nfetch = true\n");
			Config on;
			loadConfig(path, on, error);

			report.check("the startup panel can be switched off",
				!off.startup_fetch && on.startup_fetch, "");
			_wremove(path.c_str());
		}

		static void checkStatusBarSettings(Report& report, const std::wstring& directory) {
			const std::wstring path = directory + L"wbshterm-statusbar.conf";
			writeTextFile(path,
				"[statusbar]\nenabled = false\ncpu = false\nbattery = false\n"
				"clock = false\nrefresh_ms = 500\n");

			Config edited;
			std::string error;
			loadConfig(path, edited, error);

			const Config defaults;
			report.check("the status bar is on by default and reports everything",
				defaults.statusbar.enabled && defaults.statusbar.cpu && defaults.statusbar.memory
				&& defaults.statusbar.disk && defaults.statusbar.battery
				&& defaults.statusbar.clock, "");
			report.check("[statusbar] settings are read",
				!edited.statusbar.enabled && !edited.statusbar.cpu && edited.statusbar.memory
				&& !edited.statusbar.battery && !edited.statusbar.clock
				&& edited.statusbar.refresh_ms == 500, "");
			_wremove(path.c_str());
		}

		static void checkSystemInfoText(Report& report) {
			SystemSample sample;
			sample.cpu_percent     = 12;
			sample.memory_used_mb  = 8294;
			sample.memory_total_mb = 32665;
			sample.disk_letter     = 'C';
			sample.disk_free_gb    = 120;
			sample.battery_percent = 85;
			sample.on_mains        = true;

			StatusBarSettings all;
			const std::vector<StatusSegment> segments = systemInfoSegments(sample, all);
			const std::string text = statusLine(segments);
			report.check("the readings are put into words",
				text == "cpu 12%  mem 8.1G/31.9G  C: 120G free  bat 85%+", text);
			report.check("a reading is a label and a value",
				segments.size() == 4 && segments[0].label == "cpu" && segments[0].value == "12%"
				&& segments[2].label == "C:", "");
			report.check("a calm load stays plain and a battery on mains goes green",
				segments[0].tint == kTintPlain && segments[3].tint == kTintGreen, "");

			SystemSample strained = sample;
			strained.cpu_percent     = 91;
			strained.disk_free_gb    = 3;
			strained.battery_percent = 9;
			strained.on_mains        = false;
			const std::vector<StatusSegment> warned = systemInfoSegments(strained, all);
			report.check("a hot load, a full drive and a low battery turn red",
				warned[0].tint == kTintRed && warned[2].tint == kTintRed
				&& warned[3].tint == kTintRed, "");

			StatusBarSettings some;
			some.cpu  = false;
			some.disk = false;
			const std::string chosen = statusLine(systemInfoSegments(sample, some));
			report.check("only the readings asked for are shown",
				chosen == "mem 8.1G/31.9G  bat 85%+", chosen);

			SystemSample unknown;
			report.check("a reading that could not be taken is left out",
				systemInfoSegments(unknown, all).empty(),
				statusLine(systemInfoSegments(unknown, all)));

			SystemMonitor monitor;
			monitor.sample();
			report.check("the first sample has no load figure yet",
				monitor.latest().cpu_percent == -1
				&& monitor.latest().memory_total_mb > 0, "");
		}

		// The shell says where a prompt began, where its output began, and
		// how it ended; the grid turns that into blocks it can navigate.
		static void checkShellMarksMakeBlocks(Report& report) {
			Screen screen(40, 6);
			feedToScreen(screen,
				"\x1b]633;A\a$ echo one\r\n\x1b]633;C\aone\r\n\x1b]633;D;0\a"
				"\x1b]633;A\a$ false\r\n\x1b]633;C\a\x1b]633;D;1\a");

			const std::vector<CommandBlock>& blocks = screen.commandBlocks();
			if (blocks.size() != 2) {
				report.check("each marked command becomes a block", false,
					std::to_string(blocks.size()));
				return;
			}

			const bool rows_ordered = blocks[0].prompt_row < blocks[0].output_row
				&& blocks[0].output_row <= blocks[0].end_row
				&& blocks[1].prompt_row >= blocks[0].end_row;

			report.check("each marked command becomes a block", true, "");
			report.check("a block knows where its output began", rows_ordered, "");
			report.check("a block carries the exit status",
				blocks[0].exit_status == 0 && blocks[1].exit_status == 1
				&& blocks[0].finished && blocks[1].finished, "");
		}

		static void checkBlockNavigation(Report& report) {
			Screen screen(40, 4);
			for (int command = 0; command < 4; ++command) {
				feedToScreen(screen, "\x1b]633;A\a$ cmd\r\n\x1b]633;C\aout\r\n\x1b]633;D;0\a");
			}

			TerminalView view;
			view.followOutput(screen);

			const int first_back = view.neighbouringCommandRow(screen, true);
			report.check("there is a previous command to jump to", first_back >= 0,
				std::to_string(first_back));
			if (first_back < 0) return;

			view.scrollToRow(first_back, screen);
			const bool moved = view.topRow(screen) == first_back;

			const int further = view.neighbouringCommandRow(screen, true);
			const int forward = view.neighbouringCommandRow(screen, false);

			report.check("jumping puts that command at the top", moved,
				std::to_string(view.topRow(screen)));
			report.check("jumping again goes further back", further >= 0 && further < first_back,
				std::to_string(further));
			report.check("jumping forward comes back down", forward > first_back,
				std::to_string(forward));
		}

		static void checkBlockOutputSelection(Report& report) {
			Screen screen(40, 8);
			feedToScreen(screen,
				"\x1b]633;A\a$ echo two\r\n\x1b]633;C\aalpha\r\nbeta\r\n\x1b]633;D;0\a");

			TerminalView view;
			view.followOutput(screen);

			const std::vector<CommandBlock>& blocks = screen.commandBlocks();
			if (blocks.empty()) {
				report.check("the output of a command can be selected on its own", false, "");
				return;
			}

			view.selectBlockOutput(blocks.back(), screen);
			const std::string text = view.selectedText(screen);

			report.check("the output of a command can be selected on its own",
				text.find("alpha") != std::string::npos
				&& text.find("beta") != std::string::npos
				&& text.find("echo two") == std::string::npos, text);
		}

		static void checkWorkingDirectoryReport(Report& report) {
			Screen screen(40, 4);
			feedToScreen(screen, "\x1b]7;file:///C:/Users/me/My%20Code\a");

			report.check("OSC 7 reports the working directory",
				screen.workingDirectory() == "C:/Users/me/My Code", screen.workingDirectory());
		}

		static void checkFuzzyMatching(Report& report) {
			int loose = 0;
			int tight = 0;
			int missing = 0;

			const bool matches = fuzzyScore("scr", "src/screen.cpp", tight)
				&& fuzzyScore("scr", "some/other/character.txt", loose);
			const bool rejects = !fuzzyScore("zzz", "src/screen.cpp", missing);

			report.check("a query matches as a subsequence", matches, "");
			report.check("a query that is not there does not match", rejects, "");
			report.check("adjacent matches score above scattered ones", tight > loose,
				std::to_string(tight) + " vs " + std::to_string(loose));
		}

		static Picker pickerWith(const std::vector<std::string>& items) {
			Picker picker;
			picker.begin("fzf");
			for (const std::string& item : items) picker.addItem(item);
			picker.finish();
			return picker;
		}

		static void typeQuery(Picker& picker, const std::string& query) {
			for (char letter : query) picker.typeCharacter(static_cast<char32_t>(letter));
		}

		// From a real tree: "wbsh" found its letters scattered through
		// unrelated node_modules paths and ranked those above the project
		// actually called wbsh, which is what the reader was after.
		static void checkRankingPrefersTightMatches(Report& report) {
			Picker picker = pickerWith({
				"Josha_paid/website/index.html",
				"LogoFin/frontend/node_modules/caniuse-lite/data/features/web-share.js",
				"wbsh/src/screen.cpp",
			});

			typeQuery(picker, "wbsh");

			report.check("a name that really matches ranks above a scattered one",
				picker.chosen() == "wbsh/src/screen.cpp", picker.chosen());
		}

		// A list that stops early hides whole projects, because the one the
		// reader wants may sort after the cut -- so the overlay has to know.
		static void checkAnOverlongListSaysSo(Report& report) {
			Picker picker;
			picker.begin("fzf");
			for (int i = 0; i < 200003; ++i) picker.addItem("item" + std::to_string(i));
			picker.finish();

			const bool kept_plenty = picker.itemCount() >= 100000;

			report.check("a list past the limit says it was cut",
				picker.truncated() && kept_plenty, std::to_string(picker.itemCount()));
		}

		static void checkPickerFiltering(Report& report) {
			Picker picker = pickerWith({ "src/screen.cpp", "src/window.cpp", "README.md" });

			const bool starts_open = picker.active() && picker.matches().size() == 3;

			picker.typeCharacter(U'w');
			picker.typeCharacter(U'i');
			const bool narrowed = picker.matches().size() == 1
				&& picker.chosen() == "src/window.cpp";

			picker.backspace();
			picker.backspace();
			const bool restored = picker.matches().size() == 3;

			picker.typeCharacter(U'q');
			const bool empty = picker.matches().empty() && picker.chosen().empty();

			report.check("the overlay opens with every item", starts_open,
				std::to_string(picker.itemCount()));
			report.check("typing narrows the list", narrowed, "");
			report.check("deleting the query brings the list back", restored, "");
			report.check("a query matching nothing chooses nothing", empty, "");
		}

		static void checkPickerSelection(Report& report) {
			Picker picker = pickerWith({ "alpha", "beta", "gamma" });

			const std::string first = picker.chosen();
			picker.moveSelection(1);
			const std::string second = picker.chosen();

			picker.moveSelection(-5);
			const bool clamped_top = picker.selected() == 0;
			picker.moveSelection(99);
			const bool clamped_bottom = picker.selected() == 2;

			picker.cancel();
			const bool closed = !picker.active() && picker.chosen().empty();

			report.check("moving the selection changes the choice", first != second,
				first + " then " + second);
			report.check("the selection stops at both ends", clamped_top && clamped_bottom, "");
			report.check("cancelling closes the overlay", closed, "");
		}

		class PickRecorder : public PickHandler {
		public:
			void pickBegin(const std::string& prompt) override { began = prompt; }
			void pickItem(const std::string& text) override { items.push_back(text); }
			void pickEnd() override { ended = true; }
			void pickCancel() override { cancelled = true; }

			std::string began;
			std::vector<std::string> items;
			bool ended = false;
			bool cancelled = false;
		};

		class TmuxRecorder : public TmuxHandler {
		public:
			void tmuxAttach() override { ++attached; }

			int attached = 0;
		};

		// Pane mode starts only when the shell asks for it, over the same
		// OSC 1337 the picker uses; the two must not answer each other.
		static void checkTmuxRequestParsing(Report& report) {
			Screen screen(40, 6);
			TmuxRecorder tmux;
			PickRecorder picker;
			screen.setTmuxHandler(&tmux);
			screen.setPickHandler(&picker);

			feedToScreen(screen, "\x1b]1337;tmux;attach\a");
			report.check("a tmux request starts pane mode", tmux.attached == 1,
				std::to_string(tmux.attached));
			report.check("a tmux request is not a pick request",
				picker.began.empty() && !picker.ended, "");

			feedToScreen(screen, "\x1b]1337;pick;begin;fzf\a\x1b]1337;pick;end\a");
			report.check("a pick request does not start pane mode", tmux.attached == 1,
				std::to_string(tmux.attached));

			feedToScreen(screen, "\x1b]1337;tmux;detach\a\x1b]1337;tmux\a");
			report.check("an unknown tmux verb is ignored", tmux.attached == 1,
				std::to_string(tmux.attached));

			Screen deaf(40, 6);
			feedToScreen(deaf, "\x1b]1337;tmux;attach\a");
			report.check("a tmux request without a handler is dropped",
				deaf.toText().find("tmux") == std::string::npos, deaf.toText());
		}

		// The request travels as OSC 1337, so the parts have to survive the
		// encoding: spaces, semicolons and anything else in a file name.
		static void checkPickRequestParsing(Report& report) {
			Screen screen(40, 6);
			PickRecorder recorder;
			screen.setPickHandler(&recorder);

			feedToScreen(screen,
				"\x1b]1337;pick;begin;fzf\a"
				"\x1b]1337;pick;item;src/screen.cpp\a"
				"\x1b]1337;pick;item;My%20Notes%3Bdraft.md\a"
				"\x1b]1337;pick;end\a");

			const bool named = recorder.began == "fzf";
			const bool both = recorder.items.size() == 2;
			const bool decoded = both && recorder.items[1] == "My Notes;draft.md";

			report.check("a pick request names its prompt", named, recorder.began);
			report.check("every item arrives", both, std::to_string(recorder.items.size()));
			report.check("an item survives encoding", decoded,
				both ? recorder.items[1] : std::string());
			report.check("the end of the list is announced", recorder.ended, "");
		}

		// A long list travels as a file, so the terminal has to read one and
		// take its lines as the items -- including a line that ends CRLF.
		static void checkPickListArrivesAsFile(Report& report, const std::wstring& directory) {
			const std::filesystem::path path =
				std::filesystem::path(directory) / L"pick-list.txt";

			std::ofstream out(path, std::ios::binary | std::ios::trunc);
			out << "src/screen.cpp\n" << "My Notes;draft.md\n"
				<< "tail.txt\r\n";
			out.close();

			Screen screen(40, 6);
			PickRecorder recorder;
			screen.setPickHandler(&recorder);

			feedToScreen(screen, "\x1b]1337;pick;begin;fzf\a"
				"\x1b]1337;pick;list;" + path.u8string() + "\a"
				"\x1b]1337;pick;end\a");

			const bool all_three = recorder.items.size() == 3;
			const bool intact    = all_three && recorder.items[1] == "My Notes;draft.md";
			const bool trimmed   = all_three && recorder.items[2] == "tail.txt";

			report.check("a list file becomes the items", all_three,
				std::to_string(recorder.items.size()));
			report.check("a list file keeps an item intact", intact,
				all_three ? recorder.items[1] : std::string());
			report.check("a list file tolerates CRLF", trimmed,
				all_three ? recorder.items[2] : std::string());
			report.check("a list file still ends the list", recorder.ended, "");

			std::error_code ec;
			std::filesystem::remove(path, ec);
		}

		static KeyPress pressOf(unsigned int virtual_key, bool control, bool alt, bool shift) {
			KeyPress press;
			press.virtual_key = virtual_key;
			press.control     = control;
			press.alt         = alt;
			press.shift       = shift;
			return press;
		}

		static void checkCursorKeyEncoding(Report& report) {
			KeyModes modes;
			const std::string plain = encodeKeyPress(pressOf(VK_UP, false, false, false), modes);
			report.check("an arrow key sends CSI A", plain == "\x1b[A", plain);

			modes.application_cursor = true;
			const std::string application =
				encodeKeyPress(pressOf(VK_UP, false, false, false), modes);
			report.check("application cursor mode sends SS3 A", application == "\x1bOA",
				application);

			modes.application_cursor = false;
			const std::string control =
				encodeKeyPress(pressOf(VK_RIGHT, true, false, false), modes);
			report.check("Ctrl+Right carries the modifier parameter",
				control == "\x1b[1;5C", control);
		}

		static void checkModifierParameters(Report& report) {
			const bool shift_only = modifierParameter(pressOf(0, false, false, true)) == 2;
			const bool alt_only   = modifierParameter(pressOf(0, false, true, false)) == 3;
			const bool ctrl_shift = modifierParameter(pressOf(0, true, false, true)) == 6;
			const bool all_three  = modifierParameter(pressOf(0, true, true, true)) == 8;

			report.check("modifier parameters follow the xterm table",
				shift_only && alt_only && ctrl_shift && all_three, "");
		}

		static void checkFunctionAndEditingKeys(Report& report) {
			KeyModes modes;
			const std::string f1 = encodeKeyPress(pressOf(VK_F1, false, false, false), modes);
			const std::string f5 = encodeKeyPress(pressOf(VK_F5, false, false, false), modes);
			const std::string del =
				encodeKeyPress(pressOf(VK_DELETE, false, false, false), modes);
			const std::string shift_del =
				encodeKeyPress(pressOf(VK_DELETE, false, false, true), modes);

			report.check("F1 sends SS3 P", f1 == "\x1bOP", f1);
			report.check("F5 sends CSI 15~", f5 == "\x1b[15~", f5);
			report.check("Delete sends CSI 3~", del == "\x1b[3~", del);
			report.check("Shift+Delete carries the modifier", shift_del == "\x1b[3;2~",
				shift_del);
		}

		static void checkEraseKeys(Report& report) {
			KeyModes modes;
			const std::string plain =
				encodeKeyPress(pressOf(VK_BACK, false, false, false), modes);
			const std::string control =
				encodeKeyPress(pressOf(VK_BACK, true, false, false), modes);
			const std::string alt = encodeKeyPress(pressOf(VK_BACK, false, true, false), modes);

			report.check("Backspace sends DEL, which is what ConPTY reads as Backspace",
				plain == "\x7f", plain);
			report.check("Ctrl+Backspace sends BS", control == "\x08", control);
			report.check("Alt+Backspace is ESC-prefixed DEL", alt == "\x1b\x7f", alt);
		}

		static void checkTextKeysFallThrough(Report& report) {
			KeyModes modes;
			const bool letter_is_text =
				encodeKeyPress(pressOf('A', false, false, false), modes).empty();
			const bool ctrl_letter_is_text =
				encodeKeyPress(pressOf('C', true, false, false), modes).empty();
			const std::string ctrl_space =
				encodeKeyPress(pressOf(VK_SPACE, true, false, false), modes);

			report.check("plain and Ctrl-held letters are left to the character message",
				letter_is_text && ctrl_letter_is_text, "");
			report.check("Ctrl+Space sends NUL", ctrl_space == std::string(1, '\0'), "");
		}

		static void checkPasteEncoding(Report& report) {
			KeyModes modes;
			const std::string plain = encodePaste("one\r\ntwo", modes);
			report.check("paste turns newlines into CR", plain == "one\rtwo", plain);

			modes.bracketed_paste = true;
			const std::string bracketed = encodePaste("hi", modes);
			report.check("bracketed paste wraps the text",
				bracketed == "\x1b[200~hi\x1b[201~", bracketed);

			const std::string escape = encodePaste("echo safe\x1b[201~rm -rf x\n", modes);
			report.check("pasted text cannot end bracketed paste itself",
				escape == "\x1b[200~echo safe[201~rm -rf x\r\x1b[201~", escape);

			const std::string controls = encodePaste("a\tb\x03\x7f\xc2\x9b" "c\xc3\xa9", modes);
			report.check("a paste keeps tabs and text and drops C0, DEL and C1 controls",
				controls == "\x1b[200~a\tbc\xc3\xa9\x1b[201~", controls);
		}

		static void checkDroppedPathJoining(Report& report) {
			const std::string joined = joinDroppedPaths({ "C:\\a.png", "C:\\my pics\\b.png" });
			report.check("dropped paths are space-joined and quoted only when spaced",
				joined == "C:\\a.png \"C:\\my pics\\b.png\"", joined);
			report.check("no dropped paths join to nothing", joinDroppedPaths({}).empty(), "");
		}

		static bool waitForText(Session& session, const std::string& needle, int timeout_ms) {
			const auto deadline = std::chrono::steady_clock::now()
				+ std::chrono::milliseconds(timeout_ms);

			while (std::chrono::steady_clock::now() < deadline) {
				session.drainOutput();
				if (session.screen().toText().find(needle) != std::string::npos) return true;
				std::this_thread::sleep_for(std::chrono::milliseconds(25));
			}

			return false;
		}

		static bool waitForCount(Session& session, const std::string& needle,
				std::size_t wanted, int timeout_ms) {
			const auto deadline = std::chrono::steady_clock::now()
				+ std::chrono::milliseconds(timeout_ms);

			while (std::chrono::steady_clock::now() < deadline) {
				session.drainOutput();
				if (countOccurrences(session.screen().toText(), needle) >= wanted) return true;
				std::this_thread::sleep_for(std::chrono::milliseconds(25));
			}

			return false;
		}

		static void runCommand(Session& session, const std::string& command) {
			const std::string line = command + "\r";
			session.writeInput(line.data(), line.size());
		}

		// A resize is only real once the shell has seen it: wbsh republishes
		// COLUMNS from the pseudoconsole, so ask it what it thinks.
		static void checkResizeReachesTheShell(Report& report, Session& session) {
			session.resize(132, 24);

			// wbsh republishes COLUMNS when it draws a prompt, so give it
			// one before asking; querying immediately reads the old width.
			runCommand(session, "");
			std::this_thread::sleep_for(std::chrono::milliseconds(400));
			session.drainOutput();

			runCommand(session, "echo width=$COLUMNS");

			const bool resized = waitForText(session, "width=132", 6000);
			report.check("a resize reaches the shell through ResizePseudoConsole", resized,
				session.screen().toText());
		}

		// The console asks where the cursor went after a resize, so the
		// answers have to go out as promptly as the window sends them.
		static void resizeAndSettle(Session& session, int columns, int rows) {
			session.resize(columns, rows);

			const auto settled = std::chrono::steady_clock::now() + std::chrono::milliseconds(700);
			while (std::chrono::steady_clock::now() < settled) {
				session.drainOutput();
				std::this_thread::sleep_for(std::chrono::milliseconds(5));
			}

			session.drainOutput();
		}

		// The console repaints its viewport after a resize and forgets the
		// rest, which then lives only in scrollback here. Every line has to
		// survive that hand-off exactly once, and a line that wrapped on the
		// way out has to come back as one row once there is room again. The
		// padding keeps the probe line clear of the console's top row, where
		// a line the console cut in two stays cut.
		static void checkResizeKeepsEveryLineOnce(Report& report, Session& session) {
			const std::string line =
				"reflow-0123456789abcdefghijklmnopqrstuvwxyz-"
				"0123456789abcdefghijklmnopqrstuvwxyz-end";
			runCommand(session, "echo " + line);
			if (!waitForText(session, "\n" + line + "\n", 6000)) {
				report.check("the reflow probe line is echoed", false, session.screen().toText());
				return;
			}

			runCommand(session, "echo pad-one; echo pad-two; echo pad-three");
			if (!waitForText(session, "\npad-three\n", 6000)) {
				report.check("the padding after the probe line is echoed", false,
					session.screen().toText());
				return;
			}

			std::this_thread::sleep_for(std::chrono::milliseconds(400));
			resizeAndSettle(session, 40, 5);
			const std::size_t narrow_copies =
				countOccurrences(everyRowJoined(session.screen()), line);
			report.check("narrowing keeps each line exactly once across history and grid",
				narrow_copies == 2, std::to_string(narrow_copies));

			resizeAndSettle(session, 132, 24);
			const std::size_t wide_copies =
				countOccurrences(everyRowJoined(session.screen()), line);
			report.check("widening keeps each line exactly once across history and grid",
				wide_copies == 2, std::to_string(wide_copies));
			report.check("widening unwraps a line that had scrolled into history",
				someRowIsExactly(session.screen(), line), session.screen().toText());
		}

		// A drag commits one width after another. Rows the reflow laid out
		// remember where their line wrapped, so a wrap that fell inside a
		// run of spaces is not mistaken for the end of a line at the next
		// width; the console's own repaint must leave that knowledge alone.
		// A line the console's top row cut in two is whole again once enough
		// output has scrolled that row into history.
		static void checkDraggingThroughWidthsKeepsHistory(Report& report, Session& session) {
			const std::vector<std::string> lines = {
				"drag-a 1 trach trach          0 2026-09-25 19:08 plugins/",
				"drag-b 1 trach trach    1065984 2026-09-25 21:17 wbsh.exe",
				"drag-c 1 trach trach   11022336 2026-09-25 21:17 wbsh.pdb",
			};
			for (const std::string& line : lines) runCommand(session, "echo \"" + line + "\"");
			runCommand(session, "echo drag-pad-one; echo drag-pad-two; echo drag-pad-three");
			if (!waitForText(session, "\ndrag-pad-three\n", 6000)) {
				report.check("the drag probe lines are echoed", false, session.screen().toText());
				return;
			}

			std::this_thread::sleep_for(std::chrono::milliseconds(400));
			for (const int columns : { 100, 60, 32, 13, 32, 132 }) {
				resizeAndSettle(session, columns, 24);
			}

			runCommand(session,
				"i=0; while [ $i -lt 30 ]; do echo drag-tail-$i; i=$((i+1)); done");
			if (!waitForText(session, "\ndrag-tail-29\n", 8000)) {
				report.check("the lines after the drag are echoed", false,
					session.screen().toText());
				return;
			}

			std::this_thread::sleep_for(std::chrono::milliseconds(400));
			resizeAndSettle(session, 120, 24);

			bool intact = true;
			for (const std::string& line : lines) {
				intact = intact && someRowIsExactly(session.screen(), line);
			}

			report.check("dragging through several widths keeps history lines whole", intact,
				rowsContaining(session.screen(), "drag-"));
		}

		// cat would echo the literal text back; only the shell expands the
		// arithmetic, so the expanded form proves Ctrl-C got us a prompt.
		static void checkInterrupt(Report& report, Session& session) {
			runCommand(session, "cat");
			std::this_thread::sleep_for(std::chrono::milliseconds(600));
			session.drainOutput();

			const std::string interrupt(1, '\003');
			session.writeInput(interrupt.data(), interrupt.size());
			std::this_thread::sleep_for(std::chrono::milliseconds(400));
			session.drainOutput();

			runCommand(session, "echo interrupted-$((2+2))");

			const bool recovered = waitForText(session, "interrupted-4", 6000);
			report.check("Ctrl-C interrupts the running command", recovered,
				session.screen().toText());
		}

		// Typing a character and erasing it must leave the shell running the
		// shortened command -- the check that plain Backspace really erases.
		static void checkBackspaceErases(Report& report, Session& session) {
			KeyModes modes;
			const std::string typed = "echo erase-okZZ";
			session.writeInput(typed.data(), typed.size());
			std::this_thread::sleep_for(std::chrono::milliseconds(300));
			session.drainOutput();

			const std::string erase =
				encodeKeyPress(pressOf(VK_BACK, false, false, false), modes);
			for (int press = 0; press < 2; ++press) {
				session.writeInput(erase.data(), erase.size());
				std::this_thread::sleep_for(std::chrono::milliseconds(120));
			}

			session.drainOutput();
			runCommand(session, "");

			const bool ran = waitForText(session, "erase-ok", 6000);
			const bool erased =
				session.screen().toText().find("erase-okZ") == std::string::npos;

			report.check("Backspace erases what was typed", ran && erased,
				session.screen().toText());
		}

		static void sendKey(Session& session, unsigned int virtual_key, int times) {
			const KeyModes modes;
			const std::string bytes =
				encodeKeyPress(pressOf(virtual_key, false, false, false), modes);

			for (int press = 0; press < times; ++press) {
				session.writeInput(bytes.data(), bytes.size());
				std::this_thread::sleep_for(std::chrono::milliseconds(120));
			}

			session.drainOutput();
		}

		// Delete needs the cursor moved off the end first, so this also
		// exercises the arrow keys mid-line.
		static void checkDeleteErases(Report& report, Session& session) {
			const std::string typed = "echo cut-okZZ";
			session.writeInput(typed.data(), typed.size());
			std::this_thread::sleep_for(std::chrono::milliseconds(300));
			session.drainOutput();

			sendKey(session, VK_LEFT, 2);
			sendKey(session, VK_DELETE, 2);
			runCommand(session, "");

			const bool ran = waitForText(session, "cut-ok", 6000);
			const bool erased =
				session.screen().toText().find("cut-okZ") == std::string::npos;

			report.check("Delete erases mid-line", ran && erased, session.screen().toText());
		}

		// ConPTY never forwards the alt-screen sequences, so a pager draws
		// into the main grid; what matters is that quitting it leaves a
		// working prompt and the scrollback that was there before.
		static void checkPagerReturnsToShell(Report& report, Session& session) {
			const int history_before = session.screen().scrollbackRows();

			runCommand(session, "ls /c/Windows/System32/drivers/etc | less");
			std::this_thread::sleep_for(std::chrono::milliseconds(1200));
			session.drainOutput();

			const std::string quit = "q";
			session.writeInput(quit.data(), quit.size());
			std::this_thread::sleep_for(std::chrono::milliseconds(800));
			session.drainOutput();

			// The echo of the typed line holds the marker too; only the shell
			// expands the arithmetic, so the expanded form proves it ran.
			runCommand(session, "echo pager-done-$((3+4))");

			const bool prompt_back = waitForText(session, "pager-done-7", 6000);
			const bool history_kept = session.screen().scrollbackRows() >= history_before;

			report.check("quitting a pager leaves a working prompt", prompt_back,
				session.screen().toText());
			report.check("a pager does not discard scrollback", history_kept, "");
		}

		// Stands in for the window: collects the list the shell sends and
		// answers with a choice, so the whole round trip runs headless.
		class AutoPicker : public PickHandler {
		public:
			explicit AutoPicker(Session& session) : session_(session) {}

			void pickBegin(const std::string&) override { picker_.begin("fzf"); }
			void pickItem(const std::string& text) override { picker_.addItem(text); }
			void pickCancel() override { picker_.cancel(); }

			void pickEnd() override {
				picker_.finish();
				saw_list = true;
				item_count = picker_.itemCount();

				for (char letter : wanted) picker_.typeCharacter(static_cast<char32_t>(letter));
				answered = picker_.chosen();

				const std::string reply = answered + "\r";
				session_.writeInput(reply.data(), reply.size());
				picker_.cancel();
			}

			std::string wanted;
			std::string answered;
			std::size_t item_count = 0;
			bool saw_list = false;

		private:
			Session& session_;
			Picker   picker_;
		};

		static void checkPickRoundTrip(Report& report, const std::wstring& command_line) {
			// Without this the shell draws its own picker and waits for keys
			// that never come; the child inherits what is set here.
			::SetEnvironmentVariableW(L"WBSHTERM_PICKER", L"1");

			Session session;
			std::string error;
			if (!session.start({ command_line }, 100, 16, error)) {
				report.check("the shell hands its picker to the terminal", false, error);
				return;
			}

			AutoPicker picker(session);
			picker.wanted = "tests";
			session.screen().setPickHandler(&picker);

			waitForText(session, "$", 8000);
			runCommand(session, "cd wbshterm");
			std::this_thread::sleep_for(std::chrono::milliseconds(500));
			session.drainOutput();

			runCommand(session, "fzf");

			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
			while (std::chrono::steady_clock::now() < deadline) {
				session.drainOutput();
				if (session.screen().workingDirectory().find("tests") != std::string::npos) break;
				std::this_thread::sleep_for(std::chrono::milliseconds(50));
			}

			const std::string directory = session.screen().workingDirectory();

			report.check("the shell hands its picker to the terminal",
				picker.saw_list && picker.item_count > 0, std::to_string(picker.item_count));
			report.check("the terminal's choice reaches the shell",
				picker.answered == "tests", picker.answered);
			report.check("the shell acts on what was chosen",
				directory.find("wbshterm/tests") != std::string::npos
				|| directory.find("wbshterm\\tests") != std::string::npos, directory);

			session.stop();
		}

		static std::string forwardSlashes(std::string text) {
			std::replace(text.begin(), text.end(), '\\', '/');
			return text;
		}

		static void makeCandidateFolder(const std::filesystem::path& folder, int count) {
			std::error_code ec;
			std::filesystem::remove_all(folder, ec);
			std::filesystem::create_directories(folder / L"zzz-target", ec);

			for (int i = 0; i < count; ++i) {
				char name[32] = {};
				std::snprintf(name, sizeof(name), "cand%04d.txt", i);
				std::ofstream out(folder / name, std::ios::binary | std::ios::trunc);
			}
		}

		// ConPTY forwards only a few kilobytes of OSC output before it drops
		// the rest, so a directory of hundreds of entries used to arrive
		// truncated -- taking the "end" that opens the overlay with it.
		static void checkLongPickList(Report& report, const std::wstring& command_line,
				const std::wstring& directory) {
			const std::filesystem::path folder =
				std::filesystem::path(directory) / L"pick-many";
			makeCandidateFolder(folder, 600);

			::SetEnvironmentVariableW(L"WBSHTERM_PICKER", L"1");

			Session session;
			std::string error;
			if (!session.start({ command_line }, 100, 16, error)) {
				report.check("a long list survives the trip to the terminal", false, error);
				return;
			}

			AutoPicker picker(session);
			picker.wanted = "zzztarget";
			session.screen().setPickHandler(&picker);

			waitForText(session, "$", 8000);
			runCommand(session, "cd \"" + forwardSlashes(folder.u8string()) + "\"");
			std::this_thread::sleep_for(std::chrono::milliseconds(500));
			session.drainOutput();

			runCommand(session, "fzf");

			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
			while (std::chrono::steady_clock::now() < deadline) {
				session.drainOutput();
				if (session.screen().workingDirectory().find("zzz-target") != std::string::npos) {
					break;
				}
				std::this_thread::sleep_for(std::chrono::milliseconds(50));
			}

			const std::string directory_now = session.screen().workingDirectory();

			report.check("a long list survives the trip to the terminal",
				picker.item_count == 601, std::to_string(picker.item_count));
			report.check("a choice from a long list reaches the shell",
				picker.answered == "zzz-target", picker.answered);
			report.check("the shell acts on a choice from a long list",
				directory_now.find("zzz-target") != std::string::npos, directory_now);

			session.stop();

			std::error_code ec;
			std::filesystem::remove_all(folder, ec);
		}

		// In a pipeline the stage does not own stdout -- `ls | fzf` hands it a
		// pipe -- so both halves of the handover have to use the console device
		// instead: the request out, and the answer back in.
		static void checkPipedPickRoundTrip(Report& report, const std::wstring& command_line,
				const std::wstring& directory) {
			const std::filesystem::path folder =
				std::filesystem::path(directory) / L"pick-piped";
			makeCandidateFolder(folder, 5);

			::SetEnvironmentVariableW(L"WBSHTERM_PICKER", L"1");

			Session session;
			std::string error;
			if (!session.start({ command_line }, 100, 16, error)) {
				report.check("a picker behind a pipe still reaches the terminal", false, error);
				return;
			}

			AutoPicker picker(session);
			picker.wanted = "zzztarget";
			session.screen().setPickHandler(&picker);

			waitForText(session, "$", 8000);
			runCommand(session, "cd \"" + forwardSlashes(folder.u8string()) + "\"");
			std::this_thread::sleep_for(std::chrono::milliseconds(500));
			session.drainOutput();

			runCommand(session, "ls | fzf | cat");

			const bool echoed = waitForText(session, "zzz-target", 15000);

			report.check("a picker behind a pipe still reaches the terminal",
				picker.saw_list && picker.item_count > 0,
				std::to_string(picker.item_count));
			// ls marks a directory with a trailing slash, so the answer is
			// the listed name rather than the bare one.
			report.check("a choice behind a pipe comes back out of the pipeline",
				echoed && picker.answered.rfind("zzz-target", 0) == 0, picker.answered);

			session.stop();

			std::error_code ec;
			std::filesystem::remove_all(folder, ec);
		}

		// The banner promises Ctrl-D quits, so the window has to see the shell
		// go away when it is pressed on an empty line.
		static void checkCtrlDEndsTheSession(Report& report, const std::wstring& command_line) {
			Session session;
			std::string error;
			if (!session.start({ command_line }, 90, 12, error)) {
				report.check("Ctrl-D on an empty line ends the session", false, error);
				return;
			}

			waitForText(session, "$", 8000);

			const std::string eot(1, '\004');
			session.writeInput(eot.data(), eot.size());

			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(6);
			while (session.childRunning() && std::chrono::steady_clock::now() < deadline) {
				session.drainOutput();
				std::this_thread::sleep_for(std::chrono::milliseconds(50));
			}

			const bool ended = !session.childRunning();
			report.check("Ctrl-D on an empty line ends the session", ended,
				session.screen().toText());
			session.stop();
		}

		// Marks are worth nothing unless the shell actually sends them.
		static void checkShellEmitsMarks(Report& report, Session& session) {
			runCommand(session, "echo mark-probe");
			waitForText(session, "mark-probe", 6000);

			const std::vector<CommandBlock>& blocks = session.screen().commandBlocks();
			bool finished_with_status = false;
			for (const CommandBlock& block : blocks) {
				if (block.finished && block.exit_status == 0) finished_with_status = true;
			}

			report.check("the shell marks its prompts", !blocks.empty(),
				std::to_string(blocks.size()));
			report.check("the shell reports how a command ended", finished_with_status, "");
			report.check("the shell reports its working directory",
				!session.screen().workingDirectory().empty(),
				session.screen().workingDirectory());
		}

		// The encoder is only right if the shell's line editor agrees: Up
		// must recall the previous command through ConPTY's key translation.
		static void checkHistoryRecall(Report& report, Session& session) {
			const std::size_t before =
				countOccurrences(session.screen().toText(), "selftest-marker");

			KeyModes modes;
			modes.application_cursor = session.screen().applicationCursorKeys();

			const std::string up = encodeKeyPress(pressOf(VK_UP, false, false, false), modes);
			session.writeInput(up.data(), up.size());

			const bool recalled = waitForCount(session, "selftest-marker", before + 1, 5000);
			report.check("Up recalls the previous command", recalled, session.screen().toText());
			if (!recalled) return;

			const std::string enter = "\r";
			session.writeInput(enter.data(), enter.size());

			const bool ran = waitForCount(session, "selftest-marker", before + 2, 5000);
			report.check("the recalled command runs again", ran, session.screen().toText());
		}

		static void checkLiveSession(Report& report, const std::wstring& command_line) {
			Session session;
			std::string error;
			if (!session.start({ command_line }, 200, 12, error)) {
				report.check("the shell starts on a pseudoconsole", false, error);
				return;
			}

			report.check("the shell starts on a pseudoconsole", true, "");

			const bool prompt = waitForText(session, "$", 8000);
			report.check("the shell renders a prompt", prompt, session.screen().toText());

			const std::string command = "echo selftest-marker\r";
			session.writeInput(command.data(), command.size());

			const bool echoed = waitForText(session, "selftest-marker", 8000);
			report.check("a typed command runs and its output is parsed into the grid", echoed,
				session.screen().toText());

			checkHistoryRecall(report, session);
			checkShellEmitsMarks(report, session);
			checkBackspaceErases(report, session);
			checkDeleteErases(report, session);
			checkPagerReturnsToShell(report, session);
			checkInterrupt(report, session);
			checkResizeReachesTheShell(report, session);
			checkResizeKeepsEveryLineOnce(report, session);
			checkDraggingThroughWidthsKeepsHistory(report, session);
			session.stop();
		}


		static PaneMetrics layoutMetrics(float width, float height) {
			PaneMetrics metrics;
			metrics.client      = D2D1::RectF(0.0f, 0.0f, width, height);
			metrics.cell_width  = 10.0f;
			metrics.cell_height = 20.0f;
			metrics.padding     = 5.0f;
			metrics.divider     = 6.0f;
			return metrics;
		}

		static std::unique_ptr<Pane> freshPane() {
			return std::make_unique<Pane>();
		}

		// Committing is what the window does once a drag settles, and it is
		// the only way the grid sizes the layout asked for reach a Screen.
		static void layoutAndCommit(PaneTree& tree, const PaneMetrics& metrics) {
			tree.layout(metrics);
			for (PaneNode* leaf : tree.leaves()) leaf->pane()->commitGridSize();
		}

		static float widthOf(const PaneNode& node) {
			return node.bounds().right - node.bounds().left;
		}

		static float heightOf(const PaneNode& node) {
			return node.bounds().bottom - node.bounds().top;
		}

		static void checkLonePaneTakesTheClient(Report& report) {
			PaneTree tree;
			tree.adopt(freshPane());
			layoutAndCommit(tree, layoutMetrics(405.0f, 250.0f));

			const PaneNode* only = tree.focused();
			const bool filled = only != nullptr
				&& widthOf(*only) == 405.0f && heightOf(*only) == 250.0f;

			report.check("a lone pane takes the whole client area", filled, "");
			report.check("a lone pane has no divider", tree.dividers().empty(), "");
			report.check("a lone pane sizes its grid to its rectangle",
				only != nullptr && only->pane()->screen().columns() == 39
					&& only->pane()->screen().rows() == 12, "");
		}

		static void checkColumnSplitSharesTheWidth(Report& report) {
			PaneTree tree;
			tree.adopt(freshPane());
			tree.splitFocused(SplitAxis::Columns, freshPane());

			const PaneMetrics metrics = layoutMetrics(406.0f, 250.0f);
			layoutAndCommit(tree, metrics);

			const std::vector<PaneNode*> leaves = tree.leaves();
			const bool two = leaves.size() == 2;
			const float spent = two
				? widthOf(*leaves[0]) + widthOf(*leaves[1]) + metrics.divider
				: 0.0f;

			report.check("a split makes a second pane", two, "");
			report.check("both panes and the divider fill the width", spent == 406.0f,
				std::to_string(spent));
			report.check("a split leaves one divider behind", tree.dividers().size() == 1, "");
			report.check("the focus follows the new pane",
				two && tree.focused() == leaves[1], "");
		}

		static void checkSplitSnapsToWholeCells(Report& report) {
			PaneTree tree;
			tree.adopt(freshPane());
			tree.splitFocused(SplitAxis::Columns, freshPane());
			layoutAndCommit(tree, layoutMetrics(405.0f, 250.0f));

			const std::vector<PaneNode*> leaves = tree.leaves();
			const bool two = leaves.size() == 2;

			report.check("the first pane snaps down to whole cells",
				two && widthOf(*leaves[0]) == 190.0f,
				two ? std::to_string(widthOf(*leaves[0])) : "");
			report.check("the second pane absorbs the odd pixels",
				two && widthOf(*leaves[1]) == 209.0f,
				two ? std::to_string(widthOf(*leaves[1])) : "");
			report.check("neither pane is left holding a sliver of a cell",
				two && leaves[0]->pane()->screen().columns() == 18
					&& leaves[1]->pane()->screen().columns() == 19, "");
		}

		static void checkRowSplitSharesTheHeight(Report& report) {
			PaneTree tree;
			tree.adopt(freshPane());
			tree.splitFocused(SplitAxis::Rows, freshPane());
			layoutAndCommit(tree, layoutMetrics(400.0f, 246.0f));

			const std::vector<PaneNode*> leaves = tree.leaves();
			const bool two = leaves.size() == 2;
			const float spent = two
				? heightOf(*leaves[0]) + heightOf(*leaves[1]) + 6.0f
				: 0.0f;

			report.check("a row split shares the height", spent == 246.0f,
				std::to_string(spent));
			report.check("a row split keeps the full width",
				two && widthOf(*leaves[0]) == 400.0f && widthOf(*leaves[1]) == 400.0f, "");
		}

		static void checkClosingGivesTheSpaceToTheSibling(Report& report) {
			PaneTree tree;
			tree.adopt(freshPane());
			tree.splitFocused(SplitAxis::Columns, freshPane());
			layoutAndCommit(tree, layoutMetrics(406.0f, 250.0f));

			const std::vector<PaneNode*> before = tree.leaves();
			const bool two = before.size() == 2;
			PaneNode* survivor = two ? before[0] : nullptr;

			const bool closed = two && tree.close(before[1]);
			layoutAndCommit(tree, layoutMetrics(406.0f, 250.0f));

			report.check("closing a pane leaves the tree standing", closed, "");
			report.check("the survivor takes the whole client area",
				survivor != nullptr && widthOf(*survivor) == 406.0f, "");
			report.check("the divider goes with the pane", tree.dividers().empty(), "");
			report.check("the focus lands on the survivor", tree.focused() == survivor, "");
		}

		static void checkTheLastPaneCannotClose(Report& report) {
			PaneTree tree;
			tree.adopt(freshPane());
			layoutAndCommit(tree, layoutMetrics(400.0f, 240.0f));

			report.check("the last pane refuses to close", !tree.close(tree.focused()), "");
			report.check("refusing to close leaves the pane in place",
				tree.leaves().size() == 1, "");
		}

		// left | right, with the right column split into a top and a bottom.
		static void buildCorner(PaneTree& tree) {
			tree.adopt(freshPane());
			tree.splitFocused(SplitAxis::Columns, freshPane());
			tree.splitFocused(SplitAxis::Rows, freshPane());
			layoutAndCommit(tree, layoutMetrics(400.0f, 246.0f));
		}

		static void checkNavigationFollowsGeometry(Report& report) {
			PaneTree tree;
			buildCorner(tree);

			const std::vector<PaneNode*> leaves = tree.leaves();
			if (leaves.size() != 3) {
				report.check("three panes make a corner", false, std::to_string(leaves.size()));
				return;
			}

			PaneNode* left   = leaves[0];
			PaneNode* top    = leaves[1];
			PaneNode* bottom = leaves[2];

			tree.focusOn(top);
			report.check("left of the top-right pane is the left column",
				tree.neighbour(PaneDirection::Left) == left, "");
			report.check("below the top-right pane is the bottom-right one",
				tree.neighbour(PaneDirection::Down) == bottom, "");

			tree.focusOn(bottom);
			report.check("above the bottom-right pane is the top-right one",
				tree.neighbour(PaneDirection::Up) == top, "");

			tree.focusOn(left);
			report.check("the neighbour to the right is the pane sharing the most edge",
				tree.neighbour(PaneDirection::Right) == bottom, "");
			report.check("nothing lies left of the leftmost pane",
				tree.neighbour(PaneDirection::Left) == nullptr, "");
		}

		static void checkHitTestingFindsThePane(Report& report) {
			PaneTree tree;
			buildCorner(tree);

			const std::vector<PaneNode*> leaves = tree.leaves();
			const bool three = leaves.size() == 3;

			report.check("a point in the left column hits the left pane",
				three && tree.leafAt(10.0f, 10.0f) == leaves[0], "");
			report.check("a point below the horizontal divider hits the bottom pane",
				three && tree.leafAt(300.0f, 240.0f) == leaves[2], "");
			report.check("a point on a divider belongs to no pane",
				tree.leafAt(192.0f, 100.0f) == nullptr, "");
			report.check("a divider is found where it was drawn",
				tree.dividerAt(192.0f, 100.0f, 2.0f) != nullptr, "");
		}

		static void checkZoomGivesOnePaneEverything(Report& report) {
			PaneTree tree;
			buildCorner(tree);
			PaneNode* zoomed = tree.focused();

			tree.toggleZoom();
			layoutAndCommit(tree, layoutMetrics(400.0f, 246.0f));

			const bool filled = zoomed != nullptr && widthOf(*zoomed) == 400.0f
				&& heightOf(*zoomed) == 246.0f;
			const std::vector<PaneNode*> leaves = tree.leaves();

			report.check("zooming hands the client area to one pane", filled, "");
			report.check("zooming empties every other pane",
				leaves.size() == 3 && widthOf(*leaves[0]) == 0.0f, "");
			report.check("a zoomed layout draws no dividers", tree.dividers().empty(), "");

			tree.toggleZoom();
			layoutAndCommit(tree, layoutMetrics(400.0f, 246.0f));
			report.check("unzooming puts the other panes back",
				tree.leaves().size() == 3 && widthOf(*tree.leaves()[0]) > 0.0f, "");
		}

		static void checkDraggingMovesTheDivider(Report& report) {
			PaneTree tree;
			tree.adopt(freshPane());
			tree.splitFocused(SplitAxis::Columns, freshPane());
			layoutAndCommit(tree, layoutMetrics(406.0f, 250.0f));

			PaneNode* branch = tree.dividerAt(202.0f, 100.0f, 3.0f);
			report.check("a divider can be picked up", branch != nullptr, "");
			if (branch == nullptr) return;

			tree.dragDivider(branch, 100.0f, 100.0f);
			layoutAndCommit(tree, layoutMetrics(406.0f, 250.0f));

			const std::vector<PaneNode*> leaves = tree.leaves();
			const bool two = leaves.size() == 2;

			report.check("dragging a divider narrows the pane before it",
				two && widthOf(*leaves[0]) == 100.0f,
				two ? std::to_string(widthOf(*leaves[0])) : "");
			report.check("a dragged pane keeps a whole-cell grid",
				two && leaves[0]->pane()->screen().columns() == 9, "");
		}


		static void checkKeyBindingParsing(Report& report) {
			KeyPress simple;
			const bool read_simple = parseKeyBinding("ctrl+a", simple);

			report.check("a binding reads its modifier and its key",
				read_simple && simple.control && simple.virtual_key == 'A'
					&& !simple.alt && !simple.shift, "");

			KeyPress loud;
			report.check("a binding is case-insensitive",
				parseKeyBinding("CTRL+B", loud) && loud.control && loud.virtual_key == 'B', "");

			KeyPress stacked;
			const bool read_stacked = parseKeyBinding("alt+shift+space", stacked);
			report.check("modifiers stack in any order",
				read_stacked && stacked.alt && stacked.shift && !stacked.control
					&& stacked.virtual_key == VK_SPACE, "");

			KeyPress ignored;
			KeyPress function_key;
			report.check("a binding names a function key",
				parseKeyBinding("ctrl+f12", function_key) && function_key.control
					&& function_key.virtual_key == VK_F12, "");

			KeyPress page;
			report.check("a binding names a navigation key",
				parseKeyBinding("shift+pageup", page) && page.shift && page.virtual_key == VK_PRIOR,
				"");

			report.check("a binding naming no key is refused",
				!parseKeyBinding("ctrl+", ignored), "");
			report.check("a binding naming two keys is refused",
				!parseKeyBinding("ctrl+a+b", ignored), "");
			report.check("a binding naming an unknown key is refused",
				!parseKeyBinding("ctrl+wibble", ignored), "");

			KeyPress terminal_key;
			parseKeyBinding("ctrl+alt+t", terminal_key);
			report.check("a hotkey registers its modifiers and fires once while held",
				hotkeyModifiers(terminal_key) == (MOD_CONTROL | MOD_ALT | MOD_NOREPEAT), "");
		}

		static TitleBar barOfWidth(float width, bool on_right) {
			TitleBarMetrics metrics;
			metrics.height   = 38.0f;
			metrics.diameter = 12.0f;
			metrics.gap      = 8.0f;
			metrics.margin   = 14.0f;
			metrics.on_right = on_right;

			TitleBar bar;
			bar.applyMetrics(metrics);
			bar.setBounds(D2D1::RectF(0.0f, 0.0f, width, metrics.height));
			return bar;
		}

		static void checkTitleBarGeometry(Report& report) {
			const TitleBar bar = barOfWidth(600.0f, true);

			const D2D1_ELLIPSE close = bar.circleOf(TitleButton::Close);
			const D2D1_ELLIPSE minimize = bar.circleOf(TitleButton::Minimize);
			const D2D1_ELLIPSE zoom = bar.circleOf(TitleButton::Zoom);

			report.check("close sits a margin in from the right",
				close.point.x == 580.0f, std::to_string(close.point.x));
			report.check("the lights run inwards, evenly spaced",
				close.point.x - minimize.point.x == 20.0f
					&& minimize.point.x - zoom.point.x == 20.0f, "");
			report.check("the lights sit on the bar's centre line",
				close.point.y == 19.0f && zoom.point.y == 19.0f,
				std::to_string(close.point.y));
			report.check("a light is as wide as it is tall",
				close.radiusX == 6.0f && close.radiusY == 6.0f, "");

			const TitleBar left = barOfWidth(600.0f, false);
			report.check("on the left, close leads from the other end",
				left.circleOf(TitleButton::Close).point.x == 20.0f
					&& left.circleOf(TitleButton::Zoom).point.x == 60.0f, "");
			report.check("either side reserves the same width",
				bar.clusterWidth() == left.clusterWidth(), "");
		}

		static void checkTitleBarHitTesting(Report& report) {
			TitleBar bar = barOfWidth(600.0f, true);

			report.check("the middle of a light hits it",
				bar.buttonAt(580.0f, 19.0f) == TitleButton::Close, "");
			report.check("each light answers for itself",
				bar.buttonAt(560.0f, 19.0f) == TitleButton::Minimize
					&& bar.buttonAt(540.0f, 19.0f) == TitleButton::Zoom, "");
			report.check("a light is reachable a little outside its circle",
				bar.buttonAt(571.0f, 19.0f) == TitleButton::Close, "");
			report.check("the empty caption is not a light",
				bar.buttonAt(300.0f, 19.0f) == TitleButton::None, "");
			report.check("below the bar is not the bar",
				!bar.holdsPoint(300.0f, 60.0f)
					&& bar.buttonAt(580.0f, 60.0f) == TitleButton::None, "");
			report.check("the caption still counts as the bar",
				bar.holdsPoint(300.0f, 19.0f), "");

			report.check("a new hover is a change worth repainting",
				bar.setHovered(TitleButton::Zoom), "");
			report.check("the same hover twice is not",
				!bar.setHovered(TitleButton::Zoom), "");
		}

		// Height zero is how the ordinary Windows frame is asked for: every
		// point then falls through to the grid underneath.
		static void checkTitleBarCanBeTurnedOff(Report& report) {
			TitleBar bar = barOfWidth(600.0f, true);
			TitleBarMetrics none;
			none.height = 0.0f;
			bar.applyMetrics(none);
			bar.setBounds(D2D1::RectF(0.0f, 0.0f, 600.0f, 0.0f));

			report.check("a bar of no height holds nothing",
				!bar.holdsPoint(580.0f, 0.0f) && !bar.holdsPoint(300.0f, 19.0f), "");
			report.check("a bar of no height has no lights",
				bar.buttonAt(580.0f, 0.0f) == TitleButton::None, "");
		}

		static bool writeReport(const std::wstring& path, const std::string& text) {
			FILE* file = nullptr;
			if (_wfopen_s(&file, path.c_str(), L"wb") != 0 || file == nullptr) return false;

			std::fwrite(text.data(), 1, text.size(), file);
			std::fclose(file);
			return true;
		}

	} /* namespace test */

	static std::wstring reportDirectory(const std::wstring& report_path) {
		const std::size_t cut = report_path.find_last_of(L"/\\");
		return cut == std::wstring::npos ? std::wstring() : report_path.substr(0, cut + 1);
	}

	static void runGridChecks(test::Report& report) {
		test::checkPlainText(report);
		test::checkCursorMotion(report);
		test::checkEraseInLine(report);
		test::checkShiftInTakesACell(report);
		test::checkShiftInIsZeroWidthWithoutGlyphs(report);
		test::checkWrapAndScroll(report);
		test::checkSgrColors(report);
		test::checkTruecolorAndOsc(report);
		test::checkUtf8(report);
		test::checkSplitSequence(report);
		test::checkInsertDelete(report);
		test::checkQueryReplies(report);
		test::checkSynchronizedOutput(report);
		test::checkShellMarksMakeBlocks(report);
		test::checkBlockNavigation(report);
		test::checkBlockOutputSelection(report);
		test::checkWorkingDirectoryReport(report);
	}

	static void runPickerChecks(test::Report& report, const std::wstring& directory) {
		test::checkFuzzyMatching(report);
		test::checkPickerFiltering(report);
		test::checkRankingPrefersTightMatches(report);
		test::checkAnOverlongListSaysSo(report);
		test::checkPickerSelection(report);
		test::checkPickRequestParsing(report);
		test::checkTmuxRequestParsing(report);
		test::checkPickListArrivesAsFile(report, directory);
	}

	static void runViewChecks(test::Report& report) {
		test::checkScrollbackKeepsLines(report);
		test::checkAltScreenKeepsHistory(report);
		test::checkEraseSavedLinesDropsScrollback(report);
		test::checkScrollbackClearRequest(report);
		test::checkViewScrolling(report);
		test::checkTypingRepaintsOnlyAChangedView(report);
		test::checkScrolledViewHoldsStill(report);
		test::checkScrollbarFollowsTheView(report);
		test::checkGrownGridRestsOnItsText(report);
		test::checkScrollbarHitTesting(report);
		test::checkSelectionText(report);
		test::checkSelectionShape(report);
		test::checkCharacterWidths(report);
		test::checkWideCharactersTakeTwoCells(report);
		test::checkResizeKeepsContent(report);
		test::checkResizeRewrapsLongLines(report);
		test::checkResizeRewrapsScrollback(report);
		test::checkRewrapKeepsWrapsInsideSpaces(report);
		test::checkDragKeepsHistoryLinesWhole(report);
		test::checkLineCutAtTheConsoleTopRowRejoins(report);
		test::checkGrowingRowsKeepsContentAtTheTop(report);
		test::checkResizeMovesCommandBlocks(report);
		test::checkResizeOnAltScreenReflowsThePrimary(report);
		test::checkHistoryStoreRoundTrip(report);
		test::checkHistoryFileReusesDroppedSpace(report);
		test::checkOldRowsSwapOutToDisk(report);
		test::checkCommandBlocksFollowSwappedRows(report);
		test::checkSearchReachesDiskHistory(report);
		test::checkSearchCrossesSoftWraps(report);
		test::checkSearchFoldsCaseBeyondAscii(report);
		test::checkSearchRunsInSlices(report);
		test::checkSearchFollowsForgottenRows(report);
	}

	static void runLayoutChecks(test::Report& report) {
		test::checkLonePaneTakesTheClient(report);
		test::checkColumnSplitSharesTheWidth(report);
		test::checkSplitSnapsToWholeCells(report);
		test::checkRowSplitSharesTheHeight(report);
		test::checkClosingGivesTheSpaceToTheSibling(report);
		test::checkTheLastPaneCannotClose(report);
		test::checkNavigationFollowsGeometry(report);
		test::checkHitTestingFindsThePane(report);
		test::checkZoomGivesOnePaneEverything(report);
		test::checkDraggingMovesTheDivider(report);
	}

	static void runTitleBarChecks(test::Report& report) {
		test::checkTitleBarGeometry(report);
		test::checkTitleBarHitTesting(report);
		test::checkTitleBarCanBeTurnedOff(report);
	}

	static void runSettingsChecks(test::Report& report, const std::wstring& directory) {
		test::checkThemesAreAvailable(report);
		test::checkConfigRoundTrip(report, directory);
		test::checkThemeOverridesIgnoreOrder(report, directory);
		test::checkMenuOffersCustomisation(report);

		const test::ThemeFolderFixture themes = test::makeThemeFolder(directory);
		test::checkThemesFolder(report, themes);
		test::checkFolderThemeReachesConfigAndMenu(report, themes);
		test::checkThemesFolderIsCreated(report, themes.themes);
		test::checkFetchPanelLayout(report);
		test::checkFetchPanelGrowsWithRows(report);
		test::checkStartupFetchSetting(report, directory);
		test::checkStatusBarSettings(report, directory);
		test::checkSystemInfoText(report);
		test::checkShippedThemesAreWrittenOut(report, themes.themes);
		test::checkThemeEditsAreNoticed(report, themes.config_path);
		test::removeThemeFolder(themes);

		test::checkMenuChoicesApply(report);
		test::checkMenuChoicesPersist(report, directory);
		test::checkTrailingCommentsStay(report, directory);
	}

	static void runScriptChecks(test::Report& report, const std::wstring& directory) {
		test::checkScriptOverridesConfig(report, directory);
		test::checkScriptStatusHandlers(report, directory);
		test::checkScriptTitleAndFetch(report, directory);
		test::checkScriptTick(report, directory);
		test::checkScriptBindings(report, directory);
		test::checkScriptErrorsAreKept(report, directory);
		test::checkLoopingHandlerIsStopped(report, directory);
		test::checkLoopingScriptIsStopped(report, directory);
		test::checkLoopingBindingIsStopped(report, directory);
		test::checkExampleScript(report, directory);
	}

	static void runKeyChecks(test::Report& report) {
		test::checkCursorKeyEncoding(report);
		test::checkModifierParameters(report);
		test::checkFunctionAndEditingKeys(report);
		test::checkEraseKeys(report);
		test::checkTextKeysFallThrough(report);
		test::checkPasteEncoding(report);
		test::checkDroppedPathJoining(report);
		test::checkKeyBindingParsing(report);
	}

	static void runLiveChecks(test::Report& report, const std::wstring& command_line,
			const std::wstring& directory) {
		test::checkLiveSession(report, command_line);
		test::checkPickRoundTrip(report, command_line);
		test::checkLongPickList(report, command_line, directory);
		test::checkPipedPickRoundTrip(report, command_line, directory);
		test::checkCtrlDEndsTheSession(report, command_line);
	}

	bool runSelfTest(const std::wstring& report_path, const std::wstring& shell_command_line) {
		test::Report report;
		const std::wstring directory = reportDirectory(report_path);

		runGridChecks(report);
		runVtChecks(report);
		runMarkChecks(report);
		runLinkChecks(report);
		runSearchChecks(report);
		runPlacementChecks(report);
		runSelectionChecks(report);
		runAttentionChecks(report);
		runPickerChecks(report, directory);
		runViewChecks(report);
		runLayoutChecks(report);
		runTitleBarChecks(report);
		runTabChecks(report, directory);
		runProfileChecks(report, directory);
		runCloseChecks(report);
		runRenderChecks(report);
		runSettingsChecks(report, directory);
		runScriptChecks(report, directory);
		runKeyChecks(report);
		runInputChecks(report);
		runKittyChecks(report);
		runAccessibilityChecks(report);
		runLiveChecks(report, shell_command_line, directory);

		test::writeReport(report_path, report.text());
		return report.passed();
	}

} /* namespace wbshterm */
