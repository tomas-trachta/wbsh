/**
 * @file coreutils_paths.cpp
 * @brief `realpath`, `readlink`, `basename` and `dirname`.
 */

#include "coreutils_internal.h"

#include <cstdio>
#include <cwctype>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "commandio.h"
#include "executor.h"
#include "optscan.h"
#include "pathconv.h"
#include "procfs.h"

namespace fs = std::filesystem;

namespace wbsh::paths_detail {

	static const int kMaxLinkDepth = 40;

	enum LongOption { kRelativeTo = 256, kRelativeBase };

	/// Which components of a path may be missing.
	enum class MayMiss { Nothing, LastName, Anything };

	struct ResolveRules {
		MayMiss missing = MayMiss::LastName;
		bool keep_links = false;
	};

	struct ResolvedPath {
		std::string posix;
		/// Empty for a path inside /proc, which Windows does not know.
		fs::path native;
	};

	static bool isSlash(char c) {
		return c == '/' || c == '\\';
	}

	static std::string withoutTrailingSlashes(std::string path) {
		while (path.size() > 1 && isSlash(path.back())) path.pop_back();
		return path;
	}

	static bool isPresent(const fs::path& native) {
		std::error_code ec;
		return fs::symlink_status(native, ec).type() != fs::file_type::not_found;
	}

	// fs::canonical refuses a link whose target is missing; realpath names the
	// place where the target would be.
	static fs::path followDanglingLinks(fs::path native) {
		std::error_code ec;
		for (int depth = 0; depth < kMaxLinkDepth; ++depth) {
			if (!isLinkStatus(fs::symlink_status(native, ec)) || fs::exists(native, ec)) break;

			const fs::path target = fs::read_symlink(native, ec);
			if (ec) break;
			native = target.is_absolute() ? target : native.parent_path() / target;
		}

		return native;
	}

	static fs::path canonicalForm(const fs::path& native, const ResolveRules& rules) {
		std::error_code ec;
		fs::path resolved;
		if (!rules.keep_links) resolved = fs::weakly_canonical(native, ec);
		if (rules.keep_links || ec) resolved = fs::absolute(native, ec).lexically_normal();
		return withoutExtendedPrefix(resolved);
	}

	static bool checkPresence(const fs::path& native, bool as_directory, MayMiss missing,
			std::error_code& ec) {
		if (missing == MayMiss::Anything) return true;

		std::error_code probe;
		const bool present = isPresent(native) && !isLinkStatus(fs::symlink_status(native, probe));
		const fs::path parent = native.parent_path();
		if (present) {
			if (!as_directory || fs::is_directory(native, probe)) return true;
			ec = std::make_error_code(std::errc::not_a_directory);
			return false;
		}

		if (missing == MayMiss::LastName && fs::is_directory(parent, probe)) return true;

		const bool parent_is_file = fs::exists(parent, probe) && !fs::is_directory(parent, probe);
		ec = std::make_error_code(parent_is_file ? std::errc::not_a_directory
			: std::errc::no_such_file_or_directory);
		return false;
	}

	static bool resolveNative(Executor& exec, const std::string& path, const ResolveRules& rules,
			ResolvedPath& resolved, std::error_code& ec) {
		std::error_code absolute_ec;
		const std::string name = withoutTrailingSlashes(path);
		fs::path native = longPathSafe(fs::absolute(toNative(exec, name), absolute_ec));
		if (!rules.keep_links) native = followDanglingLinks(std::move(native));

		const bool as_directory = isSlash(path.back());
		const bool link_kept = rules.keep_links && isPresent(native) && !as_directory;
		if (!link_kept && !checkPresence(native, as_directory, rules.missing, ec)) return false;

		resolved.native = canonicalForm(native, rules);
		resolved.posix = withoutTrailingSlashes(
			exec.pathConv().toPosix(pathToUtf8(resolved.native)));
		return true;
	}

	static bool resolvePath(Executor& exec, const std::string& path, const ResolveRules& rules,
			ResolvedPath& resolved, std::error_code& ec) {
		if (path.empty()) {
			ec = std::make_error_code(std::errc::no_such_file_or_directory);
			return false;
		}

		if (!isProcPath(path)) return resolveNative(exec, path, rules, resolved, ec);

		const ProcNode node = lookupProcPath(exec.pathConv(), path, true);
		if (node.type == ProcType::Outside) {
			return resolvePath(exec, node.target, rules, resolved, ec);
		}

		if (node.type == ProcType::Missing) {
			ec = std::make_error_code(std::errc::no_such_file_or_directory);
			return false;
		}

		resolved.posix = node.canonical;
		return true;
	}

