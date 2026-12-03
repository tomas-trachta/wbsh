/**
 * @file coreutils.cpp
 * @brief File / system coreutils plus the helpers shared by the
 *        coreutils_*.cpp family. Scope is pragmatic: enough flags to
 *        cover everyday interactive use and common scripts.
 */

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  define NOMINMAX
#  include <windows.h>

#  include <fcntl.h>
#  include <io.h>
#endif /* _WIN32 */

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unordered_map>
#include <vector>

#include "awk.h"
#include "coreutils_internal.h"
#include "diagnostics.h"
#include "devices.h"
#include "executor.h"
#include "filetimes.h"
#include "exitstatus.h"
#include "fifo.h"
#include "filemode.h"
#include "inflate.h"
#include "interrupt.h"
#include "jobcontrol.h"
#include "numparse.h"
#include "optscan.h"
#include "procfs.h"
#include "signalbox.h"
#include "signals.h"
#include "stdinsync.h"
#include "termreq.h"
#include "timefmt.h"

namespace wbsh {

	namespace fs = std::filesystem;

	static const int         kFallbackConsoleColumns = 80;
	static const int         kFallbackConsoleRows    = 24;
	static const std::size_t kStreamChunk            = 4096;
	static const int kStatusInterruptedSleep         = 130;
	static const int kSignalContinue                 = 18;
	static const int kSignalStop                     = 19;
	static const int kSignalTerminalStop             = 20;
	static const std::size_t kTimeTextCapacity       = 256;
	static const int         kDefaultUserId          = 1000;
	static const int         kDefaultGroupId         = 1000;
	static const double      kSeqEpsilon             = 1e-12;
	static const int         kMktempAttempts         = 200;
	static const std::size_t kMktempMinPlaceholders  = 3;
	static const std::size_t kSiblingTempPlaceholders = 6;
	static const int         kSignalTerm             = 15;

	void perr(const std::string& cmd, const std::string& path, const std::error_code& ec) {
		std::fprintf(stderr, "wbsh: %s: %s: %s\n",
			cmd.c_str(), path.c_str(), ec.message().c_str());
	}

	std::string posixErrorText(const std::error_code& ec) {
		const std::error_condition condition = ec.default_error_condition();
		if (condition.category() != std::generic_category()) return ec.message();
		return std::strerror(condition.value());
	}

	void perr(const std::string& cmd, const std::string& msg) {
		std::fprintf(stderr, "wbsh: %s: %s\n", cmd.c_str(), msg.c_str());
	}

	int showToolVersion(const char* cmd) {
		std::printf("%s (wbsh) %d.%d.%d\n", cmd, WBSH_VERSION_MAJOR, WBSH_VERSION_MINOR,
			WBSH_VERSION_PATCH);
		std::fflush(stdout);
		return 0;
	}

	fs::path toNative(Executor& exec, const std::string& p) {
		return utf8ToPath(exec.pathConv().toWin32(p));
	}

	fs::path withImplicitExe(const fs::path& native) {
		if (native.empty() || !native.has_filename() || isDevicePath(native)) return native;

		std::error_code ec;
		if (fs::symlink_status(native, ec).type() != fs::file_type::not_found) return native;

		fs::path exe = native;
		exe += ".exe";
		return fs::is_regular_file(exe, ec) ? exe : native;
	}

	static std::FILE* fopenFifo(const fs::path& native, const char* mode) {
		const bool update = std::strchr(mode, '+') != nullptr;
		const bool reading = mode[0] == 'r' && !update;
		int access = reading ? _O_RDONLY : _O_WRONLY;
		if (update) access = _O_RDWR;

		const int fd = openFifo(native, access);
		if (fd < 0) return nullptr;

		std::FILE* stream = _fdopen(fd, update ? "r+b" : (reading ? "rb" : "wb"));
		if (stream == nullptr) _close(fd);
		return stream;
	}

	static std::FILE* fopenProc(Executor& exec, const std::string& path, const char* mode) {
		const ProcNode node = lookupProcPath(exec.pathConv(), path, true);
		if (node.type == ProcType::Outside) return fopenNative(exec, node.target, mode);
		return fopenProcNode(exec.pathConv(), node, mode);
	}

	static bool namesStandardInput(const std::string& path) {
		return path == "/dev/stdin" || path == "/dev/fd/0" || path == "/proc/self/fd/0";
	}

	// The /dev/stdin mount names the console; a reader wants fd 0 itself,
	// which may be a pipe or a file. The stream owns a duplicate, so
	// closing it leaves fd 0 open.
	static std::FILE* reopenStandardInput(const char* mode) {
		const int fd = _dup(0);
		if (fd < 0) return nullptr;
		if (std::strchr(mode, 'b') != nullptr) _setmode(fd, _O_BINARY);

		std::FILE* stream = _fdopen(fd, mode);
		if (stream == nullptr) _close(fd);
		return stream;
	}

	// Windows calls a name with `*` or `?` invalid; no such file can exist.
	static bool hasForbiddenNameChar(const std::string& path) {
		return path.find_first_of("*?<>|\"") != std::string::npos;
	}

	std::FILE* fopenNative(Executor& exec, const std::string& p, const char* mode) {
		if (mode[0] == 'r' && namesStandardInput(p)) return reopenStandardInput(mode);

		if (isGeneratorDevice(p)) {
			if (mode[0] == 'r') return fopenGeneratorDevice(p);
			return openUtf8("NUL", mode);
		}

		if (isProcPath(p)) return fopenProc(exec, p, mode);

		// Only a reader takes NAME.exe for a missing NAME; a writer makes NAME.
		const bool reading = mode[0] == 'r' && std::strchr(mode, '+') == nullptr;
		fs::path native = toNative(exec, p);
		if (reading) native = withImplicitExe(native);
		if (isFifoFile(native)) return fopenFifo(native, mode);

		std::FILE* stream = openUtf8(pathToUtf8(native), mode);
		if (stream == nullptr && reading && errno == EINVAL && hasForbiddenNameChar(p)) errno = ENOENT;
		return stream;
	}

	fs::path shellTempDirectory(Executor& exec) {
		for (const char* name : { "TMPDIR", "TEMP", "TMP" }) {
			const std::string value = exec.env().get(name);
			if (!value.empty()) return toNative(exec, value);
		}

		std::error_code ec;
		const fs::path system = fs::temp_directory_path(ec);
		return ec ? fs::path() : system;
	}

	bool isLinkStatus(const fs::file_status& status) {
		return status.type() == fs::file_type::symlink || status.type() == fs::file_type::junction;
	}

	bool queryFileIdentity(const fs::path& native, FileIdentity& identity) {
#ifdef _WIN32
		HANDLE handle = ::CreateFileW(native.c_str(), FILE_READ_ATTRIBUTES,
			FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
			FILE_FLAG_BACKUP_SEMANTICS, nullptr);
		if (handle == INVALID_HANDLE_VALUE) return false;

		BY_HANDLE_FILE_INFORMATION info{};
		const bool ok = ::GetFileInformationByHandle(handle, &info) != FALSE;
		::CloseHandle(handle);
		if (!ok) return false;

		identity.volume = info.dwVolumeSerialNumber;
		const std::uint64_t high = info.nFileIndexHigh;
		identity.index = (high << 32) | info.nFileIndexLow;
		return true;
#else
		(void)native;
		(void)identity;
		return false;
#endif /* _WIN32 */
	}

	std::string quoteShellArgv(const std::vector<std::string>& argv) {
		std::string line;
		for (const std::string& arg : argv) {
			if (!line.empty()) line.push_back(' ');
			line.push_back('\'');
			for (char ch : arg) {
				if (ch == '\'') line += "'\\''";
				else            line.push_back(ch);
			}

			line.push_back('\'');
		}

		return line;
	}

	static bool startsWithDash(const std::string& arg) {
		return !arg.empty() && arg[0] == '-';
	}

	static bool isOptionNotStdin(const std::string& arg) {
		return startsWithDash(arg) && arg != "-";
	}

	static bool isShortFlagCluster(const std::string& arg) {
		return arg.size() > 1 && arg[0] == '-' && arg[1] != '-';
	}

	static bool hasShortFlag(const std::string& cluster, char flag) {
		return cluster.find(flag, 1) != std::string::npos;
	}

	static bool isDigitChar(char c) {
		return std::isdigit(static_cast<unsigned char>(c)) != 0;
	}

	static std::string withErrno(const std::string& path) {
		return path + ": " + std::strerror(errno);
	}

	static std::FILE* openInputOrStdin(Executor& exec, const std::string& name) {
		if (name == "-") return stdin;
		return fopenNative(exec, name, "rb");
	}

	static void closeUnlessStdin(std::FILE* stream) {
		if (stream != stdin) std::fclose(stream);
	}

	static void takeRemainingOperands(const std::vector<std::string>& args, std::size_t from,
	                                  std::vector<std::string>& operands) {
		for (std::size_t i = from; i < args.size(); ++i) operands.push_back(args[i]);
	}

	static std::string joinWords(const std::vector<std::string>& words) {
		std::string joined;
		for (std::size_t i = 0; i < words.size(); ++i) {
			if (i != 0) joined.push_back(' ');
			joined += words[i];
		}

		return joined;
	}

	std::string currentUserName(Executor& exec) {
		std::string user = exec.env().get("USER");
		if (user.empty()) user = exec.env().get("USERNAME");
		if (user.empty()) user = "user";
		return user;
	}

	static std::tm brokenDownTime(std::time_t epoch, bool utc) {
		std::tm result{};
#ifdef _WIN32
		if (utc) {
			gmtime_s(&result, &epoch);
			return result;
		}

		localtime_s(&result, &epoch);
#else
		if (utc) {
			gmtime_r(&epoch, &result);
			return result;
		}

		localtime_r(&epoch, &result);
#endif
		return result;
	}

	static std::string formatTime(const std::tm& time, const char* format) {
		char text[kTimeTextCapacity];
		std::strftime(text, sizeof(text), format, &time);
		return text;
	}

	static bool stdoutIsTty() {
#ifdef _WIN32
		return _isatty(_fileno(stdout)) != 0;
#else
		return false;
#endif
	}

#ifdef _WIN32
	// GetVersionEx answers 6.2 to every program not manifested for a newer
	// Windows; ntdll's RtlGetVersion tells the truth.
	WindowsVersion windowsVersion() {
		typedef LONG (WINAPI *RtlGetVersionFn)(OSVERSIONINFOW*);
		WindowsVersion version;
		const HMODULE ntdll = ::GetModuleHandleW(L"ntdll.dll");
		const auto query = ntdll == nullptr ? nullptr
			: reinterpret_cast<RtlGetVersionFn>(::GetProcAddress(ntdll, "RtlGetVersion"));
		OSVERSIONINFOW os{};
		os.dwOSVersionInfoSize = sizeof(os);
		if (query == nullptr || query(&os) != 0) return version;

		version.major = os.dwMajorVersion;
		version.minor = os.dwMinorVersion;
		version.build = os.dwBuildNumber;
		return version;
	}

	// msys2-runtime names the kernel after MSYSTEM: MSYS (or none) gives
	// MSYS_NT, a 32-bit environment MINGW32_NT and every other MINGW64_NT.
	static std::string msystemKernelPrefix(const std::string& msystem) {
		if (msystem.empty() || msystem == "MSYS") return "MSYS";
		if (msystem.find("32") != std::string::npos) return "MINGW32";

		return "MINGW64";
	}

	std::string unameSystemName(const std::string& msystem, const std::string& override_name) {
		if (!override_name.empty()) return override_name;

		const WindowsVersion os = windowsVersion();
		return msystemKernelPrefix(msystem) + "_NT-" + std::to_string(os.major) + "."
			+ std::to_string(os.minor) + "-" + std::to_string(os.build);
	}
#endif /* _WIN32 */

	bool isConsoleStream(std::FILE* stream) {
#ifdef _WIN32
		const HANDLE handle = reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(stream)));
		DWORD mode = 0;
		return handle != INVALID_HANDLE_VALUE && ::GetConsoleMode(handle, &mode) != 0;
#else
		return isatty(fileno(stream)) != 0;
#endif
	}

	void bufferStdoutForNul() {
#ifdef _WIN32
		const HANDLE handle = reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(stdout)));
		if (handle == INVALID_HANDLE_VALUE || ::GetFileType(handle) != FILE_TYPE_CHAR) return;
		if (isConsoleStream(stdout)) return;

		std::setvbuf(stdout, nullptr, _IOFBF, 64 * 1024);
