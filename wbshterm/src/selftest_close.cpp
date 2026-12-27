/**
 * @file selftest_close.cpp
 * @brief The closing checks: which keys close, what a close takes with it,
 *        when a command counts as running, and how the question reads.
 */

#include "selftest_internal.h"

#include "close_request.h"
#include "keymap.h"

#include <windows.h>

#include <memory>
#include <string>
#include <vector>

namespace wbshterm {

	namespace test {

		static const char* const kPromptThenCommand =
			"\x1b]133;A\a$ \x1b]133;B\amake\r\n\x1b]633;E;make -j8\a\x1b]133;C\a";

		static KeyPress controlKey(unsigned int virtual_key, bool shift) {
			KeyPress press;
			press.virtual_key = virtual_key;
			press.control     = true;
			press.shift       = shift;
			return press;
		}

		static TabKey tabKeyOf(unsigned int virtual_key, bool shift, bool classic_keys) {
			std::size_t index = 0;
			return tabKeyFor(controlKey(virtual_key, shift), classic_keys, index);
		}

		static void checkCtrlWIsTheShells(Report& report) {
			report.check("Ctrl+W goes to the shell with the classic keys on",
				tabKeyOf('W', false, true) == TabKey::None, "");
			report.check("Ctrl+W is left to the character it types",
				encodeKeyPress(controlKey('W', false), KeyModes()).empty(), "");
			report.check("Ctrl+Shift+W closes the pane either way",
				tabKeyOf('W', true, true) == TabKey::ClosePane
					&& tabKeyOf('W', true, false) == TabKey::ClosePane, "");
		}

		static void checkClassicTabKeys(Report& report) {
			std::size_t index = 0;
			report.check("Ctrl+3 is the third tab",
				tabKeyFor(controlKey('3', false), true, index) == TabKey::TabNumber && index == 2,
				std::to_string(index));
			report.check("Ctrl+T and Ctrl+9 are still the browser's",
				tabKeyOf('T', false, true) == TabKey::NewTab
					&& tabKeyOf('9', false, true) == TabKey::LastTab, "");
			report.check("without the classic keys they are the shell's",
				tabKeyOf('T', false, false) == TabKey::None
					&& tabKeyOf('3', false, false) == TabKey::None, "");
			report.check("Ctrl+Tab steps whether they are on or not",
				tabKeyOf(VK_TAB, false, false) == TabKey::NextTab
					&& tabKeyOf(VK_TAB, true, true) == TabKey::PreviousTab, "");

			KeyPress altgr = controlKey('T', false);
			altgr.alt = true;
			report.check("AltGr, which is Ctrl+Alt, is no tab key",
				tabKeyFor(altgr, true, index) == TabKey::None, "");
		}

		static bool runningAfter(const std::string& bytes) {
			Screen screen(40, 6);
			feedToScreen(screen, bytes);
			return screen.commandRunning();
		}

		static void checkRunningFollowsTheMarks(Report& report) {
			const std::string running = kPromptThenCommand;
			report.check("a shell without marks is never known to be busy",
				!runningAfter("$ make\r\ncc -c a.c\r\n"), "");
			report.check("a shell at its prompt is not busy",
				!runningAfter("\x1b]133;A\a$ \x1b]133;B\avim no"), "");
			report.check("a command is running from its C mark", runningAfter(running), "");
			report.check("its D mark ends it", !runningAfter(running + "\x1b]133;D;0\a"), "");
			report.check("so does a prompt, its D mark lost",
				!runningAfter(running + "\x1b]133;A\a$ "), "");
			report.check("a program on the alternate screen is running",
				runningAfter(running + "\x1b[?1049h\x1b[2J"), "");
			report.check("a program that cleared its own prompt is still running",
				runningAfter(running + "\x1b[H\x1b[2J\x1b[3J"), "");
			report.check("and one that reset the terminal", runningAfter(running + "\x1b" "c"), "");
		}

		static void checkRunningCommandIsNamed(Report& report) {
			Screen screen(40, 6);
			feedToScreen(screen, std::string(kPromptThenCommand) + "\x1b[H\x1b[2J\x1b]133;C\a");
			report.check("the running command keeps its name once erased",
				screen.runningCommand() == "make -j8", screen.runningCommand());

			feedToScreen(screen, "\x1b]133;D;0\a\x1b]133;A\a$ \x1b]133;C\a");
			report.check("a command whose line was not sent has no name",
				screen.commandRunning() && screen.runningCommand().empty(),
				screen.runningCommand());
		}

		static TabList paneTabs(const std::vector<int>& panes) {
			TabList tabs;
			for (const int count : panes) {
				auto tab = std::make_unique<Tab>();
				tab->panes.adopt(std::make_unique<Pane>());
				for (int pane = 1; pane < count; ++pane) {
					tab->panes.splitFocused(SplitAxis::Columns, std::make_unique<Pane>());
				}

				tabs.insert(tabs.count(), std::move(tab));
			}

			return tabs;
		}

