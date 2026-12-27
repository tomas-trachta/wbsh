/**
 * @file coreutils_archive.cpp
 * @brief `zip`: make and update zip archives. A new archive is written
 *        beside the old one and takes its place only once it is complete.
 */

#include "coreutils_internal.h"

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#endif

#include <fcntl.h>
#include <io.h>

#include <algorithm>
#include <cerrno>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <map>
#include <string>
#include <system_error>
#include <vector>

#include "archivepath.h"
#include "bytestream.h"
#include "commandio.h"
#include "executor.h"
#include "filemode.h"
#include "filetimes.h"
#include "fnmatch.h"
#include "interrupt.h"
#include "optscan.h"
#include "pathconv.h"
#include "zipentry.h"
#include "zipformat.h"

namespace fs = std::filesystem;

namespace wbsh::zip_detail {

	static const int kOk = 0;
	static const int kBadArchive = 3;
	static const int kTestFailed = 8;
	static const int kInterrupted = 9;
	static const int kNothingToDo = 12;
	static const int kWriteFailed = 14;
	static const int kCreateFailed = 15;
	static const int kBadUsage = 16;
	static const int kOpenFailed = 18;

	static const int kDefaultLevel = 6;
	static const char* const kPackedSuffixes = ".Z:.zip:.zoo:.arc:.lzh:.arj";

	// "Made by": Unix, so that the mode bits count, and format version 3.0.
	static const std::uint16_t kMadeByUnix = (3u << 8) | 30u;
	static const std::uint16_t kVersionStored = 10;
	static const std::uint16_t kVersionDeflated = 20;
	static const std::uint32_t kUnixRegular = 0100000;
	static const std::uint32_t kUnixDirectory = 0040000;
	static const std::uint32_t kDosReadOnly = 0x01;
	static const std::uint32_t kDosDirectory = 0x10;

	// Compressed data can be a little larger than its input.
	static const std::uint64_t kZip64From = 0xF0000000u;

	enum class Action { Add, Update, Freshen, Delete };

	enum OptId {
		kRecurse, kQuiet, kVerbose, kLevel0, kLevel1, kLevel2, kLevel3, kLevel4, kLevel5, kLevel6,
		kLevel7, kLevel8, kLevel9, kExclude, kInclude, kJunk, kNoDirectories, kUpdate, kFreshen,
		kDelete, kMove, kTest, kNamesFromInput, kNoExtra, kOutput, kStoreSuffixes, kVersion,
		kNoEffect,
	};

	static const std::vector<OptDef> kZipOptions = {
		{ kRecurse,        'r', "recurse-paths",  OptArg::None },
		{ kQuiet,          'q', "quiet",          OptArg::None },
		{ kVerbose,        'v', "verbose",        OptArg::None },
		{ kLevel0,         '0', "store",          OptArg::None },
		{ kLevel1,         '1', "compress-1",     OptArg::None },
		{ kLevel2,         '2', "compress-2",     OptArg::None },
		{ kLevel3,         '3', "compress-3",     OptArg::None },
		{ kLevel4,         '4', "compress-4",     OptArg::None },
		{ kLevel5,         '5', "compress-5",     OptArg::None },
		{ kLevel6,         '6', "compress-6",     OptArg::None },
		{ kLevel7,         '7', "compress-7",     OptArg::None },
		{ kLevel8,         '8', "compress-8",     OptArg::None },
		{ kLevel9,         '9', "compress-9",     OptArg::None },
		{ kExclude,        'x', "exclude",        OptArg::Required },
		{ kInclude,        'i', "include",        OptArg::Required },
		{ kJunk,           'j', "junk-paths",     OptArg::None },
		{ kNoDirectories,  'D', "no-dir-entries", OptArg::None },
		{ kUpdate,         'u', "update",         OptArg::None },
		{ kFreshen,        'f', "freshen",        OptArg::None },
		{ kDelete,         'd', "delete",         OptArg::None },
		{ kMove,           'm', "move",           OptArg::None },
		{ kTest,           'T', "test",           OptArg::None },
		{ kNamesFromInput, '@', "names-stdin",    OptArg::None },
		{ kNoExtra,        'X', "no-extra",       OptArg::None },
		{ kOutput,         'O', "output-file",    OptArg::Required },
		{ kStoreSuffixes,  'n', "suffixes",       OptArg::Required },
		{ kVersion,        0,   "version",        OptArg::None },
		{ kNoEffect,       'S', "system-hidden",  OptArg::None },
		{ kNoEffect,       'g', "grow",           OptArg::None },
	};

