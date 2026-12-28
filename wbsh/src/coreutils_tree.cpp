/**
 * @file coreutils_tree.cpp
 * @brief `tree`: directories drawn as an indented tree, or as JSON.
 */

#include "coreutils_internal.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "commandio.h"
#include "executor.h"
#include "filemode.h"
#include "filetimes.h"
#include "fnmatch.h"
#include "gitignore.h"
#include "interrupt.h"
#include "numparse.h"
#include "optscan.h"
#include "pathconv.h"
#include "timefmt.h"

namespace wbsh::tree_detail {

	namespace fs = std::filesystem;

	static const int kUsageError = 1;
	static const int kReadError = 2;
	static const long long kRecentSeconds = 365LL * 24 * 3600 / 2;

	enum OptId {
		kAll, kDirsOnly, kFollow, kFullPath, kLevel, kInclude, kExclude, kGitignore, kIgnoreCase,
		kMatchDirs, kPrune, kNoReport, kFileLimit, kCharset, kOutput, kAccepted, kQuote, kSize,
		kHuman, kSi, kDiskUsage, kDate, kTimeFormat, kClassify, kMode, kByVersion, kByTime,
		kUnsorted, kReverse, kDirsFirst, kFilesFirst, kSort, kNoIndent, kNoColor, kColor, kJson,
		kVersion,
	};

	static const std::vector<OptDef> kTreeOptions = {
		{ kAll,        'a', nullptr,       OptArg::None },
		{ kDirsOnly,   'd', nullptr,       OptArg::None },
		{ kFollow,     'l', nullptr,       OptArg::None },
		{ kFullPath,   'f', nullptr,       OptArg::None },
		{ kLevel,      'L', nullptr,       OptArg::Required },
		{ kInclude,    'P', nullptr,       OptArg::Required },
		{ kExclude,    'I', nullptr,       OptArg::Required },
		{ kGitignore,  0,   "gitignore",   OptArg::None },
		{ kIgnoreCase, 0,   "ignore-case", OptArg::None },
		{ kMatchDirs,  0,   "matchdirs",   OptArg::None },
		{ kPrune,      0,   "prune",       OptArg::None },
		{ kNoReport,   0,   "noreport",    OptArg::None },
		{ kFileLimit,  0,   "filelimit",   OptArg::Required },
		{ kCharset,    0,   "charset",     OptArg::Required },
		{ kOutput,     'o', nullptr,       OptArg::Required },
		{ kAccepted,   'q', nullptr,       OptArg::None },
		{ kAccepted,   'N', nullptr,       OptArg::None },
		{ kAccepted,   'A', nullptr,       OptArg::None },
		{ kAccepted,   'S', nullptr,       OptArg::None },
		{ kQuote,      'Q', nullptr,       OptArg::None },
		{ kSize,       's', nullptr,       OptArg::None },
		{ kHuman,      'h', nullptr,       OptArg::None },
		{ kSi,         0,   "si",          OptArg::None },
		{ kDiskUsage,  0,   "du",          OptArg::None },
		{ kDate,       'D', nullptr,       OptArg::None },
		{ kTimeFormat, 0,   "timefmt",     OptArg::Required },
		{ kClassify,   'F', nullptr,       OptArg::None },
		{ kMode,       'p', nullptr,       OptArg::None },
		{ kByVersion,  'v', nullptr,       OptArg::None },
		{ kByTime,     't', nullptr,       OptArg::None },
		{ kUnsorted,   'U', nullptr,       OptArg::None },
		{ kReverse,    'r', nullptr,       OptArg::None },
		{ kDirsFirst,  0,   "dirsfirst",   OptArg::None },
		{ kFilesFirst, 0,   "filesfirst",  OptArg::None },
		{ kSort,       0,   "sort",        OptArg::Required },
		{ kNoIndent,   'i', nullptr,       OptArg::None },
		{ kNoColor,    'n', nullptr,       OptArg::None },
		{ kColor,      'C', nullptr,       OptArg::None },
		{ kJson,       'J', nullptr,       OptArg::None },
		{ kVersion,    0,   "version",     OptArg::None },
	};

	enum class SortKey { Name, Version, Size, Time, None };
	enum class Grouping { Mixed, DirectoriesFirst, FilesFirst };
	enum class SizeStyle { None, Bytes, Binary, Decimal };