		static CloseRequest closing(CloseScope scope, const TabList& tabs, std::size_t index) {
			CloseRequest request;
			request.scope = scope;
			request.tab   = &tabs.at(index);
			request.pane  = tabs.at(index).panes.focused()->pane();
			return request;
		}

		static std::size_t paneCount(CloseScope scope, const TabList& tabs, std::size_t index) {
			return panesClosedBy(closing(scope, tabs, index), tabs).size();
		}

		static void checkWhatACloseTakes(Report& report) {
			const TabList tabs = paneTabs({ 1, 2, 3 });
			report.check("closing a pane ends that pane",
				paneCount(CloseScope::Pane, tabs, 2) == 1, "");
			report.check("closing a tab ends its panes",
				paneCount(CloseScope::Tab, tabs, 1) == 2, "");
			report.check("closing the other tabs ends all but its own",
				paneCount(CloseScope::OtherTabs, tabs, 1) == 4, "");
			report.check("closing the tabs to the right ends theirs",
				paneCount(CloseScope::TabsAfter, tabs, 0) == 5
					&& paneCount(CloseScope::TabsAfter, tabs, 2) == 0, "");
			report.check("closing the window ends every pane",
				panesClosedBy(CloseRequest(), tabs).size() == 6, "");
		}

		static void checkWhatIsGoneIsLeftAlone(Report& report) {
			TabList tabs = paneTabs({ 1, 2 });
			const CloseRequest tab  = closing(CloseScope::Tab, tabs, 0);
			const CloseRequest pane = closing(CloseScope::Pane, tabs, 0);
			const CloseRequest rest = closing(CloseScope::OtherTabs, tabs, 0);
			const std::unique_ptr<Tab> gone = tabs.remove(0);

			report.check("a tab that ended meanwhile takes nothing with it",
				panesClosedBy(tab, tabs).empty() && panesClosedBy(rest, tabs).empty(), "");
			report.check("nor does a pane that did",
				panesClosedBy(pane, tabs).empty()
					&& resolveClose(pane, tabs).scope == CloseScope::Pane, "");
			report.check("a tab that ended does not stand for the window",
				resolveClose(tab, tabs).scope == CloseScope::Tab, "");
		}

		static void checkLastPaneIsTheTab(Report& report) {
			const TabList two = paneTabs({ 1, 2 });
			const CloseRequest lone = resolveClose(closing(CloseScope::Pane, two, 0), two);
			report.check("a tab's only pane closes as the tab",
				lone.scope == CloseScope::Tab && lone.tab == &two.at(0), "");
			report.check("one pane of a split closes as itself",
				resolveClose(closing(CloseScope::Pane, two, 1), two).scope == CloseScope::Pane, "");

			const TabList one = paneTabs({ 1 });
			report.check("the only pane of the only tab closes as the window",
				resolveClose(closing(CloseScope::Pane, one, 0), one).scope == CloseScope::Window,
				"");
		}

		static void checkCloseQuestion(Report& report) {
			const std::wstring one = closeQuestion(CloseScope::Tab, { "make\n-j8" });
			report.check("the question names the command, on one line",
				one == L"A command is still running in this tab.\n\n    make -j8\n\n"
					L"Close this tab and end it?", "");

			const std::wstring unnamed = closeQuestion(CloseScope::Pane, { "" });
			report.check("a command with no name is only counted",
				unnamed == L"A command is still running in this pane.\n\n"
					L"Close this pane and end it?", "");

			const std::wstring many = closeQuestion(CloseScope::Window,
				{ "a", "b", "", "c", "d", "e", "f" });
			report.check("a long list is cut short and counted",
				many.find(L"7 commands are still running in this window.") == 0
					&& many.find(L"    e\n    and 2 more\n") != std::wstring::npos, "");

			const std::wstring wide = closeQuestion(CloseScope::Pane,
				{ std::string(59, 'x') + "\xF0\x9F\x98\x80 tail" });
			report.check("a long command is cut between characters",
				wide.find(std::wstring(59, L'x') + L"\u2026\n") != std::wstring::npos, "");
		}

	} /* namespace test */

	void runCloseChecks(test::Report& report) {
		test::checkCtrlWIsTheShells(report);
		test::checkClassicTabKeys(report);
		test::checkRunningFollowsTheMarks(report);
		test::checkRunningCommandIsNamed(report);
		test::checkWhatACloseTakes(report);
		test::checkWhatIsGoneIsLeftAlone(report);
		test::checkLastPaneIsTheTab(report);
		test::checkCloseQuestion(report);
	}

} /* namespace wbshterm */
