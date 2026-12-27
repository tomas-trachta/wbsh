/**
 * @file coreutils_unzip.cpp
 * @brief `unzip`: extract, test, list and print zip archives, with
 *        Info-ZIP's questions, messages and exit statuses.
 */

#include "coreutils_internal.h"

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#endif

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#include "commandio.h"
#include "zipentry.h"
#include "archivepath.h"
#include "bytestream.h"
#include "executor.h"
#include "filetimes.h"
#include "fnmatch.h"
#include "inflate.h"
#include "interrupt.h"
#include "optscan.h"
#include "pathconv.h"
#include "zipformat.h"

namespace fs = std::filesystem;

namespace wbsh::unzip_detail {

	static const int kOk = 0;
	static const int kWarning = 1;
	static const int kDamaged = 2;
	static const int kSevere = 3;
	static const int kNoArchive = 9;
	static const int kBadUsage = 10;
	static const int kNothingMatched = 11;
	static const int kDiskFull = 50;
	static const int kInterrupted = 80;
	static const int kUnsupported = 81;
	static const int kEncrypted = 82;

	enum class Mode { Extract, List, ListVerbose, Names, Test, Print, PrintWithNames, Comment };
	enum class Existing { Ask, Overwrite, Keep };

	enum OptId {
		kList, kVerbose, kTest, kPipe, kPrint, kShowComment, kQuiet, kOverwrite, kNever, kFreshen,
		kUpdate, kDirectory, kJunk, kExclude, kAnyCase, kZipInfo, kOnePerLine, kNoTimes, kNoEffect,
	};

	static const std::vector<OptDef> kUnzipOptions = {
		{ kList,        'l', nullptr,   OptArg::None },
		{ kVerbose,     'v', nullptr,   OptArg::None },
		{ kTest,        't', nullptr,   OptArg::None },
		{ kPipe,        'p', nullptr,   OptArg::None },
		{ kPrint,       'c', nullptr,   OptArg::None },
		{ kShowComment, 'z', nullptr,   OptArg::None },
		{ kQuiet,       'q', nullptr,   OptArg::None },
		{ kOverwrite,   'o', nullptr,   OptArg::None },
		{ kNever,       'n', nullptr,   OptArg::None },
		{ kFreshen,     'f', nullptr,   OptArg::None },
		{ kUpdate,      'u', nullptr,   OptArg::None },
		{ kDirectory,   'd', nullptr,   OptArg::Required },
		{ kJunk,        'j', nullptr,   OptArg::None },
		{ kExclude,     'x', nullptr,   OptArg::Required },
		{ kAnyCase,     'C', nullptr,   OptArg::None },
		{ kZipInfo,     'Z', nullptr,   OptArg::None },
		{ kOnePerLine,  '1', nullptr,   OptArg::None },
		{ kNoTimes,     'D', nullptr,   OptArg::None },
		{ kNoEffect,    'b', nullptr,   OptArg::None },
		{ kNoEffect,    'K', nullptr,   OptArg::None },
		{ kNoEffect,    'X', nullptr,   OptArg::None },
	};

	struct Options {
		Mode mode = Mode::Extract;
		Existing existing = Existing::Ask;
		int quiet = 0;
		bool freshen = false;
		bool update = false;
		bool junk_paths = false;
		bool any_case = false;
		bool keep_times = true;
		std::string directory;
		std::string archive;
		std::vector<std::string> wanted;
		std::vector<std::string> excluded;
	};

	struct Session {
		Executor& exec;
		Options options;
		std::FILE* file = nullptr;
		int status = kOk;
		std::vector<ZipEntry> directories;
	};

	// Keeps messages and the list of members in order when both go to one place.
	static void complain(const std::string& message) {
		std::fflush(cmdOut());
		perr("unzip", message);
	}

	static void raise(Session& session, int status) {
		session.status = (std::max)(session.status, status);
	}

	struct Switches {
		bool list = false;
		bool verbose = false;
		bool overwrite = false;
		bool never = false;
		bool zipinfo = false;
		bool one_per_line = false;
	};

