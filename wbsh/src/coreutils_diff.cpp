/**
 * @file coreutils_diff.cpp
 * @brief `diff`: options, files and directories; the comparison itself is in
 *        diff_engine.cpp, the output formats in diff_output.cpp.
 */

#include "coreutils_internal.h"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "diff_internal.h"
#include "commandio.h"
#include "executor.h"
#include "filetimes.h"
#include "fnmatch.h"
#include "interrupt.h"
#include "numparse.h"
#include "optscan.h"
#include "pathconv.h"
#include "timefmt.h"

namespace fs = std::filesystem;

namespace wbsh::diff_detail {

	static const int kSame = 0;
	static const int kDifferent = 1;
	static const int kTrouble = 2;
	static const int kInterrupted = 130;
	static const int kDefaultContext = 3;
	static const std::size_t kBinaryProbeSize = 32768;
	static const char* const kFunctionPattern = "^[[:alpha:]$_]";

	enum OptId {
		kNormal, kUnified, kUnifiedLines, kContext, kContextLines, kSideBySide, kBrief,
		kIdentical, kWidth, kLeftColumn, kSuppressCommon, kShowFunction, kFunctionLine, kLabel,
		kExpandTabs, kInitialTab, kTabSize, kColor, kRecursive, kNewFile, kNewFileInSecond,
		kExclude, kExcludeFrom, kStartingFile, kIgnoreCase, kIgnoreTabs, kIgnoreTrailing,
		kIgnoreAmount, kIgnoreAll, kIgnoreBlankLines, kIgnoreMatching, kText, kStripCr, kMinimal,
		kNoEffect, kVersion, kDigit0,
	};

	static const std::vector<OptDef> kDiffOptions = {
		{ kNormal,           0,   "normal",                  OptArg::None },
		{ kUnified,          'u', nullptr,                   OptArg::None },
		{ kUnifiedLines,     'U', nullptr,                   OptArg::Required },
		{ kUnifiedLines,     0,   "unified",                 OptArg::Optional },
		{ kContext,          'c', nullptr,                   OptArg::None },
		{ kContextLines,     'C', nullptr,                   OptArg::Required },
		{ kContextLines,     0,   "context",                 OptArg::Optional },
		{ kSideBySide,       'y', "side-by-side",            OptArg::None },
		{ kBrief,            'q', "brief",                   OptArg::None },
		{ kIdentical,        's', "report-identical-files",  OptArg::None },
		{ kWidth,            'W', "width",                   OptArg::Required },
		{ kLeftColumn,       0,   "left-column",             OptArg::None },
		{ kSuppressCommon,   0,   "suppress-common-lines",   OptArg::None },
		{ kShowFunction,     'p', "show-c-function",         OptArg::None },
		{ kFunctionLine,     'F', "show-function-line",      OptArg::Required },
		{ kLabel,            'L', "label",                   OptArg::Required },
		{ kExpandTabs,       't', "expand-tabs",             OptArg::None },
		{ kInitialTab,       'T', "initial-tab",             OptArg::None },
		{ kTabSize,          0,   "tabsize",                 OptArg::Required },
		{ kColor,            0,   "color",                   OptArg::Optional },
		{ kRecursive,        'r', "recursive",               OptArg::None },
		{ kNewFile,          'N', "new-file",                OptArg::None },
		{ kNewFileInSecond,  'P', "unidirectional-new-file", OptArg::None },
		{ kExclude,          'x', "exclude",                 OptArg::Required },
		{ kExcludeFrom,      'X', "exclude-from",            OptArg::Required },
		{ kStartingFile,     'S', "starting-file",           OptArg::Required },
		{ kIgnoreCase,       'i', "ignore-case",             OptArg::None },
		{ kIgnoreTabs,       'E', "ignore-tab-expansion",    OptArg::None },
		{ kIgnoreTrailing,   'Z', "ignore-trailing-space",   OptArg::None },
		{ kIgnoreAmount,     'b', "ignore-space-change",     OptArg::None },
		{ kIgnoreAll,        'w', "ignore-all-space",        OptArg::None },
		{ kIgnoreBlankLines, 'B', "ignore-blank-lines",      OptArg::None },
		{ kIgnoreMatching,   'I', "ignore-matching-lines",   OptArg::Required },
		{ kText,             'a', "text",                    OptArg::None },
		{ kStripCr,          0,   "strip-trailing-cr",       OptArg::None },
		{ kMinimal,          'd', "minimal",                 OptArg::None },
		{ kNoEffect,         'H', "speed-large-files",       OptArg::None },
		{ kNoEffect,         0,   "horizon-lines",           OptArg::Required },
		{ kVersion,          0,   "version",                 OptArg::None },
		{ kDigit0 + 0,       '0', nullptr,                   OptArg::None },
		{ kDigit0 + 1,       '1', nullptr,                   OptArg::None },
		{ kDigit0 + 2,       '2', nullptr,                   OptArg::None },
		{ kDigit0 + 3,       '3', nullptr,                   OptArg::None },
		{ kDigit0 + 4,       '4', nullptr,                   OptArg::None },
		{ kDigit0 + 5,       '5', nullptr,                   OptArg::None },
		{ kDigit0 + 6,       '6', nullptr,                   OptArg::None },
		{ kDigit0 + 7,       '7', nullptr,                   OptArg::None },
		{ kDigit0 + 8,       '8', nullptr,                   OptArg::None },
		{ kDigit0 + 9,       '9', nullptr,                   OptArg::None },
	};

