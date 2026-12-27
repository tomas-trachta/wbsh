/**
 * @file selftest_search.cpp
 * @brief Self-test checks for the search box: every match in view, the count
 *        kept true while output arrives, searching while typing, and the
 *        switches for case and expressions.
 */

#include "selftest_internal.h"

#include "box_input.h"
#include "search.h"
#include "utf8.h"

#include <windows.h>

#include <chrono>
#include <string>
#include <vector>

namespace wbshterm {

	namespace test {

		static const std::chrono::milliseconds kNoTime(0);

		static void feedLines(Screen& screen, const std::string& line, int count) {
			for (int index = 0; index < count; ++index) feedToScreen(screen, line + "\r\n");
		}

		static void typeQuery(SearchBox& search, const std::string& text) {
			for (const char letter : text) {
				search.typeCharacter(static_cast<unsigned char>(letter));
			}
		}

		/** Searches for the typed query and counts it, both to the end. */
		static bool settle(SearchBox& search, const Screen& screen, const TerminalView& view,
				SearchHit& hit) {
			search.startTyped(screen, view);

			SearchStep result = SearchStep::kPending;
			while (result == SearchStep::kPending) result = search.step(screen, view, kNoTime, hit);
			while (search.counting()) search.countOn(screen, kNoTime);
			return result == SearchStep::kFound;
		}

		static bool captionHas(const SearchBox& search, const Screen& screen,
				const std::wstring& text) {
			return search.caption(screen).find(text) != std::wstring::npos;
		}

		static std::string captionText(const SearchBox& search, const Screen& screen) {
			return narrowUtf16(search.caption(screen));
		}

		static void checkEveryMatchInView(Report& report) {
			Screen screen(20, 4);
			feedToScreen(screen, "one two one\r\nnone\r\nONE\r\nthree\r\nlast one");

			SearchBox search;
			search.open();
			typeQuery(search, "one");

			const std::vector<SearchHit> all = search.hitsInView(screen, 0);
			report.check("every match in view is found, several in a row too",
				all.size() == 4 && all[0].column == 0 && all[1].column == 8
					&& all[1].end_column == 10 && all[2].row == 1 && all[3].row == 2,
				std::to_string(all.size()));
			report.check("the view's top row decides which",
				search.hitsInView(screen, 1).size() == 3, "");

			search.close();
			report.check("a closed box marks nothing", search.hitsInView(screen, 0).empty(), "");
		}

		static void checkMatchReachingIntoView(Report& report) {
			Screen screen(6, 2);
			feedToScreen(screen, "abcdefghijkl\r\nx");

			SearchBox search;
			search.open();
			typeQuery(search, "efgh");
			const std::vector<SearchHit> hits = search.hitsInView(screen, 1);
			report.check("a match that began above the view is marked in it",
				hits.size() == 1 && hits[0].row == 0 && hits[0].end_row == 1
					&& hits[0].end_column == 1, std::to_string(hits.size()));
		}

		static void checkCountAndNumber(Report& report) {
			Screen screen(20, 4);
			feedLines(screen, "a match and a match", 27);
			TerminalView view;
			view.followOutput(screen);

			SearchBox search;
			search.open();
			typeQuery(search, "match");

			SearchHit hit;
			const bool found = settle(search, screen, view, hit);
			report.check("the box says which match of how many it is at",
				found && captionHas(search, screen, L"(54 of 54)"), captionText(search, screen));

			search.find(screen, view, true, hit);
			search.find(screen, view, true, hit);
			report.check("and goes along with Enter",
				captionHas(search, screen, L"(52 of 54)"), captionText(search, screen));
		}

		static void checkCountRunsInSlices(Report& report) {
			Screen screen(20, 4);
			feedLines(screen, "needle", 300);
			TerminalView view;
			view.followOutput(screen);

			SearchBox search;
			search.open();
			typeQuery(search, "needle");
			search.countOn(screen, kNoTime);
			report.check("a slice with no time left leaves the count open",
				search.counting() && captionHas(search, screen, L"1\u2026"),
				captionText(search, screen));

			SearchHit hit;
			settle(search, screen, view, hit);
			report.check("and it ends with the whole of it",
				!search.counting() && captionHas(search, screen, L"300 of 300"),
				captionText(search, screen));
		}

		static void checkCountFollowsOutput(Report& report) {
			Screen screen(20, 4);
			feedLines(screen, "needle", 10);
			feedToScreen(screen, "nee");
			TerminalView view;
			view.followOutput(screen);

			SearchBox search;
			search.open();
			typeQuery(search, "needle");
			SearchHit hit;
			settle(search, screen, view, hit);
			const bool before = captionHas(search, screen, L"10 of 10");

			feedToScreen(screen, "dle\r\nhay\r\nneedle\r\n");
			search.noteOutput();
			while (search.counting()) search.countOn(screen, kNoTime);
			report.check("output adds to the count, a line it finishes included",
				before && captionHas(search, screen, L"10 of 12"), captionText(search, screen));

			feedToScreen(screen, "\x1b[H\x1b[2J");
			search.noteOutput();
			while (search.counting()) search.countOn(screen, kNoTime);
			SearchBox fresh;
			fresh.open();
			typeQuery(fresh, "needle");
			while (fresh.counting()) fresh.countOn(screen, kNoTime);
			report.check("what is erased from the grid is no longer counted",
				captionHas(search, screen, L"10 of 10") && captionHas(fresh, screen, L"10 in all"),
				captionText(search, screen) + " / " + captionText(fresh, screen));
		}