	struct Options {
		Action action = Action::Add;
		int level = kDefaultLevel;
		bool recurse = false;
		bool quiet = false;
		bool verbose = false;
		bool junk_paths = false;
		bool directories = true;
		bool move = false;
		bool test = false;
		bool extra_times = true;
		bool names_from_input = false;
		bool version = false;
		std::string store_suffixes = kPackedSuffixes;
		std::string archive;
		std::string output;
		std::vector<std::string> inputs;
		std::vector<std::string> excluded;
		std::vector<std::string> included;
	};

	/// A file or directory to go into the archive.
	struct Input {
		std::string path;
		std::string name;
		fs::path native;
		std::uint64_t size = 0;
		long long modified = 0;
		std::uint32_t attributes = 0;
		bool directory = false;
		bool from_stdin = false;
		bool written = false;
	};

	/// What becomes of one entry of the new archive.
	struct Step {
		ZipEntry entry;
		bool existing = false;
		bool removed = false;
		Input* input = nullptr;
	};

	struct Session {
		Executor& exec;
		Options options;
		std::FILE* messages = cmdOut();
		int status = kOk;
		std::FILE* old_file = nullptr;
		ZipDirectory old_directory;
		std::vector<Input> inputs;
		std::vector<FileIdentity> open_directories;
		FileIdentity archive_identity;
		bool archive_exists = false;
		std::uint64_t total_in = 0;
		std::uint64_t total_out = 0;
	};

	// Keeps messages and the list of files in order when both go to one place.
	static void complain(const std::string& message) {
		std::fflush(cmdOut());
		perr("zip", message);
	}

	static bool isOptionLevel(int id) {
		return id >= kLevel0 && id <= kLevel9;
	}

	static void applyOption(const OptHit& hit, Options& options) {
		if (isOptionLevel(hit.id)) {
			options.level = hit.id - kLevel0;
			return;
		}

		switch (hit.id) {
			case kRecurse:
				options.recurse = true;
				break;
			case kQuiet:
				options.quiet = true;
				break;
			case kVerbose:
				options.verbose = true;
				break;
			case kExclude:
				options.excluded.push_back(hit.value);
				break;
			case kInclude:
				options.included.push_back(hit.value);
				break;
			case kJunk:
				options.junk_paths = true;
				break;
			case kNoDirectories:
				options.directories = false;
				break;
			case kUpdate:
				options.action = Action::Update;
				break;
			case kFreshen:
				options.action = Action::Freshen;
				break;
			case kDelete:
				options.action = Action::Delete;
				break;
			case kMove:
				options.move = true;
				break;
			case kTest:
				options.test = true;
				break;
			case kNamesFromInput:
				options.names_from_input = true;
				break;
			case kNoExtra:
				options.extra_times = false;
				break;
			case kOutput:
				options.output = hit.value;
				break;
			case kStoreSuffixes:
				options.store_suffixes = hit.value;
				break;
			case kVersion:
				options.version = true;
				break;
			default:
				break;
		}
	}

	static std::string baseName(const std::string& path) {
		return path.substr(path.find_last_of("/\\") + 1);
	}

	static std::string archiveName(const std::string& given) {
		const bool complete = given == "-" || baseName(given).find('.') != std::string::npos;
		return complete ? given : given + ".zip";
	}

	static bool parseOptions(const std::vector<std::string>& args, Options& options) {
		OptScanResult scanned;
		if (!scanOptions("zip", withRepeatedListOptions(args, "xi", "On"), kZipOptions, scanned)) {
			return false;
		}

		for (const OptHit& hit : scanned.hits) applyOption(hit, options);
		if (options.version) return true;
		if (scanned.operands.empty()) {
			complain("missing archive name");
			return false;
		}

		options.archive = archiveName(scanned.operands[0]);
		options.output = options.output.empty() ? options.archive : archiveName(options.output);
		options.inputs.assign(scanned.operands.begin() + 1, scanned.operands.end());
		return true;
	}

