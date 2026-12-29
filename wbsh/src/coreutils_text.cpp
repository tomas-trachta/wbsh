/**
 * @file coreutils_text.cpp
 * @brief Text-processing coreutils: uniq, cut, tee, paste,
 *        tac, rev, nl, fold, column, expand,
 *        unexpand, comm (awk lives in awk.cpp).
 */

#include "coreutils_internal.h"

#include <algorithm>
#include <cctype>
#include <climits>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "asciitext.h"
#include "awk.h"
#include "commandio.h"
#include "executor.h"
#include "numparse.h"
#include "optscan.h"
#include "posixregex.h"
#include "recordreader.h"

namespace wbsh {

	namespace fs = std::filesystem;

	static const std::size_t kReadChunk = 4096;
	static const int kDefaultTabstop = 8;
	static const int kFoldDefaultWidth = 80;
	static const char* const kColumnDefaultSeparators = " \t";
	static const char* const kColumnDefaultOutputSeparator = "  ";
	static const char* const kStdinPath = "-";

	static bool isOptionArg(const std::string& arg) {
		return !arg.empty() && arg[0] == '-' && arg != kStdinPath;
	}

	static bool isNumericOption(const std::string& arg) {
		return isOptionArg(arg) && std::isdigit(static_cast<unsigned char>(arg[1])) != 0;
	}

	static bool hasAttachedValue(const std::string& arg, const char* option) {
		return arg.size() > 2 && arg.compare(0, 2, option) == 0;
	}

	static void defaultToStdin(std::vector<std::string>& files) {
		if (files.empty()) files.push_back(kStdinPath);
	}

	static bool readsStdin(const std::vector<std::string>& files) {
		return files.empty() || files[0] == kStdinPath;
	}

	// Calls `on_record` for every `terminator`-terminated record and once
	// more for a trailing unterminated one; an empty trailing buffer is not
	// a record. A false return from `on_record` (output gone) stops the scan.
	template <typename Fn>
	static bool forEachRecord(FILE* stream, char terminator, Fn on_record) {
		RecordReader reader(stream, terminator);
		std::string record;
		while (reader.next(record)) {
			if (!on_record(record)) return false;
		}

		return true;
	}

	template <typename Fn>
	static void forEachLine(FILE* stream, Fn on_line) {
		forEachRecord(stream, '\n', [&](const std::string& line) {
			on_line(line);
			return !stdoutFailed();
		});
	}

	static bool outputOk(FILE* out) {
		return std::ferror(out) == 0;
	}

	static void writeRecord(FILE* out, const std::string& record, char terminator) {
		std::fwrite(record.data(), 1, record.size(), out);
		std::fputc(terminator, out);
	}

	static bool parseCountValue(const std::string& text, std::size_t& out) {
		unsigned long long value = 0;
		std::size_t consumed = 0;
		if (text.empty() || text[0] == '-' || text[0] == ' ') return false;
		if (!parseULL(text, value, &consumed) || consumed != text.size()) return false;

		out = static_cast<std::size_t>(value);
		return true;
	}

	static FILE* openInputStream(Executor& exec, const char* tool, const std::string& path) {
		if (path == kStdinPath) return cmdIn();

		FILE* stream = fopenNative(exec, path, "rb");
		if (stream == nullptr) perr(tool, path + ": " + std::strerror(errno));
		return stream;
	}

	static void closeInputStream(FILE* stream) {
		if (stream != nullptr && stream != cmdIn()) std::fclose(stream);
	}

	static bool rejectExtraOperand(const char* tool, const std::vector<std::string>& operands,
			std::size_t allowed) {
		if (operands.size() <= allowed) return false;

		perr(tool, "extra operand '" + operands[allowed] + "'");
		return true;
	}

	// Runs `on_stream` over stdin when no file (or "-") is named, else
	// over each file in turn; the first file that fails to open ends the run.
	template <typename Fn>
	static int runOnInputs(Executor& exec, const char* tool,
			const std::vector<std::string>& files, Fn on_stream) {
		if (readsStdin(files)) {
			on_stream(cmdIn());
			return stdoutFailed() ? stdoutFailureStatus() : 0;
		}

		for (const auto& path : files) {
			if (stdoutFailed()) return stdoutFailureStatus();

			FILE* stream = fopenNative(exec, path, "rb");
			if (stream == nullptr) {
				perr(tool, path, std::error_code(errno, std::system_category()));
				return 1;
			}

			on_stream(stream);
			std::fclose(stream);
		}

		return stdoutFailed() ? stdoutFailureStatus() : 0;
	}

	enum class UniqDelimit { None, Prepend, Separate };

	struct UniqOptions {
		bool count = false;
		bool output_unique = true;
		bool output_first_repeated = true;
		bool output_later_repeated = false;
		bool fold = false;
		UniqDelimit delimit = UniqDelimit::None;
		std::size_t skip_fields = 0;
		std::size_t skip_chars = 0;
		std::size_t check_chars = SIZE_MAX;
		char terminator = '\n';
		std::string input = kStdinPath;
		std::string output = kStdinPath;
	};

	enum UniqOptionId {
		kUniqCount, kUniqRepeated, kUniqAllRepeated, kUniqSkipFields, kUniqIgnoreCase,
		kUniqSkipChars, kUniqUnique, kUniqZero, kUniqCheckChars
	};

	static const std::vector<OptDef> kUniqOptionDefs = {
		{ kUniqCount,       'c', "count",           OptArg::None     },
		{ kUniqRepeated,    'd', "repeated",        OptArg::None     },
		{ kUniqAllRepeated, 'D', nullptr,           OptArg::None     },
		{ kUniqAllRepeated, 0,   "all-repeated",    OptArg::Optional },
		{ kUniqSkipFields,  'f', "skip-fields",     OptArg::Required },
		{ kUniqIgnoreCase,  'i', "ignore-case",     OptArg::None     },
		{ kUniqSkipChars,   's', "skip-chars",      OptArg::Required },
		{ kUniqUnique,      'u', "unique",          OptArg::None     },
		{ kUniqZero,        'z', "zero-terminated", OptArg::None     },
		{ kUniqCheckChars,  'w', "check-chars",     OptArg::Required },
	};

	static bool applyUniqAllRepeated(const OptHit& hit, UniqOptions& options) {
		options.output_unique = false;
		options.output_later_repeated = true;
		if (!hit.has_value || hit.value == "none") {
			options.delimit = UniqDelimit::None;
		} else if (hit.value == "prepend") {
			options.delimit = UniqDelimit::Prepend;
		} else if (hit.value == "separate") {
			options.delimit = UniqDelimit::Separate;
		} else {
			perr("uniq", "invalid argument '" + hit.value + "' for '--all-repeated'");
			return false;
		}

		return true;
	}

	static bool applyUniqCount(const OptHit& hit, std::size_t& out, const char* what) {
		if (parseCountValue(hit.value, out)) return true;

		perr("uniq", hit.value + ": invalid number of " + what);
		return false;
	}

	static bool applyUniqHit(const OptHit& hit, UniqOptions& options) {
		switch (hit.id) {
		case kUniqCount:
			options.count = true;
			return true;
		case kUniqRepeated:
			options.output_unique = false;
			return true;
		case kUniqAllRepeated:
			return applyUniqAllRepeated(hit, options);
		case kUniqSkipFields:
			return applyUniqCount(hit, options.skip_fields, "fields to skip");
		case kUniqIgnoreCase:
			options.fold = true;
			return true;
		case kUniqSkipChars:
			return applyUniqCount(hit, options.skip_chars, "bytes to skip");
		case kUniqUnique:
			options.output_first_repeated = false;
			return true;
		case kUniqZero:
			options.terminator = '\0';
			return true;
		case kUniqCheckChars:
			return applyUniqCount(hit, options.check_chars, "bytes to compare");
		default:
			return false;
		}
	}