	struct Options {
		bool all = false;
		bool directories_only = false;
		bool follow_links = false;
		bool full_path = false;
		long long level = 0;
		std::vector<std::string> includes;
		std::vector<std::string> excludes;
		bool gitignore = false;
		bool ignore_case = false;
		bool match_directories = false;
		bool prune = false;
		bool report = true;
		long long file_limit = 0;
		bool ascii = false;
		std::string output;
		bool quote = false;
		SizeStyle size = SizeStyle::None;
		bool disk_usage = false;
		bool date = false;
		std::string time_format;
		bool classify = false;
		bool mode = false;
		SortKey sort = SortKey::Name;
		bool reverse = false;
		Grouping grouping = Grouping::Mixed;
		bool indent = true;
		bool no_color = false;
		bool color = false;
		bool json = false;
		bool version = false;
		std::vector<std::string> operands;
	};

	/// An open directory as its entries see it: the rules of its .gitignore,
	/// and through @p outer those of the directories around it.
	struct Place {
		std::shared_ptr<const Place> outer;
		std::string name;
		FileIdentity identity;
		bool has_identity = false;
		std::vector<IgnoreRule> rules;
	};

	struct Node {
		std::string name;
		std::string shown;
		fs::path native;
		bool is_directory = false;
		bool is_link = false;
		std::string target;
		std::uintmax_t size = 0;
		DateValue modified;
		unsigned mode = 0;
		std::string note;
		bool expanded = false;
		std::vector<Node> children;
	};

	struct Walk {
		Executor& exec;
		const Options& options;
		std::FILE* out = cmdOut();
		long directories = 0;
		long files = 0;
		std::uintmax_t bytes = 0;
		bool failed = false;
	};

	static bool stopped() {
		return stdoutFailed() || ctrlCPending();
	}

	static std::string lowered(std::string text) {
		for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		return text;
	}

	static void addPatterns(const std::string& list, std::vector<std::string>& patterns) {
		std::size_t start = 0;
		while (start <= list.size()) {
			std::size_t bar = list.find('|', start);
			if (bar == std::string::npos) bar = list.size();
			if (bar > start) patterns.push_back(list.substr(start, bar - start));
			start = bar + 1;
		}
	}

	static bool parsePositive(const std::string& text, const char* message, long long& value) {
		if (parseLL(text, value) && value > 0) return true;

		perr("tree", message);
		return false;
	}

	static bool parseSortKey(const std::string& text, Options& options) {
		if (text == "name") options.sort = SortKey::Name;
		else if (text == "version") options.sort = SortKey::Version;
		else if (text == "size") options.sort = SortKey::Size;
		else if (text == "mtime" || text == "ctime") options.sort = SortKey::Time;
		else if (text == "none") options.sort = SortKey::None;
		else {
			perr("tree", "sort type '" + text
				+ "' not valid, should be one of: name,version,size,mtime,ctime,none");
			return false;
		}

		return true;
	}

	static void setSizeStyle(SizeStyle style, Options& options) {
		const bool replaces = style != SizeStyle::Bytes || options.size == SizeStyle::None;
		if (replaces) options.size = style;
	}

	static bool applyListingOption(const OptHit& hit, Options& options) {
		switch (hit.id) {
			case kAll:
				options.all = true;
				return true;
			case kDirsOnly:
				options.directories_only = true;
				return true;
			case kFollow:
				options.follow_links = true;
				return true;
			case kGitignore:
				options.gitignore = true;
				return true;
			case kIgnoreCase:
				options.ignore_case = true;
				return true;
			case kMatchDirs:
				options.match_directories = true;
				return true;
			case kPrune:
				options.prune = true;
				return true;
			case kInclude:
				addPatterns(hit.value, options.includes);
				return true;
			case kExclude:
				addPatterns(hit.value, options.excludes);
				return true;
			default:
				return false;
		}
	}

	static bool applySortOption(const OptHit& hit, Options& options) {
		switch (hit.id) {
			case kByVersion:
				options.sort = SortKey::Version;
				return true;
			case kByTime:
				options.sort = SortKey::Time;
				return true;
			case kUnsorted:
				options.sort = SortKey::None;
				return true;
			case kReverse:
				options.reverse = true;
				return true;
			case kDirsFirst:
				options.grouping = Grouping::DirectoriesFirst;
				return true;
			case kFilesFirst:
				options.grouping = Grouping::FilesFirst;
				return true;
			default:
				return false;
		}
	}