	static void readNamesFromInput(Options& options) {
		std::string line;
		int c = 0;
		while ((c = std::fgetc(cmdIn())) != EOF) {
			if (c != '\n') {
				line.push_back(static_cast<char>(c));
				continue;
			}

			if (!line.empty() && line.back() == '\r') line.pop_back();
			if (!line.empty()) options.inputs.push_back(line);
			line.clear();
		}

		if (!line.empty()) options.inputs.push_back(line);
	}

	static bool matchesAny(const std::vector<std::string>& patterns, const std::string& name) {
		return std::any_of(patterns.begin(), patterns.end(), [&name](std::string pattern) {
			while (pattern.compare(0, 2, "./") == 0) pattern.erase(0, 2);
			return pattern == name || fnmatchFull(pattern, name);
		});
	}

	static bool passesFilters(const Options& options, const std::string& name) {
		if (matchesAny(options.excluded, name)) return false;
		return options.included.empty() || matchesAny(options.included, name);
	}

	static std::string entryName(const std::string& path) {
		std::string name = path;
		stripMemberRoot(name);

		std::string clean;
		for (const char c : name) {
			if (c != '/' || clean.empty() || clean.back() != '/') clean.push_back(c);
		}

		while (clean.compare(0, 2, "./") == 0) clean.erase(0, 2);
		return clean == "." ? std::string() : clean;
	}

	static bool isArchiveItself(const Session& session, const fs::path& native) {
		FileIdentity identity;
		return session.archive_exists && queryFileIdentity(native, identity)
			&& identity == session.archive_identity;
	}

	static void failInput(Session& session, const std::string& path, const std::string& problem) {
		complain("warning: " + path + ": " + problem);
		session.status = kOpenFailed;
	}

	static std::uint32_t entryAttributes(const Input& input, bool read_only) {
		const std::uint32_t kind = input.directory ? kUnixDirectory : kUnixRegular;
		const std::uint32_t mode = kind | filePermissions(input.native, input.directory, read_only);
		std::uint32_t dos = input.directory ? kDosDirectory : 0;
		if (read_only && !input.directory) dos |= kDosReadOnly;
		return (mode << 16) | dos;
	}

	static bool describeInput(Input& input) {
		std::error_code ec;
		FileTimes times;
		if (!readFileTimes(input.native, true, times)) return false;

		const DWORD attributes = ::GetFileAttributesW(input.native.c_str());
		const bool read_only = attributes != INVALID_FILE_ATTRIBUTES
			&& (attributes & FILE_ATTRIBUTE_READONLY) != 0;
		input.modified = times.modify.seconds;
		input.attributes = entryAttributes(input, read_only);
		if (input.directory) return true;

		input.size = fs::file_size(input.native, ec);
		return !ec;
	}

	static void addInput(Session& session, Input input) {
		if (session.options.junk_paths) input.name = baseName(input.name);
		if (input.directory) input.name += "/";
		if (!passesFilters(session.options, input.name)) return;
		if (!input.directory && isArchiveItself(session, input.native)) return;
		if (!describeInput(input)) return failInput(session, input.path, "cannot be read");

		session.inputs.push_back(input);
	}

	static Input makeInput(const std::string& path, const fs::path& native, bool directory) {
		Input input;
		input.path = path;
		input.native = native;
		input.directory = directory;
		input.name = entryName(path);
		while (!input.name.empty() && input.name.back() == '/') input.name.pop_back();
		return input;
	}

	static void gatherPath(Session& session, const std::string& path, const fs::path& native);

	static void gatherChildren(Session& session, const std::string& path, const fs::path& native) {
		std::error_code ec;
		fs::directory_iterator it(native, ec);
		if (ec) return failInput(session, path, posixErrorText(ec));

		const std::string prefix = path.back() == '/' ? path : path + "/";
		while (it != fs::directory_iterator() && !ctrlCPending()) {
			gatherPath(session, prefix + pathToUtf8(it->path().filename()), it->path());
			it.increment(ec);
			if (ec) return failInput(session, path, posixErrorText(ec));
		}
	}

	// A link or junction to a directory above itself would never end.
	static void gatherDirectory(Session& session, const std::string& path, const fs::path& native) {
		FileIdentity identity;
		if (!queryFileIdentity(native, identity)) return failInput(session, path, "cannot be read");

		std::vector<FileIdentity>& open = session.open_directories;
		if (std::find(open.begin(), open.end(), identity) != open.end()) {
			return failInput(session, path, "directory loop, skipped");
		}

		const Input input = makeInput(path, native, true);
		const bool wanted = session.options.directories && !session.options.junk_paths;
		if (wanted && !input.name.empty()) addInput(session, input);
		if (!session.options.recurse) return;

		open.push_back(identity);
		gatherChildren(session, path, native);
		open.pop_back();
	}

