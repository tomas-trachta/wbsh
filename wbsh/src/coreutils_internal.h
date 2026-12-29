#pragma once

/**
 * @file coreutils_internal.h
 * @brief Internal split-points between coreutils translation units.
 *
 * coreutils.cpp is the main bundled-coreutils entry; self-contained
 * subsystems (text processing, archives, encodings, the `bc`
 * calculator, `curl`, hashing) live in their own files and expose only
 * a per-category register function so that registerCoreutils() can
 * wire them in without seeing their internals.
 */

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <map>
#include <string>
#include <system_error>
#include <vector>

#include "interrupt.h"

namespace wbsh {

	class Executor;

	void perr(const std::string& cmd, const std::string& path,
	          const std::error_code& ec);
	void perr(const std::string& cmd, const std::string& msg);

	/// `CMD (wbsh) X.Y.Z` on stdout, the `--version` answer of a bundled
	/// tool. Returns 0.
	int showToolVersion(const char* cmd);

	/// strerror-style text ("No such file or directory") for errors that map
	/// to an errno value; Windows' own message for the rest.
	std::string posixErrorText(const std::error_code& ec);

	/// Translate an arg-style path (POSIX-or-Win32, UTF-8) to a native
	/// filesystem::path without mojibake on non-ASCII names.
	std::filesystem::path toNative(Executor& exec, const std::string& p);

	/// As in Git Bash, a missing NAME with a regular file NAME.exe beside it
	/// is that file, so `ls "$JAVA_HOME/bin/java"` finds java.exe. Any other
	/// @p native (a device path is not probed) is returned as it is.
	std::filesystem::path withImplicitExe(const std::filesystem::path& native);

	/// fopen on a UTF-8, POSIX-or-Win32 path (`_wfopen` on Windows).
	std::FILE* fopenNative(Executor& exec, const std::string& p, const char* mode);

	/// The command's stdin for "-"; nullptr with errno set when the file cannot be opened.
	std::FILE* openInputOrStdin(Executor& exec, const std::string& name);

	void closeUnlessStdin(std::FILE* stream);

	bool isDirectoryOperand(Executor& exec, const std::string& operand);

	bool hasReadOnlyAttribute(const std::filesystem::path& native);

	/// `$?` for @p process, a HANDLE that has ended.
	int processExitStatus(void* process);

	/// `uname -m`.
	const char* machineName();

	/// The directory named by the shell's TMPDIR, TEMP or TMP, in that order
	/// (POSIX or Win32 form), else the system's; empty when there is none.
	std::filesystem::path shellTempDirectory(Executor& exec);

	/// A new empty file in shellTempDirectory(), named after @p prefix; empty on failure.
	std::string createShellTempFile(Executor& exec, const wchar_t* prefix);

	/// Appends the bytes of the file at @p path, a native UTF-8 path; false if it cannot be opened.
	bool appendFileText(const std::string& path, std::string& text);

	/// Symbolic links and NTFS junctions are both "links" to the POSIX tools.
	/// GetLastError() in words.
	std::string lastErrorText();

	/// Prints a help text; the command's exit status.
	int showText(const char* text);

	/// The value of a one-letter option, joined (`-n5`) or as the next argument.
	bool takeOptionValue(const std::vector<std::string>& args, std::size_t& i, const char* flag,
	                     std::string& value);

	bool isLinkStatus(const std::filesystem::file_status& status);

	/// Volume serial plus file index: equal for every name of one file or directory.
	struct FileIdentity {
		std::uint64_t volume = 0;
		std::uint64_t index = 0;

		bool operator==(const FileIdentity& other) const {
			return volume == other.volume && index == other.index;
		}
	};

	/// Identity of the file @p native resolves to (links followed); false if it cannot be opened.
	bool queryFileIdentity(const std::filesystem::path& native, FileIdentity& identity);

	/// Create and open (binary, write) a new file `<prefix>XXXXXX` in the directory of
	/// @p target, so it can later replace @p target by rename; nullptr with errno set on failure.
	std::FILE* createSiblingTempFile(const std::filesystem::path& target, const std::string& prefix,
	                                 std::filesystem::path& temp);

	/// The words of @p argv single-quoted for the shell parser, joined by spaces.
	std::string quoteShellArgv(const std::vector<std::string>& argv);

	/// Remove a file, link or empty directory, clearing a read-only attribute if that is
	/// what stands in the way. Links are removed, never followed.
	bool removeFileOrEmptyDirectory(const std::filesystem::path& native, std::error_code& ec);

	struct ProcessInfo {
		unsigned long pid = 0;
		unsigned long parent_pid = 0;
		unsigned long threads = 0;
		long base_priority = 0;
		std::string name;
	};

	/// Every running process (Toolhelp snapshot order).
	std::vector<ProcessInfo> listProcesses();

	/// The command line @p pid was started with; empty when Windows refuses to tell.
	std::string processCommandLine(unsigned long pid);

