/**
 * @file setup.cpp
 * @brief Process-environment seeding and child-shell state inheritance.
 */

#include "setup.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <iterator>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

#include "coreutils_internal.h"
#include "numparse.h"
#include "parentpid.h"
#include "pathconv.h"

namespace wbsh {
	static void trimTrailingNuls(std::wstring& text) {
		while (!text.empty() && text.back() == L'\0') text.pop_back();
	}

	static std::wstring expandEnvironmentStrings(const std::wstring& text) {
		const DWORD needed = ::ExpandEnvironmentStringsW(text.c_str(), nullptr, 0);
		if (needed == 0) return text;

		std::wstring expanded(needed, L'\0');
		::ExpandEnvironmentStringsW(text.c_str(), expanded.data(), needed);
		trimTrailingNuls(expanded);
		return expanded;
	}

	static std::string wideToUtf8(const std::wstring& text) {
		const int length = static_cast<int>(text.size());
		const int needed = ::WideCharToMultiByte(CP_UTF8, 0, text.data(), length,
			nullptr, 0, nullptr, nullptr);
		std::string utf8(needed, '\0');
		::WideCharToMultiByte(CP_UTF8, 0, text.data(), length,
			utf8.data(), needed, nullptr, nullptr);
		return utf8;
	}

	static bool readRegistryValue(HKEY key, const wchar_t* value, std::wstring& text,
	                              DWORD& type) {
		DWORD size = 0;
		const LONG probed = ::RegQueryValueExW(key, value, nullptr, &type, nullptr, &size);
		if (probed != ERROR_SUCCESS) return false;
		if (type != REG_SZ && type != REG_EXPAND_SZ) return false;
		if (size == 0) return false;

		text.assign(size / sizeof(wchar_t) + 1, L'\0');
		const LONG read = ::RegQueryValueExW(key, value, nullptr, &type,
			reinterpret_cast<LPBYTE>(text.data()), &size);
		return read == ERROR_SUCCESS;
	}

