/**
 * @file coreutils_date.cpp
 * @brief `date`: the time now, of a date string, of a file or of a list.
 */

#include "coreutils_internal.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "commandio.h"
#include "dateparse.h"
#include "executor.h"
#include "filetimes.h"
#include "optscan.h"
#include "timefmt.h"

namespace wbsh::date_detail {

	enum OptId { kDate, kDateFile, kIso, kRfcEmail, kRfc3339, kReference, kSet, kUtc, kVersion };

	static const std::vector<OptDef> kDateOptions = {
		{ kDate,      'd', "date",      OptArg::Required },
		{ kDateFile,  'f', "file",      OptArg::Required },
		{ kIso,       'I', "iso-8601",  OptArg::Optional },
		{ kRfcEmail,  'R', "rfc-email", OptArg::None },
		{ kRfcEmail,  0,   "rfc-822",   OptArg::None },
		{ kRfcEmail,  0,   "rfc-2822",  OptArg::None },
		{ kRfc3339,   0,   "rfc-3339",  OptArg::Required },
		{ kReference, 'r', "reference", OptArg::Required },
		{ kSet,       's', "set",       OptArg::Required },
		{ kUtc,       'u', "utc",       OptArg::None },
		{ kUtc,       0,   "universal", OptArg::None },
		{ kVersion,   0,   "version",   OptArg::None },
	};

	static const char* const kDefaultFormat = "%a %b %e %H:%M:%S %Z %Y";
	static const char* const kRfcEmailFormat = "%a, %d %b %Y %H:%M:%S %z";

	struct Precision {
		const char* name;
		const char* format;
	};

	static const std::vector<Precision> kIsoPrecisions = {
		{ "hours",   "%Y-%m-%dT%H%:z" },
		{ "minutes", "%Y-%m-%dT%H:%M%:z" },
		{ "date",    "%Y-%m-%d" },
		{ "seconds", "%Y-%m-%dT%H:%M:%S%:z" },
		{ "ns",      "%Y-%m-%dT%H:%M:%S,%N%:z" },
	};

	static const std::vector<Precision> kRfc3339Precisions = {
		{ "date",    "%Y-%m-%d" },
		{ "seconds", "%Y-%m-%d %H:%M:%S%:z" },
		{ "ns",      "%Y-%m-%d %H:%M:%S.%N%:z" },
	};

	enum class Source { Now, Text, TextFile, FileTime };

	struct Options {
		Source source = Source::Now;
		std::string source_text;
		std::string format;
		bool has_format = false;
		bool utc = false;
		bool set = false;
		bool version = false;
	};

	static bool setFormat(const std::string& format, Options& options) {
		if (options.has_format) {
			perr("date", "multiple output formats specified");
			return false;
		}

		options.format = format;
		options.has_format = true;
		return true;
	}

	static bool setPrecision(const std::vector<Precision>& precisions, const std::string& option,
			const std::string& name, Options& options) {
		for (const Precision& precision : precisions) {
			if (!name.empty() && std::string(precision.name).compare(0, name.size(), name) == 0) {
				return setFormat(precision.format, options);
			}
		}

		std::string valid;
		for (const Precision& precision : precisions) {
			valid += "\n  - '" + std::string(precision.name) + "'";
		}

		perr("date", "invalid argument '" + name + "' for '" + option
			+ "'\nValid arguments are:" + valid);
		return false;
	}

	static bool setSource(Source source, const std::string& text, Options& options) {
		if (options.source != Source::Now && options.source != source) {
			perr("date", "the options to specify dates for printing are mutually exclusive");
			return false;
		}

		options.source = source;
		options.source_text = text;
		return true;
	}