	struct Request {
		Options options;
		bool style_given = false;
		bool version = false;
		/// The largest N of `-U N` and `-C N`, and of the old form `-N`.
		int context = -1;
		int digits = -1;
		bool default_context = false;
		std::vector<std::string> operands;
	};

	static bool usageError(const std::string& message) {
		perr("diff", message + "\nTry 'diff --help' for more information.");
		return false;
	}

	static bool setStyle(OutputStyle style, Request& request) {
		if (request.style_given && request.options.style != style) {
			return usageError("conflicting output style options");
		}

		request.options.style = style;
		request.style_given = true;
		return true;
	}

	static bool parseWholeNumber(const std::string& text, int lowest, int& value) {
		std::size_t consumed = 0;
		int parsed = 0;
		if (!parseInt(text, parsed, 10, &consumed)) return false;
		if (consumed != text.size() || parsed < lowest) return false;

		value = parsed;
		return true;
	}

	static bool setContextStyle(OutputStyle style, const OptHit& hit, Request& request) {
		static const int kMaxContext = INT_MAX / 4;
		int context = -1;
		if (hit.has_value && !parseWholeNumber(hit.value, 0, context)) {
			return usageError("invalid context length '" + hit.value + "'");
		}

		if (!hit.has_value) request.default_context = true;
		request.context = (std::max)(request.context, (std::min)(context, kMaxContext));
		return setStyle(style, request);
	}

	// The old form of `-U N`: `-5u`, or `-5` with any context style.
	static void addDigit(int digit, Request& request) {
		static const int kMaxBeforeDigit = INT_MAX / 100;
		const int digits = (std::min)((std::max)(request.digits, 0), kMaxBeforeDigit);
		request.digits = digits * 10 + digit;
	}

	static int contextLines(const Request& request) {
		int context = request.context;
		if (context >= 0 && request.default_context) context = (std::max)(context, kDefaultContext);

		const int asked = (std::max)(context, request.digits);
		return asked < 0 ? kDefaultContext : asked;
	}

	static bool setPositive(const char* what, const std::string& text, int& value) {
		static const int kMaxColumns = INT_MAX / 4;
		if (!parseWholeNumber(text, 1, value)) {
			return usageError(std::string("invalid ") + what + " '" + text + "'");
		}

		value = (std::min)(value, kMaxColumns);
		return true;
	}

	static bool addRegex(const std::string& pattern, std::vector<PosixRegex>& regexes) {
		PosixRegex regex;
		if (!regex.compile(pattern, RegexOptions())) {
			perr("diff", pattern + ": " + regex.error());
			return false;
		}

		regexes.push_back(regex);
		return true;
	}

	static bool setColor(const OptHit& hit, Options& options) {
		const std::string when = hit.has_value ? hit.value : "auto";
		if (when != "always" && when != "auto" && when != "never") {
			return usageError("invalid color '" + when + "'");
		}

		options.color = when == "always" || (when == "auto" && isConsoleStream(cmdOut()));
		return true;
	}

