/**
 * @file coreutils_du.cpp
 * @brief `du` and `df`: the space files take and the space volumes have left.
 *
 * Sizes are allocated bytes in whole kilobytes per file or directory, the
 * numbers Git Bash's du gives for NTFS (0 for a small directory).
 */

#include "coreutils_internal.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <filesystem>
#include <string>
#include <system_error>
#include <unordered_set>
#include <utility>
#include <vector>

#include "commandio.h"
#include "executor.h"
#include "fnmatch.h"
#include "numparse.h"
#include "optscan.h"
#include "pathconv.h"

namespace fs = std::filesystem;

namespace wbsh::du_detail {

	static const std::uintmax_t kKibibyte = 1024;
	static const std::uintmax_t kMebibyte = kKibibyte * kKibibyte;
	static const std::size_t kListingBytes = 64 * 1024;

	enum LongOption { kApparentSize = 256, kExclude, kSi };

	struct SizeStyle {
		std::uintmax_t block = kKibibyte;
		/// 1024 or 1000 for sizes such as 1.5K, 0 for counts of blocks.
		unsigned human_base = 0;
		/// The unit after each count, for `-B M` (but not `-B 1M`).
		std::string suffix;
	};

	struct DuOptions {
		bool summarize = false;
		bool all = false;
		bool apparent = false;
		bool total = false;
		bool separate = false;
		bool count_links = false;
		bool follow_operands = false;
		bool has_depth = false;
		int max_depth = 0;
		long long threshold = 0;
		char terminator = '\n';
		SizeStyle style;
		std::vector<std::string> excluded;
		std::vector<std::string> paths;
	};

	static const std::vector<OptDef> kDuOptions = {
		{ '0',           '0', "null",             OptArg::None },
		{ 'a',           'a', "all",              OptArg::None },
		{ 'b',           'b', "bytes",            OptArg::None },
		{ 'B',           'B', "block-size",       OptArg::Required },
		{ 'c',           'c', "total",            OptArg::None },
		{ 'd',           'd', "max-depth",        OptArg::Required },
		{ 'D',           'D', "dereference-args", OptArg::None },
		{ 'D',           'H', nullptr,            OptArg::None },
		{ 'h',           'h', "human-readable",   OptArg::None },
		{ 'k',           'k', nullptr,            OptArg::None },
		{ 'l',           'l', "count-links",      OptArg::None },
		{ 'm',           'm', nullptr,            OptArg::None },
		{ 'P',           'P', "no-dereference",   OptArg::None },
		{ 's',           's', "summarize",        OptArg::None },
		{ 'S',           'S', "separate-dirs",    OptArg::None },
		{ 't',           't', "threshold",        OptArg::Required },
		{ 'x',           'x', "one-file-system",  OptArg::None },
		{ kApparentSize, 0,   "apparent-size",    OptArg::None },
		{ kExclude,      0,   "exclude",          OptArg::Required },
		{ kSi,           0,   "si",               OptArg::None },
	};

	// GNU rounds sizes up, so that a file never looks smaller than it is.
	static std::uintmax_t divideUp(std::uintmax_t value, std::uintmax_t divisor) {
		return value / divisor + (value % divisor != 0 ? 1 : 0);
	}

	static std::string humanSize(std::uintmax_t bytes, unsigned base) {
		static const char kBinaryUnits[] = "KMGTPE";
		static const char kDecimalUnits[] = "kMGTPE";
		const char* const units = base == 1000 ? kDecimalUnits : kBinaryUnits;
		if (bytes < base) return std::to_string(bytes);

		std::uintmax_t unit = base;
		std::size_t index = 0;
		while (index + 2 < sizeof(kBinaryUnits) && divideUp(bytes, unit) >= base) {
			unit *= base;
			++index;
		}

		const std::uintmax_t tenths = bytes / unit * 10 + divideUp(bytes % unit * 10, unit);
		if (tenths >= 100) return std::to_string(divideUp(bytes, unit)) + units[index];
		return std::to_string(tenths / 10) + "." + std::to_string(tenths % 10) + units[index];
	}