	static void gatherPath(Session& session, const std::string& path, const fs::path& native) {
		std::error_code ec;
		const fs::file_status status = fs::status(native, ec);
		if (fs::is_directory(status)) return gatherDirectory(session, path, native);
		if (fs::is_regular_file(status)) return addInput(session, makeInput(path, native, false));

		failInput(session, path, fs::exists(status) ? "not a regular file" : "cannot be read");
	}

	static void gatherStdin(Session& session) {
		Input input;
		input.path = "-";
		input.name = "-";
		input.from_stdin = true;
		input.size = kZip64From;
		input.modified = static_cast<long long>(std::time(nullptr));
		input.attributes = (kUnixRegular | 0600u) << 16;
		session.inputs.push_back(input);
	}

	static void gatherInputs(Session& session) {
		std::error_code ec;
		for (const std::string& path : session.options.inputs) {
			if (path == "-") {
				gatherStdin(session);
				continue;
			}

			const fs::path native = toNative(session.exec, path);
			if (path.empty() || !fs::exists(native, ec)) {
				complain("warning: name not matched: " + path);
				session.status = kOpenFailed;
				continue;
			}

			gatherPath(session, path, native);
		}
	}

	static bool sameFile(const Input& a, const Input& b) {
		FileIdentity first;
		FileIdentity second;
		return queryFileIdentity(a.native, first) && queryFileIdentity(b.native, second)
			&& first == second;
	}

	// The same file named twice is stored once; two files under one name,
	// as -j makes them, cannot be told apart later.
	static bool dropRepeatedInputs(Session& session) {
		std::map<std::string, std::size_t> seen;
		std::vector<Input> kept;
		for (const Input& input : session.inputs) {
			const auto added = seen.emplace(input.name, kept.size());
			if (added.second) {
				kept.push_back(input);
				continue;
			}

			const Input& first = kept[added.first->second];
			if (input.from_stdin || first.from_stdin || !sameFile(first, input)) {
				complain("two files would get the name " + input.name + " in the archive: "
					+ first.path + " and " + input.path);
				return false;
			}
		}

		session.inputs = std::move(kept);
		return true;
	}

	static bool openExisting(Session& session) {
		std::error_code ec;
		const std::string& archive = session.options.archive;
		const fs::path native = toNative(session.exec, archive);
		if (archive == "-" || !fs::exists(native, ec)) return true;

		session.old_file = fopenNative(session.exec, archive, "rb");
		if (session.old_file == nullptr) {
			complain(archive + ": " + std::strerror(errno));
			session.status = kCreateFailed;
			return false;
		}

		session.archive_exists = queryFileIdentity(native, session.archive_identity);
		const ZipReadStatus status = readZipDirectory(session.old_file, session.old_directory);
		if (status == ZipReadStatus::Ok) return true;

		complain(archive + ": " + zipProblemText(status) + "; the file is left as it is");
		session.status = kBadArchive;
		return false;
	}

	static std::vector<Step> stepsForExisting(const Session& session) {
		std::vector<Step> steps;
		for (const ZipEntry& entry : session.old_directory.entries) {
			Step step;
			step.entry = entry;
			step.existing = true;
			steps.push_back(step);
		}

		return steps;
	}

	static bool planDeletions(Session& session, std::vector<Step>& steps) {
		bool any = false;
		for (const std::string& pattern : session.options.inputs) {
			bool matched = false;
			for (Step& step : steps) {
				if (!matchesAny({ pattern }, step.entry.name)) continue;
				if (!passesFilters(session.options, step.entry.name)) continue;

				step.removed = true;
				matched = true;
			}

			if (!matched) complain("warning: name not matched: " + pattern);
			any = any || matched;
		}

		return any;
	}

	static bool isNewer(const Input& input, const ZipEntry& entry) {
		return input.modified > static_cast<long long>(zipModificationTime(entry));
	}