#endif
	}

	bool isDiskStream(std::FILE* stream) {
		const HANDLE handle = reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(stream)));
		return handle != INVALID_HANDLE_VALUE && ::GetFileType(handle) == FILE_TYPE_DISK;
	}

	static bool isPipeStream(std::FILE* stream) {
		const HANDLE handle = reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(stream)));
		return handle != INVALID_HANDLE_VALUE && ::GetFileType(handle) == FILE_TYPE_PIPE;
	}

	bool stdoutFailed() {
		return std::ferror(stdout) != 0;
	}

	int stdoutFailureStatus() {
		return isPipeStream(stdout) ? kSigPipeStatus : 1;
	}

	bool queryConsoleSize(int& columns, int& rows) {
#ifdef _WIN32
		const HANDLE handle = ::GetStdHandle(STD_OUTPUT_HANDLE);
		if (handle == INVALID_HANDLE_VALUE) return false;

		CONSOLE_SCREEN_BUFFER_INFO info{};
		if (::GetConsoleScreenBufferInfo(handle, &info) == 0) return false;

		columns = info.srWindow.Right - info.srWindow.Left + 1;
		rows    = info.srWindow.Bottom - info.srWindow.Top + 1;
		return true;
#else
		(void)columns;
		(void)rows;
		return false;
#endif
	}

	static int consoleWidth() {
		int columns = 0;
		int rows = 0;
		if (queryConsoleSize(columns, rows) && columns > 0) return columns;
		return kFallbackConsoleColumns;
	}

	struct LsOpts {
		bool all = false;
		bool long_fmt = false;
		bool one = false;
		bool human = false;
		bool reverse = false;
		bool sort_mtime = false;
		bool sort_size = false;
		bool recursive = false;
		bool directory_itself = false;
		bool use_color = false;
		enum { LongIso, FullIso, Iso, CustomStyle } time_style = LongIso;
		std::string time_format;
		enum { Auto, Always, Never } color = Auto;
		enum { NoIndicator, SlashIndicator, FileTypeIndicator, ClassifyIndicator }
			indicator = NoIndicator;
	};

	struct LsEntry {
		std::string name;
		fs::path full;
		fs::file_status status{};
		std::uintmax_t size = 0;
		fs::file_time_type mtime{};
		bool is_dir = false;
		bool is_symlink = false;
		bool is_socket = false;
		bool is_fifo = false;
		bool is_executable = false;
		bool is_hidden = false;
		bool valid = false;
		unsigned permissions = 0;
	};

	static bool windowsHidden(const fs::path& path) {
#ifdef _WIN32
		const DWORD attributes = ::GetFileAttributesW(path.wstring().c_str());
		if (attributes == INVALID_FILE_ATTRIBUTES) return false;
		return (attributes & FILE_ATTRIBUTE_HIDDEN) != 0;
#else
		(void)path;
		return false;
#endif
	}

	static bool windowsReadOnly(const fs::path& path) {
#ifdef _WIN32
		const DWORD attributes = ::GetFileAttributesW(path.wstring().c_str());
		if (attributes == INVALID_FILE_ATTRIBUTES) return false;
		return (attributes & FILE_ATTRIBUTE_READONLY) != 0;
#else
		(void)path;
		return false;
#endif
	}

	static bool lsNeedsPermissions(const LsOpts& opts) {
		return opts.long_fmt || opts.use_color || opts.indicator == LsOpts::ClassifyIndicator;
	}

	static void readEntryPermissions(LsEntry& entry) {
		entry.permissions = filePermissions(entry.full, entry.is_dir, windowsReadOnly(entry.full));
		entry.is_executable = !entry.is_dir && (entry.permissions & 0100) != 0;
	}

	static LsEntry collectEntry(const fs::path& parent, const std::string& name,
	                            const LsOpts& opts) {
		LsEntry entry;
		entry.name = name;
		const fs::path native = utf8ToPath(name);
		entry.full = parent.empty() ? native : (parent / native);

		std::error_code ec;
		entry.status = fs::symlink_status(entry.full, ec);
		entry.is_symlink = !ec && (fs::is_symlink(entry.status)
			|| entry.status.type() == fs::file_type::junction);
		const fs::file_status real = entry.is_symlink ? fs::status(entry.full, ec) : entry.status;
		entry.is_dir = !ec && fs::is_directory(real);
		if (!ec && fs::is_regular_file(entry.status)) {
			entry.size = fs::file_size(entry.full, ec);
			entry.is_socket = ec && isUnixSocketFile(entry.full);
			entry.is_fifo = !ec && isFifoFile(entry.full);
			if (ec || entry.is_fifo) entry.size = 0;
		}

		std::error_code mtime_ec;
		entry.mtime = fs::last_write_time(entry.full, mtime_ec);
		if (entry.is_socket) entryWriteTime(entry.full, entry.mtime);
		entry.is_hidden = (!name.empty() && name[0] == '.') || windowsHidden(entry.full);
		if (lsNeedsPermissions(opts)) readEntryPermissions(entry);
		entry.valid = true;
		return entry;
	}

	static const char* lsColorCode(const LsEntry& entry) {
		if (entry.is_symlink) return "\x1b[36;1m";
		if (entry.is_dir) return "\x1b[34;1m";
		if (entry.is_socket) return "\x1b[35;1m";
		if (entry.is_fifo) return "\x1b[40;33m";
		if (entry.is_executable) return "\x1b[32;1m";
		return nullptr;
	}

	static std::string colorize(const LsEntry& entry, bool use_color) {
		if (!use_color) return entry.name;

		const char* code = lsColorCode(entry);
		if (code == nullptr) return entry.name;
		return std::string(code) + entry.name + "\x1b[0m";
	}

	static std::string classifySuffix(const LsEntry& entry, const LsOpts& opts) {
		if (opts.indicator == LsOpts::NoIndicator) return "";
		if (entry.is_symlink) return opts.indicator == LsOpts::SlashIndicator ? "" : "@";
		if (entry.is_dir) return "/";
		if (entry.is_socket) return opts.indicator == LsOpts::SlashIndicator ? "" : "=";
		if (entry.is_fifo) return opts.indicator == LsOpts::SlashIndicator ? "" : "|";
		if (entry.is_executable && opts.indicator == LsOpts::ClassifyIndicator) return "*";
		return "";
	}

	static std::string humanSize(std::uintmax_t bytes) {
		static const char* const kUnits[] = { "", "K", "M", "G", "T", "P" };
		static const int kUnitCount = static_cast<int>(sizeof(kUnits) / sizeof(kUnits[0]));

		double value = static_cast<double>(bytes);
		int unit = 0;
		while (value >= 1024.0 && unit + 1 < kUnitCount) {
			value /= 1024.0;
			++unit;
		}

		char text[32];
		if (unit == 0) {
			std::snprintf(text, sizeof(text), "%llu", static_cast<unsigned long long>(bytes));
		} else if (value >= 10.0) {
			std::snprintf(text, sizeof(text), "%.0f%s", value, kUnits[unit]);
		} else {
			std::snprintf(text, sizeof(text), "%.1f%s", value, kUnits[unit]);
		}

		return text;
	}

	static std::string formatMtime(const fs::file_time_type& mtime, const LsOpts& opts) {
		const DateValue when = dateFromFileTime(mtime);
		const std::time_t epoch = static_cast<std::time_t>(when.seconds);
		switch (opts.time_style) {
			case LsOpts::FullIso:
				return formatFullIsoTime(when);
			case LsOpts::Iso:
				return formatLocalTime("%m-%d %H:%M", epoch);
			case LsOpts::CustomStyle:
				return formatLocalTime(opts.time_format, epoch);
			default:
				return formatLocalTime("%Y-%m-%d %H:%M", epoch);
		}
	}

	static char permTypeChar(const LsEntry& entry) {
		if (entry.is_symlink) return 'l';
		if (entry.is_dir) return 'd';
		if (entry.is_socket) return 's';
		if (entry.is_fifo) return 'p';
		return '-';
	}

	static std::string permString(const LsEntry& entry) {
		static const char kLetters[] = "rwxrwxrwx";
		std::string perms(1, permTypeChar(entry));
		for (int bit = 0; bit < 9; ++bit) {
			perms.push_back((entry.permissions & (0400u >> bit)) != 0 ? kLetters[bit] : '-');
		}

		return perms;
	}

	static bool lsNameLess(const LsEntry& a, const LsEntry& b) {
		const std::size_t common = std::min(a.name.size(), b.name.size());
		for (std::size_t i = 0; i < common; ++i) {
			const int ca = std::tolower(static_cast<unsigned char>(a.name[i]));
			const int cb = std::tolower(static_cast<unsigned char>(b.name[i]));
			if (ca != cb) return ca < cb;
		}

		if (a.name.size() != b.name.size()) return a.name.size() < b.name.size();
		return a.name < b.name;
	}

	static bool lsMtimeLess(const LsEntry& a, const LsEntry& b) {
		if (a.mtime != b.mtime) return a.mtime > b.mtime;
		return lsNameLess(a, b);
	}

	static bool lsSizeLess(const LsEntry& a, const LsEntry& b) {
		if (a.size != b.size) return a.size > b.size;
		return lsNameLess(a, b);
	}

	using LsLess = bool (*)(const LsEntry&, const LsEntry&);

	static LsLess lsComparator(const LsOpts& opts) {
		if (opts.sort_mtime) return lsMtimeLess;
		if (opts.sort_size) return lsSizeLess;
		return lsNameLess;
	}

	static void sortEntries(std::vector<LsEntry>& items, const LsOpts& opts) {
		std::sort(items.begin(), items.end(), lsComparator(opts));
		if (opts.reverse) std::reverse(items.begin(), items.end());
	}

	static std::vector<std::string> lsLabels(const std::vector<LsEntry>& items,
	                                         const LsOpts& opts) {
		std::vector<std::string> labels;
		labels.reserve(items.size());
		for (const auto& entry : items) labels.push_back(entry.name + classifySuffix(entry, opts));
		return labels;
	}

	static std::size_t longestLabel(const std::vector<std::string>& labels) {
		std::size_t longest = 0;
		for (const auto& label : labels) longest = std::max(longest, label.size());
		return longest;
	}

	static void printOnePerLine(const std::vector<LsEntry>& items, const LsOpts& opts) {
		for (const auto& entry : items) {
			std::fputs(colorize(entry, opts.use_color).c_str(), stdout);
			std::fputs(classifySuffix(entry, opts).c_str(), stdout);
			std::fputc('\n', stdout);
		}
	}

	static void printPadding(std::size_t from, std::size_t to) {
		for (std::size_t k = from; k < to; ++k) std::fputc(' ', stdout);
	}

	static void printGrid(const std::vector<LsEntry>& items, const std::vector<std::string>& labels,
	                      const LsOpts& opts) {
		const std::size_t pad  = longestLabel(labels) + 2;
		const std::size_t cols = std::max<std::size_t>(1, consoleWidth() / pad);
		const std::size_t rows = (items.size() + cols - 1) / cols;

		for (std::size_t row = 0; row < rows; ++row) {
			for (std::size_t col = 0; col < cols; ++col) {
				const std::size_t index = col * rows + row;
				if (index >= items.size()) break;

				const std::string shown = colorize(items[index], opts.use_color)
					+ classifySuffix(items[index], opts);
				std::fputs(shown.c_str(), stdout);

				const bool more_in_row = col + 1 < cols && (col + 1) * rows + row < items.size();
				if (more_in_row) printPadding(labels[index].size(), pad);
			}

			std::fputc('\n', stdout);
		}
	}

	static void printColumns(const std::vector<LsEntry>& items, const LsOpts& opts) {
		if (items.empty()) return;
		if (opts.one || !stdoutIsTty()) {
			printOnePerLine(items, opts);
			return;
		}

		printGrid(items, lsLabels(items, opts), opts);
	}

	static std::string lsSizeText(const LsEntry& entry, const LsOpts& opts) {
		if (opts.human) return humanSize(entry.size);
		return std::to_string(entry.size);
	}

	static std::size_t widestSizeText(const std::vector<LsEntry>& items, const LsOpts& opts) {
		std::size_t widest = 1;
		for (const auto& entry : items) widest = std::max(widest, lsSizeText(entry, opts).size());
		return widest;
	}

	static void printLong(const std::vector<LsEntry>& items, const LsOpts& opts, Executor& exec) {
		const std::string user = currentUserName(exec);
		const std::size_t size_width = widestSizeText(items, opts);

		for (const auto& entry : items) {
			const std::string size = lsSizeText(entry, opts);
			const std::string padding(size_width - size.size(), ' ');
			const std::string label = colorize(entry, opts.use_color)
				+ classifySuffix(entry, opts);
			std::fprintf(stdout, "%s 1 %s %s %s%s %s %s\n",
				permString(entry).c_str(), user.c_str(), user.c_str(),
				padding.c_str(), size.c_str(), formatMtime(entry.mtime, opts).c_str(),
				label.c_str());
		}
	}

	namespace ls_detail {

		enum OptId {
			kLsAll,
			kLsLong,
			kLsOnePerLine,
			kLsHuman,
			kLsReverse,
			kLsSortTime,
			kLsSortSize,
			kLsClassify,
			kLsSlash,
			kLsFileType,
			kLsIndicatorStyle,
			kLsRecursive,
			kLsDirectory,
			kLsColor,
			kLsFullTime,
			kLsTimeStyle,
		};

	}  // namespace ls_detail

	static const std::vector<OptDef>& lsOptionDefs() {
		static const std::vector<OptDef> defs = {
			{ ls_detail::kLsAll,            'a', "all",             OptArg::None },
			{ ls_detail::kLsAll,            'A', "almost-all",      OptArg::None },
			{ ls_detail::kLsLong,           'l', nullptr,           OptArg::None },
			{ ls_detail::kLsOnePerLine,     '1', nullptr,           OptArg::None },
			{ ls_detail::kLsHuman,          'h', "human-readable",  OptArg::None },
			{ ls_detail::kLsReverse,        'r', "reverse",         OptArg::None },
			{ ls_detail::kLsSortTime,       't', nullptr,           OptArg::None },
			{ ls_detail::kLsSortSize,       'S', nullptr,           OptArg::None },
			{ ls_detail::kLsClassify,       'F', "classify",        OptArg::Optional },
			{ ls_detail::kLsSlash,          'p', nullptr,           OptArg::None },
			{ ls_detail::kLsFileType,       0,   "file-type",       OptArg::None },
			{ ls_detail::kLsIndicatorStyle, 0,   "indicator-style", OptArg::Required },
			{ ls_detail::kLsRecursive,      'R', "recursive",       OptArg::None },
			{ ls_detail::kLsDirectory,      'd', "directory",       OptArg::None },
			{ ls_detail::kLsColor,          0,   "color",           OptArg::Optional },
			{ ls_detail::kLsFullTime,       0,   "full-time",       OptArg::None },
			{ ls_detail::kLsTimeStyle,      0,   "time-style",      OptArg::Required },
		};
		return defs;
	}

	static bool reportBadTimeStyle(const std::string& style) {
		std::fprintf(stderr, "wbsh: ls: invalid argument '%s' for 'time style'\n", style.c_str());
		std::fprintf(stderr, "Valid arguments are:\n  - [posix-]full-iso\n  - [posix-]long-iso\n"
			"  - [posix-]iso\n  - [posix-]locale\n"
			"  - +FORMAT (e.g., +%%H:%%M) for a 'date'-style format\n");
		return false;
	}

	static bool reportBadLsArgument(const std::string& value, const char* option) {
		std::fprintf(stderr, "wbsh: ls: invalid argument '%s' for '--%s'\n",
			value.c_str(), option);
		return false;
	}

	static bool applyLsColor(const OptHit& hit, LsOpts& opts) {
		const std::string& when = hit.value;
		if (!hit.has_value || when == "auto" || when == "tty" || when == "if-tty") {
			opts.color = LsOpts::Auto;
		} else if (when == "always" || when == "yes" || when == "force") {
			opts.color = LsOpts::Always;
		} else if (when == "never" || when == "no" || when == "none") {
			opts.color = LsOpts::Never;
		} else {
			return reportBadLsArgument(when, "color");
		}

		return true;
	}

	static bool applyLsClassify(const OptHit& hit, LsOpts& opts) {
		const std::string& when = hit.value;
		if (!hit.has_value || when == "always" || when == "yes" || when == "force") {
			opts.indicator = LsOpts::ClassifyIndicator;
		} else if (when == "auto" || when == "tty" || when == "if-tty") {
			opts.indicator = stdoutIsTty() ? LsOpts::ClassifyIndicator : LsOpts::NoIndicator;
		} else if (when == "never" || when == "no" || when == "none") {
			opts.indicator = LsOpts::NoIndicator;
		} else {
			return reportBadLsArgument(when, "classify");
		}

		return true;
	}

	static bool applyLsIndicatorStyle(const std::string& style, LsOpts& opts) {
		if (style == "none")           opts.indicator = LsOpts::NoIndicator;
		else if (style == "slash")     opts.indicator = LsOpts::SlashIndicator;
		else if (style == "file-type") opts.indicator = LsOpts::FileTypeIndicator;
		else if (style == "classify")  opts.indicator = LsOpts::ClassifyIndicator;
		else return reportBadLsArgument(style, "indicator-style");
		return true;
	}

	// --time-style: full-iso, long-iso, iso, locale or +FORMAT, each
	// optionally `posix-` prefixed.
	static bool applyLsTimeStyle(const std::string& requested, LsOpts& opts) {
		const bool posix = requested.compare(0, 6, "posix-") == 0;
		const std::string style = posix ? requested.substr(6) : requested;
		if (!style.empty() && style[0] == '+') {
			opts.time_style = LsOpts::CustomStyle;
			opts.time_format = style.substr(1);
		} else if (style == "full-iso") {
			opts.time_style = LsOpts::FullIso;
		} else if (style == "long-iso" || style == "locale") {
			opts.time_style = LsOpts::LongIso;
		} else if (style == "iso") {
			opts.time_style = LsOpts::Iso;
		} else {
			return reportBadTimeStyle(requested);
		}

		return true;
	}

	static bool applyLsTimeOption(const OptHit& hit, LsOpts& opts) {
		if (hit.id == ls_detail::kLsTimeStyle) return applyLsTimeStyle(hit.value, opts);

		opts.long_fmt = true;
		opts.time_style = LsOpts::FullIso;
		return true;
	}

	static bool applyLsIndicatorOption(const OptHit& hit, LsOpts& opts) {
		switch (hit.id) {
			case ls_detail::kLsClassify:
				return applyLsClassify(hit, opts);
			case ls_detail::kLsSlash:
				opts.indicator = LsOpts::SlashIndicator;
				return true;
			case ls_detail::kLsFileType:
				opts.indicator = LsOpts::FileTypeIndicator;
				return true;
			case ls_detail::kLsIndicatorStyle:
				return applyLsIndicatorStyle(hit.value, opts);
			case ls_detail::kLsFullTime:
			case ls_detail::kLsTimeStyle:
				return applyLsTimeOption(hit, opts);
			default:
				return applyLsColor(hit, opts);
		}
	}

	static bool applyLsOption(const OptHit& hit, LsOpts& opts) {
		switch (hit.id) {
			case ls_detail::kLsAll:
				opts.all = true;
				return true;
			case ls_detail::kLsLong:
				opts.long_fmt = true;
				return true;
			case ls_detail::kLsOnePerLine:
				opts.one = true;
				return true;
			case ls_detail::kLsHuman:
				opts.human = true;
				return true;
			case ls_detail::kLsReverse:
				opts.reverse = true;
				return true;
			case ls_detail::kLsSortTime:
				opts.sort_mtime = true;
				return true;
			case ls_detail::kLsSortSize:
				opts.sort_size = true;
				return true;
			case ls_detail::kLsRecursive:
				opts.recursive = true;
				return true;
			case ls_detail::kLsDirectory:
				opts.directory_itself = true;
				return true;
			default:
				return applyLsIndicatorOption(hit, opts);
		}
	}

	static int parseLsArgs(const std::vector<std::string>& args,
	                       LsOpts& opts, std::vector<std::string>& paths) {
		OptScanResult scanned;
		if (!scanOptions("ls", args, lsOptionDefs(), scanned)) return 2;

		for (const OptHit& hit : scanned.hits) {
			if (!applyLsOption(hit, opts)) return 2;
		}

		paths = scanned.operands;
		if (paths.empty()) paths.push_back(".");
		opts.use_color = opts.color == LsOpts::Always
			|| (opts.color == LsOpts::Auto && stdoutIsTty());
		return 0;
	}

#ifdef _WIN32
	// A directory read hands over each name with its attributes, size and
	// time, so a plain file or directory needs no further call. Links,
	// junctions and sockets (reparse points) and FIFO markers (system
	// attribute) still go through collectEntry for the exact answer.
	static bool lsEntryFromFindData(const fs::path& parent, const WIN32_FIND_DATAW& data,
	                                const LsOpts& opts, LsEntry& entry) {
		const DWORD slow = FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_SYSTEM;
		if ((data.dwFileAttributes & slow) != 0) return false;

		const bool dir = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
		entry.name = wideToUtf8(data.cFileName);
		entry.full = parent / data.cFileName;
		entry.status = fs::file_status(dir ? fs::file_type::directory : fs::file_type::regular);
		entry.is_dir = dir;
		if (!dir) entry.size = (std::uintmax_t(data.nFileSizeHigh) << 32) | data.nFileSizeLow;

		const auto ticks = (std::uint64_t(data.ftLastWriteTime.dwHighDateTime) << 32)
			| data.ftLastWriteTime.dwLowDateTime;
		entry.mtime = fs::file_time_type(fs::file_time_type::duration(ticks));
		const bool hidden_attribute = (data.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) != 0;
		entry.is_hidden = data.cFileName[0] == L'.' || hidden_attribute;
		if (lsNeedsPermissions(opts)) readEntryPermissions(entry);
		entry.valid = true;
		return true;
	}

	static bool findLsEntries(const fs::path& target, const LsOpts& opts,
	                          std::vector<LsEntry>& items) {
		WIN32_FIND_DATAW data{};
		const std::wstring pattern = longPathSafe(target / L"*").wstring();
		const HANDLE find = ::FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &data,
			FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
		if (find == INVALID_HANDLE_VALUE) return false;

		do {
			const std::wstring name = data.cFileName;
			if (name == L"." || name == L"..") continue;

			LsEntry entry;
			if (!lsEntryFromFindData(target, data, opts, entry)) {
				entry = collectEntry(target, wideToUtf8(name), opts);
			}

			if (!opts.all && entry.is_hidden) continue;
			items.push_back(std::move(entry));
		} while (::FindNextFileW(find, &data) != 0);

		::FindClose(find);
		return true;
	}