	static bool parseUniqArgs(const std::vector<std::string>& args, UniqOptions& options) {
		OptScanResult scan;
		if (!scanOptions("uniq", args, kUniqOptionDefs, scan)) return false;

		for (const OptHit& hit : scan.hits) {
			if (!applyUniqHit(hit, options)) return false;
		}

		if (options.count && options.output_later_repeated) {
			perr("uniq", "printing all duplicated lines and repeat counts is meaningless");
			return false;
		}

		if (rejectExtraOperand("uniq", scan.operands, 2)) return false;
		if (!scan.operands.empty()) options.input = scan.operands[0];
		if (scan.operands.size() > 1) options.output = scan.operands[1];
		return true;
	}

	static std::size_t uniqKeyStart(const std::string& line, const UniqOptions& options) {
		std::size_t i = 0;
		for (std::size_t field = 0; field < options.skip_fields && i < line.size(); ++field) {
			while (i < line.size() && isBlankChar(line[i])) ++i;
			while (i < line.size() && !isBlankChar(line[i])) ++i;
		}

		return i + (std::min)(options.skip_chars, line.size() - i);
	}

	static bool equalFoldRange(const std::string& a, std::size_t a_at, const std::string& b,
			std::size_t b_at, std::size_t length) {
		for (std::size_t i = 0; i < length; ++i) {
			if (std::tolower(static_cast<unsigned char>(a[a_at + i]))
					!= std::tolower(static_cast<unsigned char>(b[b_at + i]))) return false;
		}

		return true;
	}

	static bool uniqKeysMatch(const std::string& a, std::size_t a_at, const std::string& b,
			std::size_t b_at, const UniqOptions& options) {
		const std::size_t a_length = (std::min)(a.size() - a_at, options.check_chars);
		const std::size_t b_length = (std::min)(b.size() - b_at, options.check_chars);
		if (a_length != b_length) return false;

		if (options.fold) return equalFoldRange(a, a_at, b, b_at, a_length);
		return a.compare(a_at, a_length, b, b_at, b_length) == 0;
	}

	struct UniqRun {
		FILE* out = nullptr;
		std::string previous;
		std::size_t previous_key = 0;
		bool have_previous = false;
		std::uintmax_t match_count = 0;
		bool first_delimiter = true;
	};

	static void uniqWriteLine(UniqRun& run, const UniqOptions& options, bool match) {
		const bool wanted = run.match_count == 0 ? options.output_unique
			: !match ? options.output_first_repeated
			: options.output_later_repeated;
		if (!wanted) return;

		if (options.count) {
			std::fprintf(run.out, "%7llu ", static_cast<unsigned long long>(run.match_count + 1));
		}

		writeRecord(run.out, run.previous, options.terminator);
	}

	// Mirrors GNU's group delimiting: a separator goes before the second line
	// of every repeated group, except the first group in `separate` mode.
	static void uniqDelimitGroup(UniqRun& run, const UniqOptions& options, bool match) {
		if (options.delimit == UniqDelimit::None) return;

		if (!match) {
			if (run.match_count != 0) run.first_delimiter = false;
			return;
		}

		if (run.match_count != 1) return;
		if (options.delimit == UniqDelimit::Prepend || !run.first_delimiter) {
			std::fputc(options.terminator, run.out);
		}
	}

	static void uniqStartRun(UniqRun& run, const std::string& line, std::size_t key) {
		run.previous = line;
		run.previous_key = key;
		run.have_previous = true;
	}

	// Outside --all-repeated the comparison line stays the first of its
	// group, as in GNU, which matters once -w / -s / -f / -i make
	// non-identical lines compare equal.
	static bool uniqFeedLine(UniqRun& run, const UniqOptions& options, const std::string& line) {
		const std::size_t key = uniqKeyStart(line, options);
		if (!run.have_previous) {
			uniqStartRun(run, line, key);
			return true;
		}

		const bool match = uniqKeysMatch(line, key, run.previous, run.previous_key, options);
		if (match) ++run.match_count;
		uniqDelimitGroup(run, options, match);

		if (!match || options.output_later_repeated) {
			uniqWriteLine(run, options, match);
			uniqStartRun(run, line, key);
			if (!match) run.match_count = 0;
		}

		return outputOk(run.out);
	}

	static void uniqRunStream(FILE* in, FILE* out, const UniqOptions& options) {
		UniqRun run;
		run.out = out;
		const bool finished = forEachRecord(in, options.terminator,
			[&](const std::string& line) { return uniqFeedLine(run, options, line); });

		if (finished && run.have_previous) uniqWriteLine(run, options, false);
	}

	static FILE* openUniqOutput(Executor& exec, const std::string& path) {
		if (path == kStdinPath) return cmdOut();

		FILE* stream = fopenNative(exec, path, "wb");
		if (stream == nullptr) perr("uniq", path + ": " + std::strerror(errno));
		return stream;
	}

	static int builtin_uniq(Executor& exec, const std::vector<std::string>& args) {
		UniqOptions options;
		if (!parseUniqArgs(args, options)) return 1;

		FILE* in = openInputStream(exec, "uniq", options.input);
		if (in == nullptr) return 1;

		FILE* out = openUniqOutput(exec, options.output);
		if (out == nullptr) {
			closeInputStream(in);
			return 1;
		}

		uniqRunStream(in, out, options);
		closeInputStream(in);
		if (out != cmdOut()) std::fclose(out);
		std::fflush(cmdOut());
		return 0;
	}

	static const std::size_t kCutOpenEnd = SIZE_MAX;

	struct CutRange {
		std::size_t lo;
		std::size_t hi;
	};

	enum class CutMode { None, Bytes, Fields };

	struct CutOptions {
		CutMode mode = CutMode::None;
		std::string list;
		bool have_delim = false;
		char delim = '\t';
		bool have_output_delim = false;
		std::string output_delim;
		bool only_delimited = false;
		bool complement = false;
		char terminator = '\n';
		std::vector<std::string> files;
		std::vector<CutRange> ranges;
	};

	static bool cutFail(const std::string& message) {
		perr("cut", message);
		return false;
	}

	static bool parseCutBound(const std::string& text, std::size_t& out) {
		if (text.empty()) return false;
		for (char c : text) {
			if (std::isdigit(static_cast<unsigned char>(c)) == 0) return false;
		}

		return parseCountValue(text, out);
	}

	static std::string cutBadValueMessage(CutMode mode, const std::string& token) {
		if (mode == CutMode::Fields) return "invalid field value '" + token + "'";
		return "invalid byte/character position '" + token + "'";
	}

	static std::string cutNumberedFromOneMessage(CutMode mode) {
		if (mode == CutMode::Fields) return "fields are numbered from 1";
		return "byte/character positions are numbered from 1";
	}

	static bool parseCutBounds(const std::string& token, CutMode mode, CutRange& range) {
		const std::size_t dash = token.find('-');
		const std::string left = token.substr(0, dash);
		const std::string right = dash == std::string::npos ? left : token.substr(dash + 1);
		if (dash != std::string::npos && left.empty() && right.empty()) {
			return cutFail("invalid range with no endpoint: -");
		}

		range.lo = 1;
		range.hi = kCutOpenEnd;
		const bool left_ok = left.empty() || parseCutBound(left, range.lo);
		const bool right_ok = right.empty() || parseCutBound(right, range.hi);
		if (!left_ok || !right_ok) return cutFail(cutBadValueMessage(mode, token));
		return true;
	}