	static void applyOption(const OptHit& hit, Options& options, Switches& switches) {
		switch (hit.id) {
			case kList:
				switches.list = true;
				break;
			case kVerbose:
				switches.verbose = true;
				break;
			case kTest:
				options.mode = Mode::Test;
				break;
			case kPipe:
				options.mode = Mode::Print;
				break;
			case kPrint:
				options.mode = Mode::PrintWithNames;
				break;
			case kShowComment:
				options.mode = Mode::Comment;
				break;
			case kQuiet:
				++options.quiet;
				break;
			case kOverwrite:
				switches.overwrite = true;
				break;
			case kNever:
				switches.never = true;
				break;
			case kFreshen:
				options.freshen = true;
				break;
			case kUpdate:
				options.update = true;
				break;
			case kDirectory:
				options.directory = hit.value;
				break;
			case kJunk:
				options.junk_paths = true;
				break;
			case kExclude:
				options.excluded.push_back(hit.value);
				break;
			case kAnyCase:
				options.any_case = true;
				break;
			case kZipInfo:
				switches.zipinfo = true;
				break;
			case kOnePerLine:
				switches.one_per_line = true;
				break;
			case kNoTimes:
				options.keep_times = false;
				break;
			default:
				break;
		}
	}

	static bool applySwitches(const Switches& switches, Options& options) {
		if (switches.zipinfo != switches.one_per_line) {
			complain("of the ZipInfo mode only -Z1 is supported");
			return false;
		}

		if (switches.never && switches.overwrite) {
			complain("caution: both -n and -o specified; ignoring -o");
		}

		if (switches.zipinfo) options.mode = Mode::Names;
		else if (switches.verbose) options.mode = Mode::ListVerbose;
		else if (switches.list) options.mode = Mode::List;

		if (switches.never) options.existing = Existing::Keep;
		else if (switches.overwrite) options.existing = Existing::Overwrite;
		return true;
	}

	static bool parseOptions(const std::vector<std::string>& args, Options& options) {
		OptScanResult scanned;
		const std::vector<std::string> words = withRepeatedListOptions(args, "x", "d");
		if (!scanOptions("unzip", words, kUnzipOptions, scanned)) return false;

		Switches switches;
		for (const OptHit& hit : scanned.hits) applyOption(hit, options, switches);
		if (!applySwitches(switches, options)) return false;
		if (scanned.operands.empty()) {
			complain("missing archive name");
			return false;
		}

		options.archive = scanned.operands[0];
		options.wanted.assign(scanned.operands.begin() + 1, scanned.operands.end());
		return true;
	}

	static std::string lowered(std::string text) {
		for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		return text;
	}

	static bool nameMatches(const Options& options, const std::string& pattern,
			const std::string& name) {
		if (options.any_case) return fnmatchFull(lowered(pattern), lowered(name));
		return pattern == name || fnmatchFull(pattern, name);
	}

	/// Which entries the command line asks for, noting the patterns that found any.
	struct Selection {
		std::vector<ZipEntry> entries;
		std::vector<char> pattern_matched;
	};

	static bool isWanted(const Options& options, const std::string& name, Selection& selection) {
		bool wanted = options.wanted.empty();
		for (std::size_t k = 0; k < options.wanted.size(); ++k) {
			if (!nameMatches(options, options.wanted[k], name)) continue;

			selection.pattern_matched[k] = 1;
			wanted = true;
		}

		return wanted;
	}

	static bool isExcluded(const Options& options, const std::string& name) {
		for (const std::string& pattern : options.excluded) {
			if (nameMatches(options, pattern, name)) return true;
		}

		return false;
	}

	static Selection selectEntries(const Options& options, const ZipDirectory& directory) {
		Selection selection;
		selection.pattern_matched.resize(options.wanted.size());
		for (const ZipEntry& entry : directory.entries) {
			if (!isWanted(options, entry.name, selection)) continue;
			if (!isExcluded(options, entry.name)) selection.entries.push_back(entry);
		}

		return selection;
	}

	static void reportUnmatched(Session& session, const Selection& selection) {
		for (std::size_t k = 0; k < selection.pattern_matched.size(); ++k) {
			if (selection.pattern_matched[k] != 0) continue;

			complain("caution: filename not matched: " + session.options.wanted[k]);
			raise(session, kNothingMatched);
		}

		if (selection.entries.empty()) raise(session, kNothingMatched);
	}