	static bool addExcludesFrom(Executor& exec, const std::string& path, Options& options) {
		std::vector<std::string> patterns;
		if (!readAllLines(exec, path, patterns)) {
			perr("diff", path + ": " + std::strerror(errno));
			return false;
		}

		for (std::string& pattern : patterns) {
			if (!pattern.empty() && pattern.back() == '\r') pattern.pop_back();
			if (!pattern.empty()) options.excluded.push_back(pattern);
		}

		return true;
	}

	static bool applyFormatOption(const OptHit& hit, Request& request, bool& known) {
		Options& options = request.options;
		switch (hit.id) {
			case kNormal:
				return setStyle(OutputStyle::Normal, request);
			case kUnified:
			case kUnifiedLines:
				return setContextStyle(OutputStyle::Unified, hit, request);
			case kContext:
			case kContextLines:
				return setContextStyle(OutputStyle::Context, hit, request);
			case kSideBySide:
				return setStyle(OutputStyle::SideBySide, request);
			case kWidth:
				return setPositive("width", hit.value, options.width);
			case kTabSize:
				return setPositive("tabsize", hit.value, options.tab_size);
			case kShowFunction:
				return addRegex(kFunctionPattern, options.function_lines);
			case kFunctionLine:
				return addRegex(hit.value, options.function_lines);
			case kColor:
				return setColor(hit, options);
			case kLabel:
				options.labels.push_back(hit.value);
				if (options.labels.size() <= 2) return true;
				perr("diff", "too many file label options");
				return false;
			default:
				known = false;
				return true;
		}
	}

	static void ignoreSpace(IgnoredSpace wanted, Options& options) {
		options.ignored_space = (std::max)(options.ignored_space, wanted);
	}

	static bool applyComparisonOption(const OptHit& hit, Options& options, bool& known) {
		switch (hit.id) {
			case kIgnoreCase:
				options.ignore_case = true;
				return true;
			case kIgnoreTabs:
				options.ignore_tab_expansion = true;
				return true;
			case kIgnoreTrailing:
				ignoreSpace(IgnoredSpace::Trailing, options);
				return true;
			case kIgnoreAmount:
				ignoreSpace(IgnoredSpace::Amount, options);
				return true;
			case kIgnoreAll:
				ignoreSpace(IgnoredSpace::All, options);
				return true;
			case kIgnoreBlankLines:
				options.ignore_blank_lines = true;
				return true;
			case kIgnoreMatching:
				return addRegex(hit.value, options.ignored_lines);
			case kText:
				options.text = true;
				return true;
			case kStripCr:
				options.strip_trailing_cr = true;
				return true;
			case kMinimal:
				options.minimal = true;
				return true;
			default:
				known = false;
				return true;
		}
	}

	static bool applyRemainingOption(Executor& exec, const OptHit& hit, Request& request) {
		Options& options = request.options;
		switch (hit.id) {
			case kBrief:
				options.brief = true;
				return true;
			case kIdentical:
				options.report_identical = true;
				return true;
			case kLeftColumn:
				options.left_column = true;
				return true;
			case kSuppressCommon:
				options.suppress_common = true;
				return true;
			case kExpandTabs:
				options.expand_tabs = true;
				return true;
			case kInitialTab:
				options.initial_tab = true;
				return true;
			case kRecursive:
				options.recursive = true;
				return true;
			case kNewFile:
				options.new_file = true;
				return true;
			case kNewFileInSecond:
				options.new_file_in_second = true;
				return true;
			case kExclude:
				options.excluded.push_back(hit.value);
				return true;
			case kExcludeFrom:
				return addExcludesFrom(exec, hit.value, options);
			case kStartingFile:
				options.starting_file = hit.value;
				return true;
			case kVersion:
				request.version = true;
				return true;
			default:
				return true;
		}
	}

	static bool applyOption(Executor& exec, const OptHit& hit, Request& request) {
		if (hit.id >= kDigit0) {
			addDigit(hit.id - kDigit0, request);
			return true;
		}

		bool known = true;
		if (!applyFormatOption(hit, request, known)) return false;
		if (known) return true;

		known = true;
		if (!applyComparisonOption(hit, request.options, known)) return false;
		return known || applyRemainingOption(exec, hit, request);
	}

	// The arguments that are not operands, quoted where the shell needs it.
	static std::string switchText(const std::vector<std::string>& args,
			const std::vector<std::string>& operands) {
		std::string text;
		std::size_t next = 0;
		for (const std::string& arg : args) {
			if (next < operands.size() && arg == operands[next]) {
				++next;
				continue;
			}

			if (arg != "--") text += " " + shellQuoteForReuse(arg);
		}

		return text;
	}