	static bool parseCutToken(const std::string& token, CutMode mode, CutRange& range) {
		if (token.empty()) return cutFail(cutNumberedFromOneMessage(mode));
		if (!parseCutBounds(token, mode, range)) return false;

		if (range.lo == 0 || range.hi == 0) return cutFail(cutNumberedFromOneMessage(mode));
		if (range.lo > range.hi) return cutFail("invalid decreasing range");
		return true;
	}

	static bool isCutListSeparator(char c) {
		return c == ',' || c == ' ' || c == '\t';
	}

	static bool parseCutList(const std::string& list, CutMode mode, std::vector<CutRange>& ranges) {
		std::size_t start = 0;
		while (start <= list.size()) {
			std::size_t end = start;
			while (end < list.size() && !isCutListSeparator(list[end])) ++end;

			CutRange range{};
			if (!parseCutToken(list.substr(start, end - start), mode, range)) return false;
			ranges.push_back(range);
			start = end + 1;
		}

		return true;
	}

	static void mergeCutRanges(std::vector<CutRange>& ranges) {
		std::sort(ranges.begin(), ranges.end(),
			[](const CutRange& a, const CutRange& b) { return a.lo < b.lo; });

		std::vector<CutRange> merged;
		for (const CutRange& range : ranges) {
			if (!merged.empty() && range.lo <= merged.back().hi) {
				merged.back().hi = (std::max)(merged.back().hi, range.hi);
				continue;
			}

			merged.push_back(range);
		}

		ranges = std::move(merged);
	}

	static std::vector<CutRange> complementCutRanges(const std::vector<CutRange>& ranges) {
		std::vector<CutRange> inverse;
		std::size_t next = 1;
		for (const CutRange& range : ranges) {
			if (range.lo > next) inverse.push_back({ next, range.lo - 1 });
			if (range.hi == kCutOpenEnd) return inverse;
			next = range.hi + 1;
		}

		inverse.push_back({ next, kCutOpenEnd });
		return inverse;
	}

	enum CutOptionId {
		kCutBytes, kCutDelimiter, kCutFields, kCutIgnored, kCutComplement,
		kCutOnlyDelimited, kCutOutputDelimiter, kCutZero
	};

	static const std::vector<OptDef> kCutOptionDefs = {
		{ kCutBytes,           'b', "bytes",            OptArg::Required },
		{ kCutBytes,           'c', "characters",       OptArg::Required },
		{ kCutDelimiter,       'd', "delimiter",        OptArg::Required },
		{ kCutFields,          'f', "fields",           OptArg::Required },
		{ kCutIgnored,         'n', nullptr,            OptArg::None     },
		{ kCutComplement,      0,   "complement",       OptArg::None     },
		{ kCutOnlyDelimited,   's', "only-delimited",   OptArg::None     },
		{ kCutOutputDelimiter, 0,   "output-delimiter", OptArg::Required },
		{ kCutZero,            'z', "zero-terminated",  OptArg::None     },
	};

	static bool setCutList(CutOptions& options, CutMode mode, const std::string& list) {
		if (options.mode != CutMode::None) return cutFail("only one type of list may be specified");

		options.mode = mode;
		options.list = list;
		return true;
	}

	static bool setCutDelimiter(CutOptions& options, const std::string& value) {
		if (value.size() > 1) return cutFail("the delimiter must be a single character");

		options.have_delim = true;
		options.delim = value.empty() ? '\0' : value[0];
		return true;
	}

	static bool applyCutHit(const OptHit& hit, CutOptions& options) {
		switch (hit.id) {
		case kCutBytes:
			return setCutList(options, CutMode::Bytes, hit.value);
		case kCutFields:
			return setCutList(options, CutMode::Fields, hit.value);
		case kCutDelimiter:
			return setCutDelimiter(options, hit.value);
		case kCutIgnored:
			return true;
		case kCutComplement:
			options.complement = true;
			return true;
		case kCutOnlyDelimited:
			options.only_delimited = true;
			return true;
		case kCutOutputDelimiter:
			options.have_output_delim = true;
			options.output_delim = hit.value;
			return true;
		case kCutZero:
			options.terminator = '\0';
			return true;
		default:
			return false;
		}
	}

	static bool checkCutModeOptions(const CutOptions& options) {
		if (options.mode == CutMode::None) {
			return cutFail("you must specify a list of bytes, characters, or fields");
		}

		if (options.mode == CutMode::Fields) return true;
		if (options.have_delim) {
			return cutFail("an input delimiter may be specified only when operating on fields");
		}

		if (options.only_delimited) {
			return cutFail("suppressing non-delimited lines makes sense"
				" only when operating on fields");
		}

		return true;
	}

	static bool buildCutRanges(CutOptions& options) {
		if (!parseCutList(options.list, options.mode, options.ranges)) return false;

		mergeCutRanges(options.ranges);
		if (options.complement) options.ranges = complementCutRanges(options.ranges);
		return true;
	}

	static bool parseCutArgs(const std::vector<std::string>& args, CutOptions& options) {
		OptScanResult scan;
		if (!scanOptions("cut", args, kCutOptionDefs, scan)) return false;

		for (const OptHit& hit : scan.hits) {
			if (!applyCutHit(hit, options)) return false;
		}

		if (!checkCutModeOptions(options)) return false;
		if (!buildCutRanges(options)) return false;

		if (!options.have_output_delim && options.mode == CutMode::Fields) {
			options.output_delim.assign(1, options.delim);
		}

		options.files = scan.operands;
		defaultToStdin(options.files);
		return true;
	}

	// Ranges are sorted and disjoint, so the cursor only ever moves forward
	// along a line.
	struct CutCursor {
		const std::vector<CutRange>& ranges;
		std::size_t at = 0;

		bool selects(std::size_t n) {
			while (at < ranges.size() && ranges[at].hi < n) ++at;
			return at < ranges.size() && ranges[at].lo <= n;
		}

		bool startsRange(std::size_t n) const {
			return at < ranges.size() && ranges[at].lo == n;
		}

		bool exhausted() const {
			return at >= ranges.size();
		}
	};

	static void cutEmitBytes(const std::string& line, const CutOptions& options, std::string& out) {
		CutCursor cursor{ options.ranges };
		bool printed = false;
		for (std::size_t k = 0; k < line.size() && !cursor.exhausted(); ++k) {
			if (!cursor.selects(k + 1)) continue;

			if (options.have_output_delim && printed && cursor.startsRange(k + 1)) {
				out += options.output_delim;
			}

			out.push_back(line[k]);
			printed = true;
		}
	}

	static void cutEmitFields(const std::string& line, const CutOptions& options,
			std::string& out) {
		CutCursor cursor{ options.ranges };
		bool printed = false;
		std::size_t field = 1;
		std::size_t start = 0;
		while (start <= line.size() && !cursor.exhausted()) {
			std::size_t end = line.find(options.delim, start);
			if (end == std::string::npos) end = line.size();

			if (cursor.selects(field)) {
				if (printed) out += options.output_delim;
				out.append(line, start, end - start);
				printed = true;
			}

			start = end + 1;
			++field;
		}
	}

	static bool cutEmitLine(const std::string& line, const CutOptions& options) {
		std::string out;
		if (options.mode == CutMode::Bytes) {
			cutEmitBytes(line, options, out);
		} else if (line.find(options.delim) == std::string::npos) {
			if (options.only_delimited) return true;
			out = line;
		} else {
			cutEmitFields(line, options, out);
		}

		writeRecord(cmdOut(), out, options.terminator);
		return outputOk(cmdOut());
	}