		static void checkCountFollowsForgottenRows(Report& report) {
			Screen screen(12, 2);
			screen.setScrollbackLimit(0);
			screen.setHistoryDiskLimit(1);
			feedLines(screen, "needle", 1000);

			SearchBox search;
			search.open();
			typeQuery(search, "needle");
			while (search.counting()) search.countOn(screen, kNoTime);

			feedLines(screen, "needle", 300);
			search.noteOutput();
			while (search.counting()) search.countOn(screen, kNoTime);

			const std::wstring kept = std::to_wstring(1300 - screen.forgottenRows());
			report.check("rows dropped from history leave the count",
				screen.forgottenRows() > 0 && captionHas(search, screen, kept + L" in all"),
				captionText(search, screen));

			screen.resize(4, 2);
			while (search.counting()) search.countOn(screen, kNoTime);
			report.check("a new width is counted over, wrapped matches included",
				captionHas(search, screen, kept + L" in all"), captionText(search, screen));
		}

		static void checkTypingNarrowsTheHit(Report& report) {
			Screen screen(20, 4);
			feedToScreen(screen, "alpha\r\nalps\r\nalto\r\nother\r\nmore\r\nlast");
			TerminalView view;
			view.followOutput(screen);

			SearchBox search;
			search.open();
			SearchHit hit;
			typeQuery(search, "al");
			const bool two = settle(search, screen, view, hit) && hit.row == 2;
			typeQuery(search, "p");
			view.scrollToRow(0, screen);
			const bool three = settle(search, screen, view, hit) && hit.row == 1;
			typeQuery(search, "h");
			const bool four = settle(search, screen, view, hit) && hit.row == 0;
			search.backspace();
			const bool back = settle(search, screen, view, hit) && hit.row == 1;
			report.check("each letter typed narrows the match, each one erased goes back",
				two && three && four && back, std::to_string(hit.row));

			search.find(screen, view, true, hit);
			typeQuery(search, "h");
			report.check("after Enter, typing goes on from the match it went to",
				settle(search, screen, view, hit) && hit.row == 0, std::to_string(hit.row));

			typeQuery(search, "zz");
			report.check("letters that match nothing say so",
				!settle(search, screen, view, hit) && captionHas(search, screen, L"(no match)"),
				captionText(search, screen));
		}

		static void checkNothingOlderIsLeft(Report& report) {
			Screen screen(20, 4);
			feedToScreen(screen, "needle\r\nneedle");
			TerminalView view;
			view.followOutput(screen);

			SearchBox search;
			search.open();
			typeQuery(search, "needle");
			SearchHit hit;
			settle(search, screen, view, hit);
			search.find(screen, view, true, hit);
			const bool more = search.find(screen, view, true, hit);
			report.check("past the oldest match the box still says how many there are",
				!more && captionHas(search, screen, L"no more, 2 in all"),
				captionText(search, screen));
		}

		static void checkBoxMovesToAnotherPane(Report& report) {
			Screen first(20, 4);
			Screen second(20, 4);
			feedToScreen(first, "needle\r\nneedle\r\nx");
			feedToScreen(second, "x\r\nx\r\nneedle");
			TerminalView view;
			view.followOutput(first);

			SearchBox search;
			search.open();
			typeQuery(search, "needle");
			SearchHit hit;
			settle(search, first, view, hit);

			search.changeScreen();
			while (search.counting()) search.countOn(second, kNoTime);
			const bool counted = captionHas(search, second, L"(1 in all)");
			report.check("moved to another pane, the box counts and searches there afresh",
				counted && search.find(second, view, true, hit) && hit.row == 2,
				captionText(search, second));
		}

		static void checkCaseSwitch(Report& report) {
			Screen screen(20, 4);
			feedToScreen(screen, "Error\r\nerror\r\n\xc4\x8c" "aj \xc4\x8d" "aj");

			SearchBox search;
			search.open();
			typeQuery(search, "Error");
			const std::size_t either = search.hitsInView(screen, 0).size();
			search.toggleCase();
			const std::size_t exact = search.hitsInView(screen, 0).size();
			report.check("the case switch tells Error from error", either == 2 && exact == 1,
				std::to_string(either) + " " + std::to_string(exact));

			SearchBox czech;
			czech.open();
			czech.typeText(U"\u010Daj");
			const std::size_t loose = czech.hitsInView(screen, 0).size();
			czech.toggleCase();
			report.check("beyond ASCII as well",
				loose == 2 && czech.hitsInView(screen, 0).size() == 1, std::to_string(loose));
		}