	static bool applyOption(const OptHit& hit, Options& options) {
		switch (hit.id) {
			case kDate:
				return setSource(Source::Text, hit.value, options);
			case kDateFile:
				return setSource(Source::TextFile, hit.value, options);
			case kReference:
				return setSource(Source::FileTime, hit.value, options);
			case kIso:
				return setPrecision(kIsoPrecisions, "--iso-8601",
					hit.has_value ? hit.value : "date", options);
			case kRfcEmail:
				return setFormat(kRfcEmailFormat, options);
			case kRfc3339:
				return setPrecision(kRfc3339Precisions, "--rfc-3339", hit.value, options);
			case kSet:
				options.set = true;
				return true;
			case kUtc:
				options.utc = true;
				return true;
			case kVersion:
				options.version = true;
				return true;
			default:
				return false;
		}
	}

	static bool applyOperand(const std::string& operand, Options& options) {
		if (!operand.empty() && operand[0] == '+') return setFormat(operand.substr(1), options);

		if (options.source != Source::Now || options.set) {
			perr("date", "the argument '" + operand + "' lacks a leading '+';\n"
				"when using an option to specify date(s), any non-option\n"
				"argument must be a format string beginning with '+'");
			return false;
		}

		if (operand.size() < 8 || operand.find_first_not_of("0123456789.") != std::string::npos) {
			perr("date", "invalid date '" + operand + "'");
			return false;
		}

		options.set = true;
		return true;
	}

	static bool parseOptions(const std::vector<std::string>& args, Options& options) {
		OptScanResult scanned;
		if (!scanOptions("date", args, kDateOptions, scanned)) return false;

		for (const OptHit& hit : scanned.hits) {
			if (!applyOption(hit, options)) return false;
		}

		if (scanned.operands.size() > 1) {
			perr("date", "extra operand '" + scanned.operands[1] + "'");
			return false;
		}

		if (!scanned.operands.empty() && !applyOperand(scanned.operands[0], options)) return false;
		if (!options.has_format) options.format = kDefaultFormat;
		return true;
	}

	static bool printTime(const Options& options, const DateValue& when) {
		std::string text;
		if (!formatGnuTime(options.format, when, options.utc, text)) {
			perr("date", "time '" + std::to_string(when.seconds) + "' is out of range");
			return false;
		}

		text.push_back('\n');
		std::fwrite(text.data(), 1, text.size(), cmdOut());
		return true;
	}

	static bool printDateString(const Options& options, const std::string& text) {
		DateValue when;
		if (parseDateString(text, currentDateValue(), options.utc, when)) {
			return printTime(options, when);
		}

		perr("date", "invalid date '" + text + "'");
		return false;
	}

	static bool printDateFile(Executor& exec, const Options& options) {
		std::vector<std::string> lines;
		if (!readAllLines(exec, options.source_text, lines)) {
			perr("date", options.source_text + ": " + std::strerror(errno));
			return false;
		}

		bool ok = true;
		for (const std::string& line : lines) {
			if (!printDateString(options, line)) ok = false;
		}

		return ok;
	}

	static bool printFileTime(Executor& exec, const Options& options) {
		FileTimes times;
		if (readFileTimes(toNative(exec, options.source_text), true, times)) {
			return printTime(options, times.modify);
		}

		perr("date", options.source_text + ": " + std::strerror(ENOENT));
		return false;
	}

	static bool printRequested(Executor& exec, const Options& options) {
		switch (options.source) {
			case Source::Text:
				return printDateString(options, options.source_text);
			case Source::TextFile:
				return printDateFile(exec, options);
			case Source::FileTime:
				return printFileTime(exec, options);
			case Source::Now:
			default:
				return printTime(options, currentDateValue());
		}
	}

	static int builtin_date(Executor& exec, const std::vector<std::string>& args) {
		Options options;
		if (!parseOptions(args, options)) return 1;
		if (options.version) return showToolVersion("date");
		if (options.set) {
			perr("date", "cannot set date: setting the system clock is not supported");
			return 1;
		}

		return printRequested(exec, options) ? 0 : 1;
	}

}  // namespace wbsh::date_detail

namespace wbsh {

	void registerDateBuiltin(Executor& exec) {
		exec.registerBuiltin("date", date_detail::builtin_date);
	}

}  // namespace wbsh
