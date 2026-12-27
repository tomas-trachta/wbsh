/**
 * @file main.cpp
 * @brief Entry point: locate the shell, then window, snapshot or selftest.
 */

#include "config.h"
#include "drop_down.h"
#include "fetch.h"
#include "handoff.h"
#include "listener.h"
#include "script.h"
#include "replay.h"
#include "selftest.h"
#include "snapshot.h"
#include "window.h"

#include <shellapi.h>

#include <cctype>
#include <cstdio>
#include <objbase.h>
#include <string>
#include <vector>

#pragma comment(lib, "shell32.lib")

namespace wbshterm {

	enum class Mode {
		Window,
		Snapshot,
		SelfTest,
		Replay,
		Fetch,
		Listen,
	};

	struct Options {
		Mode         mode = Mode::Window;
		std::wstring shell_path;
		std::wstring shell_args = L"-i";
		std::wstring output_path;
		std::wstring record_path;
		std::wstring replay_path;
		std::wstring dump_path;
		std::vector<std::string> feeds;
		int          columns    = 100;
		int          rows       = 30;
		unsigned int delay_ms   = 400;
		unsigned int gap_ms     = 400;
		unsigned int settle_ms  = 600;
		int          scroll_lines = 0;
		std::wstring selection;
		std::wstring config_path;
		std::wstring directory;
		std::wstring profile;
		bool         as_tab     = false;
		bool         drop_down  = false;
		bool         own_shell  = false;
	};

	static std::string narrow(const std::wstring& text) {
		if (text.empty()) return std::string();

		const int needed = ::WideCharToMultiByte(CP_UTF8, 0, text.c_str(),
			static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
		std::string out(static_cast<std::size_t>(needed), '\0');
		::WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
			out.data(), needed, nullptr, nullptr);
		return out;
	}

	// Reads the two hex digits after a \x, advancing past them. Anything
	// shorter is taken literally, so a lone \x is not a parse error.
	static char readHexByte(const std::string& text, std::size_t& index) {
		int value = 0;
		int digits = 0;

		while (digits < 2 && index + 1 < text.size() && std::isxdigit(
				static_cast<unsigned char>(text[index + 1])) != 0) {
			const char digit = text[++index];
			const int part = digit <= '9' ? digit - '0' : (std::tolower(digit) - 'a' + 10);
			value = value * 16 + part;
			++digits;
		}

		return digits == 0 ? 'x' : static_cast<char>(value);
	}

	static std::string unescape(const std::string& text) {
		std::string out;
		for (std::size_t i = 0; i < text.size(); ++i) {
			if (text[i] != '\\' || i + 1 == text.size()) {
				out.push_back(text[i]);
				continue;
			}

			switch (text[++i]) {
			case 'n':  out.push_back('\n'); break;
			case 'r':  out.push_back('\r'); break;
			case 't':  out.push_back('\t'); break;
			case 'e':  out.push_back('\x1b'); break;
			case '\\': out.push_back('\\'); break;
			case 'x':  out.push_back(readHexByte(text, i)); break;
			default:   out.push_back('\\'); out.push_back(text[i]); break;
			}
		}

		return out;
	}

	static std::wstring directoryOfThisExe() {
		wchar_t path[MAX_PATH] = {};
		const DWORD length = ::GetModuleFileNameW(nullptr, path, MAX_PATH);
		const std::wstring full(path, length);

		const std::size_t cut = full.find_last_of(L'\\');
		return cut == std::wstring::npos ? std::wstring() : full.substr(0, cut + 1);
	}