	static std::string formatSize(std::uintmax_t bytes, const SizeStyle& style) {
		if (style.human_base != 0) return humanSize(bytes, style.human_base);
		return std::to_string(divideUp(bytes, style.block)) + style.suffix;
	}

	static void setBlock(SizeStyle& style, std::uintmax_t block) {
		style.block = block;
		style.human_base = 0;
		style.suffix.clear();
	}

	static bool setBlockText(const char* tool, SizeStyle& style, const std::string& text) {
		const bool has_count = !text.empty() && text[0] >= '0' && text[0] <= '9';
		unsigned long long block = 0;
		if (!parseByteSize(has_count ? text : "1" + text, block) || block == 0) {
			perr(tool, "invalid --block-size argument '" + text + "'");
			return false;
		}

		setBlock(style, block);
		if (!has_count) style.suffix = text;
		return true;
	}

	// The options du and df share.
	static bool applySizeOption(const char* tool, const OptHit& hit, SizeStyle& style) {
		switch (hit.id) {
			case 'h':
				style.human_base = 1024;
				break;
			case kSi:
				style.human_base = 1000;
				break;
			case 'k':
				setBlock(style, kKibibyte);
				break;
			case 'm':
				setBlock(style, kMebibyte);
				break;
			case 'B':
				return setBlockText(tool, style, hit.value);
			default:
				break;
		}

		return true;
	}

	static bool setMaxDepth(DuOptions& options, const std::string& text) {
		std::size_t used = 0;
		options.has_depth = true;
		if (parseInt(text, options.max_depth, 10, &used) && used == text.size()
			&& options.max_depth >= 0) {
			return true;
		}

		perr("du", "invalid maximum depth '" + text + "'");
		return false;
	}

	static bool setThreshold(DuOptions& options, const std::string& text) {
		const bool negative = !text.empty() && text[0] == '-';
		unsigned long long size = 0;
		if (!parseByteSize(negative ? text.substr(1) : text, size) || (negative && size == 0)) {
			perr("du", "invalid --threshold argument '" + text + "'");
			return false;
		}

		options.threshold = static_cast<long long>(size);
		if (negative) options.threshold = -options.threshold;
		return true;
	}

	static bool applyDuOption(const OptHit& hit, DuOptions& options) {
		switch (hit.id) {
			case '0':
				options.terminator = '\0';
				break;
			case 'a':
				options.all = true;
				break;
			case 'b':
				options.apparent = true;
				setBlock(options.style, 1);
				break;
			case 'c':
				options.total = true;
				break;
			case 'd':
				return setMaxDepth(options, hit.value);
			case 'D':
				options.follow_operands = true;
				break;
			case 'l':
				options.count_links = true;
				break;
			case 'P':
				options.follow_operands = false;
				break;
			case 's':
				options.summarize = true;
				break;
			case 'S':
				options.separate = true;
				break;
			case 't':
				return setThreshold(options, hit.value);
			case kApparentSize:
				options.apparent = true;
				break;
			case kExclude:
				options.excluded.push_back(hit.value);
				break;
			default:
				return applySizeOption("du", hit, options.style);
		}

		return true;
	}

	static bool checkSummarize(DuOptions& options) {
		if (!options.summarize) return true;
		if (options.all) {
			perr("du", "cannot both summarize and show all entries");
			return false;
		}

		if (options.has_depth && options.max_depth != 0) {
			perr("du", "summarizing conflicts with --max-depth="
				+ std::to_string(options.max_depth));
			return false;
		}

		options.has_depth = true;
		return true;
	}

	static bool parseDuArgs(const std::vector<std::string>& args, DuOptions& options) {
		OptScanResult scan;
		if (!scanOptions("du", args, kDuOptions, scan)) return false;

		for (const OptHit& hit : scan.hits) {
			if (!applyDuOption(hit, options)) return false;
		}

		options.paths = std::move(scan.operands);
		if (options.paths.empty()) options.paths.push_back(".");
		return checkSummarize(options);
	}

	struct Entry {
		std::wstring name;
		std::uintmax_t size = 0;
		std::uintmax_t allocated = 0;
		std::uint64_t index = 0;
		bool is_directory = false;
	};