	static int builtin_cut(Executor& exec, const std::vector<std::string>& args) {
		CutOptions options;
		if (!parseCutArgs(args, options)) return 1;

		int status = 0;
		for (const auto& file : options.files) {
			FILE* stream = openInputStream(exec, "cut", file);
			if (stream == nullptr) {
				status = 1;
				continue;
			}

			const bool finished = forEachRecord(stream, options.terminator,
				[&](const std::string& line) { return cutEmitLine(line, options); });
			closeInputStream(stream);
			if (!finished) break;
		}

		std::fflush(cmdOut());
		return status;
	}

	namespace tee_detail {

		enum OptionId { kAppend, kIgnored, kOutputError };

		struct Options {
			bool append = false;
			bool outlives_stdout = false;
			bool stops_on_error = false;
			std::vector<std::string> files;
		};

		struct Output {
			std::string name;
			std::FILE* stream;
		};

	}  // namespace tee_detail

	static const std::vector<OptDef> kTeeOptions = {
		{ tee_detail::kAppend,      'a', "append",            OptArg::None },
		{ tee_detail::kIgnored,     'i', "ignore-interrupts", OptArg::None },
		{ tee_detail::kOutputError, 'p', nullptr,             OptArg::None },
		{ tee_detail::kOutputError, 0,   "output-error",      OptArg::Optional },
	};

	static bool applyTeeErrorMode(const std::string& mode, tee_detail::Options& options) {
		const bool warns = mode.empty() || mode == "warn" || mode == "warn-nopipe";
		const bool exits = mode == "exit" || mode == "exit-nopipe";
		if (!warns && !exits) {
			perr("tee", "invalid argument '" + mode + "' for '--output-error'");
			return false;
		}

		options.outlives_stdout = mode != "exit";
		options.stops_on_error = exits;
		return true;
	}

	static bool parseTeeArgs(const std::vector<std::string>& args, tee_detail::Options& options) {
		OptScanResult scan;
		if (!scanOptions("tee", args, kTeeOptions, scan)) return false;

		for (const OptHit& hit : scan.hits) {
			if (hit.id == tee_detail::kAppend) options.append = true;

			const bool error_mode = hit.id == tee_detail::kOutputError;
			if (error_mode && !applyTeeErrorMode(hit.value, options)) return false;
		}

		options.files = scan.operands;
		return true;
	}

	static bool teeOpenOutputs(Executor& exec, const tee_detail::Options& options,
			std::vector<tee_detail::Output>& outputs) {
		bool opened = true;
		for (const std::string& file : options.files) {
			std::FILE* stream = fopenNative(exec, file, options.append ? "ab" : "wb");
			if (stream != nullptr) {
				outputs.push_back({ file, stream });
				continue;
			}

			perr("tee", file + ": " + std::strerror(errno));
			opened = false;
		}

		return opened;
	}

	// Flushed at once, so the log can be followed and the next command in the
	// pipeline sees each line as it comes.
	static bool teeWrite(std::FILE* stream, const char* data, std::size_t size) {
		return std::fwrite(data, 1, size, stream) == size && std::fflush(stream) == 0;
	}

	static bool teeWriteFiles(std::vector<tee_detail::Output>& outputs, const char* data,
			std::size_t size) {
		bool written = true;
		for (tee_detail::Output& output : outputs) {
			if (output.stream == nullptr || teeWrite(output.stream, data, size)) continue;

			perr("tee", output.name + ": " + std::strerror(errno));
			std::fclose(output.stream);
			output.stream = nullptr;
			written = false;
		}

		return written;
	}

	static bool teeCopy(const tee_detail::Options& options,
			std::vector<tee_detail::Output>& outputs) {
		char chunk[kReadChunk];
		bool written = true;
		while (options.outlives_stdout || !stdoutFailed()) {
			const std::size_t got = readAvailable(cmdIn(), chunk, sizeof(chunk));
			if (got == 0) break;

			if (!stdoutFailed()) teeWrite(cmdOut(), chunk, got);
			if (!teeWriteFiles(outputs, chunk, got)) written = false;
			if (!written && options.stops_on_error) break;
		}

		return written;
	}

	static int builtin_tee(Executor& exec, const std::vector<std::string>& args) {
		tee_detail::Options options;
		if (!parseTeeArgs(args, options)) return 1;

		std::vector<tee_detail::Output> outputs;
		const bool opened = teeOpenOutputs(exec, options, outputs);
		const bool stopped = !opened && options.stops_on_error;
		const bool written = !stopped && teeCopy(options, outputs);
		for (const tee_detail::Output& output : outputs) {
			if (output.stream != nullptr) std::fclose(output.stream);
		}

		if (stdoutFailed() && !options.outlives_stdout) return stdoutFailureStatus();
		return opened && written ? 0 : 1;
	}

	static bool readRecord(FILE* stream, char terminator, std::string& record, bool& terminated) {
		record.clear();
		terminated = appendRecord(stream, terminator, record);
		return terminated || !record.empty();
	}

	static bool openAllInputs(Executor& exec, const char* tool,
			const std::vector<std::string>& files, std::vector<FILE*>& streams) {
		for (const auto& path : files) {
			FILE* stream = openInputStream(exec, tool, path);
			if (stream == nullptr) {
				for (FILE* opened : streams) closeInputStream(opened);
				streams.clear();
				return false;
			}

			streams.push_back(stream);
		}

		return true;
	}

	struct PasteOptions {
		std::vector<std::string> delims;
		bool serial = false;
		char terminator = '\n';
		std::vector<std::string> files;
	};

	enum PasteOptionId { kPasteDelimiters, kPasteSerial, kPasteZero };

	static const std::vector<OptDef> kPasteOptionDefs = {
		{ kPasteDelimiters, 'd', "delimiters",      OptArg::Required },
		{ kPasteSerial,     's', "serial",          OptArg::None     },
		{ kPasteZero,       'z', "zero-terminated", OptArg::None     },
	};

	static std::string pasteEscape(char escaped) {
		switch (escaped) {
		case 'n':
			return "\n";
		case 't':
			return "\t";
		case 'b':
			return "\b";
		case 'f':
			return "\f";
		case 'r':
			return "\r";
		case 'v':
			return "\v";
		case '0':
			return std::string();
		default:
			return std::string(1, escaped);
		}
	}

	// Each list entry is one delimiter; `\0` is the empty one.
	static bool parsePasteDelimiters(const std::string& spec, std::vector<std::string>& delims) {
		delims.clear();
		for (std::size_t i = 0; i < spec.size(); ++i) {
			if (spec[i] != '\\') {
				delims.emplace_back(1, spec[i]);
				continue;
			}

			if (i + 1 == spec.size()) {
				perr("paste", "delimiter list ends with an unescaped backslash: " + spec);
				return false;
			}

			delims.push_back(pasteEscape(spec[++i]));
		}

		if (delims.empty()) delims.emplace_back();
		return true;
	}

	static bool applyPasteHit(const OptHit& hit, PasteOptions& options) {
		switch (hit.id) {
		case kPasteDelimiters:
			return parsePasteDelimiters(hit.value, options.delims);
		case kPasteSerial:
			options.serial = true;
			return true;
		case kPasteZero:
			options.terminator = '\0';
			return true;
		default:
			return false;
		}
	}

	static bool parsePasteArgs(const std::vector<std::string>& args, PasteOptions& options) {
		options.delims.assign(1, "\t");

		OptScanResult scan;
		if (!scanOptions("paste", args, kPasteOptionDefs, scan)) return false;

		for (const OptHit& hit : scan.hits) {
			if (!applyPasteHit(hit, options)) return false;
		}

		options.files = scan.operands;
		defaultToStdin(options.files);
		return true;
	}

	static const std::string& pasteDelimiter(const PasteOptions& options, std::size_t index) {
		return options.delims[index % options.delims.size()];
	}