	static std::string dateText(const ZipEntry& entry) {
		char text[32];
		std::snprintf(text, sizeof(text), "%04d-%02d-%02d %02d:%02d", (entry.dos_date >> 9) + 1980,
			(entry.dos_date >> 5) & 0x0F, entry.dos_date & 0x1F, entry.dos_time >> 11,
			(entry.dos_time >> 5) & 0x3F);
		return text;
	}

	static std::string methodText(const ZipEntry& entry) {
		if (entry.method == kZipStored) return "Stored";
		if (entry.method == kZipDeflated) return "Defl:N";

		char text[16];
		std::snprintf(text, sizeof(text), "Unk:%03u", static_cast<unsigned>(entry.method));
		return text;
	}

	struct Totals {
		std::uint64_t size = 0;
		std::uint64_t compressed = 0;
		std::size_t files = 0;

		const char* noun() const { return files == 1 ? "file" : "files"; }
	};

	static void listShort(const std::vector<ZipEntry>& entries, bool bare) {
		if (!bare) {
			std::fprintf(cmdOut(), "  Length      Date    Time    Name\n");
			std::fprintf(cmdOut(), "---------  ---------- -----   ----\n");
		}

		Totals totals;
		for (const ZipEntry& entry : entries) {
			if (stdoutFailed()) return;

			std::fprintf(cmdOut(), "%9" PRIu64 "  %s   %s\n", entry.size, dateText(entry).c_str(),
				entry.name.c_str());
			totals.size += entry.size;
			++totals.files;
		}

		if (bare) return;

		std::fprintf(cmdOut(), "---------                     -------\n");
		std::fprintf(cmdOut(), "%9" PRIu64 "                     %zu %s\n", totals.size,
			totals.files,
			totals.noun());
	}

	static void listVerbose(const std::vector<ZipEntry>& entries, bool bare) {
		if (!bare) {
			std::fprintf(cmdOut(),
				" Length   Method    Size  Cmpr    Date    Time   CRC-32   Name\n");
			std::fprintf(cmdOut(),
				"--------  ------  ------- ---- ---------- ----- --------  ----\n");
		}

		Totals totals;
		for (const ZipEntry& entry : entries) {
			if (stdoutFailed()) return;

			std::fprintf(cmdOut(), "%8" PRIu64 "  %6s %8" PRIu64 " %3d%% %s %08x  %s\n", entry.size,
				methodText(entry).c_str(), entry.compressed_size,
				zipSavedPercent(entry.size, entry.compressed_size), dateText(entry).c_str(),
				entry.crc, entry.name.c_str());
			totals.size += entry.size;
			totals.compressed += entry.compressed_size;
			++totals.files;
		}

		if (bare) return;

		std::fprintf(cmdOut(),
			"--------          -------  ---                            -------\n");
		std::fprintf(cmdOut(),
			"%8" PRIu64 "         %8" PRIu64 " %3d%%                            %zu %s\n",
			totals.size, totals.compressed, zipSavedPercent(totals.size, totals.compressed),
			totals.files, totals.noun());
	}

	static int unpackStatus(const ZipEntry& entry, const UnpackResult& result) {
		if (result.interrupted) return kInterrupted;
		if ((entry.flags & kZipFlagEncrypted) != 0) return kEncrypted;
		if (result.unsupported) return kUnsupported;
		return kDamaged;
	}

	static bool unpack(Session& session, const ZipEntry& entry, ByteSink& sink) {
		const UnpackResult result = unpackZipEntry(session.file, entry, sink);
		if (result.ok) return true;

		const bool reader_is_gone = result.error.empty();
		if (reader_is_gone) return false;

		complain(entry.name + ": " + result.error);
		raise(session, unpackStatus(entry, result));
		return false;
	}

	static void printEntry(Session& session, const ZipEntry& entry) {
		const bool with_names = session.options.mode == Mode::PrintWithNames;
		if (with_names && session.options.quiet == 0) {
			std::fprintf(cmdOut(),
				entry.method == kZipStored ? " extracting: %s\n" : "  inflating: %s\n",
				entry.name.c_str());
		}

		FileSink sink(cmdOut());
		if (!entry.isDirectory()) unpack(session, entry, sink);
		if (with_names && session.options.quiet == 0) std::fprintf(cmdOut(), "\n");
	}

