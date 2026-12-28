/**
 * @file coreutils_process.cpp
 * @brief Process and system-state builtins: pgrep, pkill, pidof,
 *        killall, timeout, watch, uptime, free (ps is coreutils_ps.cpp).
 *
 * Windows has no signals to deliver, so every "signal" a user names is
 * accepted for compatibility and ends the target the only way Windows
 * can: TerminateProcess, with 128 + the signal number as its exit code.
 * Signal 0 delivers nothing and only checks that the target is running.
 */

#include "coreutils_internal.h"

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  define NOMINMAX
#  include <windows.h>
#  include <psapi.h>
#  pragma comment(lib, "psapi.lib")
#  include <tlhelp32.h>
#endif /* _WIN32 */

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <string>
#include <thread>
#include <vector>

#include "commandio.h"
#include "executor.h"
#include "exitstatus.h"
#include "interrupt.h"
#include "numparse.h"
#include "optscan.h"
#include "pathconv.h"
#include "posixregex.h"
#include "signalbox.h"
#include "signals.h"
#include "termreq.h"

namespace wbsh {

#ifdef _WIN32

	namespace process_detail {

		struct MatchOptions {
			bool exact = false;
			bool ignore_case = false;
			bool invert = false;
			bool newest = false;
			bool oldest = false;
			bool list_name = false;
			bool list_full = false;
			bool full = false;
			int signal = 15;
			std::string delimiter = "\n";
			std::string pattern;
		};

		enum TimeoutOptionId {
			kTimeoutSignal = 1, kTimeoutKillAfter, kTimeoutPreserve, kTimeoutForeground,
			kTimeoutVerbose,
		};

		struct TimeoutOptions {
			double seconds = 0.0;
			double kill_after = 0.0;
			int signal = 15;
			bool preserve_status = false;
			bool verbose = false;
			std::vector<std::string> command;
		};

		struct WatchOptions {
			double interval = 2.0;
			bool show_header = true;
			std::string command;
		};

		struct PageFileTotals {
			unsigned long long total_pages = 0;
			unsigned long long used_pages = 0;
		};

	}  // namespace process_detail

	using process_detail::MatchOptions;
	using process_detail::TimeoutOptions;
	using process_detail::WatchOptions;

	static const int    kStatusTimedOut       = 124;
	static const double kShortestWatchInterval = 0.1;
	static const int    kStatusTimeoutFailed  = 125;
	static const int    kStatusCannotInvoke   = 126;
	static const int    kStatusNotFound       = 127;
	static const int    kSignalInterrupt      = 2;
	static const int    kSignalKill           = 9;
	static const int    kSignalTerm           = 15;
	static const DWORD  kWatchPollMs          = 50;
	static const double kBytesPerKibibyte     = 1024.0;
	static const unsigned long long kMsPerSecond = 1000ULL;

	static std::string upperAscii(std::string text) {
		for (char& c : text) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
		return text;
	}

	static std::string lowerAscii(std::string text) {
		for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		return text;
	}

	bool parseSignalName(const std::string& text, int& signum) {
		return parseSignalSpec(text, signum);
	}

	static std::string processNameStem(const std::string& name) {
		const std::string lower = lowerAscii(name);
		if (lower.size() > 4 && lower.compare(lower.size() - 4, 4, ".exe") == 0) {
			return name.substr(0, name.size() - 4);
		}

		return name;
	}

	ProcessProbe probeProcess(unsigned long pid) {
		const HANDLE process = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
			static_cast<DWORD>(pid));
		if (process == nullptr) {
			const bool denied = ::GetLastError() == ERROR_ACCESS_DENIED;
			return denied ? ProcessProbe::Denied : ProcessProbe::Missing;
		}