#endif

	static void reportLsCannotAccess(const std::string& path, const std::string& reason) {
		perr("ls", "cannot access '" + path + "': " + reason);
	}

	static void reportLsCannotOpenDirectory(const std::string& path, const std::error_code& ec) {
		perr("ls", "cannot open directory '" + path + "': " + posixErrorText(ec));
	}

	static bool collectLsDirectoryEntries(const fs::path& target, const LsOpts& opts,
	                                      const std::string& source_path,
	                                      std::vector<LsEntry>& items) {
#ifdef _WIN32
		if (findLsEntries(target, opts, items)) return true;
#endif
		std::error_code ec;
		fs::directory_iterator it(target, ec);
		if (ec) {
			reportLsCannotOpenDirectory(source_path, ec);
			return false;
		}

		for (const auto& dir_entry : it) {
			LsEntry entry = collectEntry(target, pathToUtf8(dir_entry.path().filename()), opts);
			if (!opts.all && entry.is_hidden) continue;
			items.push_back(std::move(entry));
		}

		return true;
	}

	static void emitLsItems(const std::vector<LsEntry>& items, const LsOpts& opts, Executor& exec) {
		if (opts.long_fmt) printLong(items, opts, exec);
		else               printColumns(items, opts);
	}

	enum class LsHeader { None, First, Subsequent };

	static void printLsHeader(const std::string& path, LsHeader header) {
		if (header == LsHeader::None) return;
		if (header == LsHeader::Subsequent) std::fputc('\n', stdout);
		std::fprintf(stdout, "%s:\n", path.c_str());
	}

	static int listSubdirectories(Executor& exec, const LsOpts& opts, const std::string& path,
	                              const std::vector<LsEntry>& items);

	static LsEntry procEntry(Executor& exec, const std::string& path, const std::string& name) {
		const ProcNode node = lookupProcPath(exec.pathConv(), path, false);
		LsEntry entry;
		entry.name = name;
		entry.is_symlink = node.type == ProcType::Link;
		entry.is_dir = node.type == ProcType::Directory
			|| lookupProcPath(exec.pathConv(), path, true).type == ProcType::Directory;
		entry.mtime = fs::file_time_type::clock::now();
		entry.permissions = entry.is_dir ? 0755 : 0644;
		entry.valid = true;
		return entry;
	}

	static std::string childPath(const std::string& path, const std::string& name) {
		return (!path.empty() && path.back() == '/') ? path + name : path + "/" + name;
	}

	static std::vector<LsEntry> procDirectoryEntries(Executor& exec, const std::string& path) {
		std::vector<LsEntry> items;
		for (const std::string& name : listProcDirectory(exec.pathConv(), path)) {
			items.push_back(procEntry(exec, childPath(path, name), name));
		}

		return items;
	}

	static int listOnePath(Executor& exec, const LsOpts& opts, const std::string& path,
	                       LsHeader header);

	// As for real paths, a link operand is listed as the directory it leads
	// to unless -l or -d asks about the link itself.
	static int listProcPath(Executor& exec, const LsOpts& opts, const std::string& path,
	                        LsHeader header) {
		const bool follow = (!opts.directory_itself && !opts.long_fmt) || path.back() == '/';
		const ProcNode node = lookupProcPath(exec.pathConv(), path, follow);
		if (node.type == ProcType::Outside) return listOnePath(exec, opts, node.target, header);
		if (node.type == ProcType::Missing) {
			reportLsCannotAccess(path, "No such file or directory");
			return 1;
		}

		const bool expand = node.type == ProcType::Directory && !opts.directory_itself;
		if (expand) printLsHeader(path, header);

		std::vector<LsEntry> items = expand ? procDirectoryEntries(exec, path)
			: std::vector<LsEntry>{ procEntry(exec, path, path) };
		sortEntries(items, opts);
		emitLsItems(items, opts, exec);
		if (expand && opts.recursive) return listSubdirectories(exec, opts, path, items);
		return 0;
	}

	static int listOnePath(Executor& exec, const LsOpts& opts, const std::string& path,
	                       LsHeader header) {
		if (isProcPath(path)) return listProcPath(exec, opts, path, header);

		const fs::path target = withImplicitExe(toNative(exec, path));
		std::error_code ec;
		const fs::file_status status = fs::symlink_status(target, ec);
		if (ec) {
			reportLsCannotAccess(path, posixErrorText(ec));
			return 1;
		}

		std::vector<LsEntry> items;
		const bool expand = fs::is_directory(status) && !opts.directory_itself;
		if (expand) {
			printLsHeader(path, header);
			if (!collectLsDirectoryEntries(target, opts, path, items)) return 1;
		} else {
			LsEntry entry = collectEntry(target.parent_path(), pathToUtf8(target.filename()), opts);
			entry.name = path;
			items.push_back(std::move(entry));
		}

		sortEntries(items, opts);
		emitLsItems(items, opts, exec);
		if (expand && opts.recursive) return listSubdirectories(exec, opts, path, items);
		return 0;
	}

	// ls -R walks real directories only; a symbolic link to one is listed
	// but not entered, so a link cycle cannot recurse forever.
	static int listSubdirectories(Executor& exec, const LsOpts& opts, const std::string& path,
	                              const std::vector<LsEntry>& items) {
		int status = 0;
		for (const LsEntry& entry : items) {
			if (!entry.is_dir || entry.is_symlink) continue;
			const std::string child = (!path.empty() && path.back() == '/') ? path + entry.name
				: path + "/" + entry.name;
			if (listOnePath(exec, opts, child, LsHeader::Subsequent) != 0) status = 1;
		}

		return status;
	}

	// As GNU ls does: operands that are not directories are listed first, as
	// one block, then each directory under its own header.
	struct LsOperands {
		std::vector<LsEntry> files;
		std::vector<std::string> dirs;
		int status = 0;
	};

	static void classifyLsOperand(Executor& exec, const LsOpts& opts, const std::string& path,
	                              LsOperands& operands) {
		if (isProcPath(path)) {
			operands.dirs.push_back(path);
			return;
		}

		const fs::path target = withImplicitExe(toNative(exec, path));
		std::error_code ec;
		const fs::file_status status = fs::symlink_status(target, ec);
		if (ec) {
			reportLsCannotAccess(path, posixErrorText(ec));
			operands.status = 1;
			return;
		}

		if (fs::is_directory(status) && !opts.directory_itself) {
			operands.dirs.push_back(path);
			return;
		}

		LsEntry entry = collectEntry(target.parent_path(), pathToUtf8(target.filename()), opts);
		entry.name = path;
		operands.files.push_back(std::move(entry));
	}

	static LsOperands classifyLsOperands(Executor& exec, const LsOpts& opts,
	                                     const std::vector<std::string>& paths) {
		LsOperands operands;
		for (const std::string& path : paths) classifyLsOperand(exec, opts, path, operands);

		sortEntries(operands.files, opts);
		std::sort(operands.dirs.begin(), operands.dirs.end());
		if (opts.reverse) std::reverse(operands.dirs.begin(), operands.dirs.end());
		return operands;
	}

	static int listLsDirectories(Executor& exec, const LsOpts& opts, const LsOperands& operands,
	                             bool with_headers) {
		int status = 0;
		bool first = operands.files.empty();
		for (const std::string& dir : operands.dirs) {
			const LsHeader header = !with_headers ? LsHeader::None
				: (first ? LsHeader::First : LsHeader::Subsequent);
			if (listOnePath(exec, opts, dir, header) != 0) status = 1;
			first = false;
		}

		return status;
	}

	static int builtin_ls(Executor& exec, const std::vector<std::string>& args) {
		LsOpts opts;
		std::vector<std::string> paths;
		const int parse_status = parseLsArgs(args, opts, paths);
		if (parse_status != 0) return parse_status;

		const LsOperands operands = classifyLsOperands(exec, opts, paths);
		if (!operands.files.empty()) emitLsItems(operands.files, opts, exec);

		const bool with_headers = paths.size() > 1 || opts.recursive;
		const int dir_status = listLsDirectories(exec, opts, operands, with_headers);
		std::fflush(stdout);
		return (operands.status != 0 || dir_status != 0) ? 1 : 0;
	}

	struct CatOptions {
		bool number = false;
		bool number_nonblank = false;
		bool squeeze_blank = false;
		bool show_nonprinting = false;
		bool show_ends = false;
		bool show_tabs = false;
		std::vector<std::string> files;
	};

	struct CatEmitState {
		bool at_line_start = true;
		bool previous_blank = false;
		std::size_t lineno = 0;
	};

	struct CatLongOption {
		const char* name;
		char flag;
	};

	static const CatLongOption kCatLongOptions[] = {
		{ "--show-all",         'A' },
		{ "--number-nonblank",  'b' },
		{ "--show-ends",        'E' },
		{ "--number",           'n' },
		{ "--squeeze-blank",    's' },
		{ "--show-tabs",        'T' },
		{ "--show-nonprinting", 'v' },
	};

	static bool applyCatFlag(char flag, CatOptions& opts) {
		switch (flag) {
		case 'A':
			opts.show_nonprinting = true;
			opts.show_ends = true;
			opts.show_tabs = true;
			return true;
		case 'b':
			opts.number_nonblank = true;
			return true;
		case 'e':
			opts.show_nonprinting = true;
			opts.show_ends = true;
			return true;
		case 'E':
			opts.show_ends = true;
			return true;
		case 'n':
			opts.number = true;
			return true;
		case 's':
			opts.squeeze_blank = true;
			return true;
		case 't':
			opts.show_nonprinting = true;
			opts.show_tabs = true;
			return true;
		case 'T':
			opts.show_tabs = true;
			return true;
		case 'u':
			return true;
		case 'v':
			opts.show_nonprinting = true;
			return true;
		default:
			return false;
		}
	}

	static bool applyCatLongFlag(const std::string& arg, CatOptions& opts) {
		for (const CatLongOption& option : kCatLongOptions) {
			if (arg == option.name) return applyCatFlag(option.flag, opts);
		}

		return false;
	}

	// Flags seen before an unknown letter stay applied; the whole cluster
	// is then treated as a file name, as it always was.
	static bool applyCatShortFlags(const std::string& cluster, CatOptions& opts) {
		for (std::size_t k = 1; k < cluster.size(); ++k) {
			if (!applyCatFlag(cluster[k], opts)) return false;
		}

		return true;
	}

	static CatOptions parseCatArgs(const std::vector<std::string>& args) {
		CatOptions opts;
		for (std::size_t i = 0; i < args.size(); ++i) {
			const std::string& arg = args[i];
			if (arg == "--") {
				takeRemainingOperands(args, i + 1, opts.files);
				break;
			}

			if (applyCatLongFlag(arg, opts)) continue;
			if (isShortFlagCluster(arg) && applyCatShortFlags(arg, opts)) continue;
			opts.files.push_back(arg);
		}

		if (opts.files.empty()) opts.files.push_back("-");
		return opts;
	}

	static bool catPassesThrough(const CatOptions& opts) {
		return !opts.number && !opts.number_nonblank && !opts.squeeze_blank
			&& !opts.show_nonprinting && !opts.show_ends && !opts.show_tabs;
	}

	// GNU's -v notation: M- for a set high bit, then ^X for a control
	// character and ^? for DEL.
	static void appendVisibleByte(std::string& out, unsigned char c) {
		if (c >= 0x80) {
			out += "M-";
			c = static_cast<unsigned char>(c - 0x80);
		}

		if (c < 0x20) {
			out.push_back('^');
			out.push_back(static_cast<char>(c + 0x40));
		} else if (c == 0x7f) {
			out += "^?";
		} else {
			out.push_back(static_cast<char>(c));
		}
	}

	static void appendCatByte(std::string& out, unsigned char c, const CatOptions& opts) {
		if (c == '\t') {
			out += opts.show_tabs ? "^I" : "\t";
			return;
		}

		if (opts.show_nonprinting) {
			appendVisibleByte(out, c);
			return;
		}

		out.push_back(static_cast<char>(c));
	}

	static void appendCatLineNumber(std::string& out, std::size_t lineno) {
		char label[32];
		std::snprintf(label, sizeof(label), "%6zu\t", lineno);
		out += label;
	}

	// False for a blank line that -s squeezes away.
	static bool startCatLine(bool blank, const CatOptions& opts, CatEmitState& state,
	                         std::string& out) {
		if (blank && opts.squeeze_blank && state.previous_blank) return false;

		state.previous_blank = blank;
		state.at_line_start = false;
		const bool numbered = opts.number_nonblank ? !blank : opts.number;
		if (numbered) appendCatLineNumber(out, ++state.lineno);
		return true;
	}

	static void catEmitChunk(const char* data, std::size_t length,
	                         const CatOptions& opts, CatEmitState& state) {
		if (catPassesThrough(opts)) {
			std::fwrite(data, 1, length, stdout);
			return;
		}

		std::string out;
		out.reserve(length * 2);
		for (std::size_t i = 0; i < length; ++i) {
			const unsigned char c = static_cast<unsigned char>(data[i]);
			if (state.at_line_start && !startCatLine(c == '\n', opts, state, out)) continue;

			if (c == '\n') {
				if (opts.show_ends) out.push_back('$');
				out.push_back('\n');
				state.at_line_start = true;
				continue;
			}

			appendCatByte(out, c, opts);
		}

		std::fwrite(out.data(), 1, out.size(), stdout);
	}

	// Like read(2), whatever has arrived is returned at once, and it is
	// passed on before cat waits again: a coprocess or a slow pipe gets
	// each line through instead of waiting for a full chunk or EOF.
	static std::size_t readAvailable(std::FILE* stream, char* buffer, std::size_t size) {
		const int buffered = stream == stdin ? stdinBufferedBytes() : 0;
		if (buffered > 0) {
			const std::size_t take = std::min(size, static_cast<std::size_t>(buffered));
			return std::fread(buffer, 1, take, stream);
		}

		const int got = _read(_fileno(stream), buffer, static_cast<unsigned int>(size));
		return got > 0 ? static_cast<std::size_t>(got) : 0;
	}

	static void catStream(std::FILE* stream, const CatOptions& opts, CatEmitState& state) {
		char chunk[kStreamChunk];
		while (!stdoutFailed()) {
			const std::size_t got = readAvailable(stream, chunk, sizeof(chunk));
			if (got == 0) break;

			catEmitChunk(chunk, got, opts, state);
			std::fflush(stdout);
		}
	}

	static int catStreamFile(Executor& exec, const std::string& name,
	                         const CatOptions& opts, CatEmitState& state) {
		std::FILE* stream = openInputOrStdin(exec, name);
		if (stream == nullptr) {
			perr("cat", withErrno(name));
			return 1;
		}

		catStream(stream, opts, state);
		closeUnlessStdin(stream);
		return 0;
	}

	static int builtin_cat(Executor& exec, const std::vector<std::string>& args) {
		const CatOptions opts = parseCatArgs(args);
		CatEmitState state;
		int status = 0;
		for (const auto& file : opts.files) {
			if (stdoutFailed()) break;
			if (catStreamFile(exec, file, opts, state) != 0) status = 1;
		}

		std::fflush(stdout);
		return stdoutFailed() ? stdoutFailureStatus() : status;
	}

	static int builtin_clear(Executor&, const std::vector<std::string>&) {
		std::fputs("\x1b[H\x1b[2J\x1b[3J", stdout);
		std::fflush(stdout);
		requestScrollbackClear();
		return 0;
	}

	// A lone drive letter before ':' belongs to a Win32 entry, not to a
	// POSIX-style separator.
	static std::vector<std::string> splitSearchPath(const std::string& path) {
		std::vector<std::string> dirs;
		std::string current;
		for (char c : path) {
			const bool drive_colon = c == ':' && current.size() == 1
				&& std::isalpha(static_cast<unsigned char>(current[0])) != 0;
			if (c == ';' || (c == ':' && !drive_colon)) {
				dirs.push_back(current);
				current.clear();
				continue;
			}

			current.push_back(c);
		}

		if (!current.empty()) dirs.push_back(current);
		return dirs;
	}

	static bool findExecutableInDir(Executor& exec, const std::string& dir,
	                                const std::string& name, std::string& found) {
#ifdef _WIN32
		static const char* const kExtensions[] = { "", ".exe", ".cmd", ".bat", ".com", nullptr };
#else
		static const char* const kExtensions[] = { "", nullptr };
#endif
		const fs::path base = utf8ToPath(exec.pathConv().toWin32(dir));
		for (int e = 0; kExtensions[e] != nullptr; ++e) {
			const fs::path candidate = base / utf8ToPath(name + kExtensions[e]);
			std::error_code ec;
			if (fs::exists(candidate, ec) && !fs::is_directory(candidate, ec)) {
				found = exec.pathConv().toPosix(pathToUtf8(candidate));
				return true;
			}
		}

		return false;
	}

	static bool findOnSearchPath(Executor& exec, const std::string& name, std::string& found) {
		for (const auto& dir : splitSearchPath(exec.env().get("PATH"))) {
			if (dir.empty()) continue;
			if (findExecutableInDir(exec, dir, name, found)) return true;
		}

		return false;
	}

	static int builtin_which(Executor& exec, const std::vector<std::string>& args) {
		int status = 0;
		for (const auto& name : args) {
			if (exec.isFunction(name)) {
				std::printf("%s: shell function\n", name.c_str());
				continue;
			}

			const std::string command = exec.systemBinCommand(name);
			if (exec.isBuiltin(command)) {
				std::printf("%s: shell builtin\n", name.c_str());
				continue;
			}

			std::string found;
			if (findOnSearchPath(exec, command, found)) {
				std::printf("%s\n", found.c_str());
				continue;
			}

			std::fprintf(stderr, "wbsh: which: %s: not found\n", name.c_str());
			status = 1;
		}

		return status;
	}

	static bool makeDirectory(Executor& exec, const std::string& path, bool parents) {
		std::error_code ec;
		const fs::path native = toNative(exec, path);
		const bool created = parents
			? fs::create_directories(native, ec)
			: fs::create_directory(native, ec);
		if (ec) {
			perr("mkdir", path, ec);
			return false;
		}

		if (!created && !parents) {
			perr("mkdir", path + ": already exists");
			return false;
		}

		return true;
	}

	struct MkdirRequest {
		bool parents = false;
		std::string mode;
		std::vector<std::string> paths;
	};

	// `-m MODE`, `-mMODE` and `--mode=MODE` take the mode chmod applies.
	static bool takeMkdirMode(const std::vector<std::string>& args, std::size_t& i,
			MkdirRequest& request) {
		const std::string& arg = args[i];
		if (arg.rfind("--mode=", 0) == 0) request.mode = arg.substr(7);
		else if (arg.rfind("-m", 0) != 0) return false;
		else if (arg.size() > 2) request.mode = arg.substr(2);
		else if (i + 1 < args.size()) request.mode = args[++i];
		return true;
	}

	static MkdirRequest parseMkdirArgs(const std::vector<std::string>& args) {
		MkdirRequest request;
		for (std::size_t i = 0; i < args.size(); ++i) {
			const std::string& arg = args[i];
			if (arg == "--parents") request.parents = true;
			else if (takeMkdirMode(args, i, request)) continue;
			else if (isShortFlagCluster(arg)) request.parents = request.parents || hasShortFlag(arg, 'p');
			else request.paths.push_back(arg);
		}

		return request;
	}

	static int builtin_mkdir(Executor& exec, const std::vector<std::string>& args) {
		const MkdirRequest request = parseMkdirArgs(args);
		if (request.paths.empty()) {
			perr("mkdir", "missing operand");
			return 1;
		}

		int status = 0;
		for (const auto& path : request.paths) {
			if (!makeDirectory(exec, path, request.parents)) status = 1;
			else if (!request.mode.empty()) exec.callBuiltin("chmod", { request.mode, path });
		}

		return status;
	}

	static bool removeDirectory(Executor& exec, const std::string& path) {
		std::error_code ec;
		if (fs::remove(toNative(exec, path), ec)) return true;

		if (ec) perr("rmdir", path, ec);
		else    perr("rmdir", path + ": failed");
		return false;
	}

	static int builtin_rmdir(Executor& exec, const std::vector<std::string>& args) {
		if (args.empty()) {
			perr("rmdir", "missing operand");
			return 1;
		}

		int status = 0;
		for (const auto& path : args) {
			if (!removeDirectory(exec, path)) status = 1;
		}

		return status;
	}

	static void appendWcCount(std::string& out, std::uintmax_t value) {
		if (!out.empty()) out += " ";
		char text[64];
		std::snprintf(text, sizeof(text), "%llu", static_cast<unsigned long long>(value));
		out += text;
	}

	struct WcOptions {
		bool want_lines = false;
		bool want_words = false;
		bool want_bytes = false;
		bool want_chars = false;
		bool want_max_line = false;
		std::vector<std::string> files;
	};

	struct WcCounts {
		std::uintmax_t lines = 0;
		std::uintmax_t words = 0;
		std::uintmax_t bytes = 0;
		std::uintmax_t chars = 0;
		std::uintmax_t max_line = 0;
	};

	enum WcOptionId { kWcLines, kWcWords, kWcBytes, kWcChars, kWcMaxLine };

	static const std::vector<OptDef> kWcOptionDefs = {
		{ kWcLines,   'l', "lines",           OptArg::None },
		{ kWcWords,   'w', "words",           OptArg::None },
		{ kWcBytes,   'c', "bytes",           OptArg::None },
		{ kWcChars,   'm', "chars",           OptArg::None },
		{ kWcMaxLine, 'L', "max-line-length", OptArg::None },
	};

	static void applyWcHit(const OptHit& hit, WcOptions& opts) {
		switch (hit.id) {
		case kWcLines:
			opts.want_lines = true;
			break;
		case kWcWords:
			opts.want_words = true;
			break;
		case kWcBytes:
			opts.want_bytes = true;
			break;
		case kWcChars:
			opts.want_chars = true;
			break;
		case kWcMaxLine:
			opts.want_max_line = true;
			break;
		default:
			break;
		}
	}

	static bool parseWcArgs(const std::vector<std::string>& args, WcOptions& opts) {
		OptScanResult scan;
		if (!scanOptions("wc", args, kWcOptionDefs, scan)) return false;

		for (const OptHit& hit : scan.hits) applyWcHit(hit, opts);
		opts.files = scan.operands;

		const bool any = opts.want_lines || opts.want_words || opts.want_bytes
			|| opts.want_chars || opts.want_max_line;
		if (!any) {
			opts.want_lines = true;
			opts.want_words = true;
			opts.want_bytes = true;
		}

		if (opts.files.empty()) opts.files.push_back("-");
		return true;
	}

	static bool isUtf8LeadByte(int ch) {
		const unsigned char byte = static_cast<unsigned char>(ch);
		return byte < 0x80 || (byte & 0xC0) != 0x80;
	}

	static const std::uintmax_t kWcTabWidth = 8;

	// Display columns as GNU counts them: tabs advance to the next multiple of
	// eight, \n \r \f end the line, other control bytes take no column.
	static void advanceWcLinePosition(int ch, std::uintmax_t& position, WcCounts& counts) {
		if (ch == '\n' || ch == '\r' || ch == '\f') {
			counts.max_line = (std::max)(counts.max_line, position);
			position = 0;
		} else if (ch == '\t') {
			position += kWcTabWidth - (position % kWcTabWidth);
		} else if (static_cast<unsigned char>(ch) >= 0x80) {
			if (isUtf8LeadByte(ch)) ++position;
		} else if (std::isprint(static_cast<unsigned char>(ch)) != 0) {
			++position;
		}
	}

	static const std::size_t kWcBlockSize = 64 * 1024;

	struct WcScan {
		bool in_word = false;
		std::uintmax_t position = 0;
	};

	static void countWcByte(int ch, WcScan& scan, WcCounts& counts) {
		if (isUtf8LeadByte(ch)) ++counts.chars;
		if (ch == '\n') ++counts.lines;
		advanceWcLinePosition(ch, scan.position, counts);

		if (std::isspace(ch) != 0) {
			scan.in_word = false;
		} else if (!scan.in_word) {
			scan.in_word = true;
			++counts.words;
		}
	}

	// Read a block at a time: fgetc takes the stream lock for every byte,
	// which made `wc -c` of 100 MB take seconds. A byte count alone needs
	// no look at the bytes.
	static WcCounts wcCountStream(std::FILE* stream, bool bytes_only) {
		WcCounts counts;
		WcScan scan;
		std::vector<unsigned char> block(kWcBlockSize);
		for (;;) {
			const std::size_t got = std::fread(block.data(), 1, block.size(), stream);
			if (got == 0) break;

			counts.bytes += got;
			if (bytes_only) continue;

			for (std::size_t i = 0; i < got; ++i) countWcByte(block[i], scan, counts);
		}

		counts.max_line = (std::max)(counts.max_line, scan.position);
		return counts;
	}

	static void addWcCounts(WcCounts& totals, const WcCounts& counts) {
		totals.lines += counts.lines;
		totals.words += counts.words;
		totals.bytes += counts.bytes;
		totals.chars += counts.chars;
		totals.max_line = (std::max)(totals.max_line, counts.max_line);
	}

	static std::string formatWcLine(const WcOptions& opts, const WcCounts& counts,
	                                const std::string& label) {
		std::string out;
		if (opts.want_lines) appendWcCount(out, counts.lines);
		if (opts.want_words) appendWcCount(out, counts.words);
		if (opts.want_chars) appendWcCount(out, counts.chars);
		if (opts.want_bytes) appendWcCount(out, counts.bytes);
		if (opts.want_max_line) appendWcCount(out, counts.max_line);
		if (!label.empty()) {
			out += " ";
			out += label;
		}

		out.push_back('\n');
		return out;
	}

	static int builtin_wc(Executor& exec, const std::vector<std::string>& args) {
		WcOptions opts;
		if (!parseWcArgs(args, opts)) return 1;

		WcCounts totals;
		int status = 0;
		for (const auto& file : opts.files) {
			std::FILE* stream = openInputOrStdin(exec, file);
			if (stream == nullptr) {
				perr("wc", withErrno(file));
				status = 1;
				continue;
			}

			const bool bytes_only = opts.want_bytes && !opts.want_lines && !opts.want_words
				&& !opts.want_chars && !opts.want_max_line;
			const WcCounts counts = wcCountStream(stream, bytes_only);
			closeUnlessStdin(stream);
			std::fputs(formatWcLine(opts, counts, file == "-" ? "" : file).c_str(), stdout);
			addWcCounts(totals, counts);
		}

		if (opts.files.size() > 1) {
			std::fputs(formatWcLine(opts, totals, "total").c_str(), stdout);
		}

		std::fflush(stdout);
		return status;
	}

	static int builtin_whoami(Executor& exec, const std::vector<std::string>&) {
		std::printf("%s\n", currentUserName(exec).c_str());
		return 0;
	}

	static std::string windowsComputerName() {
#ifdef _WIN32
		wchar_t name[MAX_COMPUTERNAME_LENGTH + 1];
		DWORD length = MAX_COMPUTERNAME_LENGTH + 1;
		if (::GetComputerNameW(name, &length) != 0) return wideToUtf8(std::wstring(name, length));
#endif
		return {};
	}

	static int builtin_hostname(Executor& exec, const std::vector<std::string>&) {
		std::string host = exec.env().get("HOSTNAME");
		if (host.empty()) host = exec.env().get("COMPUTERNAME");
		if (host.empty()) host = windowsComputerName();
		std::printf("%s\n", host.c_str());
		return 0;
	}

	using EnvPair = std::pair<std::string, std::string>;

	namespace env_detail {

		struct EnvOptions {
			bool clear_all = false;
			bool null_terminated = false;
			std::vector<std::string> removed;
			std::vector<EnvPair> overrides;
			std::vector<std::string> command;
		};

		struct HiddenVar {
			std::string name;
			std::string value;
			bool exported = false;
		};

	}  // namespace env_detail

	using env_detail::EnvOptions;
	using env_detail::HiddenVar;

	static bool isEnvAssignment(const std::string& arg) {
		if (arg.find('=') == std::string::npos) return false;
		return std::isalpha(static_cast<unsigned char>(arg[0])) != 0 || arg[0] == '_';
	}

	static void applyEnvOverride(std::vector<EnvPair>& all, const EnvPair& assignment) {
		for (auto& entry : all) {
			if (entry.first != assignment.first) continue;
			entry.second = assignment.second;
			return;
		}

		all.push_back(assignment);
	}

	static bool parseEnvOption(const std::vector<std::string>& args, std::size_t& i,
	                           EnvOptions& options) {
		const std::string& arg = args[i];
		if (arg == "-i" || arg == "-" || arg == "--ignore-environment") {
			options.clear_all = true;
			return true;
		}

		if (arg == "-0" || arg == "--null") {
			options.null_terminated = true;
			return true;
		}

		if ((arg == "-u" || arg == "--unset") && i + 1 < args.size()) {
			options.removed.push_back(args[++i]);
			return true;
		}

		if (arg.size() > 2 && arg.compare(0, 2, "-u") == 0) {
			options.removed.push_back(arg.substr(2));
			return true;
		}

		return false;
	}

	// GNU env -S: blanks separate words; quotes and backslashes keep them.
	static bool splitEnvString(const std::string& text, std::vector<std::string>& words) {
		std::string word;
		bool in_word = false;
		char quote = 0;
		for (std::size_t i = 0; i < text.size(); ++i) {
			const char c = text[i];
			if (quote == '\'') {
				if (c == '\'') quote = 0;
				else           word.push_back(c);
				continue;
			}

			if (c == '\\' && i + 1 < text.size()) {
				const char next = text[++i];
				if (next == 'n')      word.push_back('\n');
				else if (next == 't') word.push_back('\t');
				else if (next == '_') word.push_back(' ');
				else                  word.push_back(next);
				in_word = true;
				continue;
			}

			if (c == '"') {
				quote = (quote == '"') ? 0 : '"';
				in_word = true;
				continue;
			}

			if (c == '\'' && quote == 0) {
				quote = '\'';
				in_word = true;
				continue;
			}

			if ((c == ' ' || c == '\t' || c == '\n') && quote == 0) {
				if (in_word) words.push_back(std::move(word));
				word.clear();
				in_word = false;
				continue;
			}

			word.push_back(c);
			in_word = true;
		}

		if (quote != 0) {
			perr("env", std::string("no terminating quote in -S string"));
			return false;
		}

		if (in_word) words.push_back(std::move(word));
		return true;
	}

	// `-S STRING`, `-SSTRING` and `--split-string=STRING` put the words of
	// STRING in place of the option, as a `#!/usr/bin/env -S cmd -x` line needs.
	static bool spliceSplitString(std::vector<std::string>& args, std::size_t i) {
		const std::string& arg = args[i];
		std::string text;
		std::size_t used = 1;
		if (arg == "-S" || arg == "--split-string") {
			if (i + 1 >= args.size()) {
				perr("env", "option requires an argument -- 'S'");
				return false;
			}
			text = args[i + 1];
			used = 2;
		} else if (arg.compare(0, 15, "--split-string=") == 0) {
			text = arg.substr(15);
		} else {
			text = arg.substr(2);
		}

		std::vector<std::string> words;
		if (!splitEnvString(text, words)) return false;
		args.erase(args.begin() + static_cast<std::ptrdiff_t>(i),
			args.begin() + static_cast<std::ptrdiff_t>(i + used));
		args.insert(args.begin() + static_cast<std::ptrdiff_t>(i), words.begin(), words.end());
		return true;
	}

	static bool isSplitStringOption(const std::string& arg) {
		return (arg.size() >= 2 && arg.compare(0, 2, "-S") == 0)
			|| arg == "--split-string" || arg.compare(0, 15, "--split-string=") == 0;
	}

	static bool parseEnvArgs(const std::vector<std::string>& given, EnvOptions& options) {
		std::vector<std::string> args = given;
		std::size_t i = 0;
		while (i < args.size() && startsWithDash(args[i])) {
			if (args[i] == "--") {
				++i;
				break;
			}

			if (isSplitStringOption(args[i])) {
				if (!spliceSplitString(args, i)) return false;
				continue;
			}

			if (!parseEnvOption(args, i, options)) {
				perr("env", "unknown option: " + args[i]);
				return false;
			}
			++i;
		}

		for (; i < args.size() && isEnvAssignment(args[i]); ++i) {
			const std::size_t eq = args[i].find('=');
			options.overrides.emplace_back(args[i].substr(0, eq), args[i].substr(eq + 1));
		}

		takeRemainingOperands(args, i, options.command);
		return true;
	}

	static bool isRemovedName(const EnvOptions& options, const std::string& name) {
		return std::find(options.removed.begin(), options.removed.end(), name)
			!= options.removed.end();
	}

	static std::vector<EnvPair> visibleEnvironment(Executor& exec, const EnvOptions& options) {
		std::vector<EnvPair> all;
		if (!options.clear_all) {
			for (const auto& entry : exec.env().vars()) {
				if (!exec.env().isExported(entry.first)) continue;
				if (isRemovedName(options, entry.first)) continue;
				all.push_back(entry);
			}

			exec.appendExportedFunctions(all);
		}

		for (const auto& assignment : options.overrides) applyEnvOverride(all, assignment);
		std::sort(all.begin(), all.end());
		return all;
	}

	static int printEnvironment(Executor& exec, const EnvOptions& options) {
		const char terminator = options.null_terminated ? '\0' : '\n';
		for (const auto& entry : visibleEnvironment(exec, options)) {
			std::printf("%s=%s", entry.first.c_str(), entry.second.c_str());
			std::fputc(terminator, stdout);
		}

		std::fflush(stdout);
		return 0;
	}

	static bool hidesVariable(const EnvOptions& options, const std::string& name, bool exported) {
		if (isRemovedName(options, name)) return true;
		return options.clear_all && exported;
	}

	static std::vector<HiddenVar> hideEnvironment(Environment& env, const EnvOptions& options) {
		std::vector<HiddenVar> hidden;
		for (const auto& entry : env.vars()) {
			const bool exported = env.isExported(entry.first);
			if (!hidesVariable(options, entry.first, exported)) continue;
			hidden.push_back(HiddenVar{ entry.first, entry.second, exported });
		}

		for (const HiddenVar& var : hidden) {
			if (isRemovedName(options, var.name)) env.unset(var.name);
			else                                  env.unexportVar(var.name);
		}

		return hidden;
	}

	static void restoreEnvironment(Environment& env, const std::vector<HiddenVar>& hidden) {
		for (const HiddenVar& var : hidden) {
			env.forceSet(var.name, var.value);
			if (var.exported) env.exportVar(var.name);
		}
	}

	static int builtin_env(Executor& exec, const std::vector<std::string>& args) {
		EnvOptions options;
		if (!parseEnvArgs(args, options)) return 125;
		if (options.command.empty()) return printEnvironment(exec, options);

		const std::vector<HiddenVar> hidden = hideEnvironment(exec.env(), options);
		const int status = exec.runResolvedCommand(options.command, options.overrides);
		restoreEnvironment(exec.env(), hidden);
		return status;
	}
	static bool fixedSizeSuffix(const std::string& suffix, unsigned long long& multiplier) {
		if (suffix.empty() || suffix == "c") multiplier = 1;
		else if (suffix == "w")              multiplier = 2;
		else if (suffix == "b")              multiplier = 512;
		else return false;
		return true;
	}

	static bool sizeSuffixPower(char letter, int& power) {
		static const char kLetters[] = "KMGTPE";
		const int upper = std::toupper(static_cast<unsigned char>(letter));
		const char* found = std::strchr(kLetters, upper);
		if (found == nullptr || upper == '\0') return false;

		power = static_cast<int>(found - kLetters) + 1;
		return true;
	}

	static bool sizeSuffixMultiplier(const std::string& suffix, unsigned long long& multiplier) {
		if (fixedSizeSuffix(suffix, multiplier)) return true;

		int power = 0;
		if (!sizeSuffixPower(suffix[0], power)) return false;

		const std::string rest = suffix.substr(1);
		const bool decimal = rest == "B";
		if (!rest.empty() && !decimal && rest != "iB") return false;

		const unsigned long long base = decimal ? 1000ULL : 1024ULL;
		multiplier = 1;
		for (int k = 0; k < power; ++k) multiplier *= base;
		return true;
	}

	bool parseByteSize(const std::string& text, unsigned long long& bytes) {
		std::size_t digits = 0;
		while (digits < text.size() && isDigitChar(text[digits])) ++digits;
		if (digits == 0) return false;

		unsigned long long value = 0;
		if (!parseULL(text.substr(0, digits), value)) return false;

		unsigned long long multiplier = 1;
		if (!sizeSuffixMultiplier(text.substr(digits), multiplier)) return false;
		if (value != 0 && multiplier > ~0ULL / value) return false;

		bytes = value * multiplier;
		return true;
	}

	bool parseDurationSeconds(const std::string& arg, double& seconds) {
		const char suffix = arg.empty() ? '\0' : arg.back();
		const bool has_unit = suffix == 's' || suffix == 'm' || suffix == 'h' || suffix == 'd';
		const std::string number = has_unit ? arg.substr(0, arg.size() - 1) : arg;
		if (!parseDouble(number, seconds)) return false;

		if (suffix == 'm') seconds *= 60.0;
		else if (suffix == 'h') seconds *= 3600.0;
		else if (suffix == 'd') seconds *= 86400.0;
		return true;
	}

	// At an interactive prompt Ctrl+Z stops the sleep; the rest of it
	// carries on as a stopped job.
	static int sleepInForeground(Executor& exec, unsigned long milliseconds,
	                             const std::string& text) {
		const ULONGLONG start = ::GetTickCount64();
		const ForegroundEnd end = waitForeground({}, consoleInput(), milliseconds);
		if (end == ForegroundEnd::Interrupted) return kStatusInterruptedSleep;
		if (end != ForegroundEnd::Stopped) return 0;

		const ULONGLONG slept = ::GetTickCount64() - start;
		const ULONGLONG rest = slept < milliseconds ? milliseconds - slept : 0;
		return exec.stopRemainingSleep(static_cast<unsigned long>(rest), text);
	}

	static const unsigned long kSignalCheckMs = 50;

	using SleepClock = std::chrono::steady_clock;

	// Rounded up, so that the last slice cannot end before the deadline.
	static unsigned long long millisecondsLeft(SleepClock::time_point end) {
		const auto left = std::chrono::ceil<std::chrono::milliseconds>(end - SleepClock::now());
		return left.count() > 0 ? static_cast<unsigned long long>(left.count()) : 0;
	}

	// A posted signal with a trap has it run at once and the sleep goes on,
	// as an external sleep would finish while the trap waited; one that ends
	// the shell, or Ctrl+C, ends the sleep early. The deadline is on
	// steady_clock: GetTickCount64 moves in steps of about 16 ms, which let
	// `sleep 0.2` end after 185 ms.
	static int sleepUnlessSignalled(Executor& exec, unsigned long milliseconds) {
		const SleepClock::time_point end = SleepClock::now()
			+ std::chrono::milliseconds(milliseconds);
		for (;;) {
			const unsigned long long left = millisecondsLeft(end);
			if (left == 0) return 0;

			const unsigned long long bounded = std::min<unsigned long long>(left, kSignalCheckMs);
			const unsigned long slice = static_cast<unsigned long>(bounded);
			if (!sleepUnlessCtrlC(slice)) return kStatusInterruptedSleep;

			const int signum = exec.interruptingSignal();
			if (signum == 0) continue;
			if (!exec.hasTrap(signalName(signum))) return kSignalStatusBase + signum;

			exec.handlePendingSignals();
			if (exec.flowPending()) return kSignalStatusBase + signum;
		}
	}

	static int builtin_sleep(Executor& exec, const std::vector<std::string>& args) {
		if (args.empty()) {
			perr("sleep", "missing operand");
			return 1;
		}

		double seconds = 0.0;
		if (!parseDurationSeconds(args[0], seconds)) {
			perr("sleep", args[0] + ": invalid time interval");
			return 1;
		}

		const unsigned long milliseconds = static_cast<unsigned long>(seconds * 1000.0);
		if (exec.jobControlActive()) {
			return sleepInForeground(exec, milliseconds, "sleep " + args[0]);
		}

		return sleepUnlessSignalled(exec, milliseconds);
	}

	static std::string stripTrailingSlashes(std::string path) {
		while (path.size() > 1 && (path.back() == '/' || path.back() == '\\')) path.pop_back();
		return path;
	}

	static void stripSuffix(std::string& name, const std::string& suffix) {
		if (name.size() <= suffix.size()) return;
		if (name.compare(name.size() - suffix.size(), suffix.size(), suffix) != 0) return;
		name.resize(name.size() - suffix.size());
	}

	static int builtin_basename(Executor&, const std::vector<std::string>& args) {
		if (args.empty()) {
			perr("basename", "missing operand");
			return 1;
		}

		const std::string path = stripTrailingSlashes(args[0]);
		const std::size_t slash = path.find_last_of("/\\");
		std::string name = (slash == std::string::npos) ? path : path.substr(slash + 1);
		if (args.size() > 1) stripSuffix(name, args[1]);

		std::printf("%s\n", name.c_str());
		return 0;
	}

	static int builtin_dirname(Executor&, const std::vector<std::string>& args) {
		if (args.empty()) {
			perr("dirname", "missing operand");
			return 1;
		}

		const std::string path = stripTrailingSlashes(args[0]);
		const std::size_t slash = path.find_last_of("/\\");
		if (slash == std::string::npos) {
			std::printf(".\n");
			return 0;
		}

		if (slash == 0) {
			std::printf("/\n");
			return 0;
		}

		std::printf("%s\n", path.substr(0, slash).c_str());
		return 0;
	}

	static void appendLinesFromStream(std::FILE* stream, std::vector<std::string>& out) {
		std::string current;
		int c = EOF;
		_lock_file(stream);
		while ((c = _fgetc_nolock(stream)) != EOF) {
			if (c != '\n') {
				current.push_back(static_cast<char>(c));
				continue;
			}

			out.push_back(std::move(current));
			current.clear();
		}

		_unlock_file(stream);
		if (!current.empty()) out.push_back(std::move(current));
	}

	bool readAllLines(Executor& exec, const std::string& path,
	                  std::vector<std::string>& out) {
		std::FILE* stream = openInputOrStdin(exec, path);
		if (stream == nullptr) return false;

		appendLinesFromStream(stream, out);
		closeUnlessStdin(stream);
		return true;
	}

	// MSVC's strftime doesn't understand the glibc `%s` (epoch seconds)
	// extension: on Windows it hands the format to the CRT's invalid-
	// parameter handler, which aborts the whole process. Substitute it
	// ourselves before the real strftime call ever sees it.
	static std::string substituteDateEpochSpecifier(const std::string& fmt, std::time_t epoch) {
		std::string out;
		for (std::size_t i = 0; i < fmt.size(); ++i) {
			if (fmt[i] == '%' && i + 1 < fmt.size() && fmt[i + 1] == 's') {
				out += std::to_string(static_cast<long long>(epoch));
				++i;
				continue;
			}

			out += fmt[i];
		}

		return out;
	}

	// std::time reads the coarse system tick, which can still report the
	// previous second after $EPOCHSECONDS (system_clock) has moved on.
	static std::time_t preciseCurrentTime() {
		return std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
	}

	static int builtin_date(Executor&, const std::vector<std::string>& args) {
		std::string fmt = "%a %b %e %H:%M:%S %Y";
		bool utc = false;
		for (const auto& arg : args) {
			if (arg == "-u" || arg == "--utc") utc = true;
			else if (!arg.empty() && arg[0] == '+') fmt = arg.substr(1);
		}

		const std::time_t now = preciseCurrentTime();
		fmt = substituteDateEpochSpecifier(fmt, now);
		std::printf("%s\n", formatTime(brokenDownTime(now, utc), fmt.c_str()).c_str());
		return 0;
	}

	struct SeqRange {
		double first = 1.0;
		double inc = 1.0;
		double last = 1.0;
	};

	static bool parseSeqNumbers(const std::vector<std::string>& nums, SeqRange& range) {
		if (nums.size() == 1) return parseDouble(nums[0], range.last);
		if (nums.size() == 2) {
			return parseDouble(nums[0], range.first) && parseDouble(nums[1], range.last);
		}

		return parseDouble(nums[0], range.first) && parseDouble(nums[1], range.inc)
			&& parseDouble(nums[2], range.last);
	}

	static bool seqContinues(double value, const SeqRange& range) {
		if (range.inc > 0) return value <= range.last + kSeqEpsilon;
		return value >= range.last - kSeqEpsilon;
	}

	static bool seqIsIntegral(const SeqRange& range) {
		return std::floor(range.first) == range.first && std::floor(range.inc) == range.inc
			&& std::floor(range.last) == range.last;
	}

	static void printSeq(const SeqRange& range, const std::string& sep) {
		const bool integral = seqIsIntegral(range);
		bool first_out = true;
		for (double value = range.first; seqContinues(value, range); value += range.inc) {
			if (stdoutFailed()) return;
			if (!first_out) std::fputs(sep.c_str(), stdout);
			if (integral) std::fprintf(stdout, "%lld", static_cast<long long>(value));
			else          std::fprintf(stdout, "%g", value);
			first_out = false;
		}
	}

	static int builtin_seq(Executor&, const std::vector<std::string>& args) {
		std::string sep = "\n";
		std::vector<std::string> nums;
		for (std::size_t i = 0; i < args.size(); ++i) {
			const std::string& arg = args[i];
			if (arg == "--") {
				takeRemainingOperands(args, i + 1, nums);
				break;
			}

			if (arg == "-s" && i + 1 < args.size()) sep = args[++i];
			else if (arg.size() > 2 && arg.compare(0, 2, "-s") == 0) sep = arg.substr(2);
			else nums.push_back(arg);
		}

		if (nums.empty() || nums.size() > 3) {
			perr("seq", "usage: seq [LAST | FIRST LAST | FIRST INC LAST]");
			return 1;
		}

		SeqRange range;
		if (!parseSeqNumbers(nums, range)) {
			perr("seq", "invalid number");
			return 1;
		}

		if (range.inc == 0) {
			perr("seq", "increment must be non-zero");
			return 1;
		}

		printSeq(range, sep);
		std::fputc('\n', stdout);
		std::fflush(stdout);
		return stdoutFailed() ? stdoutFailureStatus() : 0;
	}

	struct UnameOptions {
		bool all = false;
		bool kernel = false;
		bool node = false;
		bool release = false;
		bool version = false;
		bool machine = false;
		bool processor = false;
		bool platform = false;
		bool opsys = false;
	};

	struct UnameInfo {
		std::string kernel;
		std::string node;
		std::string arch;
		std::string release;
		std::string version;
	};

	static const char kUnameUnknown[] = "unknown";
	static const char kUnameOperatingSystem[] = "Msys";

	static void applyUnameFlag(char flag, UnameOptions& opts) {
		switch (flag) {
			case 'a':
				opts.all = true;
				break;
			case 's':
				opts.kernel = true;
				break;
			case 'n':
				opts.node = true;
				break;
			case 'r':
				opts.release = true;
				break;
			case 'v':
				opts.version = true;
				break;
			case 'm':
				opts.machine = true;
				break;
			case 'p':
				opts.processor = true;
				break;
			case 'i':
				opts.platform = true;
				break;
			case 'o':
				opts.opsys = true;
				break;
		}
	}

	static bool applyUnameLongOption(const std::string& arg, UnameOptions& opts) {
		if      (arg == "--all")               applyUnameFlag('a', opts);
		else if (arg == "--kernel-name")       applyUnameFlag('s', opts);
		else if (arg == "--nodename")          applyUnameFlag('n', opts);
		else if (arg == "--kernel-release")    applyUnameFlag('r', opts);
		else if (arg == "--kernel-version")    applyUnameFlag('v', opts);
		else if (arg == "--machine")           applyUnameFlag('m', opts);
		else if (arg == "--processor")         applyUnameFlag('p', opts);
		else if (arg == "--hardware-platform") applyUnameFlag('i', opts);
		else if (arg == "--operating-system")  applyUnameFlag('o', opts);
		else return false;
		return true;
	}

	static bool anyUnameField(const UnameOptions& opts) {
		return opts.all || opts.kernel || opts.node || opts.release || opts.version
			|| opts.machine || opts.processor || opts.platform || opts.opsys;
	}

	// -a leaves out -p and -i, whose answer is unknown, as GNU uname does.
	static void selectAllUnameFields(UnameOptions& opts) {
		opts.kernel = true;
		opts.node = true;
		opts.release = true;
		opts.version = true;
		opts.machine = true;
		opts.opsys = true;
	}

	static UnameOptions parseUnameArgs(const std::vector<std::string>& args) {
		UnameOptions opts;
		for (const auto& arg : args) {
			if (applyUnameLongOption(arg, opts)) continue;
			if (!isShortFlagCluster(arg)) continue;
			for (std::size_t k = 1; k < arg.size(); ++k) applyUnameFlag(arg[k], opts);
		}

		if (!anyUnameField(opts)) opts.kernel = true;
		if (opts.all) selectAllUnameFields(opts);
		return opts;
	}

	static std::string unameMachine() {
#if defined(_M_ARM64) || defined(__aarch64__)
		return "aarch64";
#else
		return "x86_64";
#endif
	}

	static UnameInfo collectUnameInfo(Executor& exec) {
		UnameInfo info;
		info.node = exec.env().get("COMPUTERNAME");
		if (info.node.empty()) info.node = exec.env().get("HOSTNAME");

		info.arch = unameMachine();
#ifdef _WIN32
		info.kernel = unameSystemName(exec.env().get("MSYSTEM"), exec.env().get("WBSH_UNAME_S"));

		const WindowsVersion os = windowsVersion();
		info.release = std::to_string(os.major) + "." + std::to_string(os.minor);
		info.version = std::to_string(os.build);
#else
		info.kernel = "wbsh";
		info.release = "0";
		info.version = "0";
#endif
		return info;
	}

	static void appendWord(std::string& out, const std::string& word) {
		if (!out.empty()) out += " ";
		out += word;
	}

	static std::string unameLine(const UnameOptions& opts, const UnameInfo& info) {
		std::string out;
		if (opts.kernel)    appendWord(out, info.kernel);
		if (opts.node)      appendWord(out, info.node);
		if (opts.release)   appendWord(out, info.release);
		if (opts.version)   appendWord(out, info.version);
		if (opts.machine)   appendWord(out, info.arch);
		if (opts.processor) appendWord(out, kUnameUnknown);
		if (opts.platform)  appendWord(out, kUnameUnknown);
		if (opts.opsys)     appendWord(out, kUnameOperatingSystem);
		return out;
	}

	static int builtin_uname(Executor& exec, const std::vector<std::string>& args) {
		const UnameOptions opts = parseUnameArgs(args);
		const UnameInfo info = collectUnameInfo(exec);
		std::printf("%s\n", unameLine(opts, info).c_str());
		return 0;
	}

	static void printIdField(bool as_name, const std::string& user, int id) {
		if (as_name) std::printf("%s\n", user.c_str());
		else         std::printf("%d\n", id);
	}

	static int builtin_id(Executor& exec, const std::vector<std::string>& args) {
		bool name_only = false;
		bool user_only = false;
		bool group_only = false;
		for (const auto& arg : args) {
			if (!isShortFlagCluster(arg)) continue;

			name_only = name_only || hasShortFlag(arg, 'n');
			user_only = user_only || hasShortFlag(arg, 'u');
			group_only = group_only || hasShortFlag(arg, 'g');
		}

		const std::string user = currentUserName(exec);
		if (user_only) {
			printIdField(name_only, user, kDefaultUserId);
			return 0;
		}

		if (group_only) {
			printIdField(name_only, user, kDefaultGroupId);
			return 0;
		}

		std::printf("uid=%d(%s) gid=%d(%s) groups=%d(%s)\n",
			kDefaultUserId, user.c_str(), kDefaultGroupId, user.c_str(),
			kDefaultGroupId, user.c_str());
		return 0;
	}

	static bool readLinkTarget(Executor& exec, const std::string& path, bool canonical,
	                           std::string& target);

	static bool printProcRealPath(Executor& exec, const std::string& path) {
		std::string resolved;
		if (!readLinkTarget(exec, path, true, resolved)) {
			perr("realpath", path + ": No such file or directory");
			return false;
		}

		std::printf("%s\n", resolved.c_str());
		return true;
	}

	static int builtin_realpath(Executor& exec, const std::vector<std::string>& args) {
		if (args.empty()) {
			perr("realpath", "missing operand");
			return 1;
		}

		int status = 0;
		for (const auto& path : args) {
			if (startsWithDash(path)) continue;

			if (isProcPath(path)) {
				if (!printProcRealPath(exec, path)) status = 1;
				continue;
			}

			std::error_code ec;
			const fs::path resolved = fs::weakly_canonical(toNative(exec, path), ec);
			if (ec) {
				perr("realpath", path, ec);
				status = 1;
				continue;
			}

			std::printf("%s\n", exec.pathConv().toPosix(pathToUtf8(resolved)).c_str());
		}

		return status;
	}

	static bool readProcLinkTarget(Executor& exec, const std::string& path, bool canonical,
	                               std::string& target) {
		const ProcNode node = lookupProcPath(exec.pathConv(), path, canonical);
		if (node.type == ProcType::Outside) {
			return readLinkTarget(exec, node.target, canonical, target);
		}
		if (node.type == ProcType::Missing) return false;
		if (!canonical && node.type != ProcType::Link) return false;

		target = canonical ? node.canonical : node.target;
		return true;
	}

	static bool readLinkTarget(Executor& exec, const std::string& path, bool canonical,
	                           std::string& target) {
		if (isProcPath(path)) return readProcLinkTarget(exec, path, canonical, target);

		std::error_code ec;
		const fs::path native = toNative(exec, path);
		const fs::path resolved = canonical
			? fs::weakly_canonical(native, ec)
			: fs::read_symlink(native, ec);
		if (ec) return false;

		target = exec.pathConv().toPosix(pathToUtf8(resolved));
		return true;
	}

	static int builtin_readlink(Executor& exec, const std::vector<std::string>& args) {
		bool canonical = false;
		std::vector<std::string> paths;
		for (const auto& arg : args) {
			if (arg == "-f" || arg == "-e" || arg == "-m" || arg == "--canonicalize") {
				canonical = true;
			} else if (!arg.empty() && arg[0] != '-') {
				paths.push_back(arg);
			}
		}

		if (paths.empty()) {
			perr("readlink", "missing operand");
			return 1;
		}

		int status = 0;
		for (const auto& path : paths) {
			std::string target;
			if (!readLinkTarget(exec, path, canonical, target)) {
				status = 1;
				continue;
			}

			std::printf("%s\n", target.c_str());
		}

		return status;
	}

	struct CmpOptions {
		bool quiet = false;
		std::vector<std::string> files;
	};

	static CmpOptions parseCmpArgs(const std::vector<std::string>& args) {
		CmpOptions opts;
		for (const auto& arg : args) {
			if (arg == "-s" || arg == "--silent" || arg == "--quiet") {
				opts.quiet = true;
				continue;
			}

			if (isOptionNotStdin(arg)) continue;
			opts.files.push_back(arg);
		}

		return opts;
	}

	static int compareStreams(std::FILE* first, std::FILE* second, const CmpOptions& opts) {
		long long byte = 0;
		long long line = 1;
		for (;;) {
			const int a = std::fgetc(first);
			const int b = std::fgetc(second);
			if (a == EOF && b == EOF) return 0;

			++byte;
			if (a == EOF || b == EOF) {
				const std::string& ended = a == EOF ? opts.files[0] : opts.files[1];
				if (!opts.quiet) std::fprintf(stderr, "cmp: EOF on %s\n", ended.c_str());
				return 1;
			}

			if (a != b) {
				if (!opts.quiet) {
					std::printf("%s %s differ: byte %lld, line %lld\n",
						opts.files[0].c_str(), opts.files[1].c_str(), byte, line);
				}

				return 1;
			}

			if (a == '\n') ++line;
		}
	}

	static int builtin_cmp(Executor& exec, const std::vector<std::string>& args) {
		const CmpOptions opts = parseCmpArgs(args);
		if (opts.files.size() < 2) {
			perr("cmp", "usage: cmp [-s] FILE1 FILE2");
			return 2;
		}

		std::FILE* first = openInputOrStdin(exec, opts.files[0]);
		if (first == nullptr) {
			if (!opts.quiet) perr("cmp", withErrno(opts.files[0]));
			return 2;
		}

		std::FILE* second = openInputOrStdin(exec, opts.files[1]);
		if (second == nullptr) {
			closeUnlessStdin(first);
			if (!opts.quiet) perr("cmp", withErrno(opts.files[1]));
			return 2;
		}

		const int status = compareStreams(first, second, opts);
		closeUnlessStdin(first);
		closeUnlessStdin(second);
		return status;
	}

	static void diffEmitRange(int a, int b) {
		if (a == b) std::printf("%d", a);
		else        std::printf("%d,%d", a, b);
	}

	namespace diff_internal {
		struct DiffOptions {
			bool brief = false;
			bool unified = false;
			bool recursive = false;
			bool new_file = false;
			int context = 3;
			std::vector<std::string> files;
		};

		struct UnifiedItem {
			char kind;
			int a_line;
			int b_line;
			std::string text;
		};

		struct NormalHunk {
			int a1;
			int a2;
			int b1;
			int b2;
			char kind;
		};

		using Lines = std::vector<std::string>;
		using LcsTable = std::vector<std::vector<int>>;
	}  // namespace diff_internal

	static bool applyDiffCluster(const std::string& arg, diff_internal::DiffOptions& opts) {
		if (arg == "--recursive") {
			opts.recursive = true;
			return true;
		}

		if (arg == "--new-file") {
			opts.new_file = true;
			return true;
		}

		if (arg.size() < 2 || arg[0] != '-' || arg[1] == '-' || arg[1] == 'U') return false;
		for (std::size_t k = 1; k < arg.size(); ++k) {
			if (std::strchr("rNuq", arg[k]) == nullptr) return false;
		}

		for (std::size_t k = 1; k < arg.size(); ++k) {
			if (arg[k] == 'r') opts.recursive = true;
			if (arg[k] == 'N') opts.new_file = true;
			if (arg[k] == 'u') opts.unified = true;
			if (arg[k] == 'q') opts.brief = true;
		}

		return true;
	}

	static diff_internal::DiffOptions parseDiffArgs(const std::vector<std::string>& args) {
		diff_internal::DiffOptions opts;
		for (std::size_t i = 0; i < args.size(); ++i) {
			const std::string& arg = args[i];
			if (arg == "-q" || arg == "--brief") {
				opts.brief = true;
				continue;
			}

			if (arg == "-u" || arg == "--unified") {
				opts.unified = true;
				continue;
			}

			if (applyDiffCluster(arg, opts)) continue;

			if (arg.size() > 2 && arg.compare(0, 2, "-U") == 0) {
				opts.unified = true;
				parseInt(arg.substr(2), opts.context);
				continue;
			}

			if (arg == "-U" && i + 1 < args.size()) {
				opts.unified = true;
				parseInt(args[++i], opts.context);
				continue;
			}

			if (startsWithDash(arg)) continue;
			opts.files.push_back(arg);
		}

		return opts;
	}

	static diff_internal::LcsTable
	buildLcsTable(const diff_internal::Lines& left, const diff_internal::Lines& right) {
		const std::size_t m = left.size();
		const std::size_t n = right.size();
		diff_internal::LcsTable table(m + 1, std::vector<int>(n + 1, 0));
		for (std::size_t i = 1; i <= m; ++i) {
			for (std::size_t j = 1; j <= n; ++j) {
				if (left[i - 1] == right[j - 1]) {
					table[i][j] = table[i - 1][j - 1] + 1;
				} else {
					table[i][j] = (std::max)(table[i - 1][j], table[i][j - 1]);
				}
			}
		}

		return table;
	}

	static std::vector<diff_internal::UnifiedItem>
	walkLcsToUnifiedItems(const diff_internal::Lines& left, const diff_internal::Lines& right,
	                      const diff_internal::LcsTable& table) {
		std::vector<diff_internal::UnifiedItem> items;
		int ai = static_cast<int>(left.size());
		int bj = static_cast<int>(right.size());
		while (ai > 0 || bj > 0) {
			if (ai > 0 && bj > 0 && left[ai - 1] == right[bj - 1]) {
				items.push_back({ ' ', ai, bj, left[ai - 1] });
				--ai;
				--bj;
			} else if (bj > 0 && (ai == 0 || table[ai][bj - 1] >= table[ai - 1][bj])) {
				items.push_back({ '+', 0, bj, right[bj - 1] });
				--bj;
			} else {
				items.push_back({ '-', ai, 0, left[ai - 1] });
				--ai;
			}
		}

		std::reverse(items.begin(), items.end());
		return items;
	}

	// Two changes closer than twice the context belong to one hunk.
	static int findHunkLastChange(const std::vector<diff_internal::UnifiedItem>& items,
	                              int i, int context) {
		const int count = static_cast<int>(items.size());
		int last_change = i;
		int j = i + 1;
		while (j < count) {
			if (items[j].kind != ' ') {
				last_change = j;
				++j;
				continue;
			}

			int run = 0;
			int k = j;
			while (k < count && items[k].kind == ' ' && run < 2 * context) {
				++run;
				++k;
			}

			if (k >= count || items[k].kind == ' ') break;
			j = k;
		}

		return last_change;
	}

	static void emitUnifiedHunk(const std::vector<diff_internal::UnifiedItem>& items,
	                            int hunk_start, int hunk_end) {
		int a_start = 0;
		int a_count = 0;
		int b_start = 0;
		int b_count = 0;
		for (int k = hunk_start; k <= hunk_end; ++k) {
			if (items[k].kind != '+') {
				if (a_count == 0) a_start = items[k].a_line;
				++a_count;
			}

			if (items[k].kind != '-') {
				if (b_count == 0) b_start = items[k].b_line;
				++b_count;
			}
		}

		std::printf("@@ -%d,%d +%d,%d @@\n",
			a_count == 0 ? 0 : a_start, a_count,
			b_count == 0 ? 0 : b_start, b_count);
		for (int k = hunk_start; k <= hunk_end; ++k) {
			std::putchar(items[k].kind);
			std::printf("%s\n", items[k].text.c_str());
		}
	}

	static int emitUnifiedDiff(const diff_internal::Lines& left, const diff_internal::Lines& right,
	                           const diff_internal::LcsTable& table,
	                           const diff_internal::DiffOptions& opts) {
		const auto items = walkLcsToUnifiedItems(left, right, table);
		std::printf("--- %s\n+++ %s\n", opts.files[0].c_str(), opts.files[1].c_str());

		const int count = static_cast<int>(items.size());
		int i = 0;
		while (i < count) {
			while (i < count && items[i].kind == ' ') ++i;
			if (i >= count) break;

			const int last_change = findHunkLastChange(items, i, opts.context);
			const int hunk_start = (std::max)(0, i - opts.context);
			const int hunk_end = (std::min)(count - 1, last_change + opts.context);
			emitUnifiedHunk(items, hunk_start, hunk_end);
			i = hunk_end + 1;
		}

		return 1;
	}

	static std::vector<diff_internal::NormalHunk>
	buildNormalHunks(const diff_internal::Lines& left, const diff_internal::Lines& right,
	                 const diff_internal::LcsTable& table) {
		std::vector<diff_internal::NormalHunk> hunks;
		std::size_t i = left.size();
		std::size_t j = right.size();
		while (i > 0 || j > 0) {
			if (i > 0 && j > 0 && left[i - 1] == right[j - 1]) {
				--i;
				--j;
				continue;
			}

			const std::size_t end_i = i;
			const std::size_t end_j = j;
			while (i > 0 && j > 0 && left[i - 1] != right[j - 1]) {
				if (table[i - 1][j] >= table[i][j - 1]) --i;
				else                                    --j;
			}

			while (i > 0 && (j == 0 || table[i - 1][j] >= table[i][j])) --i;
			while (j > 0 && (i == 0 || table[i][j - 1] >  table[i][j])) --j;

			int a1 = static_cast<int>(i + 1);
			const int a2 = static_cast<int>(end_i);
			int b1 = static_cast<int>(j + 1);
			const int b2 = static_cast<int>(end_j);
			char kind = 'c';
			if (a1 > a2 && b1 <= b2) {
				kind = 'a';
				--a1;
			} else if (b1 > b2 && a1 <= a2) {
				kind = 'd';
				--b1;
			}

			hunks.push_back({ a1, a2, b1, b2, kind });
		}

		std::reverse(hunks.begin(), hunks.end());
		return hunks;
	}

	static void printHunkLines(const diff_internal::Lines& lines, int from, int to,
	                           const char* prefix) {
		for (int k = from; k <= to; ++k) {
			if (k - 1 >= static_cast<int>(lines.size())) continue;
			std::printf("%s%s\n", prefix, lines[k - 1].c_str());
		}
	}

	static int emitNormalDiff(const diff_internal::Lines& left, const diff_internal::Lines& right,
	                          const diff_internal::LcsTable& table) {
		for (const auto& hunk : buildNormalHunks(left, right, table)) {
			diffEmitRange(hunk.a1, hunk.a2);
			std::putchar(hunk.kind);
			diffEmitRange(hunk.b1, hunk.b2);
			std::putchar('\n');

			if (hunk.kind == 'd' || hunk.kind == 'c') printHunkLines(left, hunk.a1, hunk.a2, "< ");
			if (hunk.kind == 'c') std::puts("---");
			if (hunk.kind == 'a' || hunk.kind == 'c') printHunkLines(right, hunk.b1, hunk.b2, "> ");
		}

		return 1;
	}

	static bool loadDiffSide(Executor& exec, const std::string& path, bool missing_is_empty,
	                         diff_internal::Lines& lines) {
		if (readAllLines(exec, path, lines)) return true;
		if (missing_is_empty) return true;

		perr("diff", withErrno(path));
		return false;
	}

	// The "diff -r a/x b/x" line that introduces each pair echoes the flags
	// that change the output, as GNU diff does.
	static std::string diffFlagText(const diff_internal::DiffOptions& opts) {
		std::string flags;
		if (opts.recursive) flags += 'r';
		if (opts.new_file) flags += 'N';
		if (opts.unified) flags += 'u';
		return flags.empty() ? std::string() : " -" + flags;
	}

	static int diffFiles(Executor& exec, const diff_internal::DiffOptions& base,
	                     const std::string& first, const std::string& second, bool announce) {
		diff_internal::DiffOptions opts = base;
		opts.files = { first, second };

		diff_internal::Lines left;
		diff_internal::Lines right;
		if (!loadDiffSide(exec, first, opts.new_file, left)) return 2;
		if (!loadDiffSide(exec, second, opts.new_file, right)) return 2;
		if (left == right) return 0;

		if (opts.brief) {
			std::printf("Files %s and %s differ\n", first.c_str(), second.c_str());
			return 1;
		}

		if (announce) std::printf("diff%s %s %s\n", diffFlagText(opts).c_str(), first.c_str(),
			second.c_str());

		const diff_internal::LcsTable table = buildLcsTable(left, right);
		if (opts.unified) return emitUnifiedDiff(left, right, table, opts);
		return emitNormalDiff(left, right, table);
	}

	static std::set<std::string> directoryNames(Executor& exec, const std::string& directory) {
		std::set<std::string> names;
		std::error_code ec;
		const fs::path native = toNative(exec, directory);
		for (fs::directory_iterator it(native, ec), end; !ec && it != end; it.increment(ec)) {
			names.insert(pathToUtf8(it->path().filename()));
		}

		return names;
	}

	static std::string joinDiffPath(const std::string& directory, const std::string& name) {
		if (!directory.empty() && directory.back() == '/') return directory + name;
		return directory + "/" + name;
	}

	static int diffDirectories(Executor& exec, const diff_internal::DiffOptions& opts,
	                           const std::string& first, const std::string& second);

	static int diffDirectoryEntry(Executor& exec, const diff_internal::DiffOptions& opts,
	                              const std::string& first, const std::string& second) {
		std::error_code ec;
		const bool first_exists = fs::exists(toNative(exec, first), ec);
		const bool second_exists = fs::exists(toNative(exec, second), ec);
		const bool first_dir = fs::is_directory(toNative(exec, first), ec);
		const bool second_dir = fs::is_directory(toNative(exec, second), ec);
		const bool one_sided = !first_exists || !second_exists;
		if (one_sided && !(opts.new_file && !first_dir && !second_dir)) {
			const std::string& present = first_exists ? first : second;
			const std::size_t slash = present.find_last_of('/');
			std::printf("Only in %s: %s\n", present.substr(0, slash).c_str(),
				present.substr(slash + 1).c_str());
			return 1;
		}

		if (first_dir && second_dir) {
			if (opts.recursive) return diffDirectories(exec, opts, first, second);
			std::printf("Common subdirectories: %s and %s\n", first.c_str(), second.c_str());
			return 0;
		}

		if (first_dir != second_dir) {
			std::printf("File %s is a %s while file %s is a %s\n", first.c_str(),
				first_dir ? "directory" : "regular file", second.c_str(),
				second_dir ? "directory" : "regular file");
			return 1;
		}

		return diffFiles(exec, opts, first, second, true);
	}

	static int diffDirectories(Executor& exec, const diff_internal::DiffOptions& opts,
	                           const std::string& first, const std::string& second) {
		std::set<std::string> names = directoryNames(exec, first);
		const std::set<std::string> others = directoryNames(exec, second);
		names.insert(others.begin(), others.end());

		int status = 0;
		for (const std::string& name : names) {
			const int entry_status = diffDirectoryEntry(exec, opts, joinDiffPath(first, name),
				joinDiffPath(second, name));
			status = (std::max)(status, entry_status);
		}

		std::fflush(stdout);
		return status;
	}

	static std::string baseNameOf(const std::string& path) {
		const std::size_t slash = path.find_last_of("/\\");
		return slash == std::string::npos ? path : path.substr(slash + 1);
	}

	static int builtin_diff(Executor& exec, const std::vector<std::string>& args) {
		const diff_internal::DiffOptions opts = parseDiffArgs(args);
		if (opts.files.size() < 2) {
			perr("diff", "usage: diff [-qrNu] FILE1 FILE2");
			return 2;
		}

		std::string first = opts.files[0];
		std::string second = opts.files[1];
		std::error_code ec;
		const bool first_dir = fs::is_directory(toNative(exec, first), ec);
		const bool second_dir = fs::is_directory(toNative(exec, second), ec);
		if (first_dir && second_dir) return diffDirectories(exec, opts, first, second);
		if (first_dir) first = joinDiffPath(first, baseNameOf(second));
		if (second_dir) second = joinDiffPath(second, baseNameOf(first));
		return diffFiles(exec, opts, first, second, false);
	}

	static std::uintmax_t treeSize(const fs::path& path, std::error_code& ec) {
		if (fs::is_regular_file(path, ec)) return fs::file_size(path, ec);
		if (!fs::is_directory(path, ec)) return 0;

		fs::recursive_directory_iterator it(path,
			fs::directory_options::skip_permission_denied, ec);
		if (ec) return 0;

		std::uintmax_t total = 0;
		for (auto cur = it; cur != fs::recursive_directory_iterator(); cur.increment(ec)) {
			if (ec) break;

			std::error_code file_ec;
			if (!cur->is_regular_file(file_ec)) continue;

			const std::uintmax_t size = cur->file_size(file_ec);
			if (!file_ec) total += size;
		}

		return total;
	}

	struct DuOptions {
		bool summary = false;
		bool human = false;
		bool all = false;
		std::vector<std::string> paths;
	};

	static std::string duFormatSize(std::uintmax_t bytes, bool human) {
		if (human) return humanSize(bytes);
		return std::to_string((bytes + 1023) / 1024);
	}

	static void printDuLine(std::uintmax_t bytes, const std::string& label, bool human) {
		std::printf("%s\t%s\n", duFormatSize(bytes, human).c_str(), label.c_str());
	}

	static int duEmitDirectory(const fs::path& native, const std::string& label,
	                           const DuOptions& opts) {
		std::error_code ec;
		fs::recursive_directory_iterator it(native,
			fs::directory_options::skip_permission_denied, ec);
		if (ec) {
			perr("du", ec.message());
			return 1;
		}

		std::uintmax_t grand = 0;
		for (auto cur = it; cur != fs::recursive_directory_iterator(); cur.increment(ec)) {
			if (ec) break;

			std::error_code file_ec;
			if (!cur->is_regular_file(file_ec)) continue;

			const std::uintmax_t size = cur->file_size(file_ec);
			if (!file_ec) grand += size;
			if (opts.all) printDuLine(size, pathToUtf8(cur->path()), opts.human);
		}

		printDuLine(grand, label, opts.human);
		return 0;
	}

	static DuOptions parseDuArgs(const std::vector<std::string>& args) {
		DuOptions opts;
		for (const auto& arg : args) {
			if (arg == "-s" || arg == "--summarize") opts.summary = true;
			else if (arg == "-h" || arg == "--human-readable") opts.human = true;
			else if (arg == "-a" || arg == "--all") opts.all = true;
			else if (startsWithDash(arg)) continue;
			else opts.paths.push_back(arg);
		}

		if (opts.paths.empty()) opts.paths.push_back(".");
		return opts;
	}

	static int duOnePath(Executor& exec, const std::string& path, const DuOptions& opts) {
		const fs::path native = withImplicitExe(toNative(exec, path));
		std::error_code ec;
		if (!fs::exists(native, ec)) {
			if (ec) perr("du", path, ec);
			else    perr("du", "cannot access '" + path + "': No such file or directory");
			return 1;
		}

		if (opts.summary) {
			printDuLine(treeSize(native, ec), path, opts.human);
			return 0;
		}

		if (fs::is_regular_file(native, ec)) {
			printDuLine(fs::file_size(native, ec), path, opts.human);
			return 0;
		}

		return duEmitDirectory(native, path, opts);
	}

	static int builtin_du(Executor& exec, const std::vector<std::string>& args) {
		const DuOptions opts = parseDuArgs(args);
		int status = 0;
		for (const auto& path : opts.paths) status |= duOnePath(exec, path, opts);
		return status;
	}

	static std::vector<std::string> logicalDriveRoots() {
		std::vector<std::string> drives;
#ifdef _WIN32
		const DWORD mask = ::GetLogicalDrives();
		for (int i = 0; i < 26; ++i) {
			if ((mask & (1u << i)) == 0) continue;
			const char root[4] = { static_cast<char>('A' + i), ':', '\\', 0 };
			drives.push_back(root);
		}
#endif
		return drives;
	}

	static std::string dfFormatSize(std::uintmax_t bytes, bool human) {
		if (human) return humanSize(bytes);
		return std::to_string(bytes / 1024);
	}

	static bool printDfRow(const std::string& drive, bool human) {
#ifdef _WIN32
		std::string root = drive;
		if (!root.empty() && root.back() != '\\' && root.back() != '/') root.push_back('\\');

		ULARGE_INTEGER avail{};
		ULARGE_INTEGER total{};
		ULARGE_INTEGER free_bytes{};
		const std::wstring wide_root = utf8ToWide(root);
		const BOOL got = ::GetDiskFreeSpaceExW(wide_root.c_str(), &avail, &total, &free_bytes);
		if (got == 0) return false;

		const std::uintmax_t total_bytes = total.QuadPart;
		const std::uintmax_t avail_bytes = avail.QuadPart;
		const std::uintmax_t used_bytes = total_bytes > avail_bytes ? total_bytes - avail_bytes : 0;
		const int percent = total_bytes == 0
			? 0
			: static_cast<int>((used_bytes * 100) / total_bytes);
		std::printf("%-20s %12s %12s %12s %4d%% %s\n",
			root.c_str(), dfFormatSize(total_bytes, human).c_str(),
			dfFormatSize(used_bytes, human).c_str(), dfFormatSize(avail_bytes, human).c_str(),
			percent, root.c_str());
#else
		(void)drive;
		(void)human;
#endif
		return true;
	}

	static int builtin_df(Executor& exec, const std::vector<std::string>& args) {
		bool human = false;
		std::vector<std::string> paths;
		for (const auto& arg : args) {
			if (arg == "-h" || arg == "--human-readable") human = true;
			else if (startsWithDash(arg)) continue;
			else paths.push_back(arg);
		}

		std::vector<std::string> drives;
		if (paths.empty()) drives = logicalDriveRoots();
		for (const auto& path : paths) drives.push_back(pathToUtf8(toNative(exec, path)));

		std::printf("%-20s %12s %12s %12s %5s %s\n",
			"Filesystem", "1K-blocks", "Used", "Available", "Use%", "Mounted on");
		int status = 0;
		for (const auto& drive : drives) {
			if (!printDfRow(drive, human)) status = 1;
		}

		return status;
	}

	struct LnOptions {
		bool symbolic = false;
		bool force = false;
		std::vector<std::string> operands;
	};

	static LnOptions parseLnArgs(const std::vector<std::string>& args) {
		LnOptions opts;
		for (const auto& arg : args) {
			if (arg == "-s" || arg == "--symbolic") {
				opts.symbolic = true;
			} else if (arg == "-f" || arg == "--force") {
				opts.force = true;
			} else if (arg == "-sf" || arg == "-fs") {
				opts.symbolic = true;
				opts.force = true;
			} else if (!startsWithDash(arg)) {
				opts.operands.push_back(arg);
			}
		}

		return opts;
	}

