/**
 * @file selftest_profile.cpp
 * @brief Self-test checks for profiles, -d, the request to another window,
 *        and the drop-down.
 */

#include "selftest_internal.h"

#include "config.h"
#include "drop_down.h"
#include "handoff.h"
#include "layout_store.h"
#include "profile.h"
#include "tab_name.h"
#include "tab_strip.h"
#include "utf8.h"

#include <windows.h>

#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

namespace wbshterm {

	namespace test {

		static void checkProfileSettings(Report& report, const std::wstring& directory) {
			const std::wstring path = directory + L"wbshterm-profiles.conf";
			std::ofstream(path, std::ios::binary | std::ios::trunc)
				<< "[profile.PowerShell]\ncommand = powershell.exe -NoLogo\ntheme = nord\n"
					"[tabs]\nreuse_window = true\n"
					"[profile.web site]\ndirectory = ~/site\ntitle = web\n"
					"[profile.PowerShell]\ntitle = PS\n[profile.]\ntitle = nobody\n";

			Config config;
			std::string error;
			loadConfig(path, config, error);
			_wremove(path.c_str());

			const std::vector<Profile>& profiles = config.profiles;
			report.check("each [profile.name] is a profile, in the order of the file",
				profiles.size() == 2 && profiles[0].name == "PowerShell"
					&& profiles[0].command == "powershell.exe -NoLogo"
					&& profiles[0].theme == "nord" && profiles[0].title == "PS"
					&& profiles[1].name == "web site" && profiles[1].directory == "~/site",
				std::to_string(profiles.size()));
			report.check("a window is reused only when asked for",
				config.tabs.reuse_window && !Config().tabs.reuse_window, "");

			const Profile* loose = findProfile(profiles, "powershell");
			report.check("a profile is found whatever the case of its name",
				loose != nullptr && loose->title == "PS"
					&& findProfile(profiles, "power") == nullptr, "");
		}

		static void checkFolders(Report& report) {
			::SetEnvironmentVariableW(L"WBSHTERM_TEST_DIR", L"C:\\some where");
			const std::wstring variable = expandedDirectory("%WBSHTERM_TEST_DIR%/src");
			::SetEnvironmentVariableW(L"WBSHTERM_TEST_DIR", nullptr);
			const std::wstring home = expandedDirectory("~/x");
			report.check("a profile's folder may use variables and ~",
				variable == L"C:\\some where\\src" && home.size() > 2 && home[0] != L'~'
					&& home.substr(home.size() - 2) == L"\\x"
					&& expandedDirectory("~old") == L"~old" && expandedDirectory("").empty(),
				narrowUtf16(variable) + " " + narrowUtf16(home));

			std::wstring folder;
			const bool root = folderArgument(L"C:\"", folder);
			report.check("the root of a drive survives its closing quote",
				root && folder == L"C:\\", narrowUtf16(folder));

			const bool relative = folderArgument(L".", folder);
			report.check("a relative folder is made absolute, and a missing one refused",
				relative && folder.size() > 2 && folder[1] == L':'
					&& !folderArgument(L"C:\\no\\such\\folder", folder)
					&& !folderArgument(L"", folder), "");
		}

		static void checkOpenRequests(Report& report) {
			OpenRequest sent;
			sent.config_path   = L"C:\\m\x011Bj\\wbshterm.conf";
			sent.tab.directory = L"C:\\a b";
			sent.tab.profile   = "web site";
			std::string text = openRequestText(sent);

			OpenRequest got;
			report.check("a request reads back as it was sent",
				parseOpenRequest(text, got) && got.config_path == sent.config_path
					&& got.tab.directory == sent.tab.directory
					&& got.tab.profile == sent.tab.profile, text);
			report.check("a request cannot carry a command",
				!parseOpenRequest(text + "command calc.exe\n", got)
					&& !parseOpenRequest("wbshterm-open 2\n", got)
					&& !parseOpenRequest("", got), "");

			COPYDATASTRUCT data{};
			data.dwData = kHandoffMark;
			data.cbData = static_cast<DWORD>(text.size());
			data.lpData = text.data();
			const bool taken = requestFromCopyData(reinterpret_cast<LPARAM>(&data), got);
			data.dwData = kHandoffMark + 1;
			report.check("only a message meant for a terminal is read",
				taken && got.tab.profile == "web site"
					&& !requestFromCopyData(reinterpret_cast<LPARAM>(&data), got)
					&& !requestFromCopyData(0, got), "");
		}