	static void testEntries(Session& session, const std::vector<ZipEntry>& entries) {
		for (const ZipEntry& entry : entries) {
			if (ctrlCPending()) return;

			NullSink sink;
			const bool ok = entry.isDirectory() || unpack(session, entry, sink);
			if (ok && session.options.quiet == 0) {
				std::fprintf(cmdOut(), "    testing: %-22s   OK\n", entry.name.c_str());
			}
		}

		if (session.options.quiet > 1) return;
		if (session.status == kOk) {
			std::fprintf(cmdOut(), "No errors detected in compressed data of %s.\n",
				session.options.archive.c_str());
		} else {
			std::fprintf(cmdOut(), "At least one error was detected in %s.\n",
				session.options.archive.c_str());
		}
	}

	static std::string joined(const std::string& directory, const std::string& name) {
		if (directory.empty()) return name;
		return directory.back() == '/' ? directory + name : directory + "/" + name;
	}

	static std::string lastComponent(const std::string& name) {
		return name.substr(name.find_last_of('/') + 1);
	}

	// As Info-ZIP does: a rooted or drive-qualified name loses its prefix
	// with a warning and a name that climbs out through `..` is skipped.
	// Either one makes the exit status 1.
	static bool outputName(Session& session, const ZipEntry& entry, std::string& name) {
		name = entry.name;
		const bool stripped = stripMemberRoot(name);
		if (memberEscapes(name)) {
			complain("skipping: " + entry.name + ": path leads outside the destination");
			raise(session, kWarning);
			return false;
		}

		if (stripped) {
			complain("warning: stripped absolute path spec from " + entry.name);
			raise(session, kWarning);
		}

		if (session.options.junk_paths) name = lastComponent(name);
		return !name.empty();
	}

	static bool makeDirectory(Session& session, std::string path) {
		std::error_code ec;
		if (path.size() > 1 && path.back() == '/') path.pop_back();

		const fs::path native = toNative(session.exec, path);
		if (native.empty() || fs::is_directory(native, ec)) return true;
		if (fs::create_directories(native, ec) || fs::is_directory(native, ec)) return true;

		complain("cannot create directory " + path + ": "
			+ (ec ? posixErrorText(ec) : std::string("a file is in the way")));
		raise(session, kWarning);
		return false;
	}

	static std::string parentOf(const std::string& path) {
		const std::size_t slash = path.find_last_of('/');
		return slash == std::string::npos ? std::string() : path.substr(0, slash);
	}

	enum class Answer { Yes, No, Rename };

	static bool readLine(std::string& line) {
		line.clear();
		int c = 0;
		while ((c = std::fgetc(cmdIn())) != EOF && c != '\n') line.push_back(static_cast<char>(c));
		if (!line.empty() && line.back() == '\r') line.pop_back();
		return c != EOF || !line.empty();
	}

	// Without an answer, at the end of the input or without a terminal,
	// nothing is overwritten.
	static Answer answerNone(Session& session) {
		std::fprintf(cmdErr(), " NULL\n(EOF or read error, treating as \"[N]one\" ...)\n");
		session.options.existing = Existing::Keep;
		raise(session, kWarning);
		return Answer::No;
	}

	static Answer askToReplace(Session& session, const std::string& path) {
		for (;;) {
			std::fflush(cmdOut());
			std::fprintf(cmdErr(), "replace %s? [y]es, [n]o, [A]ll, [N]one, [r]ename: ",
				path.c_str());
			std::fflush(cmdErr());

			std::string line;
			if (!readLine(line) || ctrlCPending()) return answerNone(session);

			switch (line.empty() ? '\0' : line[0]) {
				case 'y':
				case 'Y':
					return Answer::Yes;
				case 'n':
					return Answer::No;
				case 'A':
					session.options.existing = Existing::Overwrite;
					return Answer::Yes;
				case 'N':
					session.options.existing = Existing::Keep;
					return Answer::No;
				case 'r':
				case 'R':
					return Answer::Rename;
				default:
					std::fprintf(cmdErr(), "error:  invalid response [%s]\n", line.c_str());
					break;
			}
		}
	}

	static bool askNewName(Session& session, std::string& path) {
		std::fprintf(cmdErr(), "new name: ");
		std::fflush(cmdErr());

		std::string line;
		if (!readLine(line)) {
			answerNone(session);
			return false;
		}

		if (!line.empty()) path = line;
		return true;
	}