		DWORD code = 0;
		const bool alive = ::GetExitCodeProcess(process, &code) != 0 && code == STILL_ACTIVE;
		::CloseHandle(process);
		return alive ? ProcessProbe::Alive : ProcessProbe::Missing;
	}

	// A wbsh takes any catchable signal through its mailbox (signalbox.h);
	// every other process can only be terminated.
	bool terminateProcessId(unsigned long pid, int signum) {
		if (signum == 0) return probeProcess(pid) == ProcessProbe::Alive;
		if (signum != kSignalKill && postShellSignal(pid, signum)) return true;

		const HANDLE process = ::OpenProcess(PROCESS_TERMINATE, FALSE, pid);
		if (process == nullptr) return false;

		const bool terminated = ::TerminateProcess(process, static_cast<UINT>(128 + signum)) != 0;
		::CloseHandle(process);
		return terminated;
	}

	static unsigned long long fileTimeToMs(const FILETIME& time) {
		ULARGE_INTEGER value;
		value.LowPart = time.dwLowDateTime;
		value.HighPart = time.dwHighDateTime;
		return value.QuadPart / 10000ULL;
	}

	// Creation time doubles as the "start order" pgrep -n / -o sort by.
	static bool processTimes(DWORD pid, unsigned long long& cpu_ms,
	                         unsigned long long& created_ms) {
		const HANDLE process = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
		if (process == nullptr) return false;

		FILETIME created{};
		FILETIME exited{};
		FILETIME kernel{};
		FILETIME user{};
		const bool ok = ::GetProcessTimes(process, &created, &exited, &kernel, &user) != 0;
		::CloseHandle(process);
		if (!ok) return false;

		cpu_ms = fileTimeToMs(kernel) + fileTimeToMs(user);
		created_ms = fileTimeToMs(created);
		return true;
	}

	static bool applyMatchFlag(char flag, MatchOptions& options) {
		switch (flag) {
		case 'x': options.exact = true;       return true;
		case 'i': options.ignore_case = true; return true;
		case 'v': options.invert = true;      return true;
		case 'n': options.newest = true;      return true;
		case 'o': options.oldest = true;      return true;
		case 'l': options.list_name = true;   return true;
		case 'a': options.list_full = true;   return true;
		case 'f': options.full = true;        return true;
		default:  return false;
		}
	}

	static bool applyMatchCluster(const std::string& cluster, MatchOptions& options) {
		for (std::size_t k = 1; k < cluster.size(); ++k) {
			if (!applyMatchFlag(cluster[k], options)) return false;
		}

		return true;
	}

	static bool parseMatchOption(const std::vector<std::string>& args, std::size_t& i,
	                             MatchOptions& options, bool allow_signal) {
		const std::string& arg = args[i];
		if (arg == "-d" && i + 1 < args.size()) {
			options.delimiter = args[++i];
			return true;
		}

		if (allow_signal && arg == "-s" && i + 1 < args.size()) {
			return parseSignalName(args[++i], options.signal);
		}

		if (applyMatchCluster(arg, options)) return true;
		return allow_signal && parseSignalName(arg.substr(1), options.signal);
	}

	static bool parseMatchArgs(const std::vector<std::string>& args, MatchOptions& options,
	                           bool allow_signal, const char* cmd) {
		for (std::size_t i = 0; i < args.size(); ++i) {
			const std::string& arg = args[i];
			if (arg.size() > 1 && arg[0] == '-' && options.pattern.empty()) {
				if (parseMatchOption(args, i, options, allow_signal)) continue;
				perr(cmd, "unknown option: " + arg);
				return false;
			}

			if (!options.pattern.empty()) {
				perr(cmd, "only one pattern can be provided");
				return false;
			}

			options.pattern = arg;
		}

		if (!options.pattern.empty()) return true;
		perr(cmd, "no matching criteria specified");
		return false;
	}

	static bool nameMatches(const std::string& name, const PosixRegex& pattern, bool exact) {
		const std::string stem = processNameStem(name);
		if (!exact) return pattern.test(stem) || pattern.test(name);

		return pattern.matchesWhole(stem) || pattern.matchesWhole(name);
	}

	static std::string commandLineOrName(const ProcessInfo& process) {
		const std::string line = processCommandLine(process.pid);
		return line.empty() ? process.name : line;
	}

	static bool processMatches(const ProcessInfo& process, const PosixRegex& pattern,
	                           const MatchOptions& options) {
		if (!options.full) return nameMatches(process.name, pattern, options.exact);

		const std::string line = commandLineOrName(process);
		return options.exact ? pattern.matchesWhole(line) : pattern.test(line);
	}

	static void keepNewestOrOldest(std::vector<ProcessInfo>& matches, bool newest) {
		if (matches.size() < 2) return;

		std::size_t best = 0;
		unsigned long long best_created = newest ? 0ULL : ~0ULL;
		for (std::size_t i = 0; i < matches.size(); ++i) {
			unsigned long long cpu_ms = 0;
			unsigned long long created_ms = 0;
			if (!processTimes(matches[i].pid, cpu_ms, created_ms)) continue;
			const bool better = newest ? created_ms >= best_created : created_ms < best_created;
			if (!better) continue;
			best = i;
			best_created = created_ms;
		}

		matches = { matches[best] };
	}

	static bool findMatchingProcesses(const MatchOptions& options, const char* cmd,
	                                  std::vector<ProcessInfo>& matches) {
		RegexOptions regex_options;
		regex_options.syntax = RegexSyntax::Extended;
		regex_options.ignore_case = options.ignore_case;
		PosixRegex pattern;
		if (!pattern.compile(options.pattern, regex_options)) {
			perr(cmd, "invalid pattern: " + options.pattern);
			return false;
		}

		const DWORD self = ::GetCurrentProcessId();
		for (const ProcessInfo& process : listProcesses()) {
			if (process.pid == self || process.pid == 0) continue;
			const bool hit = processMatches(process, pattern, options);
			if (hit != options.invert) matches.push_back(process);
		}

		if (options.newest || options.oldest) keepNewestOrOldest(matches, options.newest);
		return true;
	}

	static void printMatches(const std::vector<ProcessInfo>& matches, const MatchOptions& options) {
		for (std::size_t i = 0; i < matches.size(); ++i) {
			if (i != 0) std::fputs(options.delimiter.c_str(), cmdOut());
			std::fprintf(cmdOut(), "%lu", static_cast<unsigned long>(matches[i].pid));
			if (options.list_full) {
				std::fprintf(cmdOut(), " %s", commandLineOrName(matches[i]).c_str());
			} else if (options.list_name) {
				std::fprintf(cmdOut(), " %s", processNameStem(matches[i].name).c_str());
			}
		}

		if (!matches.empty()) std::fputc('\n', cmdOut());
		std::fflush(cmdOut());
	}

	static int builtin_pgrep(Executor&, const std::vector<std::string>& args) {
		MatchOptions options;
		if (!parseMatchArgs(args, options, false, "pgrep")) return 2;

		std::vector<ProcessInfo> matches;
		if (!findMatchingProcesses(options, "pgrep", matches)) return 2;

		printMatches(matches, options);
		return matches.empty() ? 1 : 0;
	}

	static int terminateAll(const std::vector<ProcessInfo>& targets, int signum, const char* cmd,
	                        bool quiet) {
		int killed = 0;
		for (const ProcessInfo& process : targets) {
			if (terminateProcessId(process.pid, signum)) {
				++killed;
				continue;
			}

			if (!quiet) {
				std::fprintf(cmdErr(), "wbsh: %s: cannot kill %lu (%s)\n", cmd,
					static_cast<unsigned long>(process.pid), process.name.c_str());
			}
		}

		return killed;
	}

	static int builtin_pkill(Executor&, const std::vector<std::string>& args) {
		MatchOptions options;
		if (!parseMatchArgs(args, options, true, "pkill")) return 2;

		std::vector<ProcessInfo> matches;
		if (!findMatchingProcesses(options, "pkill", matches)) return 2;

		return terminateAll(matches, options.signal, "pkill", false) > 0 ? 0 : 1;
	}

	static bool sameProcessName(const std::string& process_name, const std::string& wanted) {
		const std::string lower_name = lowerAscii(process_name);
		const std::string lower_wanted = lowerAscii(wanted);
		if (lower_name == lower_wanted) return true;
		return lowerAscii(processNameStem(process_name)) == lower_wanted;
	}

	static std::string trailingName(const std::string& path) {
		const std::size_t slash = path.find_last_of("/\\");
		return slash == std::string::npos ? path : path.substr(slash + 1);
	}

	static std::vector<ProcessInfo> processesNamed(const std::string& wanted) {
		std::vector<ProcessInfo> found;
		const DWORD self = ::GetCurrentProcessId();
		const std::string name = trailingName(wanted);
		for (const ProcessInfo& process : listProcesses()) {
			if (process.pid == self) continue;
			if (sameProcessName(process.name, name)) found.push_back(process);
		}

		return found;
	}

	static const std::vector<OptDef> kPidofOptions = {
		{ 'q', 'q', nullptr, OptArg::None },
		{ 's', 's', nullptr, OptArg::None },
	};

	static int builtin_pidof(Executor&, const std::vector<std::string>& args) {
		OptScanResult scan;
		if (!scanOptions("pidof", args, kPidofOptions, scan)) return 1;

		const bool single = scan.has('s');
		if (scan.has('q')) {
			const auto runs = [](const std::string& name) { return !processesNamed(name).empty(); };
			return std::any_of(scan.operands.begin(), scan.operands.end(), runs) ? 0 : 1;
		}

		bool any_printed = false;
		for (const std::string& arg : scan.operands) {
			for (const ProcessInfo& process : processesNamed(arg)) {
				const unsigned long pid = static_cast<unsigned long>(process.pid);
				std::fprintf(cmdOut(), "%s%lu", any_printed ? " " : "", pid);
				any_printed = true;
				if (single) break;
			}
		}

		if (any_printed) std::fputc('\n', cmdOut());
		std::fflush(cmdOut());
		return any_printed ? 0 : 1;
	}

	static bool parseKillallOption(const std::string& arg, int& signum, bool& quiet) {
		if (arg == "-q") {
			quiet = true;
			return true;
		}

		return parseSignalName(arg.substr(1), signum);
	}

	static int builtin_killall(Executor&, const std::vector<std::string>& args) {
		int signum = kSignalTerm;
		bool quiet = false;
		std::vector<std::string> names;
		for (const std::string& arg : args) {
			if (arg.size() > 1 && arg[0] == '-' && names.empty()) {
				if (parseKillallOption(arg, signum, quiet)) continue;
				perr("killall", "unknown option: " + arg);
				return 2;
			}

			names.push_back(arg);
		}

		int status = 0;
		for (const std::string& name : names) {
			const std::vector<ProcessInfo> targets = processesNamed(name);
			if (terminateAll(targets, signum, "killall", quiet) > 0) continue;
			if (!quiet) perr("killall", name + ": no process killed");
			status = 1;
		}

		return status;
	}

	static const std::vector<OptDef>& timeoutOptionDefs() {
		static const std::vector<OptDef> defs = {
			{ process_detail::kTimeoutSignal,     's', "signal",          OptArg::Required },
			{ process_detail::kTimeoutKillAfter,  'k', "kill-after",      OptArg::Required },
			{ process_detail::kTimeoutPreserve,   0,   "preserve-status", OptArg::None },
			{ process_detail::kTimeoutForeground, 'f', "foreground",      OptArg::None },
			{ process_detail::kTimeoutVerbose,    'v', "verbose",         OptArg::None },
		};
		return defs;
	}

	static bool parseTimeoutDuration(const std::string& text, double& seconds) {
		if (parseDurationSeconds(text, seconds) && seconds >= 0.0) return true;

		perr("timeout", "invalid time interval '" + text + "'");
		return false;
	}

	static bool applyTimeoutHit(const OptHit& hit, TimeoutOptions& options) {
		switch (hit.id) {
			case process_detail::kTimeoutSignal:
				if (parseSignalName(hit.value, options.signal)) return true;
				perr("timeout", "invalid signal '" + hit.value + "'");
				return false;
			case process_detail::kTimeoutKillAfter:
				return parseTimeoutDuration(hit.value, options.kill_after);
			case process_detail::kTimeoutPreserve:
				options.preserve_status = true;
				return true;
			case process_detail::kTimeoutVerbose:
				options.verbose = true;
				return true;
			default:
				return true;
		}
	}

	static bool parseTimeoutArgs(const std::vector<std::string>& args, TimeoutOptions& options) {
		OptScanResult scanned;
		if (!scanOptions("timeout", args, timeoutOptionDefs(), scanned, OptOrder::StopAtOperand)) return false;

		for (const OptHit& hit : scanned.hits) {
			if (!applyTimeoutHit(hit, options)) return false;
		}

		const std::vector<std::string>& operands = scanned.operands;
		if (operands.size() < 2) {
			perr("timeout", "usage: timeout [-s SIG] [-k DURATION] [--preserve-status] "
				"DURATION COMMAND...");
			return false;
		}

		if (!parseTimeoutDuration(operands[0], options.seconds)) return false;

		options.command.assign(operands.begin() + 1, operands.end());
		return true;
	}

	// The child goes into a kill-on-close job so a builtin run through a
	// child wbsh takes its own children down with it when time runs out.
	static HANDLE createKillOnCloseJob() {
		const HANDLE job = ::CreateJobObjectW(nullptr, nullptr);
		if (job == nullptr) return nullptr;

		JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
		limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
		::SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits,
			sizeof(limits));
		return job;
	}

	static DWORD timeoutMilliseconds(double seconds) {
		if (seconds <= 0.0) return INFINITE;
		const double ms = seconds * 1000.0;
		if (ms >= static_cast<double>(INFINITE - 1)) return INFINITE - 1;
		return static_cast<DWORD>(ms);
	}

	static int processExitCode(HANDLE process) {
		DWORD exit_code = 0;
		::GetExitCodeProcess(process, &exit_code);
		return shellStatusFromExitCode(exit_code);
	}

	static std::string signalLabel(int signum) {
		const char* name = signalName(signum);
		return name != nullptr ? std::string(name) : std::to_string(signum);
	}

	static void announceSignal(const TimeoutOptions& options, int signum) {
		if (!options.verbose) return;

		std::fprintf(cmdErr(), "timeout: sending signal %s to command '%s'\n",
			signalLabel(signum).c_str(), options.command[0].c_str());
	}

	// A wbsh command takes the signal in its mailbox and decides when to
	// end, as a Unix command would; anything else is terminated.
	static void terminateChild(HANDLE job, HANDLE process, int signum) {
		const unsigned long pid = ::GetProcessId(process);
		if (signum != kSignalKill && postShellSignal(pid, signum)) {
			::WaitForSingleObject(process, INFINITE);
			return;
		}

		const UINT code = static_cast<UINT>(128 + signum);
		if (job == nullptr || ::TerminateJobObject(job, code) == 0) {
			::TerminateProcess(process, code);
		}

		::WaitForSingleObject(process, INFINITE);
	}

	static int expireTimedOutChild(HANDLE job, HANDLE process, const TimeoutOptions& options) {
		announceSignal(options, options.signal);
		terminateChild(job, process, options.signal);
		if (options.preserve_status) return processExitCode(process);
		return options.signal == kSignalKill ? 128 + kSignalKill : kStatusTimedOut;
	}

	static bool hasGracePeriod(const TimeoutOptions& options) {
		return options.kill_after > 0.0 && options.signal != kSignalKill && options.signal != 0;
	}

	// With -k the first signal has to be one the command can survive, and
	// the only such thing Windows can aim at one console process group is
	// Ctrl+Break; KILL follows if the command is still there afterwards.
	static bool sendSurvivableSignal(HANDLE process, int signum) {
		const unsigned long pid = ::GetProcessId(process);
		if (postShellSignal(pid, signum)) return true;
		return ::GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, pid) != 0;
	}

	static int expireGracefully(HANDLE job, HANDLE process, const TimeoutOptions& options) {
		if (!sendSurvivableSignal(process, options.signal)) {
			return expireTimedOutChild(job, process, options);
		}

		announceSignal(options, options.signal);
		const DWORD grace = timeoutMilliseconds(options.kill_after);
		if (::WaitForSingleObject(process, grace) == WAIT_OBJECT_0) {
			return options.preserve_status ? processExitCode(process) : kStatusTimedOut;
		}

		announceSignal(options, kSignalKill);
		terminateChild(job, process, kSignalKill);
		return 128 + kSignalKill;
	}

	// A child in a process group of its own never sees Ctrl+C, so the wait
	// watches for it and ends the command on the user's behalf.
	static DWORD waitWatchingCtrlC(HANDLE process, DWORD timeout_ms, bool& interrupted) {
		const ULONGLONG deadline = ::GetTickCount64() + timeout_ms;
		for (;;) {
			const ULONGLONG now = ::GetTickCount64();
			const DWORD left = timeout_ms == INFINITE ? INFINITE
				: static_cast<DWORD>(now >= deadline ? 0 : deadline - now);
			const DWORD waited = ::WaitForSingleObject(process, (std::min)(left, kWatchPollMs));
			if (waited != WAIT_TIMEOUT || left <= kWatchPollMs) return waited;

			if (takeCtrlC()) {
				interrupted = true;
				return WAIT_TIMEOUT;
			}
		}
	}

	static int superviseChild(HANDLE job, HANDLE process, const TimeoutOptions& options) {
		const DWORD timeout_ms = timeoutMilliseconds(options.seconds);
		if (!hasGracePeriod(options)) {
			const DWORD waited = ::WaitForSingleObject(process, timeout_ms);
			if (waited != WAIT_TIMEOUT) return processExitCode(process);
			return expireTimedOutChild(job, process, options);
		}

		const ScopedCtrlCCapture capture;
		bool interrupted = false;
		const DWORD waited = waitWatchingCtrlC(process, timeout_ms, interrupted);
		if (interrupted) {
			terminateChild(job, process, kSignalInterrupt);
			return 128 + kSignalInterrupt;
		}

		if (waited != WAIT_TIMEOUT) return processExitCode(process);
		return expireGracefully(job, process, options);
	}

	static int runUnderTimeout(Executor& exec, const TimeoutOptions& options) {
		SpawnPlacement placement;
		placement.job = createKillOnCloseJob();
		placement.new_process_group = hasGracePeriod(options);

		const HANDLE process = exec.spawnCommand(options.command, placement);
		if (process == INVALID_HANDLE_VALUE) {
			if (placement.job != nullptr) ::CloseHandle(placement.job);
			return exec.findExecutable(options.command[0]).empty()
				? kStatusNotFound
				: kStatusCannotInvoke;
		}

		const int status = superviseChild(placement.job, process, options);
		::CloseHandle(process);
		if (placement.job != nullptr) ::CloseHandle(placement.job);
		return status;
	}

	static int builtin_timeout(Executor& exec, const std::vector<std::string>& args) {
		TimeoutOptions options;
		if (!parseTimeoutArgs(args, options)) return kStatusTimeoutFailed;
		return runUnderTimeout(exec, options);
	}

	static const std::vector<OptDef> kWatchOptions = {
		{ 'c', 'c', "color",       OptArg::None },
		{ 'd', 'd', "differences", OptArg::Optional },
		{ 'n', 'n', "interval",    OptArg::Required },
		{ 't', 't', "no-title",    OptArg::None },
		{ 'x', 'x', "exec",        OptArg::None },
	};

	static bool parseWatchInterval(const std::string& text, double& interval) {
		std::size_t used = 0;
		if (!parseDouble(text, interval, &used) || used != text.size()) {
			perr("watch", "failed to parse argument: '" + text + "'");
			return false;
		}

		interval = (std::max)(interval, kShortestWatchInterval);
		return true;
	}

	static bool parseWatchArgs(const std::vector<std::string>& args, WatchOptions& options) {
		OptScanResult scan;
		if (!scanOptions("watch", args, kWatchOptions, scan, OptOrder::StopAtOperand)) return false;

		options.show_header = !scan.has('t');
		for (const OptHit& hit : scan.hits) {
			if (hit.id == 'n' && !parseWatchInterval(hit.value, options.interval)) return false;
		}

		for (const std::string& word : scan.operands) {
			if (!options.command.empty()) options.command.push_back(' ');
			options.command += word;
		}

		if (!options.command.empty()) return true;

		perr("watch", "usage: watch [-n SECS] [-t] COMMAND...");
		return false;
	}

	static std::string currentClockText() {
		const std::time_t now = std::time(nullptr);
		std::tm local{};
		localtime_s(&local, &now);
		char text[64];
		std::strftime(text, sizeof(text), "%a %b %e %H:%M:%S %Y", &local);
		return text;
	}

	static void printWatchHeader(const WatchOptions& options) {
		int columns = 80;
		int rows = 24;
		queryConsoleSize(columns, rows);

		char left[64];
		std::snprintf(left, sizeof(left), "Every %.1fs: ", options.interval);
		const std::string head = left + options.command;
		const std::string clock = currentClockText();
		const int gap = columns - static_cast<int>(head.size() + clock.size());
		std::fprintf(cmdOut(), "%s%*s%s\n\n", head.c_str(), gap > 1 ? gap : 1, "", clock.c_str());
	}

	static bool sleepUnlessInterrupted(double seconds) {
		const auto deadline = std::chrono::steady_clock::now()
			+ std::chrono::milliseconds(static_cast<long long>(seconds * 1000.0));
		while (std::chrono::steady_clock::now() < deadline) {
			if (ctrlCPending()) return false;
			std::this_thread::sleep_for(std::chrono::milliseconds(kWatchPollMs));
		}

		return !ctrlCPending();
	}

	static int builtin_watch(Executor& exec, const std::vector<std::string>& args) {
		WatchOptions options;
		if (!parseWatchArgs(args, options)) return 1;

		ScopedCtrlCCapture capture;
		for (;;) {
			std::fputs("\x1b[H\x1b[2J", cmdOut());
			if (options.show_header) printWatchHeader(options);
			std::fflush(cmdOut());

			exec.executeText(options.command, "watch");
			std::fflush(cmdOut());
			if (exec.flowPending() || !sleepUnlessInterrupted(options.interval)) break;
		}

		takeCtrlC();
		return 0;
	}

	std::string uptimeText(unsigned long long uptime_ms) {
		const unsigned long long minutes_total = uptime_ms / kMsPerSecond / 60ULL;
		const unsigned long long days = minutes_total / (24ULL * 60ULL);
		const unsigned long long hours = (minutes_total / 60ULL) % 24ULL;
		const unsigned long long minutes = minutes_total % 60ULL;

		char text[64];
		if (days == 0) {
			std::snprintf(text, sizeof(text), "%2llu:%02llu", hours, minutes);
			return text;
		}

		std::snprintf(text, sizeof(text), "%llu day%s, %2llu:%02llu", days,
			days == 1 ? "" : "s", hours, minutes);
		return text;
	}

	static const std::vector<OptDef> kUptimeOptions = {
		{ 'p', 'p', "pretty", OptArg::None },
		{ 's', 's', "since",  OptArg::None },
	};

	static int printBootTime(std::time_t boot) {
		std::tm local{};
		localtime_s(&local, &boot);
		char text[32];
		std::strftime(text, sizeof(text), "%Y-%m-%d %H:%M:%S", &local);
		std::fprintf(cmdOut(), "%s\n", text);
		return 0;
	}

	static int builtin_uptime(Executor&, const std::vector<std::string>& args) {
		OptScanResult scan;
		if (!scanOptions("uptime", args, kUptimeOptions, scan)) return 1;
		if (!scan.operands.empty()) {
			perr("uptime", "extra operand '" + scan.operands[0] + "'");
			return 1;
		}

		const unsigned long long uptime_ms = ::GetTickCount64();
		const std::time_t now = std::time(nullptr);
		if (scan.has('s')) return printBootTime(now - static_cast<std::time_t>(uptime_ms / 1000));
		if (scan.has('p')) {
			std::fprintf(cmdOut(), "up %s\n", uptimeText(uptime_ms).c_str());
			return 0;
		}

		std::tm local{};
		localtime_s(&local, &now);
		std::fprintf(cmdOut(), " %02d:%02d:%02d up %s,  load average: 0.00, 0.00, 0.00\n",
			local.tm_hour, local.tm_min, local.tm_sec, uptimeText(uptime_ms).c_str());
		return 0;
	}

	enum FreeLongOption { kFreeKilo = 256, kFreeMega, kFreeGiga, kFreeSi };

	static const std::vector<OptDef> kFreeOptions = {
		{ 'b',       'b', "bytes", OptArg::None },
		{ 'k',       'k', "kibi",  OptArg::None },
		{ 'm',       'm', "mebi",  OptArg::None },
		{ 'g',       'g', "gibi",  OptArg::None },
		{ kFreeKilo, 0,   "kilo",  OptArg::None },
		{ kFreeMega, 0,   "mega",  OptArg::None },
		{ kFreeGiga, 0,   "giga",  OptArg::None },
		{ kFreeSi,   0,   "si",    OptArg::None },
		{ 'h',       'h', "human", OptArg::None },
		{ 't',       't', "total", OptArg::None },
	};

	static double freeUnitDivisor(int option, double kilo) {
		switch (option) {
			case 'b':
				return 1.0;
			case 'm':
				return kilo * kilo;
			case 'g':
				return kilo * kilo * kilo;
			case kFreeKilo:
				return 1e3;
			case kFreeMega:
				return 1e6;
			case kFreeGiga:
				return 1e9;
			case 'k':
			default:
				return kilo;
		}
	}

	static double freeDivisor(const OptScanResult& scan) {
		const double kilo = scan.has(kFreeSi) ? 1000.0 : kBytesPerKibibyte;
		int unit = 'k';
		for (const OptHit& hit : scan.hits) {
			if (hit.id != 'h' && hit.id != 't' && hit.id != kFreeSi) unit = hit.id;
		}

		return freeUnitDivisor(unit, kilo);
	}

	static std::string humanSize(unsigned long long bytes) {
		static const char kUnits[] = "BKMGTP";
		double value = static_cast<double>(bytes);
		std::size_t unit = 0;
		while (value >= kBytesPerKibibyte && unit + 1 < sizeof(kUnits) - 1) {
			value /= kBytesPerKibibyte;
			++unit;
		}

		char text[32];
		if (unit == 0) std::snprintf(text, sizeof(text), "%lluB", bytes);
		else           std::snprintf(text, sizeof(text), "%.1f%ci", value, kUnits[unit]);
		return text;
	}

	static std::string freeCell(unsigned long long bytes, double divisor, bool human) {
		if (human) return humanSize(bytes);
		char text[32];
		std::snprintf(text, sizeof(text), "%llu",
			static_cast<unsigned long long>(static_cast<double>(bytes) / divisor));
		return text;
	}

	static void printFreeRow(const char* label, unsigned long long total, unsigned long long free,
	                         double divisor, bool human) {
		std::fprintf(cmdOut(), "%-6s %12s %12s %12s\n", label,
			freeCell(total, divisor, human).c_str(),
			freeCell(total - free, divisor, human).c_str(),
			freeCell(free, divisor, human).c_str());
	}

	using process_detail::PageFileTotals;

	static BOOL CALLBACK addPageFile(LPVOID context, PENUM_PAGE_FILE_INFORMATION info, LPCWSTR) {
		auto* totals = static_cast<PageFileTotals*>(context);
		totals->total_pages += info->TotalSize;
		totals->used_pages += info->TotalInUse;
		return TRUE;
	}

	void pageFileUsage(unsigned long long& total, unsigned long long& free) {
		PageFileTotals totals;
		::EnumPageFilesW(addPageFile, &totals);

		SYSTEM_INFO system{};
		::GetSystemInfo(&system);
		total = totals.total_pages * system.dwPageSize;
		free = (totals.total_pages - totals.used_pages) * system.dwPageSize;
	}

	static int builtin_free(Executor&, const std::vector<std::string>& args) {
		OptScanResult scan;
		if (!scanOptions("free", args, kFreeOptions, scan)) return 1;
		if (!scan.operands.empty()) {
			perr("free", "extra operand '" + scan.operands[0] + "'");
			return 1;
		}

		MEMORYSTATUSEX status{};
		status.dwLength = sizeof(status);
		if (::GlobalMemoryStatusEx(&status) == 0) {
			perr("free", "cannot query memory status");
			return 1;
		}

		const bool human = scan.has('h');
		const double divisor = freeDivisor(scan);
		unsigned long long swap_total = 0;
		unsigned long long swap_free = 0;
		pageFileUsage(swap_total, swap_free);

		std::fprintf(cmdOut(), "%-6s %12s %12s %12s\n", "", "total", "used", "free");
		printFreeRow("Mem:", status.ullTotalPhys, status.ullAvailPhys, divisor, human);
		printFreeRow("Swap:", swap_total, swap_free, divisor, human);
		if (scan.has('t')) {
			printFreeRow("Total:", status.ullTotalPhys + swap_total,
				status.ullAvailPhys + swap_free, divisor, human);
		}

		std::fflush(cmdOut());
		return 0;
	}

	void registerProcessBuiltins(Executor& exec) {
		exec.registerBuiltin("pgrep",   builtin_pgrep);
		exec.registerBuiltin("pkill",   builtin_pkill);
		exec.registerBuiltin("pidof",   builtin_pidof);
		exec.registerBuiltin("killall", builtin_killall);
		exec.registerBuiltin("timeout", builtin_timeout);
		exec.registerBuiltin("watch",   builtin_watch);
		exec.registerBuiltin("uptime",  builtin_uptime);
		exec.registerBuiltin("free",    builtin_free);
	}

#else

	void registerProcessBuiltins(Executor&) {}

#endif /* _WIN32 */

}  // namespace wbsh
