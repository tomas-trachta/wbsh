/**
 * @file selftest_attention.cpp
 * @brief Self-test checks for notices, progress, the bell and ended commands.
 */

#include "selftest_internal.h"

#include "attention.h"
#include "base64.h"
#include "notifier.h"
#include "screen.h"

#include <string>
#include <vector>

namespace wbshterm {

	namespace test {

		class CollectingAttention : public AttentionHandler {
		public:
			void rang() override { ++bells; }
			void noticed(const Notice& notice) override {
				notices.push_back(notice.title + "|" + notice.body);
			}
			void progressed(const Progress& progress) override {
				log += std::to_string(static_cast<int>(progress.state)) + ":"
					+ std::to_string(progress.percent) + " ";
			}
			void commandEnded(const EndedCommand& command) override {
				ended.push_back(command);
			}

			int                       bells = 0;
			std::vector<std::string>  notices;
			std::string               log;
			std::vector<EndedCommand> ended;
		};

		static void checkBell(Report& report) {
			Screen screen(20, 2);
			CollectingAttention heard;
			feedToScreen(screen, "\a");
			screen.setAttentionHandler(&heard);
			feedToScreen(screen, "a\ab\x1b]0;title\a");
			report.check("the bell is heard, and the one that ends a sequence is not one",
				heard.bells == 1 && screen.cell(0, 1).code == U'b', std::to_string(heard.bells));
		}

		static void checkNotices(Report& report) {
			Screen screen(20, 2);
			CollectingAttention heard;
			screen.setAttentionHandler(&heard);

			feedToScreen(screen, "\x1b]9; 3  tests failed \a"
				"\x1b]777;notify;Agent;needs; you\x1b\\");
			report.check("OSC 9 and OSC 777 are notices",
				heard.notices == std::vector<std::string>{ "|3 tests failed", "Agent|needs; you" },
				std::to_string(heard.notices.size()));

			heard.notices.clear();
			feedToScreen(screen, "\x1b]9;9;C:/work\a\x1b]9;12\a\x1b]9; \a\x1b]777;other;a;b\a");
			report.check("the numbered commands of OSC 9 and other verbs are not",
				heard.notices.empty(), "");
		}

		static void checkNoticesInParts(Report& report) {
			Screen screen(20, 2);
			CollectingAttention heard;
			screen.setAttentionHandler(&heard);

			feedToScreen(screen, "\x1b]99;;Hello\a");
			feedToScreen(screen, "\x1b]99;i=1:d=0;Build \a\x1b]99;i=1:p=body:e=1;ZG9uZQ==\a");
			report.check("OSC 99 puts a notice together from its parts",
				heard.notices == std::vector<std::string>{ "Hello|", "Build|done" },
				heard.notices.empty() ? "" : heard.notices.back());

			heard.notices.clear();
			feedToScreen(screen, "\x1b]99;i=1:d=0;left\a\x1b]99;i=2;other\a\x1b]99;p=?;\a");
			report.check("a new notice drops the unfinished one, and a query is not a notice",
				heard.notices == std::vector<std::string>{ "other|" }, "");
		}

		static void checkProgressReports(Report& report) {
			Screen screen(20, 2);
			CollectingAttention heard;
			screen.setAttentionHandler(&heard);

			feedToScreen(screen, "\x1b]9;4;1;40\a\x1b]9;4;2\a\x1b]9;4;3;7\a\x1b]9;4;1;250\a"
				"\x1b]9;4;9;1\a\x1b]9;4;0\a");
			report.check("OSC 9;4 is progress, an error keeping the last percentage",
				heard.log == "1:40 2:40 3:0 1:100 0:0 " && heard.notices.empty(), heard.log);

			heard.log.clear();
			feedToScreen(screen, "\x1b]133;C\a\x1b]9;4;1;50\a\x1b]133;D;130\a\x1b]133;A\a");
			report.check("a program that is killed leaves no progress behind",
				heard.log == "1:50 0:0 ", heard.log);
		}

		static void checkCommandEnds(Report& report) {
			Screen screen(20, 4);
			CollectingAttention heard;
			screen.setAttentionHandler(&heard);

			feedToScreen(screen, "\x1b]133;D\a\x1b]133;A\a$ \x1b]633;E;make all\a\x1b]133;C\a");
			const bool early = !heard.ended.empty();
			feedToScreen(screen, "\x1b[3J\x1b]133;D;2\a\x1b]133;D;2\a");
			report.check("a command that ends is reported once, with its line and status",
				!early && heard.ended.size() == 1 && heard.ended[0].line == "make all"
					&& heard.ended[0].exit_status == 2, std::to_string(heard.ended.size()));
		}