	static bool applyDetailOption(const OptHit& hit, Options& options) {
		switch (hit.id) {
			case kSize:
				setSizeStyle(SizeStyle::Bytes, options);
				return true;
			case kHuman:
				setSizeStyle(SizeStyle::Binary, options);
				return true;
			case kSi:
				setSizeStyle(SizeStyle::Decimal, options);
				return true;
			case kDiskUsage:
				setSizeStyle(SizeStyle::Bytes, options);
				options.disk_usage = true;
				return true;
			case kDate:
				options.date = true;
				return true;
			case kTimeFormat:
				options.date = true;
				options.time_format = hit.value;
				return true;
			case kMode:
				options.mode = true;
				return true;
			default:
				return false;
		}
	}

	static bool applyStyleOption(const OptHit& hit, Options& options) {
		switch (hit.id) {
			case kFullPath:
				options.full_path = true;
				return true;
			case kNoReport:
				options.report = false;
				return true;
			case kCharset:
				options.ascii = lowered(hit.value).find("ascii") != std::string::npos;
				return true;
			case kOutput:
				options.output = hit.value;
				return true;
			case kQuote:
				options.quote = true;
				return true;
			case kClassify:
				options.classify = true;
				return true;
			case kNoIndent:
				options.indent = false;
				return true;
			case kNoColor:
				options.no_color = true;
				return true;
			case kColor:
				options.color = true;
				return true;
			case kJson:
				options.json = true;
				return true;
			case kVersion:
				options.version = true;
				return true;
			case kAccepted:
				return true;
			default:
				return false;
		}
	}

	static bool applyCheckedOption(const OptHit& hit, Options& options) {
		switch (hit.id) {
			case kLevel:
				return parsePositive(hit.value, "Invalid level, must be greater than 0.",
					options.level);
			case kFileLimit:
				return parsePositive(hit.value, "Invalid file limit, must be greater than 0.",
					options.file_limit);
			case kSort:
				return parseSortKey(hit.value, options);
			default:
				return applyListingOption(hit, options) || applySortOption(hit, options)
					|| applyDetailOption(hit, options) || applyStyleOption(hit, options);
		}
	}

	static bool parseOptions(const std::vector<std::string>& args, Options& options) {
		OptScanResult scan;
		if (!scanOptions("tree", args, kTreeOptions, scan)) return false;

		for (const OptHit& hit : scan.hits) {
			if (!applyCheckedOption(hit, options)) return false;
		}

		options.operands = scan.operands;
		if (options.operands.empty()) options.operands.push_back(".");
		return true;
	}

	static bool wantsColor(const Options& options) {
		if (options.color) return true;
		if (options.no_color || options.json || !options.output.empty()) return false;
		return isConsoleStream(cmdOut());
	}

	static bool matchesPattern(const Options& options, std::string pattern, std::string name,
			bool is_directory) {
		if (pattern.size() > 1 && pattern.back() == '/') {
			if (!is_directory) return false;
			pattern.pop_back();
		}

		if (options.ignore_case) {
			pattern = lowered(pattern);
			name = lowered(name);
		}

		return fnmatchFull(pattern, name);
	}

	static bool matchesAny(const Options& options, const std::vector<std::string>& patterns,
			const Node& node) {
		for (const std::string& pattern : patterns) {
			if (matchesPattern(options, pattern, node.name, node.is_directory)) return true;
		}

		return false;
	}

	static std::vector<IgnoreRule> readRules(Executor& exec, const fs::path& file) {
		std::error_code ec;
		std::vector<std::string> lines;
		if (fs::is_regular_file(file, ec)) readAllLines(exec, pathToUtf8(file), lines);
		return parseIgnoreRules(lines);
	}

	static std::shared_ptr<Place> makePlace(const Walk& walk, const std::string& name,
			const fs::path& native, std::shared_ptr<const Place> outer) {
		auto place = std::make_shared<Place>();
		place->outer = std::move(outer);
		place->name = name;
		if (walk.options.follow_links) {
			place->has_identity = queryFileIdentity(native, place->identity);
		}

		if (walk.options.gitignore) place->rules = readRules(walk.exec, native / ".gitignore");
		return place;
	}

	static bool isRepositoryRoot(const fs::path& directory) {
		std::error_code ec;
		return fs::exists(directory / ".git", ec);
	}

