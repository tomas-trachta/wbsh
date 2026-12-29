#pragma once

/**
 * @file selftest_internal.h
 * @brief What the self-test's translation units share: the report and grid helpers.
 */

#include "screen.h"

#include <string>

namespace wbshterm {

	namespace test {

		class Report {
		public:
			void check(const std::string& name, bool passed, const std::string& detail);
			bool passed() const { return failures_ == 0; }
			const std::string& text() const { return text_; }

		private:
			std::string text_;
			int         failures_ = 0;
		};

		/** Parses @p bytes into @p screen and returns the grid as text. */
		std::string feedToScreen(Screen& screen, const std::string& bytes);

		std::string firstLine(const std::string& text);

	} /* namespace test */

	/** The escape-sequence checks: modes, resets, scrolling and SGR. */
	void runVtChecks(test::Report& report);

	/** What the shell's marks feed: command lines and times, printed paths, saved layouts. */
	void runMarkChecks(test::Report& report);

	/** What Ctrl+click follows: URLs, hyperlinks and paths, and the cells they cover. */
	void runLinkChecks(test::Report& report);

	/** Search: matches in view, the count, typing, the case and expression switches. */
	void runSearchChecks(test::Report& report);

	/** Full screen, and where a window opens: the file, lost screens, other windows. */
	void runPlacementChecks(test::Report& report);

	/** Selecting: the mouse's modifiers, rectangles, dropped history, copy mode. */
	void runSelectionChecks(test::Report& report);

	/** Input to the window and text out of it: typing, the wheel, copying, the picker. */
	void runInputChecks(test::Report& report);

	/** The kitty keyboard protocol: its flags and what keys become under them. */
	void runKittyChecks(test::Report& report);

	/** The text screen readers get: units, boundaries, line breaks. */
	void runAccessibilityChecks(test::Report& report);

	/** Tabs: order and selection, the strip, the session file, [tabs]. */
	void runTabChecks(test::Report& report, const std::wstring& directory);

	/** Notices, progress and the bell, and what is done about them. */
	void runAttentionChecks(test::Report& report);

	/** Profiles: the settings, the command line, the request to another window. */
	void runProfileChecks(test::Report& report, const std::wstring& directory);

	/** Closing: the keys, what goes, when a command runs, the question. */
	void runCloseChecks(test::Report& report);

	/** Drawing: what a grid painted into a bitmap in memory looks like. */
	void runRenderChecks(test::Report& report);

} /* namespace wbshterm */
