/**
 * @file coreutils_ln.cpp
 * @brief `ln`: hard links and symbolic links.
 */

#include "coreutils_internal.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "commandio.h"
#include "executor.h"
#include "optscan.h"
#include "pathconv.h"

namespace fs = std::filesystem;

namespace wbsh::ln_detail {

	struct Options {
		bool symbolic = false;
		bool force = false;
		bool verbose = false;
		bool relative = false;
		/// A destination that is a link to a directory is replaced, not entered.
		bool no_dereference = false;
		bool never_directory = false;
		std::string directory;
		std::vector<std::string> operands;
	};

	static const std::vector<OptDef> kLnOptions = {
		{ 'f', 'f', "force",               OptArg::None },
		{ 'n', 'n', "no-dereference",      OptArg::None },
		{ 'P', 'P', "physical",            OptArg::None },
		{ 'r', 'r', "relative",            OptArg::None },
		{ 's', 's', "symbolic",            OptArg::None },
		{ 't', 't', "target-directory",    OptArg::Required },
		{ 'T', 'T', "no-target-directory", OptArg::None },
		{ 'v', 'v', "verbose",             OptArg::None },
	};

	static bool isDirectory(Executor& exec, const std::string& path) {
		std::error_code ec;
		return fs::is_directory(toNative(exec, path), ec);
	}

	static bool isLink(const fs::path& native) {
		std::error_code ec;
		return isLinkStatus(fs::symlink_status(native, ec));
	}

	static bool usageError(const std::string& problem) {
		perr("ln", problem);
		return false;
	}

	static bool entersDirectory(Executor& exec, const Options& options) {
		const std::string& last = options.operands.back();
		if (options.never_directory || !isDirectory(exec, last)) return false;
		return !options.no_dereference || !isLink(toNative(exec, last));
	}

	// Leaves the targets in `operands` and says where their links go: into
	// `directory`, or to `link` when there is one target with a name for it.
	static bool splitOperands(Executor& exec, Options& options, std::string& link) {
		if (options.operands.empty()) return usageError("missing file operand");
		if (!options.directory.empty()) {
			if (options.never_directory) {
				return usageError("cannot combine --target-directory and --no-target-directory");
			}

			if (isDirectory(exec, options.directory)) return true;
			return usageError("target directory '" + options.directory + "': Not a directory");
		}

		const std::size_t count = options.operands.size();
		if (options.never_directory && count != 2) {
			return usageError(count < 2
				? "missing destination file operand after '" + options.operands[0] + "'"
				: "extra operand '" + options.operands[2] + "'");
		}

		if (count == 1) {
			options.directory = ".";
			return true;
		}

		const std::string last = options.operands.back();
		const bool enters = entersDirectory(exec, options);
		options.operands.pop_back();
		if (enters)          options.directory = last;
		else if (count == 2) link = last;
		else                 return usageError("target '" + last + "': No such file or directory");
		return true;
	}

	static bool parseLnArgs(const std::vector<std::string>& args, Options& options) {
		OptScanResult scan;
		if (!scanOptions("ln", args, kLnOptions, scan)) return false;

		options.symbolic = scan.has('s');
		options.force = scan.has('f');
		options.verbose = scan.has('v');
		options.relative = scan.has('r');
		options.no_dereference = scan.has('n');
		options.never_directory = scan.has('T');
		for (const OptHit& hit : scan.hits) {
			if (hit.id == 't') options.directory = hit.value;
		}

		options.operands = std::move(scan.operands);
		if (!options.relative || options.symbolic) return true;
		return usageError("cannot do --relative without --symbolic");
	}

	static bool isRelative(const std::string& path) {
		return !path.empty() && path[0] != '/' && path[0] != '\\'
			&& !(path.size() > 1 && path[1] == ':');
	}

	static fs::path resolvedPath(const fs::path& native) {
		std::error_code ec;
		const fs::path resolved = fs::weakly_canonical(native, ec);
		return ec ? fs::absolute(native, ec) : resolved;
	}

	static std::string relativeTarget(Executor& exec, const std::string& target,
			const fs::path& link) {
		std::error_code ec;
		const fs::path directory = resolvedPath(fs::absolute(link, ec).parent_path());
		const fs::path resolved = resolvedPath(toNative(exec, target));
		const fs::path relative = resolved.lexically_relative(directory);
		return pathToUtf8(relative.empty() ? resolved : relative);
	}

	// A relative target is relative to the link's directory and Windows
	// resolves it only with backslashes.
	static std::string symlinkText(Executor& exec, const Options& options,
			const std::string& target, const fs::path& link) {
		if (options.relative) return relativeTarget(exec, target, link);
		if (!isRelative(target)) return exec.pathConv().toWin32(target);

		std::string native = target;
		std::replace(native.begin(), native.end(), '/', '\\');
		return native;
	}