#ifdef _WIN32
	static bool createWindowsLink(const std::string& native_target, const std::string& native_link,
	                              bool symbolic) {
		const std::wstring wide_target = utf8ToFileWide(native_target);
		const std::wstring wide_link = utf8ToFileWide(native_link);
		if (!symbolic) {
			return ::CreateHardLinkW(wide_link.c_str(), wide_target.c_str(), nullptr) != 0;
		}

		DWORD flags = SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE;
		std::error_code ec;
		const fs::path resolved = utf8ToPath(native_link).parent_path() / utf8ToPath(native_target);
		const fs::path checked = utf8ToPath(native_target).is_absolute() ? utf8ToPath(native_target)
			: resolved;
		if (fs::is_directory(checked, ec)) flags |= SYMBOLIC_LINK_FLAG_DIRECTORY;
		return ::CreateSymbolicLinkW(wide_link.c_str(), wide_target.c_str(), flags) != 0;
	}

	// A relative target is relative to the link's directory and Windows
	// resolves it only with backslashes.
	static std::string symlinkTargetText(Executor& exec, const std::string& target) {
		const bool relative = !target.empty() && target[0] != '/' && target[0] != '\\'
			&& !(target.size() > 1 && target[1] == ':');
		if (!relative) return exec.pathConv().toWin32(target);

		std::string native = target;
		std::replace(native.begin(), native.end(), '/', '\\');
		return native;
	}