		static PaneNews endedAfter(std::uint64_t ms, int status) {
			PaneNews news;
			news.command_ended       = true;
			news.command.line        = "make all";
			news.command.ran_ms      = ms;
			news.command.exit_status = status;
			return news;
		}

		static void checkReactionToCommands(Report& report) {
			const AttentionSettings settings;
			const Onlooker looking   = { true, true };
			const Onlooker other_tab = { true, false };
			const Onlooker away      = { false, true };

			const Reaction seen = reactionTo(endedAfter(90000, 0), looking, settings, "site");
			report.check("what the user is looking at needs no telling",
				seen.mark == TabMark::None && !seen.flash && !seen.notify, "");

			const Reaction quick = reactionTo(endedAfter(500, 1), other_tab, settings, "site");
			report.check("a short command in another tab marks it and no more",
				quick.mark == TabMark::Failed && !quick.flash && !quick.notify, "");

			const Reaction slow = reactionTo(endedAfter(125000, 0), away, settings, "site");
			report.check("a long one flashes and notifies when the window is left",
				slow.mark == TabMark::None && slow.flash && slow.notify
					&& slow.notice.title == "Finished after 2 min 5 s"
					&& slow.notice.body == "make all", slow.notice.title);

			AttentionSettings never;
			never.long_command = 0;
			const Reaction quiet = reactionTo(endedAfter(9000000, 2), away, never, "site");
			report.check("long_command = 0 keeps commands to the marks",
				!quiet.flash && !quiet.notify, "");
		}

		static void checkReactionToPrograms(Report& report) {
			const Onlooker other_tab = { true, false };
			const Onlooker away      = { false, false };
			PaneNews bell;
			bell.rang = true;
			PaneNews notice;
			notice.has_notice  = true;
			notice.notice.body = "ready";

			AttentionSettings settings;
			const Reaction rang = reactionTo(bell, away, settings, "site");
			report.check("the bell marks and flashes but does not notify",
				rang.mark == TabMark::Called && rang.flash && !rang.notify, "");

			const Reaction told = reactionTo(notice, other_tab, settings, "site");
			report.check("a notice without a title carries the tab's name",
				told.mark == TabMark::Called && !told.flash && told.notify
					&& told.notice.title == "site" && told.notice.body == "ready",
				told.notice.title);

			settings.mark_tabs     = false;
			settings.flash_taskbar = false;
			settings.notifications = false;
			const Reaction off = reactionTo(notice, away, settings, "site");
			report.check("with all of it off nothing happens",
				off.mark == TabMark::None && !off.flash && !off.notify, "");
		}

		static void checkCombinedProgress(Report& report) {
			const Progress none;
			const Progress far_on  = { ProgressState::Normal, 80 };
			const Progress begun   = { ProgressState::Normal, 20 };
			const Progress busy    = { ProgressState::Busy, 0 };
			const Progress failed  = { ProgressState::Error, 90 };
			report.check("of several bars the taskbar shows the least done",
				combinedProgress({ none, far_on, busy, begun }) == begun, "");
			report.check("and an error before all",
				combinedProgress({ begun, failed, busy }) == failed
					&& combinedProgress({}) == none, "");
		}

		static void checkNoticeText(Report& report) {
			const std::wstring cut = cutToFit(L"abc\xD83D\xDE00zzz", 6);
			report.check("a long notice is cut with its end, not through a character",
				cut == L"abc\u2026" && cutToFit(L"abcde", 6) == L"abcde", "");

			NoticeLimit limit;
			const bool first = limit.allows(100);
			const bool flood = limit.allows(1900);
			report.check("notices come one at a time",
				first && !flood && limit.allows(2100), "");
			report.check("base64 text is decoded", decodeBase64("ZG9uZQ==") == "done", "");
		}

	} /* namespace test */

	void runAttentionChecks(test::Report& report) {
		test::checkBell(report);
		test::checkNotices(report);
		test::checkNoticesInParts(report);
		test::checkProgressReports(report);
		test::checkCommandEnds(report);
		test::checkReactionToCommands(report);
		test::checkReactionToPrograms(report);
		test::checkCombinedProgress(report);
		test::checkNoticeText(report);
	}

} /* namespace wbshterm */