	static bool pasteSerialLine(const PasteOptions& options, std::size_t& count,
			const std::string& line) {
		if (count != 0) std::fputs(pasteDelimiter(options, count - 1).c_str(), cmdOut());
		std::fwrite(line.data(), 1, line.size(), cmdOut());
		++count;
		return outputOk(cmdOut());
	}

	static bool pasteSerialStream(FILE* stream, const PasteOptions& options) {
		std::size_t count = 0;
		const bool finished = forEachRecord(stream, options.terminator,
			[&](const std::string& line) { return pasteSerialLine(options, count, line); });

		std::fputc(options.terminator, cmdOut());
		return finished && outputOk(cmdOut());
	}

	static int pasteSerial(const std::vector<FILE*>& streams, const PasteOptions& options) {
		for (FILE* stream : streams) {
			if (!pasteSerialStream(stream, options)) break;
		}

		return 0;
	}

	static bool pasteBuildRow(const std::vector<FILE*>& streams, std::vector<bool>& live,
			const PasteOptions& options, std::string& row) {
		bool any = false;
		bool terminated = false;
		std::string record;
		row.clear();
		for (std::size_t col = 0; col < streams.size(); ++col) {
			if (col != 0) row += pasteDelimiter(options, col - 1);
			if (!live[col]) continue;

			if (readRecord(streams[col], options.terminator, record, terminated)) {
				row += record;
				any = true;
			} else {
				live[col] = false;
			}
		}

		return any;
	}

	static int pasteParallel(const std::vector<FILE*>& streams, const PasteOptions& options) {
		std::vector<bool> live(streams.size(), true);
		std::string row;
		while (pasteBuildRow(streams, live, options, row)) {
			writeRecord(cmdOut(), row, options.terminator);
			if (!outputOk(cmdOut())) break;
		}

		return 0;
	}

	static int builtin_paste(Executor& exec, const std::vector<std::string>& args) {
		PasteOptions options;
		if (!parsePasteArgs(args, options)) return 1;

		std::vector<FILE*> streams;
		if (!openAllInputs(exec, "paste", options.files, streams)) return 1;

		const int status = options.serial
			? pasteSerial(streams, options)
			: pasteParallel(streams, options);
		for (FILE* stream : streams) closeInputStream(stream);
		std::fflush(cmdOut());
		return status;
	}

	static const std::vector<OptDef> kTacOptions = {
		{ 'b', 'b', "before",    OptArg::None },
		{ 's', 's', "separator", OptArg::Required },
	};

	static bool readWholeInput(Executor& exec, const std::string& file, std::string& text) {
		FILE* stream = file == kStdinPath ? cmdIn() : fopenNative(exec, file, "rb");
		if (stream == nullptr) {
			perr("tac", "failed to open '" + file + "' for reading: " + std::strerror(errno));
			return false;
		}

		char chunk[kReadChunk];
		for (;;) {
			const std::size_t got = readBlock(chunk, sizeof(chunk), stream);
			if (got == 0) break;
			text.append(chunk, got);
		}

		closeInputStream(stream);
		return true;
	}

	// The records from the last to the first; a separator belongs to the
	// record it ends, or with @p before to the one it starts.
	static void writeReversed(const std::string& text, const std::string& separator, bool before) {
		std::size_t end = text.size();
		std::size_t search = text.size();
		while (search > 0 && !stdoutFailed()) {
			const std::size_t found = search < separator.size() ? std::string::npos
				: text.rfind(separator, search - separator.size());
			if (found == std::string::npos) break;

			const std::size_t start = before ? found : found + separator.size();
			std::fwrite(text.data() + start, 1, end - start, cmdOut());
			end = start;
			search = found;
		}

		std::fwrite(text.data(), 1, end, cmdOut());
	}

	static int builtin_tac(Executor& exec, const std::vector<std::string>& args) {
		OptScanResult scan;
		if (!scanOptions("tac", args, kTacOptions, scan)) return 1;

		std::string separator = "\n";
		for (const OptHit& hit : scan.hits) {
			if (hit.id == 's') separator = hit.value.empty() ? std::string(1, '\0') : hit.value;
		}

		int status = 0;
		defaultToStdin(scan.operands);
		for (const std::string& file : scan.operands) {
			std::string text;
			if (readWholeInput(exec, file, text)) writeReversed(text, separator, scan.has('b'));
			else                                  status = 1;
		}

		std::fflush(cmdOut());
		return stdoutFailed() ? stdoutFailureStatus() : status;
	}

	static std::size_t utf8SequenceLength(const std::string& text, std::size_t at) {
		const unsigned char lead = static_cast<unsigned char>(text[at]);
		const std::size_t wanted = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;

		std::size_t length = 1;
		while (length < wanted && at + length < text.size()
				&& (static_cast<unsigned char>(text[at + length]) & 0xC0) == 0x80) ++length;
		return length;
	}

	static std::string reverseCharacters(const std::string& line) {
		std::string out(line.size(), '\0');
		std::size_t end = line.size();
		std::size_t at = 0;
		while (at < line.size()) {
			const std::size_t length = utf8SequenceLength(line, at);
			end -= length;
			out.replace(end, length, line, at, length);
			at += length;
		}

		return out;
	}

	static const std::vector<OptDef> kRevOptionDefs = {
		{ 0, '0', "zero", OptArg::None },
	};

	static void revStream(FILE* stream, char terminator) {
		std::string line;
		bool terminated = false;
		while (readRecord(stream, terminator, line, terminated)) {
			const std::string reversed = reverseCharacters(line);
			std::fwrite(reversed.data(), 1, reversed.size(), cmdOut());
			if (terminated) std::fputc(terminator, cmdOut());
			if (!outputOk(cmdOut())) return;
		}
	}

	static int builtin_rev(Executor& exec, const std::vector<std::string>& args) {
		OptScanResult scan;
		if (!scanOptions("rev", args, kRevOptionDefs, scan)) return 1;

		const char terminator = scan.hits.empty() ? '\n' : '\0';
		std::vector<std::string> files = scan.operands;
		defaultToStdin(files);

		int status = 0;
		for (const auto& file : files) {
			FILE* stream = openInputStream(exec, "rev", file);
			if (stream == nullptr) {
				status = 1;
				continue;
			}

			revStream(stream, terminator);
			closeInputStream(stream);
		}

		std::fflush(cmdOut());
		return status;
	}

	namespace nl_detail {

		enum class Style { All, NonEmpty, None, Regex };

		enum class Section { Header, Body, Footer, Text };

		struct SectionStyle {
			Style style = Style::None;
			PosixRegex regex;
		};

		struct Options {
			SectionStyle header;
			SectionStyle body;
			SectionStyle footer;
			std::string format = "rn";
			int width = 6;
			std::string separator = "\t";
			long long start = 1;
			long long increment = 1;
			long long join_blank = 1;
			bool renumber = true;
			std::string delimiter = "\\:";
			std::vector<std::string> files;
		};

		struct State {
			const SectionStyle* current = nullptr;
			long long line_no = 1;
			long long blank_run = 0;
			std::string output;
		};

		enum OptionId {
			kBody, kDelimiter, kFooter, kHeader, kIncrement, kJoinBlank, kFormat,
			kNoRenumber, kSeparator, kStart, kWidth
		};

	}  // namespace nl_detail