	static std::vector<IgnoreRule> repositoryExcludes(const Walk& walk, const fs::path& root) {
		return readRules(walk.exec, root / ".git" / "info" / "exclude");
	}

	static void addRepositoryExcludes(const Walk& walk, const fs::path& root, Place& place) {
		const std::vector<IgnoreRule> excludes = repositoryExcludes(walk, root);
		place.rules.insert(place.rules.begin(), excludes.begin(), excludes.end());
	}

	// Inside a repository the .gitignore files above the operand count too.
	static std::shared_ptr<Place> rootPlace(const Walk& walk, const Node& root) {
		std::error_code ec;
		const fs::path here = fs::absolute(root.native, ec).lexically_normal();
		std::vector<fs::path> outside;
		fs::path top = here.has_filename() ? here : here.parent_path();
		if (walk.options.gitignore) {
			while (!isRepositoryRoot(top) && top.has_relative_path()) {
				outside.push_back(top);
				top = top.parent_path();
			}
		}

		const bool in_repository = walk.options.gitignore && isRepositoryRoot(top);
		if (!in_repository) return makePlace(walk, root.name, root.native, nullptr);

		std::shared_ptr<Place> place = makePlace(walk, "", top, nullptr);
		addRepositoryExcludes(walk, top, *place);
		while (!outside.empty()) {
			const fs::path& next = outside.back();
			place = makePlace(walk, pathToUtf8(next.filename()), next, place);
			outside.pop_back();
		}

		return place;
	}

	static bool ignoredByGit(const Place& innermost, const Node& node) {
		std::string path = node.name;
		for (const Place* place = &innermost; place != nullptr; place = place->outer.get()) {
			const IgnoreVerdict verdict = ignoreVerdict(place->rules, path, node.is_directory);
			if (verdict != IgnoreVerdict::None) return verdict == IgnoreVerdict::Ignored;

			path = place->name + "/" + path;
		}

		return false;
	}

	static bool isAncestor(const Place& innermost, const fs::path& native) {
		FileIdentity identity;
		if (!queryFileIdentity(native, identity)) return false;

		for (const Place* place = &innermost; place != nullptr; place = place->outer.get()) {
			if (place->has_identity && place->identity == identity) return true;
		}

		return false;
	}

	struct Filter {
		const Options& options;
		const Place& place;
		bool include_all = false;
	};

	static bool isWanted(const Filter& filter, const Node& node) {
		const Options& options = filter.options;
		if (!options.all && node.name[0] == '.') return false;
		if (options.directories_only && !node.is_directory) return false;
		if (matchesAny(options, options.excludes, node)) return false;
		if (options.gitignore && ignoredByGit(filter.place, node)) return false;
		if (options.includes.empty() || filter.include_all || node.is_directory) return true;
		return matchesAny(options, options.includes, node);
	}

	static std::string linkTarget(const fs::path& native) {
		std::error_code ec;
		std::string target = pathToUtf8(fs::read_symlink(native, ec));
		std::replace(target.begin(), target.end(), '\\', '/');
		return target;
	}

	static bool needsMode(const Walk& walk) {
		return walk.options.mode || walk.options.classify || wantsColor(walk.options);
	}

	static void readDetails(const Walk& walk, const fs::directory_entry& entry, Node& node) {
		std::error_code ec;
		if (node.is_link) {
			node.target = linkTarget(node.native);
		} else if (!node.is_directory) {
			const std::uintmax_t size = entry.file_size(ec);
			if (!ec) node.size = size;
		}

		const fs::file_time_type modified = entry.last_write_time(ec);
		if (!ec) node.modified = dateFromFileTime(modified);
		if (!needsMode(walk)) return;

		const bool read_only = (entry.status(ec).permissions() & fs::perms::owner_write)
			== fs::perms::none;
		node.mode = node.is_link ? 0777 : filePermissions(node.native, node.is_directory, read_only);
	}

	static std::string childPath(const std::string& directory, const std::string& name) {
		return directory.empty() || directory.back() != '/' ? directory + "/" + name
			: directory + name;
	}

	static Node makeNode(const fs::directory_entry& entry, const Node& parent) {
		std::error_code ec;
		Node node;
		node.name = pathToUtf8(entry.path().filename());
		node.shown = childPath(parent.shown, node.name);
		node.native = entry.path();
		node.is_link = isLinkStatus(entry.symlink_status(ec));
		node.is_directory = entry.is_directory(ec);
		return node;
	}