	struct ProcessUsage {
		std::string user;
		std::uint64_t working_set = 0;
		std::uint64_t pagefile = 0;
		std::int64_t cpu_ticks = 0;
	};

	/// Owner, memory and CPU time (100 ns ticks) of every process by PID, read
	/// without opening any of them, so known for other users' processes too.
	std::map<unsigned long, ProcessUsage> collectProcessUsage();

	/// A signal operand as kill takes it: a number, or a name with or without SIG.
	bool parseSignalName(const std::string& text, int& signum);

	/// Ends @p pid with exit code 128 + @p signum; signal 0 only checks it is running.
	bool terminateProcessId(unsigned long pid, int signum);

	/// "2 days,  3:04": the time since boot as `uptime` and `top` show it.
	std::string uptimeText(unsigned long long uptime_ms);

	/// Size and free bytes of all page files together.
	void pageFileUsage(unsigned long long& total, unsigned long long& free);

	/// Niceness <-> priority class, the one mapping nice, renice, ps and top share
	/// (coreutils_session.cpp has the table).
	unsigned long priorityClassForNiceness(int niceness);
	int nicenessOfPriorityClass(unsigned long priority_class);
	/// From Toolhelp's thread base priority, which needs no handle to the process.
	int nicenessOfBasePriority(long base_priority);

	bool queryProcessNiceness(unsigned long pid, int& niceness, std::error_code& ec);
	bool setProcessNiceness(unsigned long pid, int niceness, std::error_code& ec);

	/// Append every line of `path` ("-" = stdin) to `lines`, stripping
	/// the trailing `\n` / `\r\n`. Returns false if the file can't be
	/// opened (errno is set).
	bool readAllLines(Executor& exec, const std::string& path,
	                  std::vector<std::string>& lines);

	/// The order of `sort -V`: runs of digits compare as numbers.
	int compareVersions(const std::string& a, const std::string& b);

	/// zlib / gzip / zip CRC-32; pass 0 to start, the previous result to continue.
	std::uint32_t crc32Update(std::uint32_t crc, const std::uint8_t* data, std::size_t length);

	/// $USER, then $USERNAME, then "user".
	std::string currentUserName(Executor& exec);

	/// An octal or symbolic (u+rw,go=r) mode as install, mkfifo and mknod
	/// take it; symbolic clauses start from 0.
	bool parseFileMode(const std::string& text, unsigned& mode);

	struct WindowsVersion {
		unsigned long major = 0;
		unsigned long minor = 0;
		unsigned long build = 0;
	};

	WindowsVersion windowsVersion();

	/// The MSYSTEM wbsh sets when the environment has none, as Git Bash does.
	constexpr char kDefaultMsystem[] = "MINGW64";

	/// `uname -s`: @p override_name (WBSH_UNAME_S) when not empty, else the
	/// MSYS-style kernel name for @p msystem, e.g. `MINGW64_NT-10.0-19045`.
	std::string unameSystemName(const std::string& msystem, const std::string& override_name);

	/// True only for a real console: _isatty also says yes for NUL.
	bool isConsoleStream(std::FILE* stream);

	/// Give stdout a full buffer when fd 1 points at NUL. The CRT counts NUL
	/// as a character device, like a console, and writes each printf call
	/// through at once, so line-by-line output to /dev/null was 2-4 times
	/// slower than to a file. Callers flush stdout before fd 1 changes.
	void bufferStdoutForNul();

	/// A regular file, where a read never waits for a writer.
	bool isDiskStream(std::FILE* stream);

	/// Like read(2): at least one byte, or whatever has arrived, instead of
	/// waiting for a full buffer; 0 at the end. A filter that flushes what it
	/// got before the next call passes a slow producer's lines on as they come.
	std::size_t readAvailable(std::FILE* stream, char* buffer, std::size_t size);

	/// A write to stdout failed, typically because the pipe's reader exited, or
	/// Ctrl+C was pressed. Producer loops stop then, as SIGPIPE or SIGINT would
	/// stop them on POSIX.
	bool stdoutFailed();

	/// fread and fgetc that report the end of the file once Ctrl+C was
	/// pressed, also when the key is what ended the input: a pipeline's
	/// neighbour gave up. A caller that goes on to replace or remove a file has to ask
	/// commandInterrupted() first.
	std::size_t readBlock(void* data, std::size_t size, std::FILE* stream);

	/// Appends all that is left of @p stream; false on a read error or Ctrl+C.
	bool appendStreamText(std::FILE* stream, std::string& text);

	inline int readByte(std::FILE* stream) {
		const int byte = commandInterrupted() ? EOF : std::fgetc(stream);
		return byte == EOF && commandInterrupted() ? EOF : byte;
	}

	/// Appends the input up to @p terminator, which is taken but not stored.
	/// False when the input ended, or Ctrl+C was pressed, before one came.
	bool appendRecord(std::FILE* stream, char terminator, std::string& record);