	static const std::vector<OptDef> kNlOptionDefs = {
		{ nl_detail::kBody,       'b', "body-numbering",       OptArg::Required },
		{ nl_detail::kDelimiter,  'd', "section-delimiter",    OptArg::Required },
		{ nl_detail::kFooter,     'f', "footer-numbering",     OptArg::Required },
		{ nl_detail::kHeader,     'h', "header-numbering",     OptArg::Required },
		{ nl_detail::kIncrement,  'i', "line-increment",       OptArg::Required },
		{ nl_detail::kJoinBlank,  'l', "join-blank-lines",     OptArg::Required },
		{ nl_detail::kFormat,     'n', "number-format",        OptArg::Required },
		{ nl_detail::kNoRenumber, 'p', "no-renumber",          OptArg::None     },
		{ nl_detail::kSeparator,  's', "number-separator",     OptArg::Required },
		{ nl_detail::kStart,      'v', "starting-line-number", OptArg::Required },
		{ nl_detail::kWidth,      'w', "number-width",         OptArg::Required },
	};

	static bool parseNlStyle(const std::string& value, const char* section,
			nl_detail::SectionStyle& out) {
		using nl_detail::Style;
		if (value == "a") {
			out.style = Style::All;
		} else if (value == "t") {
			out.style = Style::NonEmpty;
		} else if (value == "n") {
			out.style = Style::None;
		} else if (!value.empty() && value[0] == 'p'
				&& out.regex.compile(value.substr(1), RegexOptions())) {
			out.style = Style::Regex;
		} else {
			perr("nl", std::string("invalid ") + section + " numbering style: '" + value + "'");
			return false;
		}

		return true;
	}

	static bool parseNlNumber(const std::string& value, const char* what, long long& out) {
		std::size_t consumed = 0;
		if (!value.empty() && parseLL(value, out, 10, &consumed) && consumed == value.size()) {
			return true;
		}

		perr("nl", std::string("invalid ") + what + ": '" + value + "'");
		return false;
	}

	static bool parseNlWidth(const std::string& value, int& out) {
		long long width = 0;
		if (!parseNlNumber(value, "line number field width", width)) return false;
		if (width < 1 || width > INT_MAX) {
			perr("nl", "invalid line number field width: '" + value
				+ "': Numerical result out of range");
			return false;
		}

		out = static_cast<int>(width);
		return true;
	}

	static bool parseNlFormat(const std::string& value, std::string& out) {
		if (value == "ln" || value == "rn" || value == "rz") {
			out = value;
			return true;
		}

		perr("nl", "invalid line numbering format: '" + value + "'");
		return false;
	}

	static bool parseNlJoinBlank(const std::string& value, long long& out) {
		if (!parseNlNumber(value, "line number of blank lines", out)) return false;
		if (out >= 1) return true;

		perr("nl", "invalid line number of blank lines: '" + value
			+ "': Numerical result out of range");
		return false;
	}

	// A one-character delimiter implies ':' as its second character.
	static std::string nlDelimiter(const std::string& value) {
		return value.size() == 1 ? value + ":" : value;
	}

	static bool applyNlHit(const OptHit& hit, nl_detail::Options& options) {
		switch (hit.id) {
		case nl_detail::kBody:
			return parseNlStyle(hit.value, "body", options.body);
		case nl_detail::kHeader:
			return parseNlStyle(hit.value, "header", options.header);
		case nl_detail::kFooter:
			return parseNlStyle(hit.value, "footer", options.footer);
		case nl_detail::kDelimiter:
			options.delimiter = nlDelimiter(hit.value);
			return true;
		case nl_detail::kIncrement:
			return parseNlNumber(hit.value, "line number increment", options.increment);
		case nl_detail::kJoinBlank:
			return parseNlJoinBlank(hit.value, options.join_blank);
		case nl_detail::kFormat:
			return parseNlFormat(hit.value, options.format);
		case nl_detail::kNoRenumber:
			options.renumber = false;
			return true;
		case nl_detail::kSeparator:
			options.separator = hit.value;
			return true;
		case nl_detail::kStart:
			return parseNlNumber(hit.value, "starting line number", options.start);
		case nl_detail::kWidth:
			return parseNlWidth(hit.value, options.width);
		default:
			return false;
		}
	}

	static bool parseNlArgs(const std::vector<std::string>& args, nl_detail::Options& options) {
		options.body.style = nl_detail::Style::NonEmpty;

		OptScanResult scan;
		if (!scanOptions("nl", args, kNlOptionDefs, scan)) return false;

		for (const OptHit& hit : scan.hits) {
			if (!applyNlHit(hit, options)) return false;
		}

		options.files = scan.operands;
		defaultToStdin(options.files);
		return true;
	}

	static nl_detail::Section nlSectionOf(const std::string& line, const std::string& delimiter) {
		using nl_detail::Section;
		if (delimiter.empty() || line.empty() || line.size() % delimiter.size() != 0) {
			return Section::Text;
		}

		const std::size_t repeats = line.size() / delimiter.size();
		if (repeats > 3) return Section::Text;
		for (std::size_t k = 0; k < repeats; ++k) {
			if (line.compare(k * delimiter.size(), delimiter.size(), delimiter) != 0) {
				return Section::Text;
			}
		}

		if (repeats == 3) return Section::Header;
		return repeats == 2 ? Section::Body : Section::Footer;
	}

	static void nlEnterSection(nl_detail::State& state, const nl_detail::Options& options,
			nl_detail::Section section) {
		using nl_detail::Section;
		if (section == Section::Header)    state.current = &options.header;
		else if (section == Section::Body) state.current = &options.body;
		else                               state.current = &options.footer;

		if (options.renumber) state.line_no = options.start;
		std::fputc('\n', cmdOut());
	}

	// GNU's -l: under style `a`, only every Nth consecutive empty line is numbered.
	static bool nlNumbersLine(nl_detail::State& state, const nl_detail::Options& options,
			const std::string& line) {
		using nl_detail::Style;
		switch (state.current->style) {
		case Style::All:
			if (!line.empty() || ++state.blank_run == options.join_blank) {
				state.blank_run = 0;
				return true;
			}

			return false;
		case Style::NonEmpty:
			return !line.empty();
		case Style::Regex:
			return state.current->regex.test(line);
		case Style::None:
			return false;
		default:
			return false;
		}
	}

	static void nlAppendNumber(std::string& out, const nl_detail::Options& options,
			long long number) {
		std::string digits = std::to_string(number);
		const std::size_t width = static_cast<std::size_t>(options.width);
		const std::size_t pad = width > digits.size() ? width - digits.size() : 0;

		if (options.format == "ln") {
			out.append(digits).append(pad, ' ');
		} else if (options.format == "rz") {
			const std::size_t sign = number < 0 ? 1 : 0;
			out.append(digits, 0, sign).append(pad, '0').append(digits, sign);
		} else {
			out.append(pad, ' ').append(digits);
		}

		out += options.separator;
	}

	static bool nlProcessLine(nl_detail::State& state, const nl_detail::Options& options,
			const std::string& line) {
		const nl_detail::Section section = nlSectionOf(line, options.delimiter);
		if (section != nl_detail::Section::Text) {
			nlEnterSection(state, options, section);
			return outputOk(cmdOut());
		}

		state.output.clear();
		if (nlNumbersLine(state, options, line)) {
			nlAppendNumber(state.output, options, state.line_no);
			state.line_no += options.increment;
		} else {
			const std::size_t pad =
				static_cast<std::size_t>(options.width) + options.separator.size();
			state.output.append(pad, ' ');
		}

		state.output.append(line).push_back('\n');
		std::fwrite(state.output.data(), 1, state.output.size(), cmdOut());
		return outputOk(cmdOut());
	}