	static bool fileExists(const std::wstring& path) {
		const DWORD attributes = ::GetFileAttributesW(path.c_str());
		return attributes != INVALID_FILE_ATTRIBUTES
			&& (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
	}

	static std::wstring locateShell() {
		const std::wstring here = directoryOfThisExe();
		const std::wstring candidates[] = {
			here + L"wbsh.exe",
			here + L"..\\..\\x64\\Release\\wbsh.exe",
			here + L"..\\..\\x64\\Debug\\wbsh.exe",
		};

		for (const std::wstring& candidate : candidates) {
			if (fileExists(candidate)) return candidate;
		}

		wchar_t found[MAX_PATH] = {};
		if (::SearchPathW(nullptr, L"wbsh.exe", nullptr, MAX_PATH, found, nullptr) != 0) {
			return found;
		}

		return std::wstring();
	}

	static const long long kMaxGridSide = 2000;
	static const long long kMaxWaitMs = 10 * 60 * 1000;
	static const long long kMaxScrollLines = 1000000;

	// Whole decimal numbers inside [low, high] only: std::stoi throws on
	// text, and std::stoul turns "-5" into four billion.
	static bool parseNumber(const std::wstring& text, long long low, long long high,
	                        long long& out) {
		if (text.empty() || text.size() > 18) return false;

		long long value = 0;
		for (wchar_t c : text) {
			if (c < L'0' || c > L'9') return false;
			value = value * 10 + (c - L'0');
		}

		if (value < low || value > high) return false;
		out = value;
		return true;
	}

	static bool parseWait(const std::wstring& text, unsigned int& out) {
		long long value = 0;
		if (!parseNumber(text, 0, kMaxWaitMs, value)) return false;
		out = static_cast<unsigned int>(value);
		return true;
	}

	static bool parseSize(const std::wstring& value, Options& options) {
		const std::size_t cross = value.find(L'x');
		if (cross == std::wstring::npos) return false;

		long long columns = 0;
		long long rows = 0;
		if (!parseNumber(value.substr(0, cross), 1, kMaxGridSide, columns)) return false;
		if (!parseNumber(value.substr(cross + 1), 1, kMaxGridSide, rows)) return false;

		options.columns = static_cast<int>(columns);
		options.rows    = static_cast<int>(rows);
		return true;
	}

	enum class NumberOption { NotOne, Taken, Bad };

	static NumberOption parseNumberOption(const std::wstring& arg, const std::wstring& value,
	                                      Options& options) {
		bool good = true;
		long long lines = 0;
		if (arg == L"--delay")       good = parseWait(value, options.delay_ms);
		else if (arg == L"--gap")    good = parseWait(value, options.gap_ms);
		else if (arg == L"--settle") good = parseWait(value, options.settle_ms);
		else if (arg == L"--size")   good = parseSize(value, options);
		else if (arg == L"--scroll") {
			good = parseNumber(value, 0, kMaxScrollLines, lines);
			options.scroll_lines = static_cast<int>(lines);
		} else {
			return NumberOption::NotOne;
		}

		return good ? NumberOption::Taken : NumberOption::Bad;
	}

	static bool parsePlaceOption(const std::wstring& arg, const std::wstring& value,
	                             Options& options) {
		if (arg == L"--shell")        options.shell_path = value;
		else if (arg == L"--args")    options.shell_args = value;
		else if (arg == L"--profile") options.profile = value;
		else if (arg == L"--tab")     options.as_tab = true;
		else if (arg == L"--drop-down") options.drop_down = true;
		else if (arg == L"-d" || arg == L"--directory") options.directory = value;
		else return false;

		if (arg == L"--shell" || arg == L"--args") options.own_shell = true;
		return true;
	}

	static bool parseArgs(int argc, wchar_t** argv, Options& options) {
		for (int i = 1; i < argc; ++i) {
			const std::wstring arg = argv[i];
			const bool needs_value = arg == L"--shell" || arg == L"--args" || arg == L"--feed"
				|| arg == L"--snapshot" || arg == L"--selftest" || arg == L"--size"
				|| arg == L"--record" || arg == L"--replay" || arg == L"--dump"
				|| arg == L"--scroll" || arg == L"--select" || arg == L"--config"
				|| arg == L"-d" || arg == L"--directory" || arg == L"--profile"
				|| arg == L"--delay" || arg == L"--gap" || arg == L"--settle";
			if (needs_value && i + 1 >= argc) return false;

			const std::wstring value = needs_value ? argv[i + 1] : L"";
			const NumberOption number = parseNumberOption(arg, value, options);
			if (number == NumberOption::Bad) return false;
			if (number == NumberOption::Taken) {
				++i;
				continue;
			}

			if (parsePlaceOption(arg, value, options)) {
				if (needs_value) ++i;
				continue;
			}

			if (arg == L"--feed") {
				options.feeds.push_back(unescape(narrow(argv[++i])));
				continue;
			}

			if (arg == L"--record")   { options.record_path = argv[++i]; continue; }
			if (arg == L"--dump")     { options.dump_path = argv[++i]; continue; }
			if (arg == L"--select")   { options.selection = argv[++i]; continue; }
			if (arg == L"--config")   { options.config_path = argv[++i]; continue; }
			if (arg == L"--fetch")    { options.mode = Mode::Fetch; continue; }
			if (arg == L"--listen")   { options.mode = Mode::Listen; continue; }
			if (arg == L"--replay") {
				options.mode = Mode::Replay;
				options.replay_path = argv[++i];
				continue;
			}

			if (arg == L"--snapshot") {
				options.mode = Mode::Snapshot;
				options.output_path = argv[++i];
				continue;
			}

			if (arg == L"--selftest") {
				options.mode = Mode::SelfTest;
				options.output_path = argv[++i];
				continue;
			}

			return false;
		}

		return true;
	}

	static bool writeToStderr(const std::string& message) {
		HANDLE err = ::GetStdHandle(STD_ERROR_HANDLE);
		if (err == nullptr || err == INVALID_HANDLE_VALUE) {
			if (!::AttachConsole(ATTACH_PARENT_PROCESS)) return false;
			err = ::GetStdHandle(STD_ERROR_HANDLE);
		}

		if (err == nullptr || err == INVALID_HANDLE_VALUE) return false;

		const std::string line = "wbshterm: " + message + "\n";
		DWORD written = 0;
		const DWORD size = static_cast<DWORD>(line.size());
		return ::WriteFile(err, line.data(), size, &written, nullptr) != 0;
	}

	// A script, a test run or CI waits forever on a message box nobody sees,
	// so the error goes to stderr whenever there is one: redirected, or the
	// console of the parent. Only a terminal started from Explorer shows a box.
	static void reportFailure(const std::string& message) {
		if (writeToStderr(message)) return;

		const int needed = ::MultiByteToWideChar(CP_UTF8, 0, message.c_str(),
			static_cast<int>(message.size()), nullptr, 0);
		std::wstring wide(static_cast<std::size_t>(needed), L'\0');
		::MultiByteToWideChar(CP_UTF8, 0, message.c_str(), static_cast<int>(message.size()),
			wide.data(), needed);

		::MessageBoxW(nullptr, wide.c_str(), L"wbshterm", MB_ICONERROR | MB_OK);
	}

	// Every chunk of output is appended to the recording as it arrives (the
	// panes of a window share it), so the file starts empty once, here;
	// before, a second run added its bytes to the first one's.
	static void startRecording(const std::wstring& path) {
		FILE* file = nullptr;
		if (_wfopen_s(&file, path.c_str(), L"wb") == 0 && file != nullptr) std::fclose(file);
	}

	static std::wstring shellCommandLine(const Options& options) {
		std::wstring command_line = L"\"" + options.shell_path + L"\"";
		if (!options.shell_args.empty()) command_line += L" " + options.shell_args;
		return command_line;
	}

	// "row:col-row:col" in absolute rows, for showing a selection in a
	// snapshot without a mouse.
	static void applySelection(const std::wstring& text, SnapshotRequest& request) {
		if (text.empty()) return;

		int values[4] = { 0, 0, 0, 0 };
		std::size_t at = 0;
		for (int index = 0; index < 4; ++index) {
			const std::size_t end = text.find_first_of(L":-", at);
			const std::wstring part = text.substr(at, end == std::wstring::npos ? end : end - at);
			long long value = 0;
			if (!parseNumber(part, 0, kMaxScrollLines, value)) return;

			values[index] = static_cast<int>(value);
			if (end == std::wstring::npos && index < 3) return;
			at = end + 1;
		}

		request.select        = true;
		request.select_row    = values[0];
		request.select_column = values[1];
		request.select_to_row = values[2];
		request.select_to_col = values[3];
	}

	static Config loadSnapshotConfig(const Options& options) {
		Config config;
		findBuiltInTheme(config.theme_name, config.palette);

		if (options.config_path.empty()) return config;

		std::string error;
		loadConfig(options.config_path, config, error);
		return config;
	}

	static int runSnapshot(const Options& options) {
		SnapshotRequest request;
		request.command_line = shellCommandLine(options);
		request.output_path  = options.output_path;
		request.record_path  = options.record_path;
		request.feeds        = options.feeds;
		request.columns      = options.columns;
		request.rows         = options.rows;
		request.delay_ms     = options.delay_ms;
		request.gap_ms       = options.gap_ms;
		request.settle_ms    = options.settle_ms;
		request.scroll_lines = options.scroll_lines;
		request.config       = loadSnapshotConfig(options);
		applySelection(options.selection, request);

		std::string error;
		if (renderSnapshot(request, error)) return 0;

		reportFailure(error);
		return 1;
	}

	// The panel is printed by a second wbshterm, so the script runs here
	// too: its config edits and its fetch handler shape what is shown.
	static int runFetch(const Options& options) {
		const std::wstring config_path = options.config_path.empty()
			? defaultConfigPath()
			: options.config_path;

		Config config;
		findBuiltInTheme(config.theme_name, config.palette);

		std::string error;
		if (!config_path.empty()) loadConfig(config_path, config, error);

		ScriptHost script;
		script.load(scriptPath(config_path), config_path, config);

		FetchInfo info = gatherFetchInfo(config);
		script.fetchRows(info.rows);
		return printFetchPanel(info);
	}

	static int runReplay(const Options& options) {
		ReplayRequest request;
		request.input_path = options.replay_path;
		request.text_path  = options.dump_path;
		request.image_path = options.output_path;
		request.columns    = options.columns;
		request.rows       = options.rows;

		std::string error;
		if (replayStream(request, error)) return 0;

		reportFailure(error);
		return 1;
	}

	// Tells the shell this terminal draws pickers itself. Separate from the
	// startup panel: turning that off must not take the overlay with it.
	static void announcePickerSupport() {
		::SetEnvironmentVariableW(L"WBSHTERM_PICKER", L"1");
	}

	// And that it hosts panes, which is what makes `tmux` more than a
	// missing command: the shell only sends the request where it lands.
	static void announcePaneSupport() {
		::SetEnvironmentVariableW(L"WBSHTERM_PANES", L"1");
	}

	// ConPTY swallows ED 3, so the shell asks for a scrollback clear over
	// OSC 1337 instead; this says the request will be heard.
	static void announceScrollbackSupport() {
		::SetEnvironmentVariableW(L"WBSHTERM_SCROLLBACK", L"1");
	}

	// And that it runs a marked command again from the line OSC 633;E
	// carries. The shell takes this one out of its environment, so a shell
	// inside `script` or ssh does not send command lines nobody reads.
	static void announceCommandLineSupport() {
		::SetEnvironmentVariableW(L"WBSHTERM_COMMAND_LINES", L"1");
	}

	static std::wstring quoted(const std::wstring& path) {
		return L"\"" + path + L"\"";
	}

	// Only what the listener was given is passed on; anything else each
	// window works out for itself when it opens, as it does from the shortcut.
	static std::wstring forwardedWindowArguments(const Options& options) {
		std::wstring arguments;
		if (!options.config_path.empty()) arguments += L" --config " + quoted(options.config_path);
		if (!options.shell_path.empty())  arguments += L" --shell " + quoted(options.shell_path);
		return arguments;
	}

	static int runListen(const Options& options) {
		ListenerRequest request;
		request.config_path = options.config_path.empty()
			? defaultConfigPath()
			: options.config_path;
		request.window_arguments = forwardedWindowArguments(options);

		return runListener(request);
	}

	static bool placeAskedFor(const Options& options) {
		return !options.directory.empty() || !options.profile.empty();
	}

	// A tab in another window runs that window's shell and is recorded, or
	// not, along with it, so what asks for its own of either stays here.
	static bool openedElsewhere(const Options& options, const Config& config,
	                            const std::wstring& config_path, const TabStart& tab) {
		if (options.drop_down) return false;

		const bool wanted = options.as_tab || (config.tabs.reuse_window && placeAskedFor(options));
		if (!wanted || options.own_shell || !options.record_path.empty()) return false;

		return openInRunningWindow({ config_path, tab });
	}

	static bool tabFromOptions(const Options& options, TabStart& out_tab) {
		out_tab.profile = narrow(options.profile);
		if (options.directory.empty()) return true;
		if (folderArgument(options.directory, out_tab.directory)) return true;

		reportFailure("no such folder: " + narrow(options.directory));
		return false;
	}

	static int runWindow(const Options& options) {
		WindowStart start;
		start.command_line = shellCommandLine(options);
		start.asked_for    = placeAskedFor(options);
		start.drop_down    = options.drop_down;
		if (!tabFromOptions(options, start.tab)) return 2;

		const std::wstring config_path = options.config_path.empty()
			? defaultConfigPath()
			: options.config_path;

		Config config;
		findBuiltInTheme(config.theme_name, config.palette);

		std::string config_error;
		if (!config_path.empty() && !loadConfig(config_path, config, config_error)) {
			writeDefaultConfig(config_path);
			loadConfig(config_path, config, config_error);
		}

		if (openedElsewhere(options, config, config_path, start.tab)) return 0;

		ensureThemesDirectory(themesDirectory(config_path));
		writeExampleScript(scriptPath(config_path));
		announcePickerSupport();
		announcePaneSupport();
		announceScrollbackSupport();
		announceCommandLineSupport();

		TerminalWindow window;
		if (!options.record_path.empty()) window.recordTo(options.record_path);

		std::string error;
		if (!window.create(start, config, config_path, error)) {
			reportFailure(error);
			return 1;
		}

		return window.runMessageLoop();
	}

	// The key may be pressed again before the first window is there; that
	// press finds the claim taken and has nothing left to do.
	static int runDropDown(const Options& options) {
		if (toggleRunningDropDown()) return 0;

		const DropDownClaim claim;
		return claim.held() ? runWindow(options) : 0;
	}

} /* namespace wbshterm */

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
	::SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
	::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