	static std::string readRegistryString(HKEY root, const wchar_t* subkey,
	                                      const wchar_t* value) {
		HKEY key = nullptr;
		if (::RegOpenKeyExW(root, subkey, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) return {};

		std::wstring text;
		DWORD type = 0;
		const bool read = readRegistryValue(key, value, text, type);
		::RegCloseKey(key);
		if (!read) return {};

		trimTrailingNuls(text);
		if (type == REG_EXPAND_SZ) text = expandEnvironmentStrings(text);
		return wideToUtf8(text);
	}

	static std::vector<std::string> registryPathDirs(const PathConv& path_conv) {
		const std::string user = readRegistryString(HKEY_CURRENT_USER, L"Environment", L"Path");
		const std::string machine = readRegistryString(HKEY_LOCAL_MACHINE,
			L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Environment", L"Path");

		return splitPathList(path_conv.pathListWin32ToPosix(user + ";" + machine));
	}

	struct ToolDirProbe {
		const char* env_var;
		const char* suffix;
	};

	struct SearchPath {
		const PathConv&                  path_conv;
		std::vector<std::string>         dirs;
		std::unordered_set<std::wstring> keys;
	};

	// Not CharUpperBuffW: that would load user32.dll at every start.
	static std::wstring upperCased(const std::wstring& text) {
		const int length = static_cast<int>(text.size());
		std::wstring upper(text.size(), L'\0');
		const int written = ::LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE,
			text.data(), length, upper.data(), length, nullptr, nullptr, 0);
		return written == length ? upper : text;
	}

	static std::wstring searchPathKey(const PathConv& path_conv, const std::string& dir) {
		std::string posix = path_conv.toPosix(dir);
		while (!posix.empty() && posix.back() == '/') posix.pop_back();

		return upperCased(utf8ToWide(posix));
	}

	static SearchPath readSearchPath(const Environment& env, const PathConv& path_conv) {
		SearchPath path{ path_conv, {}, {} };
		const std::string value = env.get("PATH");
		if (value.empty()) return path;

		path.dirs = splitPathList(value);
		for (const std::string& dir : path.dirs) path.keys.insert(searchPathKey(path_conv, dir));
		return path;
	}

	static bool onSearchPath(const SearchPath& path, const std::string& dir) {
		return path.keys.count(searchPathKey(path.path_conv, dir)) != 0;
	}

	static void insertMissingDirs(SearchPath& path, std::size_t position,
	                              const std::vector<std::string>& dirs) {
		for (const std::string& dir : dirs) {
			if (dir.empty()) continue;
			if (!path.keys.insert(searchPathKey(path.path_conv, dir)).second) continue;

			const auto offset = static_cast<std::ptrdiff_t>(position);
			path.dirs.insert(path.dirs.begin() + offset, path.path_conv.toPosix(dir));
			++position;
		}
	}

	static void appendMissingDirs(SearchPath& path, const std::vector<std::string>& dirs) {
		insertMissingDirs(path, path.dirs.size(), dirs);
	}

	static std::string joinedSearchPath(const SearchPath& path) {
		std::string joined;
		for (std::size_t i = 0; i < path.dirs.size(); ++i) {
			if (i > 0) joined.push_back(':');
			joined += path.dirs[i];
		}

		return joined;
	}

	static bool fileExists(const std::filesystem::path& path) {
		std::error_code ec;
		const std::filesystem::file_status status = std::filesystem::status(path, ec);
		return std::filesystem::exists(status) && !std::filesystem::is_directory(status);
	}

	static std::string environmentUtf8(const char* name) {
		const wchar_t* value = ::_wgetenv(utf8ToWide(name).c_str());
		return value == nullptr ? std::string() : wideToUtf8(value);
	}

	static std::vector<std::string> probeToolDirs(const ToolDirProbe* probes,
	                                              const char* marker_exe,
	                                              const SearchPath& path) {
		std::vector<std::string> hits;
		for (int i = 0; probes[i].env_var != nullptr; ++i) {
			const std::string base = environmentUtf8(probes[i].env_var);
			if (base.empty()) continue;

			std::string dir = base + probes[i].suffix;
			if (onSearchPath(path, dir)) continue;
			if (fileExists(utf8ToPath(dir) / marker_exe)) hits.push_back(std::move(dir));
		}

		return hits;
	}

	static std::vector<std::string> findGitDirs(const SearchPath& path) {
		static const ToolDirProbe kProbes[] = {
			{ "ProgramFiles",      "\\Git\\cmd" },
			{ "ProgramFiles(x86)", "\\Git\\cmd" },
			{ "ProgramW6432",      "\\Git\\cmd" },
			{ "LOCALAPPDATA",      "\\Programs\\Git\\cmd" },
			{ "USERPROFILE",       "\\scoop\\apps\\git\\current\\cmd" },
			{ "USERPROFILE",       "\\scoop\\shims" },
			{ "ProgramData",       "\\chocolatey\\bin" },
			{ nullptr, nullptr },
		};
		return probeToolDirs(kProbes, "git.exe", path);
	}

	// Not redundant with findGitDirs: git hooks and editor wrappers use
	// `#!/usr/bin/env sh` shebangs that resolve sh through PATH, and
	// sh.exe lives in `\Git\usr\bin`, not `\Git\cmd`.
	static std::vector<std::string> findGitUnixDirs(const SearchPath& path) {
		static const ToolDirProbe kProbes[] = {
			{ "ProgramFiles",      "\\Git\\usr\\bin" },
			{ "ProgramFiles(x86)", "\\Git\\usr\\bin" },
			{ "ProgramW6432",      "\\Git\\usr\\bin" },
			{ "LOCALAPPDATA",      "\\Programs\\Git\\usr\\bin" },
			{ "USERPROFILE",       "\\scoop\\apps\\git\\current\\usr\\bin" },
			{ nullptr, nullptr },
		};
		return probeToolDirs(kProbes, "sh.exe", path);
	}

	static std::vector<std::string> findDockerDirs(const SearchPath& path) {
		static const ToolDirProbe kProbes[] = {
			{ "ProgramFiles",      "\\Docker\\Docker\\resources\\bin" },
			{ "ProgramFiles(x86)", "\\Docker\\Docker\\resources\\bin" },
			{ "ProgramW6432",      "\\Docker\\Docker\\resources\\bin" },
			{ "USERPROFILE",       "\\scoop\\apps\\docker\\current" },
			{ "USERPROFILE",       "\\scoop\\shims" },
			{ "ProgramData",       "\\chocolatey\\bin" },
			{ nullptr, nullptr },
		};
		return probeToolDirs(kProbes, "docker.exe", path);
	}

	static void seedHome(Environment& env, const PathConv& path_conv) {
		std::string home = env.get("HOME");
		if (home.empty()) home = env.get("USERPROFILE");
		if (home.empty()) return;

		env.set("HOME", path_conv.toPosix(home));
		env.exportVar("HOME");
	}

	// A shell started from another one keeps the name the directory was
	// entered by, as long as it still names the same place.
	static bool inheritsPwd(const std::string& pwd, const PathConv& path_conv,
	                        const std::filesystem::path& cwd) {
		const std::string closed = pwd + "/";
		const bool plain = closed.find("/./") == std::string::npos
			&& closed.find("/../") == std::string::npos;
		if (pwd.empty() || pwd[0] != '/' || !plain) return false;

		std::error_code ec;
		return std::filesystem::equivalent(utf8ToPath(path_conv.toWin32(pwd)), cwd, ec) && !ec;
	}

	static void seedPwd(Environment& env, const PathConv& path_conv) {
		std::error_code ec;
		const std::filesystem::path cwd = std::filesystem::current_path(ec);
		if (ec) return;

		const std::string inherited = env.get("PWD");
		env.set("PWD", inheritsPwd(inherited, path_conv, cwd)
			? inherited : path_conv.toPosix(pathToUtf8(expandShortNames(cwd))));
		env.exportVar("PWD");
	}

	static std::string windowsDir() {
		wchar_t dir[MAX_PATH] = {};
		const UINT length = ::GetSystemWindowsDirectoryW(dir, MAX_PATH);
		return length < MAX_PATH ? wideToUtf8(std::wstring(dir, length)) : std::string();
	}

	static std::size_t firstWindowsDir(const SearchPath& path) {
		const std::wstring root = searchPathKey(path.path_conv, windowsDir()) + L"/";
		const auto inside_windows = [&](const std::string& dir) {
			const std::wstring key = searchPathKey(path.path_conv, dir) + L"/";
			return key.compare(0, root.size(), root) == 0;
		};

		const auto found = std::find_if(path.dirs.begin(), path.dirs.end(), inside_windows);
		return static_cast<std::size_t>(found - path.dirs.begin());
	}

	static std::vector<std::string> dirsExcept(const PathConv& path_conv,
	                                           std::vector<std::string> dirs,
	                                           const std::vector<std::string>& excluded) {
		std::unordered_set<std::wstring> keys;
		for (const std::string& dir : excluded) keys.insert(searchPathKey(path_conv, dir));

		const auto is_excluded = [&](const std::string& dir) {
			return keys.count(searchPathKey(path_conv, dir)) != 0;
		};
		dirs.erase(std::remove_if(dirs.begin(), dirs.end(), is_excluded), dirs.end());
		return dirs;
	}

	// The caller's order wins, so found directories go behind it. Git's Unix
	// tools only have to stay ahead of System32, whose bash.exe starts WSL
	// and whose find.exe and sort.exe are other programs, even when the
	// registry lists them behind it.
	static void addDiscoveredToolDirs(Environment& env, const PathConv& path_conv) {
		SearchPath path = readSearchPath(env, path_conv);
		const std::size_t inherited = path.dirs.size();
		const std::vector<std::string> unix_dirs = findGitUnixDirs(path);

		std::size_t unix_position = inherited;
		appendMissingDirs(path, dirsExcept(path_conv, registryPathDirs(path_conv), unix_dirs));
		unix_position = firstWindowsDir(path);
		insertMissingDirs(path, unix_position, unix_dirs);
		appendMissingDirs(path, findGitDirs(path));
		appendMissingDirs(path, findDockerDirs(path));

		if (path.dirs.size() != inherited) env.set("PATH", joinedSearchPath(path));
	}

	bool isChildShell(const Environment& env) {
		return env.get("WBSH_SUBSHELL") == "1";
	}

#if !defined(WBSH_VERSION_MAJOR) || !defined(WBSH_VERSION_MINOR) || !defined(WBSH_VERSION_PATCH)
#define WBSH_VERSION_MAJOR 0
#define WBSH_VERSION_MINOR 0
#define WBSH_VERSION_PATCH 0
#endif
#define WBSH_SETUP_VSTR2(x) #x
#define WBSH_SETUP_VSTR(x) WBSH_SETUP_VSTR2(x)

	// Scripts gate on BASH_VERSION / BASH_VERSINFO, so wbsh reports the bash
	// release it is compatible with; WBSH_VERSION is its own version. OSTYPE
	// and MACHTYPE are Git Bash's, which scripts already treat as Windows.
	static const char* const kBashVersInfo[] = { "5", "2", "37", "1", "release" };
	static const char* const kWbshVersion = WBSH_SETUP_VSTR(WBSH_VERSION_MAJOR) "."
		WBSH_SETUP_VSTR(WBSH_VERSION_MINOR) "." WBSH_SETUP_VSTR(WBSH_VERSION_PATCH);

	// A self-spawned subshell keeps its parent shell's `$PPID`.
	static std::string shellParentPid(const Environment& env) {
		long long pid = 0;
		if (parseLL(env.get("WBSH_PPID"), pid)) return std::to_string(pid);

		return std::to_string(parentProcessId());
	}

	static void setReadonlyInteger(Environment& env, const std::string& name, std::string value) {
		env.unexportVar(name);
		env.set(name, std::move(value));
		env.setAttributes(name, kAttrInteger);
		env.markReadonly(name);
	}

	// There is no uid model: UID and EUID are the id `id -u` prints, never
	// 0, as in Git Bash, and GROUPS the group `id -g` prints. Bash sets
	// HOSTNAME only when it is unset.
	static void seedIdentity(Environment& env) {
		setReadonlyInteger(env, "UID", "1000");
		setReadonlyInteger(env, "EUID", "1000");
		env.setIndexedArrayFromList("GROUPS", { "1000" });
		env.markReadonly("SHELLOPTS");
		env.markReadonly("BASHOPTS");
		if (!env.get("HOSTNAME").empty()) return;

		std::string host = env.get("COMPUTERNAME");
		wchar_t name[MAX_COMPUTERNAME_LENGTH + 1];
		DWORD length = MAX_COMPUTERNAME_LENGTH + 1;
		if (host.empty() && ::GetComputerNameW(name, &length) != 0) {
			host = wideToUtf8(std::wstring(name, length));
		}
		env.set("HOSTNAME", host);
	}

	// A self-spawned subshell or pipeline stage is the same shell level.
	static void seedShellLevel(Environment& env) {
		if (isChildShell(env)) return;

		long long level = 0;
		if (!parseLL(env.get("SHLVL"), level) || level < 0) level = 0;
		env.set("SHLVL", std::to_string(level + 1));
		env.exportVar("SHLVL");
	}

	// Git Bash exports MSYSTEM; scripts and Git for Windows tools read it to
	// tell which MSYS2 environment they run in.
	static void seedMsystem(Environment& env) {
		if (!env.get("MSYSTEM").empty()) return;

		env.set("MSYSTEM", kDefaultMsystem);
		env.exportVar("MSYSTEM");
	}

	// A subshell carries on with its parent's getopts state.
	static void seedGetoptsVariables(Environment& env) {
		if (isChildShell(env)) return;

		env.set("OPTIND", "1");
		env.set("OPTERR", "1");
	}

	// The sizes of bash's alias and hashed-command tables, which these
	// arrays show in their own order.
	static const std::uint32_t kAliasHashBuckets = 64;
	static const std::uint32_t kCommandHashBuckets = 256;

	// bash always has these two associative arrays, so `declare -A` and
	// `set` list them even when nothing is aliased or hashed.
	static void seedHashArrays(Environment& env) {
		if (isChildShell(env)) return;

		env.declareAssocArray("BASH_ALIASES");
		env.declareAssocArray("BASH_CMDS");
		env.sizeAssocTable("BASH_ALIASES", kAliasHashBuckets);
		env.sizeAssocTable("BASH_CMDS", kCommandHashBuckets);
	}

	static void seedBashVariables(Environment& env, const PathConv& path_conv) {
		const std::string machine = std::string(machineName()) + "-pc-msys";
		env.set("BASH_VERSION", "5.2.37(1)-release");
		env.set("WBSH_VERSION", kWbshVersion);
		env.set("BASH", path_conv.toPosix(selfExecutablePath()));
		env.set("OSTYPE", "msys");
		env.set("HOSTTYPE", machineName());
		env.set("MACHTYPE", machine);

		std::vector<std::string> versinfo(std::begin(kBashVersInfo), std::end(kBashVersInfo));
		versinfo.push_back(machine);
		env.setIndexedArrayFromList("BASH_VERSINFO", std::move(versinfo));
		env.markReadonly("BASH_VERSINFO");

		setReadonlyInteger(env, "PPID", shellParentPid(env));
		seedIdentity(env);
		seedShellLevel(env);
		seedGetoptsVariables(env);
		seedHashArrays(env);
	}

	// The Windows variables Git Bash scripts use by their upper-case names:
	// Windows stores SystemRoot, windir, ComSpec, ProgramFiles, and Git
	// Bash (Cygwin) upper-cases exactly these.
	static const char* const kUpperCasedNames[] = {
		"SYSTEMROOT", "SYSTEMDRIVE", "WINDIR", "COMSPEC", "PROGRAMFILES", "COMMONPROGRAMFILES",
		"TMP", "TEMP", "HOMEDRIVE", "HOMEPATH", "USERPROFILE", "APPDATA", "LOCALAPPDATA",
		"ALLUSERSPROFILE", "PUBLIC", "USERNAME", "USERDOMAIN", "COMPUTERNAME", "PATHEXT",
	};

	static bool sameIgnoringCase(const std::string& a, const std::string& b) {
		if (a.size() != b.size()) return false;

		for (std::size_t i = 0; i < a.size(); ++i) {
			const auto x = static_cast<unsigned char>(a[i]);
			const auto y = static_cast<unsigned char>(b[i]);
			if (std::toupper(x) != std::toupper(y)) return false;
		}

		return true;
	}

	// The copy is not exported: Windows names are case-insensitive, and a
	// child given both SystemRoot and SYSTEMROOT could pick either.
	static void seedUpperCaseNames(Environment& env) {
		for (const char* name : kUpperCasedNames) {
			if (env.has(name)) continue;

			for (const auto& var : env.vars()) {
				if (!sameIgnoringCase(var.first, name)) continue;

				const std::string value = var.second;
				env.set(name, value);
				break;
			}
		}
	}

	// bash does not take IFS from the environment: a caller could change
	// how every script it starts splits words. A child wbsh running a
	// pipeline stage keeps its parent's IFS.
	static void resetInheritedIfs(Environment& env) {
		if (isChildShell(env) || !env.has("IFS")) return;

		env.set("IFS", " \t\n");
		env.unexportVar("IFS");
	}

	// `_` from the environment stays a plain variable, as in bash: it holds
	// the last argument of the last command, which is no one's to inherit.
	static void unexportLastArgument(Environment& env) {
		env.unexportVar("_");
	}

	static void seedPs4(Environment& env) {
		if (isChildShell(env) || env.has("PS4")) return;

		env.set("PS4", "+ ");
	}

	static void applyInheritedOption(Environment& env, const std::string& word);

	// bash turns on each option that SHELLOPTS or BASHOPTS names when it
	// finds the variable in its environment.
	static void enableListedOptions(Environment& env, const std::string& variable) {
		const std::string list = env.get(variable);
		std::size_t start = 0;
		while (start < list.size()) {
			std::size_t end = list.find(':', start);
			if (end == std::string::npos) end = list.size();

			applyInheritedOption(env, "-" + list.substr(start, end - start));
			start = end + 1;
		}
	}

	void prepareEnv(Environment& env) {
		env.loadFromProcessEnv();
		enableListedOptions(env, "SHELLOPTS");
		enableListedOptions(env, "BASHOPTS");
		seedUpperCaseNames(env);
		resetInheritedIfs(env);
		unexportLastArgument(env);

		const PathConv path_conv;
		const std::string path = env.get("PATH");
		if (!path.empty()) env.set("PATH", path_conv.pathListWin32ToPosix(path));

		if (!isChildShell(env)) addDiscoveredToolDirs(env, path_conv);

		seedHome(env, path_conv);
		seedPwd(env, path_conv);
		seedBashVariables(env, path_conv);
		seedMsystem(env);
		seedPs4(env);
	}

	static void unexportInheritedLocals(Environment& env, const std::string& names) {
		std::size_t i = 0;
		while (i < names.size()) {
			while (i < names.size() && names[i] == ' ') ++i;

			const std::size_t start = i;
			while (i < names.size() && names[i] != ' ') ++i;
			if (i > start) env.unexportVar(names.substr(start, i - start));
		}
	}

	static void replayInheritedText(Environment& env, Executor& exec, const char* var,
	                                const char* label) {
		const std::string text = env.get(var);
		if (text.empty()) return;

		env.unset(var);
		exec.executeText(text, label);
	}

	static void applyInheritedTraps(Environment& env, Executor& exec) {
		const std::string text = env.get("WBSH_TRAPS");
		if (text.empty()) return;

		env.unset("WBSH_TRAPS");
		exec.adoptInheritedTraps(text);
	}

	static void applyInheritedDirStack(Environment& env, Executor& exec) {
		const std::string text = env.get("WBSH_DIRSTACK");
		if (text.empty()) return;

		env.unset("WBSH_DIRSTACK");
		std::vector<std::string>& stack = exec.dirStack();
		stack.clear();
		std::size_t start = 0;
		while (start < text.size()) {
			std::size_t end = text.find('\n', start);
			if (end == std::string::npos) end = text.size();
			stack.push_back(text.substr(start, end - start));
			start = end + 1;
		}
	}

	// A pipeline element started from a function may `return`, as the
	// subshell bash forks for it can.
	static void applyInheritedReturnContext(Environment& env, Executor& exec) {
		if (env.get("WBSH_RETURNABLE").empty()) return;

		env.unset("WBSH_RETURNABLE");
		exec.inheritReturnContext();
	}

	// A pipeline element or coproc started where `set -e` is ignored -- under
	// `!`, in a condition -- ignores it too, as bash's forked subshell does.
	static void applyInheritedErrexitContext(Environment& env, Executor& exec) {
		if (env.get("WBSH_ERREXIT_IGNORED").empty()) return;

		env.unset("WBSH_ERREXIT_IGNORED");
		exec.pushErrexitSuppress();
	}

	static void applyInheritedDisabledBuiltins(Environment& env, Executor& exec) {
		const std::string names = env.get("WBSH_DISABLED_BUILTINS");
		if (names.empty()) return;

		env.unset("WBSH_DISABLED_BUILTINS");
		std::size_t start = 0;
		while (start < names.size()) {
			std::size_t end = names.find(' ', start);
			if (end == std::string::npos) end = names.size();
			if (end > start) exec.setBuiltinEnabled(names.substr(start, end - start), false);
			start = end + 1;
		}
	}

	static void applyInheritedFunctionFiles(Environment& env, Executor& exec) {
		const std::string text = env.get("WBSH_FUNCTION_FILES");
		if (text.empty()) return;

		env.unset("WBSH_FUNCTION_FILES");
		exec.adoptInheritedFunctionFiles(text);
	}

	static void applyInheritedOption(Environment& env, const std::string& word) {
		if (word.size() < 2) return;

		const std::string name = word.substr(1);
		const bool on = word[0] == '-';
		const SetOptionSpec* set_spec = findSetOption(name);
		if (set_spec != nullptr) env.options().*(set_spec->flag) = on;

		const ShoptSpec* shopt_spec = findShopt(name);
		if (shopt_spec != nullptr) env.shopts().*(shopt_spec->flag) = on;
	}

	static void applyInheritedOptions(Environment& env) {
		const std::string words = env.get("WBSH_OPTIONS");
		if (words.empty()) return;

		env.unset("WBSH_OPTIONS");
		std::size_t i = 0;
		while (i < words.size()) {
			while (i < words.size() && words[i] == ' ') ++i;

			const std::size_t start = i;
			while (i < words.size() && words[i] != ' ') ++i;
			applyInheritedOption(env, words.substr(start, i - start));
		}
	}

	static void applyInheritedShellParameters(Environment& env, Executor& exec) {
		long long pid = 0;
		if (parseLL(env.get("WBSH_SHELL_PID"), pid)) env.setShellPid(pid);
		env.unset("WBSH_SHELL_PID");

		int status = 0;
		if (parseInt(env.get("WBSH_STATUS"), status)) exec.setLastStatus(status);
		env.unset("WBSH_STATUS");
		env.unset("WBSH_PPID");

		const std::string letter = env.get("WBSH_INVOCATION");
		if (letter.size() == 1) env.setInvocationLetter(letter[0]);
		env.unset("WBSH_INVOCATION");
	}

	static void applyInheritedHistory(Environment& env, Executor& exec) {
		const std::string path = env.get("WBSH_HISTORY");
		if (path.empty()) return;

		env.unset("WBSH_HISTORY");
		exec.loadHistoryFromFile(path);

		std::error_code ec;
		std::filesystem::remove(utf8ToPath(path), ec);
	}

	static std::vector<std::string> splitFields(const std::string& line, std::size_t count) {
		std::vector<std::string> fields;
		std::size_t start = 0;
		while (fields.size() + 1 < count) {
			const std::size_t space = line.find(' ', start);
			if (space == std::string::npos) break;

			fields.push_back(line.substr(start, space - start));
			start = space + 1;
		}

		fields.push_back(line.substr(std::min<std::size_t>(start, line.size())));
		return fields;
	}

	// A running job stays visible to `jobs` and `wait` here through a
	// handle of our own on its process.
	static void* openJobProcess(long long pid) {
		const DWORD access = SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION;
		return ::OpenProcess(access, FALSE, static_cast<DWORD>(pid));
	}

	static void applyInheritedJob(Executor& exec, const std::string& line) {
		const std::vector<std::string> fields = splitFields(line, 5);
		if (fields.size() != 5) return;

		Executor::Job job;
		if (!parseInt(fields[0], job.id) || !parseLL(fields[1], job.pid)) return;
		if (!parseInt(fields[3], job.exit_code)) return;

		job.running = fields[2] == "1";
		job.cmd_text = fields[4];
		if (job.running) job.handle = openJobProcess(job.pid);
		if (job.running && job.handle == nullptr) return;

		exec.adoptInheritedJob(job);
	}

	static void applyInheritedJobs(Environment& env, Executor& exec) {
		const std::string text = env.get("WBSH_JOBS");
		if (text.empty()) return;

		env.unset("WBSH_JOBS");
		std::size_t start = 0;
		while (start < text.size()) {
			std::size_t end = text.find('\n', start);
			if (end == std::string::npos) end = text.size();

			applyInheritedJob(exec, text.substr(start, end - start));
			start = end + 1;
		}
	}

	static void applyInheritedSubshellLevel(Environment& env) {
		const std::string text = env.get("WBSH_SUBSHELL_LEVEL");
		if (text.empty()) return;

		env.unset("WBSH_SUBSHELL_LEVEL");
		int level = 0;
		if (parseInt(text, level)) env.setSubshellLevel(level);
	}

	void absorbInheritedState(Environment& env, Executor& exec) {
		env.unset("WBSH_SUBSHELL");
		env.unset("WBSH_UTIL_FILES");

		const std::string local_names = env.get("WBSH_LOCAL_NAMES");
		if (!local_names.empty()) {
			env.unset("WBSH_LOCAL_NAMES");
			unexportInheritedLocals(env, local_names);
		}

		exec.importEnvironmentFunctions();
		replayInheritedText(env, exec, "WBSH_FUNCTIONS", "<inherited functions>");
		replayInheritedText(env, exec, "WBSH_ALIASES",   "<inherited aliases>");
		replayInheritedText(env, exec, "WBSH_ARRAYS",    "<inherited arrays>");
		exec.adoptInheritedCallStack();
		applyInheritedFunctionFiles(env, exec);
		applyInheritedDisabledBuiltins(env, exec);
		applyInheritedTraps(env, exec);
		applyInheritedDirStack(env, exec);
		applyInheritedReturnContext(env, exec);
		applyInheritedErrexitContext(env, exec);
		env.unset("WBSH_LINENO");
		replayInheritedText(env, exec, "WBSH_ATTRIBUTES", "<inherited attributes>");
		replayInheritedText(env, exec, "WBSH_BINDINGS", "<inherited bindings>");
		replayInheritedText(env, exec, "WBSH_COMPLETIONS", "<inherited completions>");
		applyInheritedOptions(env);
		applyInheritedSubshellLevel(env);
		applyInheritedShellParameters(env, exec);
		applyInheritedHistory(env, exec);
		applyInheritedJobs(env, exec);
	}

	void sourceHomeFile(Executor& exec, const std::string& name) {
		const std::string home_dir = exec.env().get("HOME");
		if (home_dir.empty()) return;

		const std::string file_path = home_dir + "/" + name;
		const std::filesystem::path native = utf8ToPath(exec.pathConv().toWin32(file_path));
		std::error_code ec;
		if (!std::filesystem::exists(native, ec)) return;

		std::ifstream file(native, std::ios::binary);
		if (!file) return;

		std::stringstream contents;
		contents << file.rdbuf();
		exec.executeText(contents.str(), file_path);
	}

	void startLoginShell(Executor& exec) {
		exec.env().shopts().login_shell = true;
		sourceHomeFile(exec, ".wbsh_profile");
	}

}  // namespace wbsh
