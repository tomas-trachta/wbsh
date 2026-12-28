/**
 * @file coreutils_dirs.cpp
 * @brief `mkdir` and `rmdir`.
 */

#include "coreutils_internal.h"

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

namespace wbsh::dirs_detail {

	enum LongOption { kIgnoreNonEmpty = 256 };

	static bool isSlash(char c) {
		return c == '/' || c == '\\';
	}

	// "a/b/c" has the ancestors "a" and "a/b".
	static std::vector<std::string> ancestorsOf(const std::string& path) {
		std::vector<std::string> ancestors;
		for (std::size_t at = 1; at + 1 < path.size(); ++at) {
			const bool ends_name = isSlash(path[at]) && !isSlash(path[at - 1]);
			const bool more_follows = path.find_first_not_of("/\\", at) != std::string::npos;
			if (ends_name && more_follows) ancestors.push_back(path.substr(0, at));
		}

		return ancestors;
	}

	struct MkdirOptions {
		bool parents = false;
		bool verbose = false;
		std::string mode;
		std::vector<std::string> paths;
	};

	static const std::vector<OptDef> kMkdirOptions = {
		{ 'm', 'm', "mode",    OptArg::Required },
		{ 'p', 'p', "parents", OptArg::None },
		{ 'v', 'v', "verbose", OptArg::None },
	};

	static bool parseMkdirArgs(const std::vector<std::string>& args, MkdirOptions& options) {
		OptScanResult scan;
		if (!scanOptions("mkdir", args, kMkdirOptions, scan)) return false;

		options.parents = scan.has('p');
		options.verbose = scan.has('v');
		for (const OptHit& hit : scan.hits) {
			if (hit.id == 'm') options.mode = hit.value;
		}

		options.paths = std::move(scan.operands);
		if (!options.paths.empty()) return true;

		perr("mkdir", "missing operand");
		return false;
	}

	static std::vector<std::string> missingAncestors(Executor& exec, const std::string& path) {
		std::vector<std::string> missing;
		for (const std::string& ancestor : ancestorsOf(path)) {
			std::error_code ec;
			if (!fs::is_directory(toNative(exec, ancestor), ec)) missing.push_back(ancestor);
		}

		return missing;
	}

	static bool createDirectory(Executor& exec, const std::string& path,
			const MkdirOptions& options) {
		std::vector<std::string> created;
		if (options.verbose && options.parents) created = missingAncestors(exec, path);

		std::error_code ec;
		const fs::path native = longPathSafe(toNative(exec, path));
		const bool is_new = options.parents ? fs::create_directories(native, ec)
			: fs::create_directory(native, ec);
		if (ec) {
			perr("mkdir", path, ec);
			return false;
		}

		if (!is_new && !options.parents) {
			perr("mkdir", path + ": already exists");
			return false;
		}

		if (!is_new || !options.verbose) return true;

		created.push_back(path);
		for (const std::string& name : created) {
			std::fprintf(cmdOut(), "mkdir: created directory '%s'\n", name.c_str());
		}

		return true;
	}

	static int builtin_mkdir(Executor& exec, const std::vector<std::string>& args) {
		MkdirOptions options;
		if (!parseMkdirArgs(args, options)) return 1;

		int status = 0;
		for (const std::string& path : options.paths) {
			if (!createDirectory(exec, path, options)) status = 1;
			else if (!options.mode.empty()) exec.callBuiltin("chmod", { options.mode, path });
		}

		return status;
	}

	struct RmdirOptions {
		bool parents = false;
		bool verbose = false;
		bool keep_non_empty = false;
		std::vector<std::string> paths;
	};

	static const std::vector<OptDef> kRmdirOptions = {
		{ kIgnoreNonEmpty, 0,   "ignore-fail-on-non-empty", OptArg::None },
		{ 'p',             'p', "parents",                  OptArg::None },
		{ 'v',             'v', "verbose",                  OptArg::None },
	};

	static bool parseRmdirArgs(const std::vector<std::string>& args, RmdirOptions& options) {
		OptScanResult scan;
		if (!scanOptions("rmdir", args, kRmdirOptions, scan)) return false;

		options.parents = scan.has('p');
		options.verbose = scan.has('v');
		options.keep_non_empty = scan.has(kIgnoreNonEmpty);
		options.paths = std::move(scan.operands);
		if (!options.paths.empty()) return true;

		perr("rmdir", "missing operand");
		return false;
	}

	static bool removeOne(Executor& exec, const std::string& path, const RmdirOptions& options,
			std::error_code& ec) {
		if (options.verbose) std::fprintf(cmdOut(), "rmdir: removing directory, '%s'\n",
			path.c_str());

		const fs::path native = longPathSafe(toNative(exec, path));
		const fs::file_status status = fs::symlink_status(native, ec);
		if (status.type() == fs::file_type::not_found) {
			ec = std::make_error_code(std::errc::no_such_file_or_directory);
		} else if (!fs::is_directory(status)) {
			ec = std::make_error_code(std::errc::not_a_directory);
		} else {
			ec.clear();
			fs::remove(native, ec);
		}

		return !ec;
	}

	static bool isNonEmpty(const std::error_code& ec) {
		return ec == std::errc::directory_not_empty;
	}

	static bool removeWithParents(Executor& exec, const std::string& path,
			const RmdirOptions& options) {
		std::vector<std::string> doomed;
		if (options.parents) doomed = ancestorsOf(path);
		doomed.push_back(path);

		for (std::size_t left = doomed.size(); left > 0; --left) {
			std::error_code ec;
			if (removeOne(exec, doomed[left - 1], options, ec)) continue;
			if (options.keep_non_empty && isNonEmpty(ec)) return true;

			std::fflush(cmdOut());
			perr("rmdir", "failed to remove '" + doomed[left - 1] + "': " + posixErrorText(ec));
			return false;
		}

		return true;
	}

	static int builtin_rmdir(Executor& exec, const std::vector<std::string>& args) {
		RmdirOptions options;
		if (!parseRmdirArgs(args, options)) return 1;

		int status = 0;
		for (const std::string& path : options.paths) {
			if (!removeWithParents(exec, path, options)) status = 1;
		}

		return status;
	}

}  // namespace wbsh::dirs_detail

namespace wbsh {

	void registerDirectoryBuiltins(Executor& exec) {
		exec.registerBuiltin("mkdir", dirs_detail::builtin_mkdir);
		exec.registerBuiltin("rmdir", dirs_detail::builtin_rmdir);
	}

}  // namespace wbsh