	static bool readEntries(const Walk& walk, const Filter& filter, Node& directory) {
		std::error_code ec;
		fs::directory_iterator at(directory.native, ec);
		const fs::directory_iterator end;
		while (!ec && at != end && !stopped()) {
			Node node = makeNode(*at, directory);
			if (isWanted(filter, node)) {
				readDetails(walk, *at, node);
				directory.children.push_back(std::move(node));
			}

			at.increment(ec);
		}

		return !ec;
	}

	static int compareKeys(SortKey key, const Node& a, const Node& b) {
		if (key == SortKey::Version) return compareVersions(a.name, b.name);
		if (key == SortKey::Size && a.size != b.size) return a.size > b.size ? -1 : 1;
		if (key == SortKey::Time && a.modified.seconds != b.modified.seconds) {
			return a.modified.seconds < b.modified.seconds ? -1 : 1;
		}

		if (key == SortKey::Time && a.modified.nanos != b.modified.nanos) {
			return a.modified.nanos < b.modified.nanos ? -1 : 1;
		}

		return a.name.compare(b.name);
	}

	static void sortChildren(const Options& options, std::vector<Node>& children) {
		if (options.sort == SortKey::None) return;

		std::sort(children.begin(), children.end(), [&options](const Node& a, const Node& b) {
			if (options.grouping != Grouping::Mixed && a.is_directory != b.is_directory) {
				return a.is_directory == (options.grouping == Grouping::DirectoriesFirst);
			}

			const int order = compareKeys(options.sort, a, b);
			return options.reverse ? order > 0 : order < 0;
		});
	}

	static bool isOpenable(const Walk& walk, const Node& node) {
		return node.is_directory && (!node.is_link || walk.options.follow_links);
	}

	static bool overFileLimit(const Walk& walk, Node& directory) {
		const std::size_t count = directory.children.size();
		const long long limit = walk.options.file_limit;
		if (limit == 0 || count <= static_cast<unsigned long long>(limit)) return false;

		directory.children.clear();
		directory.note = std::to_string(count) + " entries exceeds filelimit, not opening dir";
		return true;
	}

	static bool readDirectory(Walk& walk, Node& directory, const Place& place) {
		const Options& options = walk.options;
		const bool include_all = options.match_directories
			&& matchesAny(options, options.includes, directory);
		if (!readEntries(walk, { options, place, include_all }, directory)) {
			directory.note = "error opening dir";
			walk.failed = true;
			return false;
		}

		return !overFileLimit(walk, directory);
	}

	static bool withinLevel(const Walk& walk, long long depth) {
		return walk.options.level == 0 || depth < walk.options.level;
	}

	static bool needsWholeTree(const Options& options) {
		return options.prune || options.disk_usage;
	}

	static bool isEmptyDirectory(const Node& node) {
		return node.is_directory && !node.is_link && node.expanded && node.children.empty();
	}

	static void expandAll(Walk& walk, Node& directory, const std::shared_ptr<const Place>& place,
			long long depth);

	static std::shared_ptr<const Place> enterDirectory(Walk& walk, Node& directory,
			const std::shared_ptr<const Place>& outer) {
		directory.expanded = true;
		if (directory.is_link && isAncestor(*outer, directory.native)) {
			directory.note = "recursive, not followed";
			return nullptr;
		}

		const std::shared_ptr<const Place> place = makePlace(walk, directory.name,
			directory.native, outer);
		return readDirectory(walk, directory, *place) ? place : nullptr;
	}

	static void settleChildren(const Walk& walk, Node& directory) {
		std::vector<Node>& children = directory.children;
		if (walk.options.prune) {
			children.erase(std::remove_if(children.begin(), children.end(), isEmptyDirectory),
				children.end());
		}

		if (walk.options.disk_usage) {
			for (const Node& child : children) directory.size += child.size;
		}
	}

	static void expandAll(Walk& walk, Node& directory, const std::shared_ptr<const Place>& place,
			long long depth) {
		for (Node& child : directory.children) {
			if (stopped()) return;
			if (!isOpenable(walk, child) || !withinLevel(walk, depth)) continue;

			const std::shared_ptr<const Place> inside = enterDirectory(walk, child, place);
			if (inside != nullptr) expandAll(walk, child, inside, depth + 1);
		}

		settleChildren(walk, directory);
	}