	static bool checkOperands(const std::vector<std::string>& operands) {
		if (operands.size() == 2) return true;
		if (operands.size() > 2) return usageError("extra operand '" + operands[2] + "'");
		return usageError("missing operand after '"
			+ (operands.empty() ? std::string("diff") : operands[0]) + "'");
	}

	static bool parseRequest(Executor& exec, const std::vector<std::string>& args,
			Request& request) {
		OptScanResult scanned;
		if (!scanOptions("diff", args, kDiffOptions, scanned)) return false;

		for (const OptHit& hit : scanned.hits) {
			if (!applyOption(exec, hit, request)) return false;
		}

		if (!request.options.function_lines.empty() && !request.style_given) {
			request.options.style = OutputStyle::Context;
		}

		request.options.context = contextLines(request);
		request.operands = scanned.operands;
		request.options.switches = switchText(args, scanned.operands);
		return request.version || checkOperands(request.operands);
	}

	// Asking for the attributes of a process substitution's pipe would open
	// it and use up its one connection.
	static bool isStream(Executor& exec, const std::string& path) {
		return path == "-" || isDevicePath(toNative(exec, path));
	}

	static bool isDirectory(Executor& exec, const std::string& path) {
		std::error_code ec;
		return !isStream(exec, path) && fs::is_directory(toNative(exec, path), ec);
	}

	static bool readWhole(std::FILE* stream, std::string& content) {
		static const std::size_t kChunk = 1 << 18;
		std::size_t size = 0;
		for (;;) {
			content.resize(size + kChunk);
			const std::size_t got = std::fread(&content[size], 1, kChunk, stream);
			size += got;
			if (got == 0 || ctrlCPending()) break;
		}

		content.resize(size);
		return std::ferror(stream) == 0;
	}

	static void dropCarriageReturns(std::string& content) {
		std::size_t kept = 0;
		for (std::size_t i = 0; i < content.size(); ++i) {
			const bool before_newline = i + 1 < content.size() && content[i + 1] == '\n';
			if (content[i] == '\r' && before_newline) continue;

			content[kept++] = content[i];
		}

		content.resize(kept);
	}

	static bool readContent(Executor& exec, const Options& options, LineFile& file) {
		std::FILE* const stream = file.name == "-" ? cmdIn() : fopenNative(exec, file.name, "rb");
		if (stream == nullptr) return false;

		const bool ok = readWhole(stream, file.content);
		const int error = errno;
		if (stream != cmdIn()) std::fclose(stream);
		errno = error;

		if (options.strip_trailing_cr) dropCarriageReturns(file.content);
		return ok;
	}

	static bool pathExists(Executor& exec, const std::string& path) {
		std::error_code ec;
		return isStream(exec, path) || fs::exists(fs::symlink_status(toNative(exec, path), ec));
	}

	static DateValue modificationTime(Executor& exec, const std::string& path) {
		FileTimes times;
		const bool on_disk = !isStream(exec, path)
			&& readFileTimes(toNative(exec, path), true, times);
		return on_disk && times.modify.seconds > 0 ? times.modify : currentDateValue();
	}

	// With @p may_be_missing a file that is not there is an empty one from 1970.
	static bool loadFile(Executor& exec, const Options& options, bool may_be_missing,
			LineFile& file) {
		if (may_be_missing && !pathExists(exec, file.name)) return true;
		if (!readContent(exec, options, file)) {
			perr("diff", file.name + ": " + std::strerror(errno));
			return false;
		}

		file.modified = modificationTime(exec, file.name);
		return true;
	}

	static bool isBinary(const std::string& content) {
		const std::size_t length = (std::min)(content.size(), kBinaryProbeSize);
		return std::memchr(content.data(), '\0', length) != nullptr;
	}

	static bool ignoresNothing(const Options& options) {
		return options.ignored_space == IgnoredSpace::None && !options.ignore_tab_expansion
			&& !options.ignore_case && !options.ignore_blank_lines && options.ignored_lines.empty();
	}

	static int reportSame(const Options& options, const LineFile& left, const LineFile& right) {
		if (options.report_identical) {
			std::fprintf(cmdOut(), "Files %s and %s are identical\n", left.name.c_str(),
				right.name.c_str());
		}

		return kSame;
	}