	static bool planAdditions(Session& session, std::vector<Step>& steps) {
		const Action action = session.options.action;
		std::map<std::string, std::size_t> existing;
		for (std::size_t k = 0; k < steps.size(); ++k) existing.emplace(steps[k].entry.name, k);

		bool any = false;
		for (Input& input : session.inputs) {
			const auto found = existing.find(input.name);
			const bool only_newer = action != Action::Add;
			if (found == existing.end()) {
				if (action == Action::Freshen) continue;

				Step step;
				step.input = &input;
				steps.push_back(step);
			} else {
				Step& step = steps[found->second];
				if (only_newer && !isNewer(input, step.entry)) continue;
				step.input = &input;
			}

			any = true;
		}

		return any;
	}

	static void describeEntry(const Options& options, const Input& input, ZipEntry& entry) {
		const std::string comment = entry.comment;
		entry = ZipEntry();
		entry.comment = comment;
		entry.version_made = kMadeByUnix;
		entry.version_needed = input.directory ? kVersionDeflated : kVersionStored;
		entry.external_attributes = input.attributes;
		setZipName(entry, input.name);
		setZipModificationTime(entry, static_cast<std::time_t>(input.modified),
			options.extra_times);
	}

	static bool hasStoredSuffix(const std::string& suffixes, const std::string& name) {
		std::size_t from = 0;
		while (from <= suffixes.size()) {
			const std::size_t end = (std::min)(suffixes.find_first_of(":;", from), suffixes.size());
			const std::string suffix = suffixes.substr(from, end - from);
			const bool ends = !suffix.empty() && name.size() >= suffix.size()
				&& name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0;
			if (ends) return true;

			from = end + 1;
		}

		return false;
	}

	static void reportEntry(Session& session, const Step& step) {
		session.total_in += step.entry.size;
		session.total_out += step.entry.compressed_size;
		if (session.options.quiet) return;

		const ZipEntry& entry = step.entry;
		const char* const verb = !step.existing ? "  adding"
			: session.options.action == Action::Freshen ? "freshening" : "updating";
		std::fprintf(session.messages, "%s: %s", verb, entry.name.c_str());
		if (session.options.verbose) {
			std::fprintf(session.messages, "\t(in=%" PRIu64 ") (out=%" PRIu64 ")", entry.size,
				entry.compressed_size);
		}

		const bool deflated = entry.method == kZipDeflated;
		std::fprintf(session.messages, " (%s %d%%)\n", deflated ? "deflated" : "stored",
			deflated ? zipSavedPercent(entry.size, entry.compressed_size) : 0);
	}

	static PackStatus packInput(Session& session, const Input& input, std::FILE* out,
			ZipEntry& entry) {
		if (input.directory) {
			entry.offset = filePosition(out);
			const std::string header = zipLocalHeader(entry, false);
			const bool ok = std::fwrite(header.data(), 1, header.size(), out) == header.size();
			return ok ? PackStatus::Ok : PackStatus::WriteFailed;
		}

		std::FILE* const in = input.from_stdin ? cmdIn() : ::_wfopen(input.native.c_str(), L"rb");
		if (in == nullptr) return PackStatus::ReadFailed;

		PackSettings settings;
		settings.zip64 = input.size >= kZip64From;
		settings.level = hasStoredSuffix(session.options.store_suffixes, input.name) ? 0
			: session.options.level;
		if (input.size == 0) settings.level = 0;

		const PackStatus status = packZipEntry(in, out, settings, entry);
		if (!input.from_stdin) std::fclose(in);
		if (entry.method == kZipDeflated) entry.version_needed = kVersionDeflated;
		return status;
	}

	static bool failPack(Session& session, PackStatus status) {
		if (status == PackStatus::Ok) return true;
		if (status == PackStatus::Interrupted) {
			session.status = kInterrupted;
			return false;
		}

		const bool read = status == PackStatus::ReadFailed;
		const std::string reason = read ? ": an entry of the old archive cannot be read"
			: std::string(": ") + std::strerror(errno);
		complain(session.options.archive + reason + "; the archive is left as it was");
		session.status = read ? kBadArchive : kWriteFailed;
		return false;
	}

	static bool keepEntry(Session& session, std::FILE* out, Step& step,
			std::vector<ZipEntry>& written) {
		if (!failPack(session, copyZipEntry(session.old_file, out, step.entry))) return false;

		written.push_back(step.entry);
		return true;
	}