	static bool createSymlink(const std::string& text, const fs::path& link) {
		const fs::path target = utf8ToPath(text);
		const fs::path resolved = target.is_absolute() ? target : link.parent_path() / target;

		std::error_code ec;
		DWORD flags = SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE;
		if (fs::is_directory(resolved, ec)) flags |= SYMBOLIC_LINK_FLAG_DIRECTORY;
		return ::CreateSymbolicLinkW(link.c_str(), utf8ToWide(text).c_str(), flags) != 0;
	}

	static bool linkError(const Options& options, const std::string& link,
			const std::string& problem) {
		const std::string kind = options.symbolic ? "symbolic" : "hard";
		return usageError("failed to create " + kind + " link '" + link + "': " + problem);
	}

	static std::string lastErrorText() {
		const DWORD code = ::GetLastError();
		if (code == ERROR_PRIVILEGE_NOT_HELD) {
			return "Windows allows symbolic links only in Developer Mode or to an administrator";
		}

		return posixErrorText(std::error_code(static_cast<int>(code), std::system_category()));
	}

	static bool checkHardTarget(const std::string& target, const fs::path& native) {
		std::error_code ec;
		const fs::file_status status = fs::symlink_status(native, ec);
		if (status.type() == fs::file_type::not_found) {
			return usageError("failed to access '" + target + "': No such file or directory");
		}

		if (!fs::is_directory(status)) return true;
		return usageError(target + ": hard link not allowed for directory");
	}

	static bool isSameName(const fs::path& a, const fs::path& b) {
		std::error_code ec;
		FileIdentity first;
		FileIdentity second;
		return !isLink(a) && !isLink(b) && queryFileIdentity(a, first)
			&& queryFileIdentity(b, second) && first == second
			&& fs::weakly_canonical(a, ec) == fs::weakly_canonical(b, ec);
	}

	static bool makeRoom(const Options& options, const std::string& target, const std::string& link,
			const fs::path& native_target, const fs::path& native_link) {
		std::error_code ec;
		const fs::file_status status = fs::symlink_status(native_link, ec);
		if (status.type() == fs::file_type::not_found) return true;
		if (!options.force) return linkError(options, link, "File exists");
		if (fs::is_directory(status)) return usageError(link + ": cannot overwrite directory");
		if (isSameName(native_target, native_link)) {
			return usageError("'" + target + "' and '" + link + "' are the same file");
		}

		if (removeFileOrEmptyDirectory(native_link, ec)) return true;
		return usageError("cannot remove '" + link + "': " + posixErrorText(ec));
	}

	static bool makeLink(Executor& exec, const Options& options, const std::string& target,
			const std::string& link) {
		const fs::path native_target = longPathSafe(toNative(exec, target));
		const fs::path native_link = longPathSafe(toNative(exec, link));
		if (!options.symbolic && !checkHardTarget(target, native_target)) return false;
		if (!makeRoom(options, target, link, native_target, native_link)) return false;

		const std::string text = options.symbolic
			? symlinkText(exec, options, target, native_link) : std::string();
		const bool made = options.symbolic ? createSymlink(text, native_link)
			: ::CreateHardLinkW(native_link.c_str(), native_target.c_str(), nullptr) != 0;
		if (!made) return linkError(options, link, lastErrorText());

		if (options.verbose) {
			std::fprintf(cmdOut(), "'%s' %s '%s'\n", link.c_str(), options.symbolic ? "->" : "=>",
				target.c_str());
		}

		return true;
	}

	static std::string nameInDirectory(const std::string& directory, std::string target) {
		while (target.size() > 1 && (target.back() == '/' || target.back() == '\\')) {
			target.pop_back();
		}

		const std::size_t slash = target.find_last_of("/\\");
		const std::string name = slash == std::string::npos ? target : target.substr(slash + 1);
		const bool ends_open = directory.back() == '/' || directory.back() == '\\';
		return directory + (ends_open ? "" : "/") + name;
	}

	static int builtin_ln(Executor& exec, const std::vector<std::string>& args) {
		Options options;
		std::string link;
		if (!parseLnArgs(args, options) || !splitOperands(exec, options, link)) return 1;
		if (!link.empty()) return makeLink(exec, options, options.operands[0], link) ? 0 : 1;

		int status = 0;
		for (const std::string& target : options.operands) {
			const std::string name = nameInDirectory(options.directory, target);
			if (!makeLink(exec, options, target, name)) status = 1;
		}

		return status;
	}

}  // namespace wbsh::ln_detail

namespace wbsh {

	void registerLnBuiltin(Executor& exec) {
		exec.registerBuiltin("ln", ln_detail::builtin_ln);
	}

}  // namespace wbsh