	static int reportDifferent(const char* kind, const LineFile& left, const LineFile& right) {
		std::fprintf(cmdOut(), "%s %s and %s differ\n", kind, left.name.c_str(),
			right.name.c_str());
		return kDifferent;
	}

	static int compareLines(const Options& options, LineFile& left, LineFile& right,
			bool announce) {
		splitLines(left);
		splitLines(right);

		std::vector<int> left_classes;
		std::vector<int> right_classes;
		classifyLines(left, right, options, left_classes, right_classes);
		std::vector<Change> changes = findChanges(left_classes, right_classes, options.minimal);
		if (ctrlCPending()) return kInterrupted;

		const bool differs = markIgnorable(left, right, options, changes);
		if (options.brief && differs) return reportDifferent("Files", left, right);

		const bool shows_rows = options.style == OutputStyle::SideBySide && !options.brief;
		if (differs && announce) {
			std::fprintf(cmdOut(), "diff%s %s %s\n", options.switches.c_str(),
				shellQuoteForReuse(left.name).c_str(), shellQuoteForReuse(right.name).c_str());
		}

		if (differs || shows_rows) printComparison({ left, right, changes, options });
		return differs ? kDifferent : reportSame(options, left, right);
	}

	static int compareLoaded(const Options& options, LineFile& left, LineFile& right,
			bool announce) {
		const bool same_bytes = left.content == right.content;
		const bool shows_rows = options.style == OutputStyle::SideBySide && !options.brief;
		if (same_bytes && !shows_rows) return reportSame(options, left, right);
		if (options.brief && ignoresNothing(options)) return reportDifferent("Files", left, right);

		const bool binary = !options.text && (isBinary(left.content) || isBinary(right.content));
		if (binary && same_bytes) return reportSame(options, left, right);
		if (binary) {
			return reportDifferent(options.brief ? "Files" : "Binary files", left, right);
		}

		return compareLines(options, left, right, announce);
	}

	struct Pair {
		std::string left;
		std::string right;
		bool left_may_be_missing = false;
		bool right_may_be_missing = false;
		bool announce = false;
	};

	static int compareFiles(Executor& exec, const Options& options, const Pair& pair) {
		LineFile left;
		LineFile right;
		left.name = pair.left;
		right.name = pair.right;
		const bool left_read = loadFile(exec, options, pair.left_may_be_missing, left);
		if (pair.left == "-" && pair.right == "-") {
			right.content = left.content;
			right.modified = left.modified;
		} else if (!loadFile(exec, options, pair.right_may_be_missing, right)) {
			return kTrouble;
		}

		if (!left_read) return kTrouble;
		if (ctrlCPending()) return kInterrupted;
		return compareLoaded(options, left, right, pair.announce);
	}

	static bool isExcluded(const Options& options, const std::string& name) {
		for (const std::string& pattern : options.excluded) {
			if (fnmatchFull(pattern, name)) return true;
		}

		return false;
	}

	static bool addDirectoryNames(Executor& exec, const Options& options,
			const std::string& directory, std::set<std::string>& names) {
		std::error_code ec;
		fs::directory_iterator it(toNative(exec, directory), ec);
		for (const fs::directory_iterator end; !ec && it != end; it.increment(ec)) {
			const std::string name = pathToUtf8(it->path().filename());
			if (!isExcluded(options, name)) names.insert(name);
		}

		if (!ec) return true;

		perr("diff", directory + ": " + posixErrorText(ec));
		return false;
	}

	static std::string joinPath(const std::string& directory, const std::string& name) {
		if (!directory.empty() && directory.back() == '/') return directory + name;
		return directory + "/" + name;
	}

	static int reportOnlyIn(const std::string& directory, const std::string& name) {
		std::fprintf(cmdOut(), "Only in %s: %s\n", directory.c_str(), name.c_str());
		return kDifferent;
	}

	static int reportKinds(const std::string& left, bool left_is_directory,
			const std::string& right, bool right_is_directory) {
		static const char* const kDirectory = "directory";
		static const char* const kFile = "regular file";
		std::fprintf(cmdOut(), "File %s is a %s while file %s is a %s\n", left.c_str(),
			left_is_directory ? kDirectory : kFile, right.c_str(),
			right_is_directory ? kDirectory : kFile);
		return kDifferent;
	}