	static std::string humanSize(std::uintmax_t bytes, SizeStyle style) {
		const bool decimal = style == SizeStyle::Decimal;
		const char* const units = decimal ? "kMGTPE" : "KMGTPE";
		const double step = decimal ? 1000.0 : 1024.0;
		double value = static_cast<double>(bytes);
		int unit = -1;
		while (value >= step && unit < 5) {
			value /= step;
			++unit;
		}

		char text[32];
		if (unit < 0) std::snprintf(text, sizeof(text), "%4.0f", value);
		else std::snprintf(text, sizeof(text), value >= 10 ? "%3.0f%c" : "%3.1f%c", value, units[unit]);
		return text;
	}

	static std::string sizeText(std::uintmax_t bytes, SizeStyle style) {
		if (style != SizeStyle::Bytes) return humanSize(bytes, style);

		char text[32];
		std::snprintf(text, sizeof(text), "%11llu", static_cast<unsigned long long>(bytes));
		return text;
	}

	static std::string timeText(const Options& options, const DateValue& modified) {
		std::string format = options.time_format;
		if (format.empty()) {
			const long long age = static_cast<long long>(currentEpochTime()) - modified.seconds;
			format = age >= 0 && age < kRecentSeconds ? "%b %e %H:%M" : "%b %e  %Y";
		}

		return formatLocalTime(format, static_cast<std::time_t>(modified.seconds));
	}

	static std::string modeText(const Node& node) {
		static const char kLetters[] = "rwxrwxrwx";
		std::string text = node.is_link ? "l" : node.is_directory ? "d" : "-";
		for (int bit = 0; bit < 9; ++bit) {
			text.push_back((node.mode & (0400u >> bit)) != 0 ? kLetters[bit] : '-');
		}

		return text;
	}

	static std::string detailText(const Options& options, const Node& node) {
		std::vector<std::string> parts;
		if (options.mode) parts.push_back(modeText(node));
		if (options.size != SizeStyle::None) parts.push_back(sizeText(node.size, options.size));
		if (options.date) parts.push_back(timeText(options, node.modified));
		if (parts.empty()) return std::string();

		std::string text = "[";
		for (std::size_t i = 0; i < parts.size(); ++i) text += (i == 0 ? "" : " ") + parts[i];
		return text + "]  ";
	}

	static std::string classifyMark(const Node& node) {
		if (node.is_link) return std::string();
		if (node.is_directory) return node.shown == "/" ? "" : "/";
		return (node.mode & 0100u) != 0 ? "*" : "";
	}

	static std::string quoted(const Options& options, const std::string& name) {
		return options.quote ? "\"" + name + "\"" : name;
	}

	static std::string colored(const Options& options, const Node& node, const std::string& name) {
		if (!wantsColor(options)) return name;

		const char* color = nullptr;
		if (node.is_link) color = "\x1b[36;1m";
		else if (node.is_directory) color = "\x1b[34;1m";
		else if ((node.mode & 0100u) != 0) color = "\x1b[32;1m";
		return color == nullptr ? name : color + name + "\x1b[0m";
	}

	static std::string nodeLine(const Options& options, const Node& node) {
		const std::string& name = options.full_path ? node.shown : node.name;
		std::string line = detailText(options, node) + colored(options, node, quoted(options, name));
		if (options.classify) line += classifyMark(node);
		if (node.is_link) line += " -> " + quoted(options, node.target);
		if (!node.note.empty()) line += "  [" + node.note + "]";
		return line;
	}

	static void put(const Walk& walk, const std::string& text) {
		std::fwrite(text.data(), 1, text.size(), walk.out);
	}

	static void count(Walk& walk, const Node& node) {
		if (node.is_directory) ++walk.directories;
		else ++walk.files;
	}

	struct Drawing {
		const char* branch;
		const char* last_branch;
		const char* trunk;
		const char* no_trunk;
	};

	static const Drawing& drawingFor(const Options& options) {
		static const Drawing kUnicode = { "├── ", "└── ", "│\xC2\xA0\xC2\xA0 ", "    " };
		static const Drawing kAscii = { "|-- ", "`-- ", "|   ", "    " };
		static const Drawing kNone = { "", "", "", "" };
		if (!options.indent) return kNone;
		return options.ascii ? kAscii : kUnicode;
	}