	int argc = 0;
	wchar_t** argv = ::CommandLineToArgvW(::GetCommandLineW(), &argc);

	wbshterm::Options options;
	const bool parsed = argv != nullptr && wbshterm::parseArgs(argc, argv, options);
	if (argv != nullptr) ::LocalFree(argv);

	if (!parsed) {
		wbshterm::reportFailure(
			"usage: wbshterm [-d <folder>] [--profile <name>] [--tab] [--shell <path>]\n"
			"                [--args <text>] [--record <file>] [--config <path>]\n"
			"       wbshterm --snapshot <png> [--feed <text>]... [--size <cols>x<rows>]\n"
			"       wbshterm --selftest <report.txt>\n"
			"       wbshterm --drop-down\n"
			"       wbshterm --listen [--config <path>] [--shell <path>]");
		return 2;
	}

	if (options.mode == wbshterm::Mode::Listen) return wbshterm::runListen(options);

	if (!options.record_path.empty()) wbshterm::startRecording(options.record_path);
	if (options.shell_path.empty()) options.shell_path = wbshterm::locateShell();
	if (options.shell_path.empty()) {
		wbshterm::reportFailure("cannot find wbsh.exe (pass --shell <path>)");
		return 2;
	}

	switch (options.mode) {
	case wbshterm::Mode::Fetch:
		return wbshterm::runFetch(options);
	case wbshterm::Mode::Replay:
		return wbshterm::runReplay(options);
	case wbshterm::Mode::Snapshot:
		return wbshterm::runSnapshot(options);
	case wbshterm::Mode::SelfTest:
		return wbshterm::runSelfTest(options.output_path,
			L"\"" + options.shell_path + L"\" " + options.shell_args) ? 0 : 1;
	case wbshterm::Mode::Window:
	default:
		return options.drop_down
			? wbshterm::runDropDown(options)
			: wbshterm::runWindow(options);
	}
}