	static int compareDirectories(Executor& exec, const Options& options, const std::string& left,
			const std::string& right, bool top_level);

	static int compareEntry(Executor& exec, const Options& options, const std::string& left_dir,
			const std::string& right_dir, const std::string& name) {
		const std::string left = joinPath(left_dir, name);
		const std::string right = joinPath(right_dir, name);
		const bool in_left = pathExists(exec, left);
		const bool in_right = pathExists(exec, right);
		const bool left_as_empty = options.new_file || options.new_file_in_second;
		if (!in_left && !left_as_empty) return reportOnlyIn(right_dir, name);
		if (!in_right && !options.new_file) return reportOnlyIn(left_dir, name);

		const bool left_is_directory = isDirectory(exec, in_left ? left : right);
		const bool right_is_directory = isDirectory(exec, in_right ? right : left);
		if (left_is_directory != right_is_directory) {
			return reportKinds(left, left_is_directory, right, right_is_directory);
		}

		if (!left_is_directory) {
			return compareFiles(exec, options, { left, right, !in_left, !in_right, true });
		}

		if (options.recursive) return compareDirectories(exec, options, left, right, false);

		std::fprintf(cmdOut(), "Common subdirectories: %s and %s\n", left.c_str(), right.c_str());
		return kSame;
	}

	static bool isSameDirectory(Executor& exec, const std::string& left, const std::string& right) {
		FileIdentity first;
		FileIdentity second;
		return queryFileIdentity(toNative(exec, left), first)
			&& queryFileIdentity(toNative(exec, right), second) && first == second;
	}

	// A directory missing on one side counts as an empty one.
	static int compareDirectories(Executor& exec, const Options& options, const std::string& left,
			const std::string& right, bool top_level) {
		if (isSameDirectory(exec, left, right)) return kSame;

		std::set<std::string> names;
		int status = kSame;
		for (const std::string& directory : { left, right }) {
			if (!pathExists(exec, directory)) continue;
			if (!addDirectoryNames(exec, options, directory, names)) status = kTrouble;
		}

		if (top_level) names.erase(names.begin(), names.lower_bound(options.starting_file));
		for (const std::string& name : names) {
			if (stdoutFailed()) return stdoutFailureStatus();
			if (ctrlCPending()) return kInterrupted;

			status = (std::max)(status, compareEntry(exec, options, left, right, name));
		}

		return status;
	}

	static std::string baseName(const std::string& path) {
		const std::size_t end = path.find_last_not_of("/\\");
		const std::string trimmed = path.substr(0, end == std::string::npos ? 0 : end + 1);
		return trimmed.substr(trimmed.find_last_of("/\\") + 1);
	}

	static int compareOperands(Executor& exec, const Options& options, std::string left,
			std::string right) {
		const bool left_is_directory = isDirectory(exec, left);
		const bool right_is_directory = isDirectory(exec, right);
		if (left_is_directory && right_is_directory) {
			return compareDirectories(exec, options, left, right, true);
		}

		if ((left_is_directory && right == "-") || (right_is_directory && left == "-")) {
			perr("diff", "cannot compare '-' to a directory");
			return kTrouble;
		}

		if (left_is_directory) left = joinPath(left, baseName(right));
		if (right_is_directory) right = joinPath(right, baseName(left));

		const bool left_exists = pathExists(exec, left);
		const bool right_exists = pathExists(exec, right);
		const bool left_as_empty = (options.new_file || options.new_file_in_second) && right_exists;
		const bool right_as_empty = options.new_file && left_exists;
		return compareFiles(exec, options, { left, right, left_as_empty, right_as_empty, false });
	}

	static int builtin_diff(Executor& exec, const std::vector<std::string>& args) {
		Request request;
		if (!parseRequest(exec, args, request)) return kTrouble;
		if (request.version) return showToolVersion("diff");

		const int status = compareOperands(exec, request.options, request.operands[0],
			request.operands[1]);
		std::fflush(cmdOut());
		return stdoutFailed() ? stdoutFailureStatus() : status;
	}

}  // namespace wbsh::diff_detail

namespace wbsh {

	void registerDiffBuiltin(Executor& exec) {
		exec.registerBuiltin("diff", diff_detail::builtin_diff);
	}

}  // namespace wbsh