	struct RealpathOptions {
		ResolveRules rules;
		bool quiet = false;
		char terminator = '\n';
		std::string relative_to;
		std::string relative_base;
		std::vector<std::string> paths;
	};

	static const std::vector<OptDef> kRealpathOptions = {
		{ 'e',           'e', "canonicalize-existing", OptArg::None },
		{ 'L',           'L', "logical",               OptArg::None },
		{ 'm',           'm', "canonicalize-missing",  OptArg::None },
		{ 'P',           'P', "physical",              OptArg::None },
		{ 'q',           'q', "quiet",                 OptArg::None },
		{ 's',           's', "strip",                 OptArg::None },
		{ 's',           0,   "no-symlinks",           OptArg::None },
		{ 'z',           'z', "zero",                  OptArg::None },
		{ kRelativeTo,   0,   "relative-to",           OptArg::Required },
		{ kRelativeBase, 0,   "relative-base",         OptArg::Required },
	};

	static void applyRealpathOption(const OptHit& hit, RealpathOptions& options) {
		switch (hit.id) {
			case 'e':
				options.rules.missing = MayMiss::Nothing;
				break;
			case 'm':
				options.rules.missing = MayMiss::Anything;
				break;
			case 'q':
				options.quiet = true;
				break;
			case 's':
				options.rules.keep_links = true;
				break;
			case 'z':
				options.terminator = '\0';
				break;
			case kRelativeTo:
				options.relative_to = hit.value;
				break;
			case kRelativeBase:
				options.relative_base = hit.value;
				break;
			default:
				break;
		}
	}

	static bool parseRealpathArgs(const std::vector<std::string>& args, RealpathOptions& options) {
		OptScanResult scan;
		if (!scanOptions("realpath", args, kRealpathOptions, scan)) return false;

		for (const OptHit& hit : scan.hits) applyRealpathOption(hit, options);
		options.paths = std::move(scan.operands);
		if (!options.paths.empty()) return true;

		perr("realpath", "missing operand");
		return false;
	}

	static wchar_t driveOf(const fs::path& path) {
		const std::wstring root = path.root_name().wstring();
		const bool has_letter = root.size() == 2 && root[1] == L':';
		return has_letter ? static_cast<wchar_t>(std::towupper(root[0])) : L'\0';
	}

	// Empty when no relative path leads from @p base to @p target.
	static std::string relativePath(const fs::path& target, const fs::path& base) {
		if (target.empty() || base.empty() || driveOf(target) != driveOf(base)) return {};

		std::string relative = pathToUtf8(target.relative_path().lexically_relative(
			base.relative_path()));
		if (target.relative_path() == base.relative_path()) relative = ".";
		for (char& c : relative) {
			if (c == '\\') c = '/';
		}

		return relative;
	}

	static bool isBelow(const fs::path& target, const fs::path& base) {
		const std::string relative = relativePath(target, base);
		return !relative.empty() && relative != ".." && relative.compare(0, 3, "../") != 0;
	}

	struct RelativeBases {
		fs::path to;
		fs::path below;
	};

	static bool resolveBase(Executor& exec, const std::string& path, const ResolveRules& rules,
			fs::path& base) {
		ResolvedPath resolved;
		std::error_code ec;
		if (!resolvePath(exec, path, rules, resolved, ec)) {
			perr("realpath", path + ": " + posixErrorText(ec));
			return false;
		}

		base = resolved.native;
		if (rules.missing != MayMiss::Nothing || fs::is_directory(base, ec)) return true;

		perr("realpath", path + ": Not a directory");
		return false;
	}

	static bool resolveBases(Executor& exec, const RealpathOptions& options, RelativeBases& bases) {
		const std::string& to = options.relative_to.empty() ? options.relative_base
			: options.relative_to;
		if (to.empty()) return true;
		if (!resolveBase(exec, to, options.rules, bases.to)) return false;
		if (options.relative_base.empty()) return true;
		if (!resolveBase(exec, options.relative_base, options.rules, bases.below)) return false;

		if (!isBelow(bases.to, bases.below)) bases = RelativeBases();
		return true;
	}

	static std::string shownPath(const ResolvedPath& resolved, const RelativeBases& bases) {
		if (bases.to.empty()) return resolved.posix;
		if (!bases.below.empty() && !isBelow(resolved.native, bases.below)) return resolved.posix;

		const std::string relative = relativePath(resolved.native, bases.to);
		return relative.empty() ? resolved.posix : relative;
	}