	// A file that cannot be read is left out, or keeps its old entry.
	static bool writeInput(Session& session, std::FILE* out, Step& step,
			std::vector<ZipEntry>& written) {
		const ZipEntry old = step.entry;
		describeEntry(session.options, *step.input, step.entry);

		const PackStatus status = packInput(session, *step.input, out, step.entry);
		if (status == PackStatus::ReadFailed) {
			failInput(session, step.input->path, "could not be read, skipped");
			step.entry = old;
			return !step.existing || keepEntry(session, out, step, written);
		}

		if (!failPack(session, status)) return false;

		step.input->written = true;
		written.push_back(step.entry);
		reportEntry(session, step);
		return true;
	}

	static bool writeStep(Session& session, std::FILE* out, Step& step,
			std::vector<ZipEntry>& written) {
		if (step.input != nullptr) return writeInput(session, out, step, written);
		if (!step.removed) return keepEntry(session, out, step, written);
		if (!session.options.quiet) {
			std::fprintf(session.messages, "deleting: %s\n", step.entry.name.c_str());
		}

		return true;
	}

	// What stands before the first entry, such as the program of a
	// self-extracting archive.
	static bool copyPreamble(Session& session, std::FILE* out) {
		const std::vector<ZipEntry>& entries = session.old_directory.entries;
		if (entries.empty()) return true;

		std::uint64_t size = entries.front().offset;
		for (const ZipEntry& entry : entries) size = (std::min)(size, entry.offset);
		if (size == 0) return true;

		return failPack(session, seekFile(session.old_file, 0)
			? copyBytes(session.old_file, out, size) : PackStatus::ReadFailed);
	}

	static bool writeArchive(Session& session, std::FILE* out, std::vector<Step>& steps) {
		ZipDirectory directory;
		directory.comment = session.old_directory.comment;
		if (!copyPreamble(session, out)) return false;

		for (Step& step : steps) {
			if (!writeStep(session, out, step, directory.entries)) return false;
		}

		const std::string bytes = zipDirectoryBytes(directory, filePosition(out));
		const bool ok = std::fwrite(bytes.data(), 1, bytes.size(), out) == bytes.size()
			&& std::fflush(out) == 0
			&& ::_chsize_s(::_fileno(out), static_cast<long long>(filePosition(out))) == 0;
		if (directory.entries.empty()) complain("warning: zip file empty");
		return failPack(session, ok ? PackStatus::Ok : PackStatus::WriteFailed);
	}

	static bool testArchive(Session& session, const fs::path& native) {
		std::FILE* const file = ::_wfopen(native.c_str(), L"rb");
		ZipDirectory directory;
		bool ok = file != nullptr && readZipDirectory(file, directory) == ZipReadStatus::Ok;
		for (const ZipEntry& entry : directory.entries) {
			if (entry.isDirectory()) continue;

			NullSink sink;
			const UnpackResult result = unpackZipEntry(file, entry, sink);
			if (result.ok) continue;

			complain(entry.name + ": " + result.error);
			ok = false;
		}

		if (file != nullptr) std::fclose(file);
		if (!ok || !session.options.quiet) {
			std::fprintf(session.messages, "test of %s %s\n", session.options.archive.c_str(),
				ok ? "OK" : "FAILED");
		}

		if (!ok) session.status = kTestFailed;
		return ok;
	}

	static bool copyToStdout(Session& session, const fs::path& temp) {
		std::FILE* const file = ::_wfopen(temp.c_str(), L"rb");
		if (file == nullptr) return failPack(session, PackStatus::WriteFailed);

		::_setmode(::_fileno(cmdOut()), _O_BINARY);
		std::error_code ec;
		const PackStatus status = copyBytes(file, cmdOut(), fs::file_size(temp, ec));
		std::fclose(file);
		return failPack(session, status);
	}

	static bool putInPlace(Session& session, const fs::path& temp, const fs::path& target) {
		if (session.options.output == "-") return copyToStdout(session, temp);
		if (::MoveFileExW(temp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING) != FALSE) {
			return true;
		}

		const std::error_code ec(static_cast<int>(::GetLastError()), std::system_category());
		complain(session.options.output + ": " + posixErrorText(ec)
			+ "; the archive is left as it was");
		session.status = kCreateFailed;
		return false;
	}