		static std::size_t expressionHits(const Screen& screen, const std::u32string& query,
				std::vector<SearchHit>& out_hits) {
			SearchBox search;
			search.open();
			search.toggleRegex();
			search.typeText(query);
			out_hits = search.hitsInView(screen, 0);
			return out_hits.size();
		}

		static void checkExpressions(Report& report) {
			Screen screen(20, 5);
			feedToScreen(screen, "GET /a 200\r\nPOST /b 404\r\n"
				"\xe6\xbc\xa2\xe5\xad\x97 \xc5\xa1x 7");

			std::vector<SearchHit> hits;
			const bool codes = expressionHits(screen, U"[0-9]{3}", hits) == 2
				&& hits[1].row == 1 && hits[1].column == 8 && hits[1].end_column == 10;
			report.check("an expression finds what it describes", codes, "");
			report.check("^ and $ are the ends of the line's text",
				expressionHits(screen, U"^post.*4$", hits) == 1 && hits[0].column == 0
					&& hits[0].end_column == 10, "");
			report.check("wide and Czech characters keep their cells",
				expressionHits(screen, U"\u5B57 \u0160.", hits) == 1 && hits[0].column == 2
					&& hits[0].end_column == 6, "");
			report.check("matches of nothing are passed over",
				expressionHits(screen, U"q*", hits) == 0
					&& expressionHits(screen, U"0*", hits) == 2, std::to_string(hits.size()));
		}

		static void checkUnfinishedExpressions(Report& report) {
			Screen screen(20, 2);
			feedToScreen(screen, "a(b aa");
			TerminalView view;
			view.followOutput(screen);

			SearchBox search;
			search.open();
			search.toggleRegex();
			typeQuery(search, "a(");
			SearchHit hit;
			report.check("an unfinished expression finds nothing and says why",
				!settle(search, screen, view, hit) && search.hitsInView(screen, 0).empty()
					&& captionHas(search, screen, L"not a valid expression"),
				captionText(search, screen));

			search.toggleRegex();
			report.check("as plain text the same letters are found",
				settle(search, screen, view, hit) && hit.column == 0, "");

			std::vector<SearchHit> hits;
			report.check("a back-reference is refused, an escaped backslash is not",
				expressionHits(screen, U"(a)\\1", hits) == 0
					&& expressionHits(screen, U"a|\\\\1", hits) == 3,
				std::to_string(hits.size()));
		}

		static BoxKey keyWith(unsigned int virtual_key, bool control, bool alt) {
			KeyPress press;
			press.virtual_key = virtual_key;
			press.control     = control;
			press.alt         = alt;
			return boxKeyFor(press);
		}

		static void checkSwitchKeys(Report& report) {
			report.check("Alt+C and Alt+R turn the switches",
				keyWith('C', false, true) == BoxKey::ToggleCase
					&& keyWith('R', false, true) == BoxKey::ToggleRegex, "");
			report.check("with AltGr the same keys type the layout's characters",
				keyWith('C', true, true) == BoxKey::Text
					&& keyWith('R', true, true) == BoxKey::Text, "");
		}

		static void checkLongQueryShowsItsEnd(Report& report) {
			Screen screen(20, 2);
			SearchBox search;
			search.open();
			typeQuery(search, "0123456789");
			report.check("of a long query the box shows the end, where one types",
				search.caption(screen, 4).find(L"find: \u20266789") == 0,
				narrowUtf16(search.caption(screen, 4)));
		}

		static void checkViewMovesOnlyWhenNeeded(Report& report) {
			Screen screen(20, 9);
			feedLines(screen, "text", 60);
			TerminalView view;
			view.followOutput(screen);

			const int resting = view.topRow(screen);
			view.reveal(resting + 2, resting + 2, screen);
			const bool still = view.topRow(screen) == resting;
			view.reveal(resting, resting, screen);
			report.check("a match in sight does not move the view, one under the box does",
				still && view.topRow(screen) == resting - 3, std::to_string(view.topRow(screen)));

			view.reveal(0, 0, screen);
			report.check("the oldest row can be shown", view.topRow(screen) == 0, "");
		}

	} /* namespace test */

	void runSearchChecks(test::Report& report) {
		test::checkEveryMatchInView(report);
		test::checkMatchReachingIntoView(report);
		test::checkCountAndNumber(report);
		test::checkCountRunsInSlices(report);
		test::checkCountFollowsOutput(report);
		test::checkCountFollowsForgottenRows(report);
		test::checkTypingNarrowsTheHit(report);
		test::checkNothingOlderIsLeft(report);
		test::checkBoxMovesToAnotherPane(report);
		test::checkCaseSwitch(report);
		test::checkExpressions(report);
		test::checkUnfinishedExpressions(report);
		test::checkSwitchKeys(report);
		test::checkLongQueryShowsItsEnd(report);
		test::checkViewMovesOnlyWhenNeeded(report);
	}

} /* namespace wbshterm */