	static int builtin_realpath(Executor& exec, const std::vector<std::string>& args) {
		RealpathOptions options;
		RelativeBases bases;
		if (!parseRealpathArgs(args, options)) return 1;
		if (!resolveBases(exec, options, bases)) return 1;

		int status = 0;
		for (const std::string& path : options.paths) {
			ResolvedPath resolved;
			std::error_code ec;
			if (resolvePath(exec, path, options.rules, resolved, ec)) {
				std::fprintf(cmdOut(), "%s%c", shownPath(resolved, bases).c_str(),
					options.terminator);
				continue;
			}

			const std::string shown = path.empty() ? "''" : path;
			if (!options.quiet) perr("realpath", shown + ": " + posixErrorText(ec));
			status = 1;
		}

		return status;
	}

	struct ReadlinkOptions {
		bool canonical = false;
		bool verbose = false;
		bool no_newline = false;
		char terminator = '\n';
		ResolveRules rules;
		std::vector<std::string> paths;
	};

	static const std::vector<OptDef> kReadlinkOptions = {
		{ 'e', 'e', "canonicalize-existing", OptArg::None },
		{ 'f', 'f', "canonicalize",          OptArg::None },
		{ 'm', 'm', "canonicalize-missing",  OptArg::None },
		{ 'n', 'n', "no-newline",            OptArg::None },
		{ 'q', 'q', "quiet",                 OptArg::None },
		{ 'q', 's', "silent",                OptArg::None },
		{ 'v', 'v', "verbose",               OptArg::None },
		{ 'z', 'z', "zero",                  OptArg::None },
	};

	static void applyReadlinkOption(int id, ReadlinkOptions& options) {
		switch (id) {
			case 'e':
				options.canonical = true;
				options.rules.missing = MayMiss::Nothing;
				break;
			case 'f':
				options.canonical = true;
				options.rules.missing = MayMiss::LastName;
				break;
			case 'm':
				options.canonical = true;
				options.rules.missing = MayMiss::Anything;
				break;
			case 'n':
				options.no_newline = true;
				break;
			case 'q':
				options.verbose = false;
				break;
			case 'v':
				options.verbose = true;
				break;
			case 'z':
				options.terminator = '\0';
				break;
			default:
				break;
		}
	}

	static bool parseReadlinkArgs(const std::vector<std::string>& args, ReadlinkOptions& options) {
		OptScanResult scan;
		if (!scanOptions("readlink", args, kReadlinkOptions, scan)) return false;

		for (const OptHit& hit : scan.hits) applyReadlinkOption(hit.id, options);
		options.paths = std::move(scan.operands);
		if (options.paths.empty()) {
			perr("readlink", "missing operand");
			return false;
		}

		if (options.no_newline && options.paths.size() > 1) {
			perr("readlink", "ignoring --no-newline with multiple arguments");
			options.no_newline = false;
		}

		return true;
	}

	static bool readLink(Executor& exec, const std::string& path, std::string& target,
			std::error_code& ec) {
		if (isProcPath(path)) {
			const ProcNode node = lookupProcPath(exec.pathConv(), path, false);
			if (node.type == ProcType::Outside) return readLink(exec, node.target, target, ec);

			target = node.target;
			if (node.type == ProcType::Link) return true;
			ec = std::make_error_code(node.type == ProcType::Missing
				? std::errc::no_such_file_or_directory : std::errc::invalid_argument);
			return false;
		}

		const fs::path native = longPathSafe(toNative(exec, path));
		if (!isPresent(native)) {
			ec = std::make_error_code(std::errc::no_such_file_or_directory);
			return false;
		}

		const fs::path link = fs::read_symlink(native, ec);
		if (ec) {
			ec = std::make_error_code(std::errc::invalid_argument);
			return false;
		}

		target = exec.pathConv().toPosix(pathToUtf8(link));
		return true;
	}

	static bool readlinkOne(Executor& exec, const std::string& path, const ReadlinkOptions& options,
			std::string& target, std::error_code& ec) {
		if (!options.canonical) return readLink(exec, path, target, ec);

		ResolvedPath resolved;
		if (!resolvePath(exec, path, options.rules, resolved, ec)) return false;
		target = resolved.posix;
		return true;
	}

