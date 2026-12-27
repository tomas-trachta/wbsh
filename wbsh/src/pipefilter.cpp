/**
 * @file pipefilter.cpp
 * @brief Which carried commands can be a pipeline stage inside the shell.
 */

#include "pipefilter.h"

#include <cctype>
#include <cstring>
#include <initializer_list>

namespace wbsh {

	namespace pipefilter_detail {

		// Operands that are never file names: `tr a b`, `echo x`.
		static const int kNoFileOperands = -1;

		struct Filter {
			const char* name;
			const char* value_options;    ///< Short options that take a value.
			const char* file_options;     ///< Short options whose value is a file.
			const char* refused_options;  ///< Short options that need a process.
			int leading_operands;         ///< Operands before the files, or kNoFileOperands.
		};

		static const Filter kFilters[] = {
			{ "awk",       "Fv",       "",   "f",    1 },
			{ "base64",    "w",        "",   "",     0 },
			{ "cat",       "",         "",   "",     0 },
			{ "cksum",     "a",        "",   "",     0 },
			{ "column",    "cso",      "",   "",     0 },
			{ "comm",      "",         "",   "",     0 },
			{ "cut",       "bcdf",     "",   "",     0 },
			{ "echo",      "",         "",   "",     kNoFileOperands },
			{ "egrep",     "efmABC",   "f",  "rRdD", 1 },
			{ "expand",    "t",        "",   "",     0 },
			{ "fgrep",     "efmABC",   "f",  "rRdD", 1 },
			{ "fmt",       "gwp",      "",   "",     0 },
			{ "fold",      "w",        "",   "",     0 },
			{ "gawk",      "Fv",       "",   "f",    1 },
			{ "grep",      "efmABC",   "f",  "rRdD", 1 },
			{ "head",      "nc",       "",   "",     0 },
			{ "hexdump",   "nsef",     "f",  "",     0 },
			{ "join",      "12aejotv", "",   "",     0 },
			{ "jq",        "fL",       "fL", "",     1 },
			{ "md5sum",    "",         "",   "",     0 },
			{ "nl",        "bdfhilnsvw", "", "",     0 },
			{ "od",        "ANjtwS",   "",   "",     0 },
			{ "paste",     "d",        "",   "",     0 },
			{ "printf",    "",         "",   "v",    kNoFileOperands },
			{ "rev",       "",         "",   "",     0 },
			{ "sed",       "efl",      "f",  "i",    1 },
			{ "seq",       "",         "",   "",     kNoFileOperands },
			{ "sha1sum",   "",         "",   "",     0 },
			{ "sha256sum", "",         "",   "",     0 },
			{ "sha512sum", "",         "",   "",     0 },
			{ "sort",      "koStT",    "o",  "",     0 },
			{ "strings",   "nte",      "",   "",     0 },
			{ "tac",       "s",        "",   "",     0 },
			{ "tail",      "ncs",      "",   "fF",   0 },
			{ "tee",       "",         "",   "",     0 },
			{ "tr",        "",         "",   "",     kNoFileOperands },
			{ "unexpand",  "t",        "",   "",     0 },
			{ "uniq",      "fsw",      "",   "",     0 },
			{ "wc",        "",         "",   "",     0 },
			{ "xxd",       "clsgo",    "",   "",     0 },
			{ "yes",       "",         "",   "",     kNoFileOperands },
		};

		static const Filter* findFilter(const std::string& name) {
			for (const Filter& filter : kFilters) {
				if (name == filter.name) return &filter;
			}

			return nullptr;
		}

		static bool startsWithAny(const std::string& text,
				std::initializer_list<const char*> prefixes) {
			for (const char* prefix : prefixes) {
				if (text.compare(0, std::strlen(prefix), prefix) == 0) return true;
			}

			return false;
		}

		static bool containsAny(const std::string& text, std::initializer_list<const char*> parts) {
			for (const char* part : parts) {
				if (text.find(part) != std::string::npos) return true;
			}

			return false;
		}

		// These name this process's own descriptors or a pipe another part
		// of the command line reads.
		static bool namesDescriptor(const std::string& argument) {
			return containsAny(argument, { "/dev/std", "/dev/fd/", "/dev/tty", "/proc/",
				"\\\\.\\pipe\\", "//./pipe/" });
		}

		// Long options may be abbreviated, so the shortest spelling counts.
		static bool refusesLongOption(const Filter& filter, const std::string& option) {
			const std::string name = filter.name;
			if (name == "awk" || name == "gawk") return true;
			if (name == "tail") return startsWithAny(option, { "--f", "--r", "--p" });
			if (name == "sed") return startsWithAny(option, { "--i" });

			const bool grep = name == "grep" || name == "egrep" || name == "fgrep";
			return grep && startsWithAny(option, { "--rec", "--de", "--di" });
		}

		static bool longOptionOpensFile(const std::string& option) {
			return startsWithAny(option, { "--file", "--files0", "--from", "--output", "--random",
				"--exclude-from", "--slurpfile", "--rawfile", "--argfile" });
		}

		struct ArgumentScan {
			const Filter& filter;
			std::vector<std::string> operands;
			bool script_given = false;
			bool opens_files = false;
			bool refused = false;
		};