	static bool isOlderThan(const fs::path& native, const ZipEntry& entry) {
		FileTimes times;
		if (!readFileTimes(native, true, times)) return true;
		return times.modify.seconds < static_cast<long long>(zipModificationTime(entry));
	}

	// Settles whether the entry is written, and under which name.
	static bool settleTarget(Session& session, const ZipEntry& entry, std::string& path) {
		std::error_code ec;
		const Options& options = session.options;
		for (;;) {
			const fs::path native = toNative(session.exec, path);
			if (!fs::exists(fs::symlink_status(native, ec))) return !options.freshen;
			if (fs::is_directory(native, ec)) {
				complain(path + ": exists as a directory");
				raise(session, kWarning);
				return false;
			}

			if ((options.freshen || options.update) && !isOlderThan(native, entry)) return false;
			if (options.existing == Existing::Overwrite) return true;
			if (options.existing == Existing::Keep) return false;

			const Answer answer = askToReplace(session, path);
			if (answer != Answer::Rename) return answer == Answer::Yes;
			if (!askNewName(session, path)) return false;
		}
	}

	static bool replaceFile(const fs::path& temp, const fs::path& target) {
		const DWORD attributes = ::GetFileAttributesW(target.c_str());
		const bool read_only = attributes != INVALID_FILE_ATTRIBUTES
			&& (attributes & FILE_ATTRIBUTE_READONLY) != 0;
		if (read_only) ::SetFileAttributesW(target.c_str(), attributes & ~FILE_ATTRIBUTE_READONLY);

		if (::MoveFileExW(temp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING) != FALSE) {
			return true;
		}

		if (read_only) ::SetFileAttributesW(target.c_str(), attributes);
		return false;
	}

	static void setModificationTime(const Session& session, const fs::path& native,
			const ZipEntry& entry) {
		if (!session.options.keep_times) return;

		DateValue when;
		when.seconds = static_cast<long long>(zipModificationTime(entry));
		if (when.seconds >= 0) writeFileTimes(native, nullptr, &when);
	}

	static void reportWriteError(Session& session, const std::string& path, int error) {
		complain(path + ": " + std::strerror(error));
		raise(session, error == ENOSPC ? kDiskFull : kWarning);
	}

	// The data goes to a temporary file first, which takes the target's
	// place only once it is complete: a damaged archive or a full disk must
	// not cost the user the file that was there.
	static void writeEntry(Session& session, const ZipEntry& entry, const std::string& path) {
		const fs::path target = toNative(session.exec, path);
		fs::path temp;
		std::FILE* const out = createSiblingTempFile(target, "unzip.", temp);
		if (out == nullptr) {
			reportWriteError(session, path, errno);
			return;
		}

		FileSink sink(out);
		const UnpackResult result = unpackZipEntry(session.file, entry, sink);
		const int write_error = errno;
		const bool written = std::fclose(out) == 0 && !sink.failed();

		std::error_code ec;
		if (!result.ok || !written) {
			fs::remove(temp, ec);
			if (sink.failed() || result.ok) return reportWriteError(session, path, write_error);

			complain(entry.name + ": " + result.error + "; not extracted");
			raise(session, unpackStatus(entry, result));
			return;
		}

		setModificationTime(session, temp, entry);
		if (replaceFile(temp, target)) return;

		fs::remove(temp, ec);
		reportWriteError(session, path, EACCES);
	}

	static void extractDirectory(Session& session, const ZipEntry& entry, const std::string& path) {
		std::error_code ec;
		if (session.options.junk_paths || session.options.freshen) return;
		if (fs::is_directory(toNative(session.exec, path), ec)) return;
		if (session.options.quiet == 0) std::fprintf(cmdOut(), "   creating: %s\n", path.c_str());
		if (!makeDirectory(session, path)) return;

		ZipEntry created = entry;
		created.name = path;
		session.directories.push_back(created);
	}

	static void extractEntry(Session& session, const ZipEntry& entry) {
		std::string name;
		if (!outputName(session, entry, name)) return;

		std::string path = joined(session.options.directory, name);
		if (name.back() == '/') return extractDirectory(session, entry, path);
		if (!settleTarget(session, entry, path)) return;
		if (!makeDirectory(session, parentOf(path))) return;

		if (session.options.quiet == 0) {
			std::fprintf(cmdOut(),
				entry.method == kZipStored ? " extracting: %s\n" : "  inflating: %s\n",
				path.c_str());
		}

		writeEntry(session, entry, path);
	}