#endif

	static int builtin_ln(Executor& exec, const std::vector<std::string>& args) {
		const LnOptions opts = parseLnArgs(args);
		if (opts.operands.size() < 2) {
			perr("ln", "usage: ln [-s] [-f] TARGET LINK");
			return 1;
		}

#ifdef _WIN32
		const std::string& target = opts.operands[0];
		const std::string& link = opts.operands[1];
		const std::string native_target = opts.symbolic ? symlinkTargetText(exec, target)
			: exec.pathConv().toWin32(target);
		const std::string native_link = exec.pathConv().toWin32(link);
		if (opts.force) ::DeleteFileW(utf8ToFileWide(native_link).c_str());
		if (createWindowsLink(native_target, native_link, opts.symbolic)) return 0;

		std::fprintf(stderr, "wbsh: ln: %s -> %s failed (err=%lu)\n",
			link.c_str(), target.c_str(), ::GetLastError());
		return 1;
#else
		(void)exec;
		perr("ln", "not supported");
		return 1;
#endif
	}

	static std::string currentCwdPosix(Executor& exec) {
		std::error_code ec;
		const fs::path cwd = fs::current_path(ec);
		if (ec) return exec.env().get("PWD");
		return exec.pathConv().toPosix(pathToUtf8(cwd));
	}

	// bash keeps $PWD on top of the stack, and DIRSTACK as the script last
	// left it: an assigned element changes the stack.
	static std::vector<std::string>& syncedDirStack(Executor& exec) {
		std::vector<std::string>& stack = exec.dirStack();
		const Environment::IndexedArray* published = exec.env().getIndexedArray("DIRSTACK");
		if (published != nullptr && !published->empty()) {
			stack.clear();
			for (const auto& entry : *published) stack.push_back(entry.second);
		}

		const std::string pwd = exec.env().has("PWD") ? exec.env().get("PWD") : currentCwdPosix(exec);
		if (stack.empty()) stack.push_back(pwd);
		else stack[0] = pwd;
		return stack;
	}

	// DIRSTACK holds the stack, the current directory first.
	static void publishDirStack(Executor& exec) {
		std::vector<std::string> entries = exec.dirStack();
		if (entries.empty()) entries.push_back(currentCwdPosix(exec));
		exec.env().setIndexedArrayFromList("DIRSTACK", std::move(entries));
	}

	// Without -l, bash shows a directory under $HOME with a leading `~`.
	static std::string politeDirectory(const Executor& exec, const std::string& dir, bool long_form) {
		const std::string home = exec.env().get("HOME");
		if (long_form || home.empty() || home == "/" || dir.compare(0, home.size(), home) != 0) {
			return dir;
		}

		const bool whole = dir.size() == home.size() || dir[home.size()] == '/';
		return whole ? "~" + dir.substr(home.size()) : dir;
	}

	struct DirsListing {
		bool long_form = false;
		bool per_line = false;
		bool numbered = false;
	};

	static void printDirEntry(const Executor& exec, const DirsListing& listing, std::size_t index) {
		const std::string dir = politeDirectory(exec, exec.dirStack()[index], listing.long_form);
		if (listing.numbered) std::printf("%2zu  %s\n", index, dir.c_str());
		else std::printf("%s\n", dir.c_str());
	}

	static void printDirStack(Executor& exec, const DirsListing& listing) {
		publishDirStack(exec);
		const std::vector<std::string>& stack = exec.dirStack();
		if (listing.numbered || listing.per_line) {
			for (std::size_t i = 0; i < stack.size(); ++i) printDirEntry(exec, listing, i);
			return;
		}

		std::string line;
		for (const std::string& dir : stack) {
			if (!line.empty()) line.push_back(' ');
			line += politeDirectory(exec, dir, listing.long_form);
		}

		std::printf("%s\n", line.c_str());
	}

	static bool isStackIndexWord(const std::string& word) {
		return word.size() > 1 && (word[0] == '+' || word[0] == '-');
	}

	static bool stackIndexNumber(const std::string& word, long long& n) {
		const std::string digits = word.substr(1);
		std::size_t used = 0;
		return !digits.empty() && parseLL(digits, n, 10, &used) && used == digits.size() && n >= 0;
	}

	// `+N` counts from the top of the stack, `-N` from the bottom.
	static bool resolveStackIndex(const std::vector<std::string>& stack, const std::string& word,
			std::size_t& index) {
		long long n = 0;
		if (!stackIndexNumber(word, n)) return false;

		const long long count = static_cast<long long>(stack.size());
		const long long found = word[0] == '+' ? n : count - 1 - n;
		if (found < 0 || found >= count) return false;

		index = static_cast<std::size_t>(found);
		return true;
	}

	static const char* const kDirsUsage = "dirs [-clpv] [+N] [-N]";
	static const char* const kPushdUsage = "pushd [-n] [+N | -N | dir]";
	static const char* const kPopdUsage = "popd [-n] [+N | -N]";

	static int reportStackUsage(const char* builtin, const std::string& word, const char* problem,
			const char* usage) {
		shellErrorf("%s: %s: %s\n", builtin, word.c_str(), problem);
		std::fprintf(stderr, "%s: usage: %s\n", builtin, usage);
		return 2;
	}

	static int reportOutOfRange(const char* builtin, const std::string& word) {
		shellErrorf("%s: %s: directory stack index out of range\n", builtin, word.c_str());
		return 1;
	}

	static std::string directoryErrorText(const fs::path& native, const std::error_code& ec) {
		std::error_code probe;
		if (!fs::exists(native, probe)) return "No such file or directory";
		if (!fs::is_directory(native, probe)) return "Not a directory";
		return ec.message();
	}

	// As `cd`: the logical path goes into PWD, the one left into OLDPWD.
	static bool enterStackDirectory(Executor& exec, const char* builtin, const std::string& dir) {
		const fs::path native = withoutExtendedPrefix(toNative(exec, dir));
		std::error_code ec;
		fs::current_path(native, ec);
		if (ec) {
			shellErrorf("%s: %s: %s\n", builtin, dir.c_str(), directoryErrorText(native, ec).c_str());
			return false;
		}

		const bool absolute = !dir.empty() && dir[0] == '/';
		exec.env().set("OLDPWD", exec.env().get("PWD"));
		exec.env().set("PWD", absolute ? dir : currentCwdPosix(exec));
		return true;
	}

	struct DirsRequest {
		DirsListing listing;
		bool clear = false;
		std::string index_word;
	};

	static int parseDirsRequest(const std::vector<std::string>& args, DirsRequest& request) {
		for (const std::string& arg : args) {
			long long n = 0;
			if (arg == "--") continue;
			if (arg == "-l") request.listing.long_form = true;
			else if (arg == "-p") request.listing.per_line = true;
			else if (arg == "-v") request.listing.numbered = true;
			else if (arg == "-c") request.clear = true;
			else if (stackIndexNumber(arg, n) && isStackIndexWord(arg)) request.index_word = arg;
			else return reportStackUsage("dirs", arg,
				isStackIndexWord(arg) ? "invalid number" : "invalid option", kDirsUsage);
		}

		return 0;
	}

	static int builtin_dirs(Executor& exec, const std::vector<std::string>& args) {
		std::vector<std::string>& stack = syncedDirStack(exec);
		DirsRequest request;
		const int usage = parseDirsRequest(args, request);
		if (usage != 0) return usage;

		if (request.clear) {
			stack.resize(1);
			publishDirStack(exec);
			return 0;
		}

		if (request.index_word.empty()) {
			printDirStack(exec, request.listing);
			return 0;
		}

		std::size_t index = 0;
		if (!resolveStackIndex(stack, request.index_word, index)) {
			return reportOutOfRange("dirs", request.index_word.substr(1));
		}

		publishDirStack(exec);
		printDirEntry(exec, request.listing, index);
		return 0;
	}

	struct StackRequest {
		bool no_cd = false;
		std::string operand;
	};

	// pushd and popd take -n, `--`, then one operand; a `+N` or `-N` one
	// must be a number. A lone `-` is a directory.
	static int parseStackRequest(const char* builtin, const char* usage,
			const std::vector<std::string>& args, StackRequest& request) {
		std::size_t i = 0;
		for (; i < args.size() && args[i] == "-n"; ++i) request.no_cd = true;
		if (i < args.size() && args[i] == "--") ++i;
		if (i >= args.size()) return 0;

		request.operand = args[i];
		long long n = 0;
		if (isStackIndexWord(request.operand) && !stackIndexNumber(request.operand, n)) {
			return reportStackUsage(builtin, request.operand, "invalid number", usage);
		}

		return 0;
	}

	// The entry at @p index comes to the top, the ones above it go below.
	static void rotateDirStack(std::vector<std::string>& stack, std::size_t index) {
		std::rotate(stack.begin(), stack.begin() + static_cast<std::ptrdiff_t>(index), stack.end());
	}

	static int pushdByIndex(Executor& exec, const StackRequest& request) {
		std::vector<std::string>& stack = exec.dirStack();
		std::size_t index = 0;
		if (!resolveStackIndex(stack, request.operand, index)) {
			return reportOutOfRange("pushd", request.operand);
		}

		if (request.no_cd) return 0;

		std::vector<std::string> rotated = stack;
		rotateDirStack(rotated, index);
		if (!enterStackDirectory(exec, "pushd", rotated[0])) return 1;

		stack = std::move(rotated);
		return 0;
	}

	static int pushdDirectory(Executor& exec, const StackRequest& request) {
		std::vector<std::string>& stack = exec.dirStack();
		if (request.no_cd) {
			stack.insert(stack.begin() + 1, request.operand);
			return 0;
		}

		if (!enterStackDirectory(exec, "pushd", request.operand)) return 1;

		stack.insert(stack.begin(), exec.env().get("PWD"));
		return 0;
	}

	static int pushdSwap(Executor& exec, const StackRequest& request) {
		std::vector<std::string>& stack = exec.dirStack();
		if (stack.size() < 2) {
			shellErrorf("pushd: no other directory\n");
			return 1;
		}

		if (!request.no_cd && !enterStackDirectory(exec, "pushd", stack[1])) return 1;

		std::swap(stack[0], stack[1]);
		return 0;
	}

	static int builtin_pushd(Executor& exec, const std::vector<std::string>& args) {
		syncedDirStack(exec);
		StackRequest request;
		const int usage = parseStackRequest("pushd", kPushdUsage, args, request);
		if (usage != 0) return usage;

		const bool by_index = isStackIndexWord(request.operand);
		int status = 0;
		if (request.operand.empty()) status = pushdSwap(exec, request);
		else if (by_index) status = pushdByIndex(exec, request);
		else status = pushdDirectory(exec, request);
		if (status != 0 || (by_index && request.no_cd)) return status;

		printDirStack(exec, DirsListing());
		return 0;
	}

	// Removing the top changes to the entry below it, unless -n, which
	// takes that entry out instead, as bash's list leaves $PWD out.
	static int popdTop(Executor& exec, const StackRequest& request) {
		std::vector<std::string>& stack = exec.dirStack();
		if (request.no_cd) {
			stack.erase(stack.begin() + 1);
			return 0;
		}

		if (!enterStackDirectory(exec, "popd", stack[1])) return 1;

		stack.erase(stack.begin());
		stack[0] = exec.env().get("PWD");
		return 0;
	}

	static int builtin_popd(Executor& exec, const std::vector<std::string>& args) {
		std::vector<std::string>& stack = syncedDirStack(exec);
		StackRequest request;
		const int usage = parseStackRequest("popd", kPopdUsage, args, request);
		if (usage != 0) return usage;
		if (!request.operand.empty() && !isStackIndexWord(request.operand)) {
			return reportStackUsage("popd", request.operand, "invalid argument", kPopdUsage);
		}

		std::size_t index = 0;
		const bool indexed = !request.operand.empty();
		if (indexed && !resolveStackIndex(stack, request.operand, index)) {
			return reportOutOfRange("popd", request.operand);
		}

		if (stack.size() < 2) {
			shellErrorf("popd: directory stack empty\n");
			return 1;
		}

		if (index == 0) {
			const int status = popdTop(exec, request);
			if (status != 0) return status;
		} else {
			stack.erase(stack.begin() + static_cast<std::ptrdiff_t>(index));
		}

		printDirStack(exec, DirsListing());
		return 0;
	}

	static int builtin_yes(Executor&, const std::vector<std::string>& args) {
		std::string line = args.empty() ? "y" : joinWords(args);
		line.push_back('\n');
		for (;;) {
			if (std::fwrite(line.data(), 1, line.size(), stdout) != line.size()) {
				return 1;   // pipe closed (downstream done) — exit cleanly
			}
		}
	}

	// --all / --ignore=N are accepted and ignored.
	static int builtin_nproc(Executor&, const std::vector<std::string>&) {
		unsigned count = std::thread::hardware_concurrency();
		if (count == 0) count = 1;
		std::printf("%u\n", count);
		return 0;
	}

	static void tputConsoleSize(int& columns, int& rows) {
		if (queryConsoleSize(columns, rows)) return;
		columns = kFallbackConsoleColumns;
		rows = kFallbackConsoleRows;
	}

	static const char* tputStaticEscape(const std::string& cap) {
		static const std::unordered_map<std::string, std::string> kEscapes = {
			{ "clear", "\x1b[2J\x1b[H" },
			{ "reset", "\033c"          },
			{ "bold",  "\x1b[1m"        },
			{ "dim",   "\x1b[2m"        },
			{ "smul",  "\x1b[4m"        },
			{ "rmul",  "\x1b[24m"       },
			{ "rev",   "\x1b[7m"        },
			{ "blink", "\x1b[5m"        },
			{ "sgr0",  "\x1b[0m"        },
			{ "op",    "\x1b[0m"        },
			{ "civis", "\x1b[?25l"      },
			{ "cnorm", "\x1b[?25h"      },
			{ "el",    "\x1b[K"         },
			{ "ed",    "\x1b[J"         },
			{ "home",  "\x1b[H"         },
		};
		const auto it = kEscapes.find(cap);
		return (it == kEscapes.end()) ? nullptr : it->second.c_str();
	}

	static int tputCursorPosition(const std::vector<std::string>& args) {
		int row = 0;
		int column = 0;
		if (!parseInt(args[1], row) || !parseInt(args[2], column)) return 1;
		std::printf("\x1b[%d;%dH", row + 1, column + 1);
		return 0;
	}

	static int tputColor(const std::string& value, int base, int reset) {
		int color = 0;
		if (!parseInt(value, color)) return 1;
		if (color >= 0 && color < 8) std::printf("\x1b[%dm", base + color);
		else                         std::printf("\x1b[%dm", reset);
		return 0;
	}

	static int tputParameterizedCap(const std::string& cap, const std::vector<std::string>& args) {
		const bool foreground = cap == "setaf" || cap == "setf";
		const bool background = cap == "setab" || cap == "setb";
		if (cap == "cup" && args.size() >= 3) return tputCursorPosition(args);
		if (foreground && args.size() >= 2) return tputColor(args[1], 30, 39);
		if (background && args.size() >= 2) return tputColor(args[1], 40, 49);
		return -1;
	}

	static int builtin_tput(Executor&, const std::vector<std::string>& args) {
		if (args.empty()) return 0;

		const std::string& cap = args[0];
		if (cap == "cols" || cap == "columns" || cap == "lines") {
			int columns = 0;
			int rows = 0;
			tputConsoleSize(columns, rows);
			std::printf("%d\n", cap == "lines" ? rows : columns);
			return 0;
		}

		const char* escape = tputStaticEscape(cap);
		if (escape != nullptr) {
			std::fputs(escape, stdout);
			return 0;
		}

		const int status = tputParameterizedCap(cap, args);
		if (status >= 0) return status;

		std::fprintf(stderr, "wbsh: tput: unknown capability: %s\n", cap.c_str());
		return 1;
	}

	namespace mktemp_internal {
		struct MktempOptions {
			bool make_dir = false;
			bool dry_run = false;
			bool quiet = false;
			std::string template_arg;
			std::string tmpdir_override;
		};
	}  // namespace mktemp_internal

	static int parseMktempArgs(const std::vector<std::string>& args,
	                           mktemp_internal::MktempOptions& opts) {
		for (std::size_t i = 0; i < args.size(); ++i) {
			const std::string& arg = args[i];
			if (arg == "-t") continue;   // legacy: use TMPDIR, which is already the default
			if      (arg == "-d" || arg == "--directory") opts.make_dir = true;
			else if (arg == "-u" || arg == "--dry-run")   opts.dry_run = true;
			else if (arg == "-q" || arg == "--quiet")     opts.quiet = true;
			else if (arg == "-p" || arg == "--tmpdir") {
				if (i + 1 < args.size()) opts.tmpdir_override = args[++i];
			} else if (arg.size() > 9 && arg.compare(0, 9, "--tmpdir=") == 0) {
				opts.tmpdir_override = arg.substr(9);
			} else if (isOptionNotStdin(arg)) {
				std::fprintf(stderr, "wbsh: mktemp: unknown option: %s\n", arg.c_str());
				return 1;
			} else if (opts.template_arg.empty()) {
				opts.template_arg = arg;
			}
		}

		if (opts.template_arg.empty()) opts.template_arg = "tmp.XXXXXXXXXX";
		return 0;
	}

	static std::string resolveMktempBaseDir(Executor& exec,
	                                        const std::string& tmpdir_override) {
		if (!tmpdir_override.empty()) return tmpdir_override;
		if (!exec.env().get("TMPDIR").empty()) return exec.env().get("TMPDIR");
		if (!exec.env().get("TEMP").empty())   return exec.env().get("TEMP");
		if (!exec.env().get("TMP").empty())    return exec.env().get("TMP");
		return "/tmp";
	}

	static fs::path resolveMktempFullPath(Executor& exec,
	                                      const std::string& template_arg,
	                                      const std::string& base_dir) {
		if (template_arg.find('/') != std::string::npos
		    || template_arg.find('\\') != std::string::npos) {
			return toNative(exec, template_arg);
		}

		return toNative(exec, base_dir) / utf8ToPath(template_arg);
	}

	static unsigned long long processIdForSeed() {
#ifdef _WIN32
		return ::GetCurrentProcessId();
#else
		return static_cast<unsigned long long>(::getpid());
#endif /* _WIN32 */
	}

	static std::string randomMktempSuffix(std::size_t xcount, int attempt) {
		static const char* const kAlphabet =
			"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
		constexpr std::size_t kAlphabetSize = 62;

		const auto ticks = std::chrono::steady_clock::now().time_since_epoch().count();
		unsigned long long mix = static_cast<unsigned long long>(ticks)
			^ (processIdForSeed() << 32)
			^ static_cast<unsigned long long>(attempt) * 0x9E3779B97F4A7C15ULL;

		std::string suffix(xcount, 'X');
		for (std::size_t k = 0; k < xcount; ++k) {
			suffix[k] = kAlphabet[mix % kAlphabetSize];
			mix = mix * 6364136223846793005ULL + 1442695040888963407ULL;
		}

		return suffix;
	}

	std::FILE* createSiblingTempFile(const fs::path& target, const std::string& prefix,
	                                 fs::path& temp) {
		const fs::path directory = target.parent_path();
		for (int attempt = 0; attempt < kMktempAttempts; ++attempt) {
			const std::string name = prefix + randomMktempSuffix(kSiblingTempPlaceholders, attempt);
			temp = directory / utf8ToPath(name);

			std::FILE* stream = openUtf8(pathToUtf8(temp), "wbx");
			if (stream != nullptr) return stream;
			if (errno != EEXIST) return nullptr;
		}

		return nullptr;
	}

	static bool tryClaimMktempCandidate(const std::string& candidate, bool make_dir) {
		std::error_code ec;
		if (make_dir) return fs::create_directory(utf8ToPath(candidate), ec) && !ec;

		std::FILE* stream = openUtf8(candidate, "wbx");
		if (stream == nullptr) return false;

		std::fclose(stream);
		return true;
	}

	static std::size_t countTrailingPlaceholders(const std::string& text) {
		std::size_t count = 0;
		while (count < text.size() && text[text.size() - 1 - count] == 'X') ++count;
		return count;
	}

	static bool claimMktempPath(Executor& exec, const std::string& prefix, std::size_t xcount,
	                            const mktemp_internal::MktempOptions& opts) {
		for (int attempt = 0; attempt < kMktempAttempts; ++attempt) {
			const std::string candidate = prefix + randomMktempSuffix(xcount, attempt);
			if (!opts.dry_run && !tryClaimMktempCandidate(candidate, opts.make_dir)) continue;

			std::printf("%s\n", exec.pathConv().toPosix(candidate).c_str());
			return true;
		}

		return false;
	}

	static int builtin_mktemp(Executor& exec, const std::vector<std::string>& args) {
		mktemp_internal::MktempOptions opts;
		const int parse_status = parseMktempArgs(args, opts);
		if (parse_status != 0) return parse_status;

		const std::string base = resolveMktempBaseDir(exec, opts.tmpdir_override);
		const std::string full = pathToUtf8(resolveMktempFullPath(exec, opts.template_arg, base));
		const std::size_t xcount = countTrailingPlaceholders(full);
		if (xcount < kMktempMinPlaceholders) {
			if (!opts.quiet) {
				std::fprintf(stderr, "wbsh: mktemp: too few X's in template '%s'\n",
					opts.template_arg.c_str());
			}

			return 1;
		}

		if (claimMktempPath(exec, full.substr(0, full.size() - xcount), xcount, opts)) return 0;

		if (!opts.quiet) {
			std::fprintf(stderr, "wbsh: mktemp: failed to create unique file from '%s'\n",
				opts.template_arg.c_str());
		}

		return 1;
	}

	static const int kSignalKill = 9;

	// kill is a bash builtin, so its errors carry the script and line.
	static void killError(const std::string& message) {
		shellError("kill: " + message);
	}
	static const int kSignalsPerListLine = 5;

	static void killPrintSignalList() {
		for (int number = 1; number <= signalCount(); ++number) {
			const bool line_end = number % kSignalsPerListLine == 0 || number == signalCount();
			std::printf("%2d) SIG%s%c", number, signalName(number), line_end ? '\n' : '\t');
		}
	}

	// `kill -l 143` names the signal a status of 128 + n stands for.
	static bool killPrintSignalSpec(const std::string& spec) {
		int number = 0;
		std::size_t used = 0;
		const bool numeric = parseInt(spec, number, 10, &used) && used == spec.size();
		if (numeric && number > kSignalStatusBase) number -= kSignalStatusBase;
		if (numeric && signalName(number) != nullptr) {
			std::printf("%s\n", signalName(number));
			return true;
		}

		if (!numeric && parseSignalSpec(spec, number) && number != 0) {
			std::printf("%d\n", number);
			return true;
		}

		killError(spec + ": invalid signal specification");
		return false;
	}

	static int killListSignals(const std::vector<std::string>& specs) {
		if (specs.empty()) {
			killPrintSignalList();
			return 0;
		}

		int status = 0;
		for (const std::string& spec : specs) {
			if (!killPrintSignalSpec(spec)) status = 1;
		}

		return status;
	}

	static bool killProbeOneProcess(int pid) {
		const ProcessProbe probe = probeProcess(static_cast<unsigned long>(pid));
		if (probe == ProcessProbe::Alive) return true;

		const char* reason = probe == ProcessProbe::Denied
			? "operation not permitted"
			: "no such process";
		killError(std::to_string(pid) + ": " + reason);
		return false;
	}

	// Stopping, continuing and probing work on any process; KILL cannot be
	// caught. Any other signal goes to a wbsh's mailbox when it has one.
	static bool postsToShell(int signum) {
		return signum != 0 && signum != kSignalKill && signum != kSignalStop
			&& signum != kSignalTerminalStop && signum != kSignalContinue;
	}

	static bool killOneProcess(int pid, int signum) {
#ifdef _WIN32
		if (signum == 0) return killProbeOneProcess(pid);
		if (signum == kSignalStop || signum == kSignalTerminalStop) {
			return suspendProcessById(static_cast<unsigned long>(pid));
		}

		if (signum == kSignalContinue) return resumeProcessById(static_cast<unsigned long>(pid));
		if (postsToShell(signum) && postShellSignal(static_cast<unsigned long>(pid), signum)) {
			return true;
		}

		const HANDLE process = ::OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid);
		if (process == nullptr) {
			killError(std::to_string(pid) + ": no such process");
			return false;
		}

		const bool terminated = ::TerminateProcess(process, static_cast<UINT>(128 + signum)) != 0;
		if (!terminated) killError(std::to_string(pid) + ": cannot terminate");
		::CloseHandle(process);
		return terminated;