	/// The status a builtin stopped by stdoutFailed() returns: 141 (killed by
	/// SIGPIPE) when stdout is a pipe, 1 otherwise.
	int stdoutFailureStatus();

	/// Visible console window size; false when stdout is not a console.
	bool queryConsoleSize(int& columns, int& rows);

	/// A count with an optional GNU size suffix: b (512), kB / KB (1000), K / KiB
	/// (1024), and the same for M, G, T, P, E; dd's c (1) and w (2) as well.
	bool parseByteSize(const std::string& text, unsigned long long& bytes);

	/// `sleep`-style interval: a number with an optional s / m / h / d unit.
	bool parseDurationSeconds(const std::string& arg, double& seconds);

	enum class ProcessProbe { Alive, Missing, Denied };

	/// The `kill -0` check: whether @p pid names a process that is still running.
	ProcessProbe probeProcess(unsigned long pid);

	/// coreutils_dirs.cpp: mkdir, rmdir.
	void registerDirectoryBuiltins(Executor& exec);
	/// coreutils_du.cpp: du, df.
	void registerDiskUsageBuiltins(Executor& exec);
	/// coreutils_paths.cpp: realpath, readlink, basename, dirname.
	void registerPathBuiltins(Executor& exec);
	void registerLnBuiltin(Executor& exec);
	void registerCmpBuiltin(Executor& exec);
	void registerSeqBuiltin(Executor& exec);
	/// coreutils_identity.cpp: whoami, logname, id, groups, hostname, uname, nproc.
	void registerIdentityBuiltins(Executor& exec);
	void registerHeadTailBuiltins(Executor& exec);
	void registerExprBuiltin(Executor& exec);

	void registerTextBuiltins(Executor& exec);

	void registerTrBuiltin(Executor& exec);

	void registerSortBuiltin(Executor& exec);

	void registerXargsBuiltin(Executor& exec);

	void registerEncodingBuiltins(Executor& exec);

	void registerDumpBuiltins(Executor& exec);

	void registerArchiveBuiltins(Executor& exec);
	void registerUnzipBuiltin(Executor& exec);

	void registerCompressBuiltins(Executor& exec);

	void registerTarBuiltin(Executor& exec);

	void registerPatchBuiltin(Executor& exec);

	void registerPagerBuiltins(Executor& exec);

	void registerWgetBuiltin(Executor& exec);

	void registerMiscBuiltins(Executor& exec);

	void registerCpioBuiltin(Executor& exec);

	void registerArBuiltin(Executor& exec);

	void registerSedBuiltin(Executor& exec);

	void registerGrepBuiltins(Executor& exec);

	void registerFindBuiltin(Executor& exec);

	void registerBcBuiltin(Executor& exec);

	void registerCurlBuiltin(Executor& exec);

	void registerHashBuiltins(Executor& exec);

	void registerProcessBuiltins(Executor& exec);

	void registerPsBuiltin(Executor& exec);

	void registerSystemExtraBuiltins(Executor& exec);

	void registerFileOpsBuiltins(Executor& exec);
	/// coreutils_stat.cpp: touch, stat.
	void registerStatBuiltins(Executor& exec);
	void registerDateBuiltin(Executor& exec);
	void registerDiffBuiltin(Executor& exec);

	void registerRemoveBuiltin(Executor& exec);

	void registerCopyBuiltins(Executor& exec);

	void registerFilterBuiltins(Executor& exec);

	void registerFzfBuiltin(Executor& exec);

	void registerImportBuiltin(Executor& exec);
	void registerTmuxBuiltin(Executor& exec);
	void registerUtilsBuiltin(Executor& exec);

	void registerSessionBuiltins(Executor& exec);

	void registerTopBuiltin(Executor& exec);

	void registerOwnerBuiltins(Executor& exec);

	void registerChmodBuiltin(Executor& exec);

	void registerInstallBuiltin(Executor& exec);

	void registerFileTypeBuiltin(Executor& exec);

	void registerManBuiltin(Executor& exec);

	void registerLocaleBuiltin(Executor& exec);

	void registerEdBuiltin(Executor& exec);

	void registerViBuiltin(Executor& exec);

	void registerMakeBuiltin(Executor& exec);

	void registerNcBuiltin(Executor& exec);

	void registerFtpBuiltins(Executor& exec);

	void registerWhoisBuiltin(Executor& exec);

	void registerHttpdBuiltin(Executor& exec);

	void registerCronBuiltins(Executor& exec);
	void registerScriptBuiltins(Executor& exec);
	void registerFifoBuiltins(Executor& exec);
	void registerTreeBuiltin(Executor& exec);
	void registerJqBuiltin(Executor& exec);
	/// coreutils_gitbash.cpp: cygpath, start, winpty.
	void registerGitBashBuiltins(Executor& exec);

}  // namespace wbsh