	struct IdentityHash {
		std::size_t operator()(const FileIdentity& identity) const {
			return std::hash<std::uint64_t>()(identity.index ^ (identity.volume << 32));
		}
	};

	struct Walk {
		const DuOptions& options;
		std::unordered_set<FileIdentity, IdentityHash> seen;
		std::uintmax_t total = 0;
		bool failed = false;
	};

	struct Place {
		fs::path native;
		std::string shown;
		std::uint64_t volume = 0;
		int depth = 0;
	};

	static bool isLinkEntry(DWORD attributes, DWORD reparse_tag) {
		return (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0
			&& IsReparseTagNameSurrogate(reparse_tag);
	}

	static void addListed(const FILE_ID_BOTH_DIR_INFO& info, std::vector<Entry>& entries) {
		Entry entry;
		entry.name.assign(info.FileName, info.FileNameLength / sizeof(wchar_t));
		if (entry.name == L"." || entry.name == L"..") return;

		const bool link = isLinkEntry(info.FileAttributes, info.EaSize);
		entry.is_directory = !link && (info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
		if (!link && !entry.is_directory) {
			entry.size = static_cast<std::uintmax_t>(info.EndOfFile.QuadPart);
			entry.allocated = static_cast<std::uintmax_t>(info.AllocationSize.QuadPart);
		}

		entry.index = static_cast<std::uint64_t>(info.FileId.QuadPart);
		entries.push_back(std::move(entry));
	}

	static void addBuffer(const unsigned char* buffer, std::vector<Entry>& entries) {
		for (;;) {
			const auto* info = reinterpret_cast<const FILE_ID_BOTH_DIR_INFO*>(buffer);
			addListed(*info, entries);
			if (info->NextEntryOffset == 0) return;
			buffer += info->NextEntryOffset;
		}
	}

	// One call returns the sizes, allocation and file IDs of many entries, so
	// no file has to be opened. False when the file system does not offer it.
	static bool listWithIds(HANDLE directory, std::vector<Entry>& entries) {
		std::vector<std::uint64_t> storage(kListingBytes / sizeof(std::uint64_t));
		const auto* buffer = reinterpret_cast<const unsigned char*>(storage.data());
		while (::GetFileInformationByHandleEx(directory, FileIdBothDirectoryInfo, storage.data(),
			static_cast<DWORD>(kListingBytes)) != 0) {
			addBuffer(buffer, entries);
		}

		return ::GetLastError() == ERROR_NO_MORE_FILES;
	}

	static bool listPlainly(const fs::path& native, std::vector<Entry>& entries,
			std::error_code& ec) {
		entries.clear();
		for (fs::directory_iterator it(native, ec), end; !ec && it != end; it.increment(ec)) {
			std::error_code entry_ec;
			Entry entry;
			entry.name = it->path().filename().wstring();
			const fs::file_status status = it->symlink_status(entry_ec);
			entry.is_directory = fs::is_directory(status);
			if (fs::is_regular_file(status)) entry.size = it->file_size(entry_ec);
			entry.allocated = entry.size;
			entries.push_back(std::move(entry));
		}

		return !ec;
	}

	static std::uintmax_t allocatedBytes(HANDLE file) {
		FILE_STANDARD_INFO info{};
		const BOOL got = ::GetFileInformationByHandleEx(file, FileStandardInfo, &info,
			sizeof(info));
		return got == 0 ? 0 : static_cast<std::uintmax_t>(info.AllocationSize.QuadPart);
	}

	static bool listDirectory(const fs::path& native, std::vector<Entry>& entries,
			std::uintmax_t& own_bytes, std::error_code& ec) {
		const HANDLE directory = ::CreateFileW(native.c_str(), FILE_LIST_DIRECTORY,
			FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
			FILE_FLAG_BACKUP_SEMANTICS, nullptr);
		if (directory == INVALID_HANDLE_VALUE) {
			ec.assign(static_cast<int>(::GetLastError()), std::system_category());
			return false;
		}

		own_bytes = allocatedBytes(directory);
		const bool listed = listWithIds(directory, entries);
		::CloseHandle(directory);
		return listed || listPlainly(native, entries, ec);
	}

	static std::uintmax_t countedBytes(std::uintmax_t size, std::uintmax_t allocated,
			const DuOptions& options) {
		if (options.apparent) return size;
		return divideUp(allocated, kKibibyte) * kKibibyte;
	}

	static bool passesThreshold(std::uintmax_t bytes, long long threshold) {
		if (threshold >= 0) return bytes >= static_cast<std::uintmax_t>(threshold);
		return bytes <= static_cast<std::uintmax_t>(-threshold);
	}

	static void printEntry(const DuOptions& options, std::uintmax_t bytes, const Place& place) {
		if (options.has_depth && place.depth > options.max_depth) return;
		if (!passesThreshold(bytes, options.threshold)) return;

		std::fprintf(cmdOut(), "%s\t%s%c", formatSize(bytes, options.style).c_str(),
			place.shown.c_str(),
			options.terminator);
	}

	static bool isExcluded(const std::string& name, const DuOptions& options) {
		for (const std::string& pattern : options.excluded) {
			if (fnmatchFull(pattern, name)) return true;
		}

		return false;
	}

	// A file reached by a second name, or through a second operand, is counted
	// once. File systems without file IDs report 0 for all of them.
	static bool alreadyCounted(Walk& walk, std::uint64_t volume, std::uint64_t index) {
		if (walk.options.count_links || index == 0) return false;
		return !walk.seen.insert({ volume, index }).second;
	}

	static Place childOf(const Place& parent, const std::wstring& name) {
		Place child;
		child.native = longPathSafe(parent.native / name);
		child.shown = parent.shown;
		if (child.shown.empty() || child.shown.back() != '/') child.shown.push_back('/');
		child.shown += wideToUtf8(name);
		child.volume = parent.volume;
		child.depth = parent.depth + 1;
		return child;
	}

	static std::uintmax_t measureDirectory(Walk& walk, const Place& place);

	static std::uintmax_t measureChild(Walk& walk, const Place& parent, const Entry& entry) {
		if (alreadyCounted(walk, parent.volume, entry.index)) return 0;
		if (entry.is_directory) return measureDirectory(walk, childOf(parent, entry.name));

		const std::uintmax_t bytes = countedBytes(entry.size, entry.allocated, walk.options);
		if (walk.options.all) printEntry(walk.options, bytes, childOf(parent, entry.name));
		return bytes;
	}

	static std::uintmax_t measureDirectory(Walk& walk, const Place& place) {
		std::vector<Entry> entries;
		std::error_code ec;
		std::uintmax_t own_bytes = 0;
		if (!listDirectory(place.native, entries, own_bytes, ec)) {
			perr("du", "cannot read directory '" + place.shown + "': " + posixErrorText(ec));
			walk.failed = true;
		}

		std::uintmax_t files = countedBytes(0, own_bytes, walk.options);
		std::uintmax_t tree = files;
		for (const Entry& entry : entries) {
			if (stdoutFailed()) return tree;
			if (isExcluded(wideToUtf8(entry.name), walk.options)) continue;

			const std::uintmax_t bytes = measureChild(walk, place, entry);
			tree += bytes;
			if (!entry.is_directory) files += bytes;
		}

		printEntry(walk.options, walk.options.separate ? files : tree, place);
		return tree;
	}

	static bool queryAllocation(const fs::path& native, Entry& entry) {
		const HANDLE file = ::CreateFileW(native.c_str(), FILE_READ_ATTRIBUTES,
			FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
			FILE_FLAG_BACKUP_SEMANTICS, nullptr);
		if (file == INVALID_HANDLE_VALUE) return false;

		FILE_STANDARD_INFO info{};
		const BOOL got = ::GetFileInformationByHandleEx(file, FileStandardInfo, &info,
			sizeof(info));
		::CloseHandle(file);
		if (got == 0) return false;

		entry.size = static_cast<std::uintmax_t>(info.EndOfFile.QuadPart);
		entry.allocated = static_cast<std::uintmax_t>(info.AllocationSize.QuadPart);
		return true;
	}

	static bool followsOperand(const std::string& path, const DuOptions& options) {
		return options.follow_operands || path.back() == '/' || path.back() == '\\';
	}

	static bool findOperand(Executor& exec, const std::string& path, Place& place,
			fs::file_status& status) {
		place.native = longPathSafe(withImplicitExe(toNative(exec, path)));
		place.shown = path;

		std::error_code ec;
		status = fs::symlink_status(place.native, ec);
		if (status.type() != fs::file_type::not_found && !ec) return true;

		if (!ec) ec = std::make_error_code(std::errc::no_such_file_or_directory);
		perr("du", "cannot access '" + path + "': " + posixErrorText(ec));
		return false;
	}

	static std::uintmax_t measureOperand(Walk& walk, const Place& place, bool is_directory,
			bool is_link) {
		if (is_directory) return measureDirectory(walk, place);

		Entry entry;
		if (!is_link) queryAllocation(place.native, entry);
		const std::uintmax_t bytes = countedBytes(entry.size, entry.allocated, walk.options);
		printEntry(walk.options, bytes, place);
		return bytes;
	}

	static void duOperand(Executor& exec, Walk& walk, const std::string& path) {
		Place place;
		fs::file_status status;
		if (path.empty() || !findOperand(exec, path, place, status)) {
			if (path.empty()) perr("du", "invalid zero-length file name");
			walk.failed = true;
			return;
		}

		std::error_code ec;
		const bool link = isLinkStatus(status) && !followsOperand(path, walk.options);
		const bool directory = !link && fs::is_directory(place.native, ec);

		FileIdentity identity;
		if (!link && queryFileIdentity(place.native, identity)) place.volume = identity.volume;
		if (alreadyCounted(walk, identity.volume, identity.index)) return;

		walk.total += measureOperand(walk, place, directory, link);
	}

	static int builtin_du(Executor& exec, const std::vector<std::string>& args) {
		DuOptions options;
		if (!parseDuArgs(args, options)) return 1;

		Walk walk{ options, {}, 0, false };
		for (const std::string& path : options.paths) {
			if (stdoutFailed()) break;
			duOperand(exec, walk, path);
		}

		if (stdoutFailed()) return stdoutFailureStatus();
		if (options.total) {
			std::fprintf(cmdOut(), "%s\ttotal%c", formatSize(walk.total, options.style).c_str(),
				options.terminator);
		}

		std::fflush(cmdOut());
		if (stdoutFailed()) return stdoutFailureStatus();
		return walk.failed ? 1 : 0;
	}

	struct DfOptions {
		SizeStyle style;
		bool show_type = false;
		std::vector<std::string> paths;
	};

	static const std::vector<OptDef> kDfOptions = {
		{ 'a', 'a', "all",            OptArg::None },
		{ 'B', 'B', "block-size",     OptArg::Required },
		{ 'h', 'h', "human-readable", OptArg::None },
		{ kSi, 'H', "si",             OptArg::None },
		{ 'k', 'k', nullptr,          OptArg::None },
		{ 'l', 'l', "local",          OptArg::None },
		{ 'm', 'm', nullptr,          OptArg::None },
		{ 'P', 'P', "portability",    OptArg::None },
		{ 'T', 'T', "print-type",     OptArg::None },
	};

	static bool parseDfArgs(const std::vector<std::string>& args, DfOptions& options) {
		OptScanResult scan;
		if (!scanOptions("df", args, kDfOptions, scan)) return false;

		for (const OptHit& hit : scan.hits) {
			if (!applySizeOption("df", hit, options.style)) return false;
		}

		options.show_type = scan.has('T');
		options.paths = std::move(scan.operands);
		return true;
	}

	static std::vector<std::wstring> driveRoots() {
		std::vector<std::wstring> roots;
		const DWORD mask = ::GetLogicalDrives();
		for (int i = 0; i < 26; ++i) {
			if ((mask & (1u << i)) == 0) continue;
			roots.push_back(std::wstring(1, static_cast<wchar_t>(L'A' + i)) + L":\\");
		}

		return roots;
	}

	static bool volumeOf(Executor& exec, const std::string& path, std::wstring& root) {
		const fs::path native = withImplicitExe(toNative(exec, path));
		std::error_code ec;
		if (!fs::exists(native, ec)) {
			if (!ec) ec = std::make_error_code(std::errc::no_such_file_or_directory);
			perr("df", path + ": " + posixErrorText(ec));
			return false;
		}

		const std::wstring full = fs::absolute(native, ec).wstring();
		root.assign(full.size() + 2, L'\0');
		if (::GetVolumePathNameW(full.c_str(), root.data(), static_cast<DWORD>(root.size())) == 0) {
			perr("df", path + ": cannot find its volume");
			return false;
		}

		root.resize(std::wcslen(root.c_str()));
		return true;
	}

	static std::string volumeType(const std::wstring& root) {
		wchar_t name[MAX_PATH + 1] = {};
		const BOOL got = ::GetVolumeInformationW(root.c_str(), nullptr, 0, nullptr, nullptr,
			nullptr, name, MAX_PATH + 1);
		return got == 0 ? "-" : wideToUtf8(name);
	}

	static std::string blockHeading(const SizeStyle& style) {
		if (style.human_base != 0) return "Size";
		if (!style.suffix.empty()) return "1" + style.suffix + "-blocks";

		const bool mebibytes = style.block % kMebibyte == 0;
		if (!mebibytes && style.block % kKibibyte != 0) return std::to_string(style.block) + "B-blocks";
		return std::to_string(style.block / (mebibytes ? kMebibyte : kKibibyte))
			+ (mebibytes ? "M-blocks" : "K-blocks");
	}

	static void printDfLine(const DfOptions& options, const std::string (&cells)[6],
			const std::string& type) {
		std::fprintf(cmdOut(), "%-20s ", cells[0].c_str());
		if (options.show_type) std::fprintf(cmdOut(), "%-8s ", type.c_str());
		std::fprintf(cmdOut(), "%12s %12s %12s %5s %s\n", cells[1].c_str(), cells[2].c_str(),
			cells[3].c_str(), cells[4].c_str(), cells[5].c_str());
	}

	static bool printVolume(const DfOptions& options, const std::wstring& root) {
		ULARGE_INTEGER available{};
		ULARGE_INTEGER total{};
		if (::GetDiskFreeSpaceExW(root.c_str(), &available, &total, nullptr) == 0) return false;

		const std::uintmax_t size = total.QuadPart;
		const std::uintmax_t left = available.QuadPart;
		const std::uintmax_t used = size > left ? size - left : 0;
		const std::uintmax_t percent = size == 0 ? 0 : used * 100 / size;

		const std::string name = wideToUtf8(root);
		const std::string cells[6] = { name, formatSize(size, options.style),
			formatSize(used, options.style), formatSize(left, options.style),
			std::to_string(percent) + "%", name };
		printDfLine(options, cells, volumeType(root));
		return true;
	}

	static int builtin_df(Executor& exec, const std::vector<std::string>& args) {
		DfOptions options;
		if (!parseDfArgs(args, options)) return 1;

		int status = 0;
		std::vector<std::wstring> roots;
		if (options.paths.empty()) roots = driveRoots();
		for (const std::string& path : options.paths) {
			std::wstring root;
			if (volumeOf(exec, path, root)) roots.push_back(root);
			else                            status = 1;
		}

		if (roots.empty()) return status;

		const char* const available = options.style.human_base != 0 ? "Avail" : "Available";
		const std::string cells[6] = { "Filesystem", blockHeading(options.style), "Used", available,
			"Use%", "Mounted on" };
		printDfLine(options, cells, "Type");
		for (const std::wstring& root : roots) {
			if (!printVolume(options, root)) status = 1;
		}

		return status;
	}

}  // namespace wbsh::du_detail

namespace wbsh {

	void registerDiskUsageBuiltins(Executor& exec) {
		exec.registerBuiltin("du", du_detail::builtin_du);
		exec.registerBuiltin("df", du_detail::builtin_df);
	}

}  // namespace wbsh