	static int builtin_nl(Executor& exec, const std::vector<std::string>& args) {
		nl_detail::Options options;
		if (!parseNlArgs(args, options)) return 1;

		nl_detail::State state;
		state.current = &options.body;
		state.line_no = options.start;

		int status = 0;
		for (const auto& file : options.files) {
			FILE* stream = openInputStream(exec, "nl", file);
			if (stream == nullptr) {
				status = 1;
				continue;
			}

			const bool finished = forEachRecord(stream, '\n',
				[&](const std::string& line) { return nlProcessLine(state, options, line); });
			closeInputStream(stream);
			if (!finished) break;
		}

		std::fflush(cmdOut());
		return status;
	}

	struct FoldOptions {
		int width = kFoldDefaultWidth;
		bool wrap_spaces = false;
		std::vector<std::string> files;
	};

	// -b and -c are both accepted: bytes and characters are the same
	// thing in the ASCII path.
	static bool parseFoldArgs(const std::vector<std::string>& args, FoldOptions& options) {
		for (std::size_t i = 0; i < args.size(); ++i) {
			const std::string& arg = args[i];
			if (arg == "-b" || arg == "--bytes" || arg == "-c" || arg == "--characters") {
				continue;
			} else if (arg == "-s" || arg == "--spaces") {
				options.wrap_spaces = true;
			} else if (arg == "-w" && i + 1 < args.size()) {
				parseInt(args[++i], options.width);
			} else if (hasAttachedValue(arg, "-w")) {
				parseInt(arg.substr(2), options.width);
			} else if (isNumericOption(arg)) {
				parseInt(arg.substr(1), options.width);
			} else if (isOptionArg(arg)) {
				perr("fold", "unknown option: " + arg);
				return false;
			} else {
				options.files.push_back(arg);
			}
		}

		if (options.width <= 0) {
			perr("fold", "width must be > 0");
			return false;
		}

		return true;
	}

	static void foldEmitLine(const std::string& line, int width, bool wrap_spaces) {
		std::size_t pos = 0;
		while (pos < line.size()) {
			std::size_t take = (std::min<std::size_t>)(width, line.size() - pos);
			if (wrap_spaces && take < line.size() - pos) {
				const std::size_t space = line.rfind(' ', pos + take - 1);
				if (space != std::string::npos && space >= pos) take = space - pos + 1;
			}

			std::fwrite(line.data() + pos, 1, take, cmdOut());
			std::fputc('\n', cmdOut());
			pos += take;
		}

		if (line.empty()) std::fputc('\n', cmdOut());
	}

	static void foldRunOnStream(FILE* stream, const FoldOptions& options) {
		forEachLine(stream, [&](const std::string& line) {
			foldEmitLine(line, options.width, options.wrap_spaces);
		});
	}

	static int builtin_fold(Executor& exec, const std::vector<std::string>& args) {
		FoldOptions options;
		if (!parseFoldArgs(args, options)) return 1;

		return runOnInputs(exec, "fold", options.files,
			[&](FILE* stream) { foldRunOnStream(stream, options); });
	}

	struct ColumnOptions {
		bool table = false;
		std::string sep = kColumnDefaultSeparators;
		std::string out_sep = kColumnDefaultOutputSeparator;
		std::vector<std::string> files;
	};

	static bool parseColumnArgs(const std::vector<std::string>& args, ColumnOptions& options) {
		for (std::size_t i = 0; i < args.size(); ++i) {
			const std::string& arg = args[i];
			if (arg == "-t" || arg == "--table") {
				options.table = true;
			} else if ((arg == "-s" || arg == "--separator") && i + 1 < args.size()) {
				options.sep = args[++i];
			} else if (hasAttachedValue(arg, "-s")) {
				options.sep = arg.substr(2);
			} else if ((arg == "-o" || arg == "--output-separator") && i + 1 < args.size()) {
				options.out_sep = args[++i];
			} else if (isOptionArg(arg)) {
				perr("column", "unknown option: " + arg);
				return false;
			} else {
				options.files.push_back(arg);
			}
		}

		return true;
	}

	// With the default separators a run of blanks counts as one
	// separator, so the empty fields it would produce are dropped.
	static std::vector<std::string> columnSplitLine(const std::string& line,
			const std::string& sep) {
		const bool collapse_runs = sep == kColumnDefaultSeparators;
		std::vector<std::string> fields;
		std::string current;
		for (char c : line) {
			if (sep.find(c) == std::string::npos) {
				current.push_back(c);
				continue;
			}

			fields.push_back(std::move(current));
			current.clear();
			if (collapse_runs) {
				while (!fields.empty() && fields.back().empty()) fields.pop_back();
			}
		}

		fields.push_back(std::move(current));
		return fields;
	}

	static void columnReadStream(FILE* stream, const std::string& sep,
			std::vector<std::vector<std::string>>& rows) {
		forEachLine(stream, [&](const std::string& line) {
			rows.push_back(columnSplitLine(line, sep));
		});
	}

	static void columnEmitPlain(const std::vector<std::vector<std::string>>& rows) {
		for (const auto& row : rows) {
			for (std::size_t i = 0; i < row.size(); ++i) {
				if (i != 0) std::fputs(" ", cmdOut());
				std::fputs(row[i].c_str(), cmdOut());
			}

			std::fputc('\n', cmdOut());
		}
	}

	static std::vector<std::size_t> columnWidths(
			const std::vector<std::vector<std::string>>& rows) {
		std::size_t cols = 0;
		for (const auto& row : rows) cols = (std::max)(cols, row.size());

		std::vector<std::size_t> widths(cols, 0);
		for (const auto& row : rows) {
			for (std::size_t i = 0; i < row.size(); ++i) {
				widths[i] = (std::max)(widths[i], row[i].size());
			}
		}

		return widths;
	}

	static void columnEmitTable(const std::vector<std::vector<std::string>>& rows,
			const std::string& out_sep) {
		const std::vector<std::size_t> widths = columnWidths(rows);
		for (const auto& row : rows) {
			for (std::size_t i = 0; i < row.size(); ++i) {
				if (i != 0) std::fputs(out_sep.c_str(), cmdOut());
				std::fputs(row[i].c_str(), cmdOut());
				if (i + 1 < row.size()) {
					for (std::size_t k = row[i].size(); k < widths[i]; ++k) std::fputc(' ',
						cmdOut());
				}
			}

			std::fputc('\n', cmdOut());
		}
	}

	static int builtin_column(Executor& exec, const std::vector<std::string>& args) {
		ColumnOptions options;
		if (!parseColumnArgs(args, options)) return 1;

		std::vector<std::vector<std::string>> rows;
		const int status = runOnInputs(exec, "column", options.files,
			[&](FILE* stream) { columnReadStream(stream, options.sep, rows); });
		if (status != 0) return status;

		if (options.table) columnEmitTable(rows, options.out_sep);
		else               columnEmitPlain(rows);
		return 0;
	}

	struct ExpandOptions {
		int tabstop = kDefaultTabstop;
		std::vector<std::string> files;
	};

	static bool parseExpandArgs(const std::vector<std::string>& args, ExpandOptions& options) {
		for (std::size_t i = 0; i < args.size(); ++i) {
			const std::string& arg = args[i];
			if ((arg == "-t" || arg == "--tabs") && i + 1 < args.size()) {
				parseInt(args[++i], options.tabstop);
			} else if (hasAttachedValue(arg, "-t")) {
				parseInt(arg.substr(2), options.tabstop);
			} else if (isNumericOption(arg)) {
				parseInt(arg.substr(1), options.tabstop);
			} else if (isOptionArg(arg)) {
				perr("expand", "unknown option: " + arg);
				return false;
			} else {
				options.files.push_back(arg);
			}
		}

		if (options.tabstop <= 0) options.tabstop = kDefaultTabstop;
		return true;
	}