	static void drawChildren(Walk& walk, Node& directory,
			const std::shared_ptr<const Place>& place, const std::string& prefix, long long depth);

	// Without --prune and --du a directory is read when its turn comes, so the
	// first lines of a large tree appear at once.
	static void drawChild(Walk& walk, Node& child, const std::shared_ptr<const Place>& place,
			const std::string& prefix, long long depth) {
		const bool opens = isOpenable(walk, child) && withinLevel(walk, depth) && !child.expanded;
		std::shared_ptr<const Place> inside = place;
		if (opens) {
			inside = enterDirectory(walk, child, place);
			sortChildren(walk.options, child.children);
		}

		count(walk, child);
		put(walk, nodeLine(walk.options, child) + "\n");
		drawChildren(walk, child, inside, prefix, depth + 1);
	}

	static void drawChildren(Walk& walk, Node& directory,
			const std::shared_ptr<const Place>& place, const std::string& prefix, long long depth) {
		const Drawing& drawing = drawingFor(walk.options);
		std::vector<Node>& children = directory.children;
		for (std::size_t i = 0; i < children.size() && !stopped(); ++i) {
			const bool last = i + 1 == children.size();
			put(walk, prefix + (last ? drawing.last_branch : drawing.branch));
			drawChild(walk, children[i], place, prefix + (last ? drawing.no_trunk : drawing.trunk),
				depth);
			children[i].children.clear();
		}
	}

	static std::string jsonText(const std::string& text) {
		std::string out = "\"";
		for (const char c : text) {
			if (static_cast<unsigned char>(c) < 0x20) {
				char escape[8];
				std::snprintf(escape, sizeof(escape), "\\u%04x", static_cast<unsigned>(c));
				out += escape;
				continue;
			}

			if (c == '"' || c == '\\') out.push_back('\\');
			out.push_back(c);
		}

		return out + "\"";
	}

	static std::string jsonFields(const Options& options, const Node& node) {
		const char* const type = node.is_link ? "link" : node.is_directory ? "directory" : "file";
		std::string text = std::string("\"type\":\"") + type + "\",\"name\":"
			+ jsonText(options.full_path ? node.shown : node.name);
		if (node.is_link) text += ",\"target\":" + jsonText(node.target);
		if (options.mode) {
			char octal[8];
			std::snprintf(octal, sizeof(octal), "%04o", node.mode);
			text += std::string(",\"mode\":\"") + octal + "\",\"prot\":\"" + modeText(node) + "\"";
		}

		if (options.size != SizeStyle::None) text += ",\"size\":" + std::to_string(node.size);
		if (options.date) text += ",\"time\":" + jsonText(timeText(options, node.modified));
		if (!node.note.empty()) text += ",\"error\":" + jsonText(node.note);
		return text;
	}

	static void writeJsonNode(Walk& walk, Node& node, const std::shared_ptr<const Place>& place,
			long long depth);

	static void writeJsonChildren(Walk& walk, Node& directory,
			const std::shared_ptr<const Place>& place, long long depth) {
		if (directory.children.empty()) return;

		put(walk, ",\"contents\":[\n");
		for (std::size_t i = 0; i < directory.children.size() && !stopped(); ++i) {
			Node& child = directory.children[i];
			std::shared_ptr<const Place> inside = place;
			if (isOpenable(walk, child) && withinLevel(walk, depth) && !child.expanded) {
				inside = enterDirectory(walk, child, place);
				sortChildren(walk.options, child.children);
			}

			count(walk, child);
			writeJsonNode(walk, child, inside, depth + 1);
			put(walk, i + 1 == directory.children.size() ? "\n" : ",\n");
			child.children.clear();
		}

		put(walk, std::string(static_cast<std::size_t>(depth) * 2, ' ') + "]");
	}

	static void writeJsonNode(Walk& walk, Node& node, const std::shared_ptr<const Place>& place,
			long long depth) {
		put(walk, std::string(static_cast<std::size_t>(depth) * 2, ' ') + "{"
			+ jsonFields(walk.options, node));
		writeJsonChildren(walk, node, place, depth);
		put(walk, "}");
	}

	static std::string withoutTrailingSlashes(std::string path) {
		while (path.size() > 1 && path.back() == '/') path.pop_back();
		return path;
	}