	// The archive may be a link: the file it leads to is the one to replace.
	static fs::path outputPath(Session& session) {
		std::error_code ec;
		if (session.options.output == "-") return shellTempDirectory(session.exec) / "zip";

		const fs::path native = toNative(session.exec, session.options.output);
		if (!isLinkStatus(fs::symlink_status(native, ec))) return native;

		const fs::path resolved = fs::canonical(native, ec);
		return ec ? native : resolved;
	}

	static void closeOldArchive(Session& session) {
		if (session.old_file != nullptr) std::fclose(session.old_file);
		session.old_file = nullptr;
	}

	static bool produceArchive(Session& session, std::vector<Step>& steps) {
		const fs::path target = outputPath(session);
		fs::path temp;
		std::FILE* const out = createSiblingTempFile(target, "zip.", temp);
		if (out == nullptr) {
			complain("cannot create " + session.options.output + ": " + std::strerror(errno));
			session.status = kCreateFailed;
			return false;
		}

		bool ok = writeArchive(session, out, steps);
		if (std::fclose(out) != 0 && ok) ok = failPack(session, PackStatus::WriteFailed);
		closeOldArchive(session);
		if (ok && session.options.test) ok = testArchive(session, temp);
		if (ok && ctrlCPending()) ok = failPack(session, PackStatus::Interrupted);
		if (ok) ok = putInPlace(session, temp, target);

		std::error_code ec;
		if (!ok || session.options.output == "-") fs::remove(temp, ec);
		return ok;
	}

	// Backwards, so that a directory comes after what it held. One that
	// still holds something stays.
	static void removeMovedInputs(Session& session) {
		for (auto it = session.inputs.rbegin(); it != session.inputs.rend(); ++it) {
			std::error_code ec;
			if (!it->written || it->from_stdin) continue;
			if (it->directory && !fs::is_empty(it->native, ec)) continue;
			if (removeFileOrEmptyDirectory(it->native, ec)) continue;

			failInput(session, it->path, "could not be deleted: " + posixErrorText(ec));
		}
	}

	static int nothingToDo(Session& session) {
		const Action action = session.options.action;
		if (session.options.test && session.archive_exists && session.options.inputs.empty()) {
			testArchive(session, toNative(session.exec, session.options.archive));
			return session.status;
		}

		if (action != Action::Freshen && action != Action::Update) {
			complain("nothing to do (" + session.options.archive + ")");
		}

		return kNothingToDo;
	}

	static void reportTotals(const Session& session) {
		if (!session.options.verbose || session.options.quiet) return;
		if (session.options.action == Action::Delete) return;

		std::fprintf(session.messages,
			"total bytes=%" PRIu64 ", compressed=%" PRIu64 " -> %d%% savings\n", session.total_in,
			session.total_out, zipSavedPercent(session.total_in, session.total_out));
	}

	static int runSession(Session& session) {
		if (!openExisting(session)) return session.status;

		std::vector<Step> steps = stepsForExisting(session);
		bool any = false;
		if (session.options.action == Action::Delete) {
			any = planDeletions(session, steps);
		} else {
			gatherInputs(session);
			if (ctrlCPending()) return kInterrupted;
			if (!dropRepeatedInputs(session)) return kBadUsage;
			any = planAdditions(session, steps);
		}

		if (!any) return nothingToDo(session);
		if (!produceArchive(session, steps)) return session.status;

		reportTotals(session);
		if (session.options.move) removeMovedInputs(session);
		return session.status;
	}

	static int builtin_zip(Executor& exec, const std::vector<std::string>& args) {
		Session session{ exec };
		if (args.size() == 1 && args[0] == "-v") return showToolVersion("zip");
		if (!parseOptions(args, session.options)) return kBadUsage;
		if (session.options.version) return showToolVersion("zip");
		if (session.options.names_from_input) readNamesFromInput(session.options);
		if (session.options.output == "-") session.messages = cmdErr();

		const ScopedCtrlCCapture capture;
		const int status = runSession(session);
		closeOldArchive(session);
		std::fflush(cmdOut());
		return stdoutFailed() ? stdoutFailureStatus() : status;
	}

}  // namespace wbsh::zip_detail

namespace wbsh {

	std::uint32_t crc32Update(std::uint32_t crc, const std::uint8_t* data,
			std::size_t length) {
		return crc32Of(crc, data, length);
	}

	void registerArchiveBuiltins(Executor& exec) {
		exec.registerBuiltin("zip", zip_detail::builtin_zip);
		registerUnzipBuiltin(exec);
	}

}  // namespace wbsh