		// True when the option's value is the next argument.
		static bool scanShortOptions(ArgumentScan& scan, const std::string& cluster) {
			for (std::size_t i = 1; i < cluster.size(); ++i) {
				const char option = cluster[i];
				if (std::strchr(scan.filter.refused_options, option) != nullptr) scan.refused = true;
				if (std::strchr(scan.filter.value_options, option) == nullptr) continue;

				if (std::strchr(scan.filter.file_options, option) != nullptr) scan.opens_files = true;
				if (option == 'e' || option == 'f') scan.script_given = true;
				return i + 1 == cluster.size();
			}

			return false;
		}

		static void scanLongOption(ArgumentScan& scan, const std::string& option) {
			if (refusesLongOption(scan.filter, option)) scan.refused = true;
			if (longOptionOpensFile(option)) scan.opens_files = true;
			if (startsWithAny(option, { "--regexp", "--expression", "--file" })) {
				scan.script_given = true;
			}
		}

		static void scanArguments(ArgumentScan& scan, const std::vector<std::string>& args) {
			bool options_ended = false;
			for (std::size_t i = 0; i < args.size(); ++i) {
				const std::string& argument = args[i];
				const bool option = !options_ended && argument.size() > 1 && argument[0] == '-';
				if (!option) {
					scan.operands.push_back(argument);
				} else if (argument == "--") {
					options_ended = true;
				} else if (argument[1] == '-') {
					scanLongOption(scan, argument);
				} else if (scanShortOptions(scan, argument)) {
					++i;
				}
			}
		}

		static bool hasFileOperand(const ArgumentScan& scan) {
			if (scan.filter.leading_operands == kNoFileOperands) return false;

			std::size_t first = scan.script_given
				? 0 : static_cast<std::size_t>(scan.filter.leading_operands);
			for (; first < scan.operands.size(); ++first) {
				if (scan.operands[first] != "-") return true;
			}

			return false;
		}

		static bool hasSinglePipe(const std::string& program) {
			for (std::size_t at = program.find('|'); at != std::string::npos;
					at = program.find('|', at)) {
				if (at + 1 >= program.size() || program[at + 1] != '|') return true;
				at += 2;
			}

			return false;
		}

		static FilterUse awkProgramUse(const std::string& program) {
			if (hasSinglePipe(program) || containsAny(program, { "system", "@" })) {
				return FilterUse::Process;
			}

			return containsAny(program, { ">", "getline" })
				? FilterUse::OpensFiles : FilterUse::StreamsOnly;
		}

		// sed's r, R, w and W, and the w flag of s: such a letter first in a
		// command, or behind other flags and before a blank. A letter in a
		// text can look the same, which only costs that stage its thread.
		static bool sedScriptMayOpenFile(const std::string& script) {
			for (std::size_t i = 0; i < script.size(); ++i) {
				if (std::strchr("rRwW", script[i]) == nullptr) continue;

				std::size_t before = i;
				while (before > 0 && std::strchr(" \t", script[before - 1]) != nullptr) --before;
				if (before == 0) return true;

				const unsigned char previous = static_cast<unsigned char>(script[before - 1]);
				const bool blank_follows = i + 1 < script.size()
					&& std::strchr(" \t", script[i + 1]) != nullptr;
				if (std::isalpha(previous) == 0 && previous != '\\') return true;
				if (blank_follows && std::strchr("gpeiImM", previous) != nullptr) return true;
			}

			return false;
		}

		static FilterUse scriptUse(const ArgumentScan& scan, const std::vector<std::string>& args) {
			const std::string name = scan.filter.name;
			if (name == "awk" || name == "gawk") {
				return scan.operands.empty() ? FilterUse::Process : awkProgramUse(scan.operands[0]);
			}

			if (name != "sed") return FilterUse::StreamsOnly;

			for (const std::string& argument : args) {
				if (sedScriptMayOpenFile(argument)) return FilterUse::OpensFiles;
			}

			return FilterUse::StreamsOnly;
		}

		static bool anyNamesDescriptor(const std::vector<std::string>& args) {
			for (const std::string& argument : args) {
				if (namesDescriptor(argument)) return true;
			}

			return false;
		}

	}  // namespace pipefilter_detail

	bool isPipelineFilter(const std::string& name) {
		return pipefilter_detail::findFilter(name) != nullptr;
	}

	FilterUse filterUse(const std::string& name, const std::vector<std::string>& args) {
		using namespace pipefilter_detail;

		const Filter* filter = findFilter(name);
		if (filter == nullptr) return FilterUse::Process;
		if (name == "echo") return FilterUse::StreamsOnly;
		if (name == "printf") {
			const bool to_variable = !args.empty() && args[0].compare(0, 2, "-v") == 0;
			return to_variable ? FilterUse::Process : FilterUse::StreamsOnly;
		}

		ArgumentScan scan{ *filter, {}, false, false, false };
		scanArguments(scan, args);
		if (scan.refused || anyNamesDescriptor(args)) return FilterUse::Process;

		const FilterUse script = scriptUse(scan, args);
		if (script == FilterUse::Process) return script;
		if (scan.opens_files || hasFileOperand(scan)) return FilterUse::OpensFiles;
		return script;
	}

}  // namespace wbsh