		static void checkNewWindowArguments(Report& report) {
			const std::wstring line = commandLineForNewWindow({ L"C:\\a b\\wbshterm.exe", L"-d",
				L"C:\\x", L"--config", L"-d", L"--profile", L"web", L"--tab", L"--args",
				L"-c \"ls\" \\" });
			report.check("one more window is not opened where this one was told to",
				line == L"\"C:\\a b\\wbshterm.exe\" \"--config\" \"-d\" \"--args\" "
					L"\"-c \\\"ls\\\" \\\\\"", narrowUtf16(line));
			report.check("nor is it a drop-down",
				commandLineForNewWindow({ L"t.exe", L"--drop-down" }) == L"\"t.exe\"", "");
		}

		static void checkProfileTabNames(Report& report) {
			TabFacts facts;
			facts.profile = "PowerShell";
			facts.title   = "C:\\Windows\\System32\\cmd.EXE";
			report.check("a shell that says nothing goes by its profile",
				tabName(facts) == "PowerShell", tabName(facts));

			facts.title = "user@host: ~";
			report.check("and by the title it sets", tabName(facts) == "user@host: ~",
				tabName(facts));
		}

		static void checkProfileInSession(Report& report) {
			PaneTree lone;
			lone.adopt(std::make_unique<Pane>());
			TabToSave tab;
			tab.leaf         = lone.focused();
			tab.look.profile = "web site";
			tab.look.color   = 3;

			const std::string text = sessionText({ tab }, 0);
			SavedSession session;
			report.check("a saved tab knows its profile",
				parseSession(text, session) && session.looks.size() == 1
					&& session.looks[0].profile == "web site" && session.looks[0].color == 3, text);
		}

		static void checkListButton(Report& report) {
			TabStrip strip;
			strip.setBounds(D2D1::RectF(0.0f, 0.0f, 600.0f, 38.0f));
			strip.wantList(true);
			strip.setTabs(2, 0);
			const D2D1_RECT_F list = strip.listRect();
			report.check("with profiles there is a button for them after the +",
				strip.listShown() && !strip.overflows() && strip.shownCount() == 2
					&& strip.hitAt(list.left + 2.0f, 20.0f).part == TabPart::List, "");

			strip.wantList(false);
			report.check("and none without", !strip.listShown(), "");
		}

		static void checkDropDownPlace(Report& report) {
			const RECT work_area = { -1920, 40, 0, 1080 };
			const RECT half = dropDownBounds(work_area, 50);
			const RECT sliver = dropDownBounds(work_area, 0);
			const RECT whole = dropDownBounds(work_area, 400);
			report.check("the drop-down hangs from the top, as wide as the screen",
				half.left == -1920 && half.right == 0 && half.top == 40 && half.bottom == 560,
				std::to_string(half.bottom));
			report.check("it is never too low to use nor larger than the screen",
				sliver.bottom == 144 && whole.bottom == 1080, std::to_string(sliver.bottom));

			report.check("it comes down fast at first and all the way",
				uncoveredPart(400, 0, 140) == 0 && uncoveredPart(400, 70, 140) == 350
					&& uncoveredPart(400, 140, 140) == 400
					&& uncoveredPart(400, 9000, 140) == 400,
				std::to_string(uncoveredPart(400, 70, 140)));
			report.check("the key shows it, brings it to the front, and hides it",
				dropDownStepFor(false, false) == DropDownStep::Show
					&& dropDownStepFor(true, false) == DropDownStep::Focus
					&& dropDownStepFor(true, true) == DropDownStep::Hide, "");
		}

		static void checkDropDownSettings(Report& report, const std::wstring& directory) {
			const std::wstring path = directory + L"wbshterm-dropdown.conf";
			std::ofstream(path, std::ios::binary | std::ios::trunc)
				<< "[dropdown]\nkey = ctrl+alt+d\nheight = 40\nmonitor = focus\n"
					"hide_on_focus_loss = true\n";

			Config config;
			std::string error;
			loadConfig(path, config, error);
			_wremove(path.c_str());

			const DropDownSettings defaults;
			report.check("there is no drop-down key until one is set", defaults.key.empty(), "");
			report.check("[dropdown] is read",
				config.dropdown.key == "ctrl+alt+d" && config.dropdown.height == 40
					&& config.dropdown.monitor == DropDownMonitor::Focus
					&& config.dropdown.hide_on_focus_loss && !defaults.hide_on_focus_loss, "");
			report.check("a monitor nobody knows leaves the setting",
				dropDownMonitorFrom("left", DropDownMonitor::Primary)
					== DropDownMonitor::Primary, "");
		}

	} /* namespace test */

	void runProfileChecks(test::Report& report, const std::wstring& directory) {
		test::checkProfileSettings(report, directory);
		test::checkFolders(report);
		test::checkOpenRequests(report);
		test::checkNewWindowArguments(report);
		test::checkProfileTabNames(report);
		test::checkProfileInSession(report);
		test::checkListButton(report);
		test::checkDropDownPlace(report);
		test::checkDropDownSettings(report, directory);
	}

} /* namespace wbshterm */