	static void expandStream(FILE* stream, int tabstop) {
		int col = 0;
		int c;
		while (!stdoutFailed() && (c = readByte(stream)) != EOF) {
			if (c == '\t') {
				const int spaces = tabstop - (col % tabstop);
				for (int i = 0; i < spaces; ++i) std::fputc(' ', cmdOut());
				col += spaces;
			} else if (c == '\n') {
				std::fputc('\n', cmdOut());
				col = 0;
			} else {
				std::fputc(c, cmdOut());
				++col;
			}
		}
	}

	static int builtin_expand(Executor& exec, const std::vector<std::string>& args) {
		ExpandOptions options;
		if (!parseExpandArgs(args, options)) return 1;

		return runOnInputs(exec, "expand", options.files,
			[&](FILE* stream) { expandStream(stream, options.tabstop); });
	}

	struct UnexpandOptions {
		int tabstop = kDefaultTabstop;
		bool all = false;
		std::vector<std::string> files;
	};

	static bool parseUnexpandArgs(const std::vector<std::string>& args, UnexpandOptions& options) {
		for (std::size_t i = 0; i < args.size(); ++i) {
			const std::string& arg = args[i];
			if (arg == "-a" || arg == "--all") {
				options.all = true;
			} else if ((arg == "-t" || arg == "--tabs") && i + 1 < args.size()) {
				parseInt(args[++i], options.tabstop);
			} else if (hasAttachedValue(arg, "-t")) {
				parseInt(arg.substr(2), options.tabstop);
			} else if (isOptionArg(arg)) {
				perr("unexpand", "unknown option: " + arg);
				return false;
			} else {
				options.files.push_back(arg);
			}
		}

		if (options.tabstop <= 0) options.tabstop = kDefaultTabstop;
		return true;
	}

	static int nextTabStop(int col, int tabstop) {
		return ((col / tabstop) + 1) * tabstop;
	}

	static void emitSpacesAsTabs(int from_col, int to_col, int tabstop) {
		int col = from_col;
		int next_tab = nextTabStop(from_col, tabstop);
		while (next_tab <= to_col) {
			std::fputc('\t', cmdOut());
			col = next_tab;
			next_tab += tabstop;
		}

		while (col < to_col) {
			std::fputc(' ', cmdOut());
			++col;
		}
	}

	static void unexpandEmitLine(const std::string& line, int tabstop, bool all) {
		std::size_t i = 0;
		int col = 0;
		bool past_indent = false;
		while (i < line.size()) {
			if (!past_indent || all) {
				const int run_start = col;
				while (i < line.size() && line[i] == ' ') {
					++i;
					++col;
				}

				if (col > run_start) {
					emitSpacesAsTabs(run_start, col, tabstop);
					continue;
				}
			}

			const char ch = line[i++];
			if (ch != ' ' && ch != '\t') past_indent = true;
			std::fputc(ch, cmdOut());
			if (ch == '\t') col = nextTabStop(col, tabstop);
			else ++col;
		}
	}

	static void unexpandRunOnStream(FILE* stream, const UnexpandOptions& options) {
		std::string line;
		int c;
		while (!stdoutFailed() && (c = readByte(stream)) != EOF) {
			if (c != '\n') {
				line.push_back(static_cast<char>(c));
				continue;
			}

			unexpandEmitLine(line, options.tabstop, options.all);
			std::fputc('\n', cmdOut());
			line.clear();
		}

		if (!line.empty()) unexpandEmitLine(line, options.tabstop, options.all);
	}

	static int builtin_unexpand(Executor& exec, const std::vector<std::string>& args) {
		UnexpandOptions options;
		if (!parseUnexpandArgs(args, options)) return 1;

		return runOnInputs(exec, "unexpand", options.files,
			[&](FILE* stream) { unexpandRunOnStream(stream, options); });
	}

	static const char* const kCommSuppressOptions[] = {
		"-1", "-2", "-3", "-12", "-21", "-13", "-31", "-23", "-32", "-123" };

	static bool isCommSuppressOption(const std::string& arg) {
		for (const char* accepted : kCommSuppressOptions) {
			if (arg == accepted) return true;
		}

		return false;
	}

	static void applyCommSuppress(const std::string& arg, bool (&suppress)[3]) {
		for (std::size_t k = 1; k < arg.size(); ++k) suppress[arg[k] - '1'] = true;
	}

	struct CommInput {
		explicit CommInput(FILE* input) : stream(input), reader(input) {
			advance();
		}

		void advance() {
			has_line = stream != nullptr && reader.next(line);
		}

		FILE* stream;
		RecordReader reader;
		std::string line;
		bool has_line = false;
	};

	static FILE* openCommInput(Executor& exec, const std::string& path) {
		FILE* stream = openInputOrStdin(exec, path);
		if (stream == nullptr) perr("comm", path, std::error_code(errno, std::system_category()));
		return stream;
	}

	static void commEmit(const bool (&suppress)[3], std::size_t column, std::string& line) {
		if (suppress[column]) return;

		line.insert(0, column, '\t');
		line.push_back('\n');
		std::fwrite(line.data(), 1, line.size(), cmdOut());
	}

	static int commOrder(const CommInput& left, const CommInput& right) {
		if (!left.has_line || !right.has_line) return left.has_line ? -1 : 1;
		return left.line.compare(right.line);
	}

	static void commMerge(const bool (&suppress)[3], CommInput& left, CommInput& right) {
		while ((left.has_line || right.has_line) && !stdoutFailed()) {
			const int order = commOrder(left, right);
			if (order == 0)     commEmit(suppress, 2, left.line);
			else if (order < 0) commEmit(suppress, 0, left.line);
			else                commEmit(suppress, 1, right.line);

			if (order <= 0) left.advance();
			if (order >= 0) right.advance();
		}
	}

	static int commFiles(Executor& exec, const bool (&suppress)[3],
			const std::vector<std::string>& files) {
		FILE* left_stream = openCommInput(exec, files[0]);
		FILE* right_stream = openCommInput(exec, files[1]);

		CommInput left(left_stream);
		CommInput right(right_stream);
		commMerge(suppress, left, right);

		closeInputStream(left_stream);
		closeInputStream(right_stream);
		return stdoutFailed() ? stdoutFailureStatus() : 0;
	}

	static int builtin_comm(Executor& exec, const std::vector<std::string>& args) {
		bool suppress[3] = { false, false, false };
		std::vector<std::string> files;
		for (const auto& arg : args) {
			if (isCommSuppressOption(arg)) {
				applyCommSuppress(arg, suppress);
				continue;
			}

			if (isOptionArg(arg)) {
				perr("comm", "unknown option: " + arg);
				return 1;
			}

			files.push_back(arg);
		}

		if (files.size() != 2) {
			perr("comm", "usage: comm [opts] FILE1 FILE2");
			return 1;
		}

		return commFiles(exec, suppress, files);
	}

	void registerTextBuiltins(Executor& exec) {
		exec.registerBuiltin("uniq",     builtin_uniq);
		exec.registerBuiltin("cut",      builtin_cut);
		exec.registerBuiltin("tee",      builtin_tee);
		exec.registerBuiltin("paste",    builtin_paste);
		exec.registerBuiltin("tac",      builtin_tac);
		exec.registerBuiltin("rev",      builtin_rev);
		exec.registerBuiltin("nl",       builtin_nl);
		exec.registerBuiltin("fold",     builtin_fold);
		exec.registerBuiltin("column",   builtin_column);
		exec.registerBuiltin("expand",   builtin_expand);
		exec.registerBuiltin("unexpand", builtin_unexpand);
		exec.registerBuiltin("comm",     builtin_comm);
		exec.registerBuiltin("awk",      builtin_awk);
		exec.registerBuiltin("gawk",     builtin_awk);
	}

}  // namespace wbsh