	// Last, since writing files into a directory changes its time.
	static void setDirectoryTimes(Session& session) {
		for (const ZipEntry& directory : session.directories) {
			setModificationTime(session, toNative(session.exec, directory.name), directory);
		}
	}

	static void extractEntries(Session& session, const std::vector<ZipEntry>& entries) {
		if (!session.options.directory.empty() && !entries.empty()
				&& !makeDirectory(session, session.options.directory)) {
			return;
		}

		for (const ZipEntry& entry : entries) {
			if (ctrlCPending() || stdoutFailed()) return;
			extractEntry(session, entry);
		}

		setDirectoryTimes(session);
	}

	static void printComment(const ZipDirectory& directory) {
		if (directory.comment.empty()) return;
		std::fprintf(cmdOut(), "%s\n", directory.comment.c_str());
	}

	static bool showsArchive(const Options& options) {
		return options.quiet == 0 && options.mode != Mode::Print && options.mode != Mode::Names;
	}

	static void printArchiveName(const Options& options) {
		if (showsArchive(options)) std::fprintf(cmdOut(), "Archive:  %s\n",
			options.archive.c_str());
	}

	static void runMode(Session& session, const std::vector<ZipEntry>& entries) {
		switch (session.options.mode) {
			case Mode::List:
				listShort(entries, session.options.quiet > 1);
				break;
			case Mode::ListVerbose:
				listVerbose(entries, session.options.quiet > 1);
				break;
			case Mode::Names:
				for (const ZipEntry& entry : entries) std::fprintf(cmdOut(), "%s\n",
					entry.name.c_str());
				break;
			case Mode::Test:
				testEntries(session, entries);
				break;
			case Mode::Print:
			case Mode::PrintWithNames:
				for (const ZipEntry& entry : entries) {
					if (ctrlCPending() || stdoutFailed()) return;
					printEntry(session, entry);
				}

				break;
			case Mode::Extract:
			default:
				extractEntries(session, entries);
				break;
		}
	}

	static bool readDirectory(Session& session, ZipDirectory& directory) {
		const ZipReadStatus status = readZipDirectory(session.file, directory);
		if (status == ZipReadStatus::Ok) return true;

		complain(session.options.archive + ": " + zipProblemText(status));
		session.status = status == ZipReadStatus::NoSignature ? kNoArchive : kSevere;
		return false;
	}

	static void runSession(Session& session) {
		printArchiveName(session.options);

		ZipDirectory directory;
		if (!readDirectory(session, directory)) return;
		if (session.options.mode == Mode::Comment || showsArchive(session.options)) {
			printComment(directory);
		}

		if (session.options.mode == Mode::Comment) return;

		const Selection selection = selectEntries(session.options, directory);
		reportUnmatched(session, selection);
		runMode(session, selection.entries);
	}

	// `unzip a` opens a.zip when there is no file a.
	static std::FILE* openArchive(Executor& exec, std::string& name) {
		std::error_code ec;
		if (!fs::is_regular_file(toNative(exec, name), ec)
				&& fs::is_regular_file(toNative(exec, name + ".zip"), ec)) {
			name += ".zip";
		}

		return fopenNative(exec, name, "rb");
	}

	static int builtin_unzip(Executor& exec, const std::vector<std::string>& args) {
		// Info-ZIP's `unzip -v` with no archive prints the version.
		if (args.size() == 1 && args[0] == "-v") return showToolVersion("unzip");

		Session session{ exec };
		if (!parseOptions(args, session.options)) return kBadUsage;

		session.file = openArchive(exec, session.options.archive);
		if (session.file == nullptr) {
			complain(session.options.archive + ": " + std::strerror(errno));
			return kNoArchive;
		}

		const ScopedCtrlCCapture capture;
		runSession(session);
		std::fclose(session.file);
		std::fflush(cmdOut());
		if (ctrlCPending()) return kInterrupted;
		return stdoutFailed() ? stdoutFailureStatus() : session.status;
	}

}  // namespace wbsh::unzip_detail

namespace wbsh {

	void registerUnzipBuiltin(Executor& exec) {
		exec.registerBuiltin("unzip", unzip_detail::builtin_unzip);
	}

}  // namespace wbsh