#else
		(void)pid;
		(void)signum;
		return true;
#endif
	}

	static Executor::Job* jobWithPid(Executor& exec, int pid) {
		for (Executor::Job& job : exec.jobsTable()) {
			if (job.pid == pid && job.running) return &job;
		}

		return nullptr;
	}

	// A job of one wbsh process (a background subshell) gets the signal in
	// its mailbox and may trap it; any other job is signalled as a whole.
	static bool signalJob(Executor& exec, Executor::Job& job, int signum) {
#ifdef _WIN32
		const bool single = job.stages.empty();
		const unsigned long pid = static_cast<unsigned long>(job.pid);
		if (single && postsToShell(signum) && postShellSignal(pid, signum)) return true;
#endif
		return exec.signalJob(job, signum);
	}

	// `%N`, `%%`, `%name`, ... name a job of this shell; a job is signalled
	// as a whole, so stopping or ending it reaches all of its processes.
	static bool killTarget(Executor& exec, const std::string& arg, int signum) {
		int pid = 0;
		if (arg.empty() || arg[0] != '%') {
			if (!parseInt(arg, pid)) {
				killError("`" + arg + "': not a pid or valid job spec");
				return false;
			}

			Executor::Job* job = jobWithPid(exec, pid);
			return job != nullptr ? signalJob(exec, *job, signum) : killOneProcess(pid, signum);
		}

		Executor::Job* job = exec.findJob(arg);
		if (job == nullptr || !job->running) {
			killError(arg + ": no such job");
			return false;
		}

		return signalJob(exec, *job, signum);
	}

	static const char* const kKillUsage = "kill: usage: kill [-s sigspec | -n signum | -sigspec] "
		"pid | jobspec ... or kill -l [sigspec]\n";

	struct KillRequest {
		int signum = kSignalTerm;
		bool list = false;
		int failure = 1;
		std::vector<std::string> operands;
	};

	static bool killSignalArgument(const std::string& option, const std::vector<std::string>& args,
	                               std::size_t& i, KillRequest& request) {
		if (i + 1 >= args.size()) {
			killError(option + ": option requires an argument");
			return false;
		}

		const std::string& spec = args[++i];
		if (parseSignalSpec(spec, request.signum)) return true;

		killError(spec + ": invalid signal specification");
		return false;
	}

	// Options end at the first operand or `--`; `-NAME` and `-NUM` name the
	// signal, and an unknown one stops everything before anything is sent.
	static bool parseKillArgs(const std::vector<std::string>& args, KillRequest& request) {
		std::size_t i = 0;
		for (; i < args.size(); ++i) {
			const std::string& arg = args[i];
			if (arg == "--") {
				++i;
				break;
			}

			if (arg.size() < 2 || arg[0] != '-') break;
			if (arg == "-l" || arg == "-L") {
				request.list = true;
				continue;
			}

			if (arg == "-s" || arg == "-n") {
				if (!killSignalArgument(arg, args, i, request)) return false;
				continue;
			}

			if (!parseSignalSpec(arg.substr(1), request.signum)) {
				killError(arg.substr(1) + ": invalid signal specification");
				return false;
			}
		}

		request.operands.assign(args.begin() + static_cast<std::ptrdiff_t>(i), args.end());
		return true;
	}

	static int builtin_kill(Executor& exec, const std::vector<std::string>& args) {
		KillRequest request;
		if (!parseKillArgs(args, request)) return request.failure;
		if (request.list) return killListSignals(request.operands);
		if (request.operands.empty()) {
			std::fputs(kKillUsage, stderr);
			return 2;
		}

		exec.reapJobs();
		int status = 0;
		for (const std::string& target : request.operands) {
			if (!killTarget(exec, target, request.signum)) status = 1;
		}

		return status;
	}

	static void registerFileBuiltins(Executor& exec) {
		exec.registerBuiltin("ls",       builtin_ls);
		exec.registerBuiltin("cat",      builtin_cat);
		exec.registerBuiltin("clear",    builtin_clear);
		exec.registerBuiltin("which",    builtin_which);
		exec.registerBuiltin("mkdir",    builtin_mkdir);
		exec.registerBuiltin("rmdir",    builtin_rmdir);
		exec.registerBuiltin("wc",       builtin_wc);
		exec.registerBuiltin("ln",       builtin_ln);
		exec.registerBuiltin("cmp",      builtin_cmp);
		exec.registerBuiltin("diff",     builtin_diff);
		exec.registerBuiltin("du",       builtin_du);
		exec.registerBuiltin("df",       builtin_df);
		exec.registerBuiltin("realpath", builtin_realpath);
		exec.registerBuiltin("readlink", builtin_readlink);
		exec.registerBuiltin("basename", builtin_basename);
		exec.registerBuiltin("dirname",  builtin_dirname);
		exec.registerBuiltin("pushd",    builtin_pushd);
		exec.registerBuiltin("popd",     builtin_popd);
		exec.registerBuiltin("dirs",     builtin_dirs);
	}

	static void registerSystemBuiltins(Executor& exec) {
		exec.registerBuiltin("whoami",   builtin_whoami);
		exec.registerBuiltin("hostname", builtin_hostname);
		exec.registerBuiltin("env",      builtin_env);
		exec.registerBuiltin("sleep",    builtin_sleep);
		exec.registerBuiltin("date",     builtin_date);
		exec.registerBuiltin("seq",      builtin_seq);
		exec.registerBuiltin("uname",    builtin_uname);
		exec.registerBuiltin("id",       builtin_id);
		exec.registerBuiltin("yes",      builtin_yes);
		exec.registerBuiltin("nproc",    builtin_nproc);
		exec.registerBuiltin("tput",     builtin_tput);
		exec.registerBuiltin("mktemp",   builtin_mktemp);
		exec.registerBuiltin("kill",     builtin_kill);
	}

	void registerCoreutils(Executor& exec) {
		registerFileBuiltins(exec);
		registerHeadTailBuiltins(exec);
		registerExprBuiltin(exec);
		registerTextBuiltins(exec);
		registerFindBuiltin(exec);
		registerTrBuiltin(exec);
		registerSortBuiltin(exec);
		registerXargsBuiltin(exec);
		registerEncodingBuiltins(exec);
		registerDumpBuiltins(exec);
		registerArchiveBuiltins(exec);
		registerCompressBuiltins(exec);
		registerTarBuiltin(exec);
		registerPatchBuiltin(exec);
		registerPagerBuiltins(exec);
		registerWgetBuiltin(exec);
		registerMiscBuiltins(exec);
		registerCpioBuiltin(exec);
		registerArBuiltin(exec);
		registerSedBuiltin(exec);
		registerGrepBuiltins(exec);
		registerSystemBuiltins(exec);
		registerProcessBuiltins(exec);
		registerPsBuiltin(exec);
		registerSystemExtraBuiltins(exec);
		registerFileOpsBuiltins(exec);
		registerStatBuiltins(exec);
		registerRemoveBuiltin(exec);
		registerCopyBuiltins(exec);
		registerFilterBuiltins(exec);
		registerBcBuiltin(exec);
		registerHashBuiltins(exec);
		registerCurlBuiltin(exec);
		registerFzfBuiltin(exec);
		registerTmuxBuiltin(exec);
		registerUtilsBuiltin(exec);
		registerSessionBuiltins(exec);
		registerTopBuiltin(exec);
		registerOwnerBuiltins(exec);
		registerChmodBuiltin(exec);
		registerInstallBuiltin(exec);
		registerFileTypeBuiltin(exec);
		registerManBuiltin(exec);
		registerLocaleBuiltin(exec);
		registerEdBuiltin(exec);
		registerViBuiltin(exec);
		registerMakeBuiltin(exec);
		registerNcBuiltin(exec);
		registerFtpBuiltins(exec);
		registerWhoisBuiltin(exec);
		registerHttpdBuiltin(exec);
		registerCronBuiltins(exec);
		registerScriptBuiltins(exec);
		registerFifoBuiltins(exec);
		registerGitBashBuiltins(exec);
	}

}  // namespace wbsh