	static int builtin_readlink(Executor& exec, const std::vector<std::string>& args) {
		ReadlinkOptions options;
		if (!parseReadlinkArgs(args, options)) return 1;

		int status = 0;
		for (const std::string& path : options.paths) {
			std::string target;
			std::error_code ec;
			if (readlinkOne(exec, path, options, target, ec)) {
				std::fputs(target.c_str(), cmdOut());
				if (!options.no_newline) std::fputc(options.terminator, cmdOut());
				continue;
			}

			if (options.verbose) perr("readlink", path + ": " + posixErrorText(ec));
			status = 1;
		}

		return status;
	}

	static std::string baseName(const std::string& path) {
		const std::string trimmed = withoutTrailingSlashes(path);
		if (trimmed.size() == 1) return isSlash(trimmed[0]) ? "/" : trimmed;

		const std::size_t slash = trimmed.find_last_of("/\\");
		return slash == std::string::npos ? trimmed : trimmed.substr(slash + 1);
	}

	static void stripSuffix(std::string& name, const std::string& suffix) {
		if (name.size() <= suffix.size()) return;
		if (name.compare(name.size() - suffix.size(), suffix.size(), suffix) != 0) return;
		name.resize(name.size() - suffix.size());
	}

	struct BasenameOptions {
		bool multiple = false;
		char terminator = '\n';
		std::string suffix;
		std::vector<std::string> names;
	};

	static const std::vector<OptDef> kBasenameOptions = {
		{ 'a', 'a', "multiple", OptArg::None },
		{ 's', 's', "suffix",   OptArg::Required },
		{ 'z', 'z', "zero",     OptArg::None },
	};

	static bool takeBasenameOperands(std::vector<std::string>& operands, BasenameOptions& options) {
		if (operands.empty()) {
			perr("basename", "missing operand");
			return false;
		}

		if (!options.multiple && operands.size() > 2) {
			perr("basename", "extra operand '" + operands[2] + "'");
			return false;
		}

		if (!options.multiple && operands.size() == 2) {
			options.suffix = operands[1];
			operands.pop_back();
		}

		options.names = std::move(operands);
		return true;
	}

	static bool parseBasenameArgs(const std::vector<std::string>& args, BasenameOptions& options) {
		OptScanResult scan;
		if (!scanOptions("basename", args, kBasenameOptions, scan, OptOrder::StopAtOperand)) {
			return false;
		}

		options.multiple = scan.has('a') || scan.has('s');
		if (scan.has('z')) options.terminator = '\0';
		for (const OptHit& hit : scan.hits) {
			if (hit.id == 's') options.suffix = hit.value;
		}

		return takeBasenameOperands(scan.operands, options);
	}

	static int builtin_basename(Executor&, const std::vector<std::string>& args) {
		BasenameOptions options;
		if (!parseBasenameArgs(args, options)) return 1;

		for (const std::string& path : options.names) {
			std::string name = baseName(path);
			stripSuffix(name, options.suffix);
			std::fprintf(cmdOut(), "%s%c", name.c_str(), options.terminator);
		}

		return 0;
	}

	static std::string dirName(const std::string& path) {
		const std::string trimmed = withoutTrailingSlashes(path);
		const std::size_t slash = trimmed.find_last_of("/\\");
		if (slash == std::string::npos) return ".";

		const std::string directory = withoutTrailingSlashes(trimmed.substr(0, slash + 1));
		return directory.size() == 1 && isSlash(directory[0]) ? "/" : directory;
	}

	static const std::vector<OptDef> kDirnameOptions = {
		{ 'z', 'z', "zero", OptArg::None },
	};

	static int builtin_dirname(Executor&, const std::vector<std::string>& args) {
		OptScanResult scan;
		if (!scanOptions("dirname", args, kDirnameOptions, scan)) return 1;
		if (scan.operands.empty()) {
			perr("dirname", "missing operand");
			return 1;
		}

		const char terminator = scan.has('z') ? '\0' : '\n';
		for (const std::string& path : scan.operands) {
			std::fprintf(cmdOut(), "%s%c", dirName(path).c_str(), terminator);
		}

		return 0;
	}

}  // namespace wbsh::paths_detail

namespace wbsh {

	void registerPathBuiltins(Executor& exec) {
		exec.registerBuiltin("realpath", paths_detail::builtin_realpath);
		exec.registerBuiltin("readlink", paths_detail::builtin_readlink);
		exec.registerBuiltin("basename", paths_detail::builtin_basename);
		exec.registerBuiltin("dirname",  paths_detail::builtin_dirname);
	}

}  // namespace wbsh