	static Node rootNode(Walk& walk, const std::string& operand) {
		Node root;
		root.name = withoutTrailingSlashes(operand);
		root.shown = root.name;
		root.native = toNative(walk.exec, operand);

		std::error_code ec;
		const fs::directory_entry entry(root.native, ec);
		root.is_directory = entry.is_directory(ec);
		if (entry.exists(ec)) readDetails(walk, entry, root);
		return root;
	}

	static void sortAll(const Options& options, Node& directory) {
		sortChildren(options, directory.children);
		for (Node& child : directory.children) sortAll(options, child);
	}

	static std::shared_ptr<const Place> openRoot(Walk& walk, Node& root) {
		root.expanded = true;
		if (!root.is_directory) {
			std::error_code ec;
			root.note = "error opening dir";
			if (fs::exists(root.native, ec)) ++walk.files;
			else walk.failed = true;
			return nullptr;
		}

		const std::shared_ptr<const Place> place = rootPlace(walk, root);
		const bool readable = readDirectory(walk, root, *place);
		if (!root.children.empty() || (!readable && !walk.failed)) ++walk.directories;
		if (needsWholeTree(walk.options)) expandAll(walk, root, place, 1);

		sortAll(walk.options, root);
		walk.bytes += root.size;
		return place;
	}

	static std::string plural(long count, const char* one, const char* many) {
		return std::to_string(count) + " " + (count == 1 ? one : many);
	}

	static void writeReport(const Walk& walk) {
		const Options& options = walk.options;
		std::string text = "\n";
		if (options.disk_usage) {
			text += " " + sizeText(walk.bytes, options.size);
			text += options.size == SizeStyle::Bytes ? " bytes used in " : " used in ";
		}

		text += plural(walk.directories, "directory", "directories");
		if (!options.directories_only) text += ", " + plural(walk.files, "file", "files");
		put(walk, text + "\n");
	}

	static void writeJsonReport(const Walk& walk) {
		std::string text = ",\n  {\"type\":\"report\"";
		if (walk.options.disk_usage) text += ",\"size\":" + std::to_string(walk.bytes);
		text += ",\"directories\":" + std::to_string(walk.directories);
		if (!walk.options.directories_only) text += ",\"files\":" + std::to_string(walk.files);
		put(walk, text + "}\n");
	}

	static void writeTrees(Walk& walk) {
		for (const std::string& operand : walk.options.operands) {
			if (stopped()) return;

			Node root = rootNode(walk, operand);
			const std::shared_ptr<const Place> place = openRoot(walk, root);
			put(walk, nodeLine(walk.options, root) + "\n");
			drawChildren(walk, root, place, "", 1);
		}

		if (walk.options.report) writeReport(walk);
	}

	static void writeJsonTrees(Walk& walk) {
		put(walk, "[\n");
		bool first = true;
		for (const std::string& operand : walk.options.operands) {
			if (stopped()) return;
			if (!first) put(walk, ",\n");

			Node root = rootNode(walk, operand);
			const std::shared_ptr<const Place> place = openRoot(walk, root);
			root.is_directory = true;
			writeJsonNode(walk, root, place, 1);
			put(walk, "\n");
			first = false;
		}

		if (walk.options.report) writeJsonReport(walk);
		put(walk, "]\n");
	}

	static bool openOutput(Walk& walk) {
		if (walk.options.output.empty()) return true;

		walk.out = fopenNative(walk.exec, walk.options.output, "wb");
		if (walk.out != nullptr) return true;

		perr("tree", walk.options.output + ": " + std::strerror(errno));
		return false;
	}

	static int builtin_tree(Executor& exec, const std::vector<std::string>& args) {
		Options options;
		if (!parseOptions(args, options)) return kUsageError;
		if (options.version) return showToolVersion("tree");

		Walk walk{ exec, options };
		if (!openOutput(walk)) return kUsageError;

		if (options.json) writeJsonTrees(walk);
		else writeTrees(walk);

		if (walk.out != cmdOut()) std::fclose(walk.out);
		else std::fflush(cmdOut());

		if (stdoutFailed()) return stdoutFailureStatus();
		return walk.failed ? kReadError : 0;
	}

}  // namespace wbsh::tree_detail

namespace wbsh {

	void registerTreeBuiltin(Executor& exec) {
		exec.registerBuiltin("tree", tree_detail::builtin_tree);
	}

}  // namespace wbsh
