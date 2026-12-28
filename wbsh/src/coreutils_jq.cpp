/**
 * @file coreutils_jq.cpp
 * @brief `jq`: options, output and exit status; the language is in the jq_*.cpp files.
 */

#include "coreutils_internal.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#endif

#include "commandio.h"
#include "executor.h"
#include "jq_eval.h"
#include "jq_input.h"
#include "jq_modules.h"
#include "jq_natives.h"
#include "jq_parser.h"
#include "jq_prelude.h"

namespace wbsh::jq_detail {

	static const char kVersion[] = "jq-1.7.1";
	static const int kSystemError = 2;
	static const int kCompileError = 3;
	static const int kNoOutput = 4;
	static const int kRuntimeError = 5;

	enum class Positional { Files, Strings, Json };

	struct Options {
		InputOptions input;
		DumpStyle style;
		bool null_input = false;
		bool raw = false;
		bool no_newline = false;
		bool nul_separated = false;
		bool unbuffered = false;
		bool exit_status = false;
		bool from_file = false;
		bool color = false;
		bool no_color = false;
		Positional positional = Positional::Files;
		const char* program = nullptr;
		std::vector<std::string> files;
		Items arguments;
		Value named = Value::object();
		bool has_library_paths = false;
		std::vector<std::string> library_paths;
	};

	// ---- options ----

	/// The options are done with, and @p status is the command's.
	struct Finished {
		bool done = false;
		int status = 0;
	};

	static const char kUsage[] =
		"Usage: jq [OPTIONS] FILTER [FILE]...\n"
		"  or:  jq [OPTIONS] --args FILTER [STRING]...\n"
		"  or:  jq [OPTIONS] --jsonargs FILTER [JSON]...\n"
		"Run each JSON input through FILTER and print the results as JSON.\n\n"
		"  -n, --null-input           run FILTER once with null, reading no input\n"
		"  -R, --raw-input            each input line is a string, not JSON\n"
		"  -s, --slurp                all inputs in one array\n"
		"  -c, --compact-output       each result on one line\n"
		"  -r, --raw-output           strings without quotes and escapes\n"
		"  -j, --join-output          like -r, without a newline after each result\n"
		"      --raw-output0          like -r, with a NUL after each result\n"
		"  -a, --ascii-output         escape everything outside ASCII\n"
		"  -S, --sort-keys            objects sorted by key\n"
		"  -C, --color-output         colors even when not writing to a terminal\n"
		"  -M, --monochrome-output    no colors\n"
		"      --tab                  indent with tabs\n"
		"      --indent N             indent with N spaces, 0 to 7\n"
		"      --unbuffered           flush after each result\n"
		"      --stream               inputs as [path, leaf] events\n"
		"      --stream-errors        like --stream, with parse errors as events\n"
		"      --seq                  application/json-seq in and out\n"
		"  -f, --from-file            the first argument is a file with the filter\n"
		"  -L DIRECTORY               look for modules in DIRECTORY\n"
		"      --arg NAME VALUE       set $NAME to the string VALUE\n"
		"      --argjson NAME JSON    set $NAME to a JSON value\n"
		"      --slurpfile NAME FILE  set $NAME to the array of values in FILE\n"
		"      --rawfile NAME FILE    set $NAME to the text of FILE\n"
		"      --args                 the arguments that follow are strings\n"
		"      --jsonargs             the arguments that follow are JSON values\n"
		"  -e, --exit-status          status 1 if the last result is false or null,\n"
		"                             4 if there is none\n"
		"  -V, --version              show the version of the language\n"
		"  -h, --help                 show this help\n\n"
		"$ARGS.named and $ARGS.positional hold the values given as arguments.\n";

	static bool usageError(const std::string& message) {
		std::fprintf(cmdErr(), "%s\nTry 'jq --help' for more information.\n", message.c_str());
		return false;
	}

	/// Long options and short letters without a value.
	struct Switch {
		char letter;
		const char* name;
		void (*apply)(Options& options);
	};

	static void setPlainOutput(Options& options) {
		options.raw = true;
	}

	static void setJoinedOutput(Options& options) {
		options.raw = true;
		options.no_newline = true;
	}

	static void setNulSeparatedOutput(Options& options) {
		setJoinedOutput(options);
		options.nul_separated = true;
	}

	static void setTabs(Options& options) {
		options.style.pretty = true;
		options.style.tabs = true;
	}

	static void setStreamErrors(Options& options) {
		options.input.json.streaming = true;
		options.input.json.errors_as_values = true;
	}

	static const Switch kSwitches[] = {
		{ 's', "slurp", [](Options& options) { options.input.slurp = true; } },
		{ 'r', "raw-output", setPlainOutput },
		{ 0, "raw-output0", setNulSeparatedOutput },
		{ 'j', "join-output", setJoinedOutput },
		{ 'c', "compact-output", [](Options& options) { options.style.pretty = false; } },
		{ 'C', "color-output", [](Options& options) { options.color = true; } },
		{ 'M', "monochrome-output", [](Options& options) { options.no_color = true; } },
		{ 'a', "ascii-output", [](Options& options) { options.style.ascii = true; } },
		{ 0, "unbuffered", [](Options& options) { options.unbuffered = true; } },
		{ 'S', "sort-keys", [](Options& options) { options.style.sorted = true; } },
		{ 'R', "raw-input", [](Options& options) { options.input.raw = true; } },
		{ 'n', "null-input", [](Options& options) { options.null_input = true; } },
		{ 'f', "from-file", [](Options& options) { options.from_file = true; } },
		{ 'b', "binary", [](Options&) {} },
		{ 0, "tab", setTabs },
		{ 0, "seq", [](Options& options) { options.input.json.sequence = true; } },
		{ 0, "stream", [](Options& options) { options.input.json.streaming = true; } },
		{ 0, "stream-errors", setStreamErrors },
		{ 'e', "exit-status", [](Options& options) { options.exit_status = true; } },
		{ 0, "args", [](Options& options) { options.positional = Positional::Strings; } },
		{ 0, "jsonargs", [](Options& options) { options.positional = Positional::Json; } },
	};

	static void showUsage(std::FILE* stream) {
		std::fputs(kUsage, stream);
	}

	/// Goes through the arguments as jq does: options may stand anywhere, a
	/// short option may be bundled, and the value of a long one is the next
	/// argument.
	class ArgumentReader {
	public:
		ArgumentReader(Executor& exec, const std::vector<std::string>& args, Options& options)
			: exec_(exec), args_(args), options_(options) {
		}

		/// False after an error message.
		bool read(Finished& finished) {
			for (; at_ < args_.size() && !finished.done; ++at_) {
				const std::string& arg = args_[at_];
				const bool is_option = !only_operands_ && arg.size() > 1 && arg[0] == '-'
					&& (arg[1] == '-' || std::isalpha(static_cast<unsigned char>(arg[1])));
				if (!(is_option ? readOption(arg, finished) : readOperand(arg))) return false;
			}

			return true;
		}

	private:
		bool readOperand(const std::string& arg) {
			if (options_.program == nullptr) {
				options_.program = arg.c_str();
				return true;
			}

			switch (options_.positional) {
				case Positional::Files:
					options_.files.push_back(arg);
					return true;
				case Positional::Strings:
					options_.arguments.push_back(Value::string(repairUtf8(arg)));
					return true;
				default:
					options_.arguments.push_back(parseJson(arg));
					if (!options_.arguments.back().is(Kind::Error)) return true;
					return usageError("jq: invalid JSON text passed to --jsonargs");
			}
		}

		bool readOption(const std::string& arg, Finished& finished) {
			if (arg == "--") {
				only_operands_ = true;
				return true;
			}

			if (arg[1] == 'L') return readLibraryPath(arg);
			if (arg[1] == '-') return readLongOption(arg.substr(2), finished);

			for (std::size_t i = 1; i < arg.size(); ++i) {
				if (!readLetter(arg[i], finished)) return usageError("jq: Unknown option " + arg);
			}

			return true;
		}

		bool readLetter(char letter, Finished& finished) {
			if (letter == 'h' || letter == 'V') {
				finish(letter == 'h', finished);
				return true;
			}

			for (const Switch& known : kSwitches) {
				if (known.letter != letter) continue;
				known.apply(options_);
				return true;
			}

			return false;
		}

		static void finish(bool help, Finished& finished) {
			if (help) showUsage(cmdOut());
			else std::fprintf(cmdOut(), "%s\n", kVersion);
			finished.done = true;
		}

		bool readLongOption(const std::string& name, Finished& finished) {
			if (name == "help" || name == "version") {
				finish(name == "help", finished);
				return true;
			}

			for (const Switch& known : kSwitches) {
				if (name != known.name) continue;
				known.apply(options_);
				return true;
			}

			if (name == "build-configuration") {
				std::fprintf(cmdOut(), "wbsh\n");
				finished.done = true;
				return true;
			}

			if (name == "indent") return readIndent();
			if (name == "arg") return readNamed(name, "value");
			if (name == "argjson") return readNamed(name, "text");
			if (name == "slurpfile" || name == "rawfile") return readNamed(name, "filename");
			return usageError("jq: Unknown option --" + name);
		}

		bool readLibraryPath(const std::string& arg) {
			options_.has_library_paths = true;
			if (arg.size() == 2 && at_ + 1 >= args_.size()) {
				return usageError("-L takes a parameter: (e.g. -L /search/path or -L/search/path)");
			}

			const std::string path = arg.size() > 2 ? arg.substr(2) : args_[++at_];
			options_.library_paths.push_back(absolutePath(exec_, path));
			return true;
		}

		bool readIndent() {
			static const int kMostSpaces = 7;
			if (at_ + 1 >= args_.size()) return usageError("jq: --indent takes one parameter");

			const std::string& text = args_[++at_];
			const bool digit = text.size() == 1 && text[0] >= '0' && text[0] <= '0' + kMostSpaces;
			if (!digit) return usageError("jq: --indent takes a number between 0 and 7");

			options_.style.tabs = false;
			options_.style.indent = text[0] - '0';
			options_.style.pretty = options_.style.indent > 0;
			return true;
		}

		bool readNamed(const std::string& option, const char* what) {
			if (at_ + 2 >= args_.size()) {
				return usageError("jq: --" + option + " takes two parameters (e.g. --" + option
					+ " varname " + what + ")");
			}

			const std::string name = args_[at_ + 1];
			const std::string& text = args_[at_ + 2];
			at_ += 2;
			if (options_.named.fields().find(name) != nullptr) return true;

			Value value;
			if (!namedValue(option, name, text, value)) return false;
			options_.named.mutableFields().set(name, std::move(value));
			return true;
		}

		bool namedValue(const std::string& option, const std::string& name, const std::string& text,
		                Value& value) {
			if (option == "arg") {
				value = Value::string(repairUtf8(text));
				return true;
			}

			if (option == "argjson") {
				value = parseJson(text);
				return !value.is(Kind::Error)
					|| usageError("jq: invalid JSON text passed to --argjson");
			}

			std::string content;
			std::string problem;
			const bool raw = option == "rawfile";
			const bool ok = raw ? readProgramFile(exec_, text, content, problem)
				: readJsonFile(exec_, text, value, problem);
			if (raw) value = Value::string(std::move(content));
			if (ok) return true;

			std::fprintf(cmdErr(), "jq: Bad JSON in --%s %s %s: %s\n", option.c_str(), name.c_str(),
				text.c_str(), problem.c_str());
			return false;
		}

		Executor& exec_;
		const std::vector<std::string>& args_;
		Options& options_;
		std::size_t at_ = 0;
		bool only_operands_ = false;
	};

	// ---- colors ----

	/// `JQ_COLORS`: the parameters of up to eight escape sequences, joined by colons.
	static bool parseColors(const std::string& text, Colors& colors) {
		static const std::size_t kLongest = 12;
		std::string* const fields[] = {
			&colors.null, &colors.falsity, &colors.truth, &colors.number, &colors.string,
			&colors.array, &colors.object, &colors.key
		};

		Colors parsed = colors;
		std::size_t start = 0;
		for (std::string* const field : fields) {
			if (start >= text.size()) break;

			const std::size_t end = (std::min)(text.find(':', start), text.size());
			const std::string code = text.substr(start, end - start);
			const bool valid = code.size() <= kLongest
				&& code.find_first_not_of("0123456789;") == std::string::npos;
			if (!valid) {
				colors = parsed;
				return false;
			}

			*field = "\x1b[" + code + "m";
			start = end + 1;
		}

		return true;
	}

	static bool wantsColor(Executor& exec, const Options& options) {
		if (options.no_color) return false;
		if (options.color) return true;
		return isConsoleStream(cmdOut()) && exec.env().get("NO_COLOR").empty();
	}

	static void setUpColors(Executor& exec, Options& options, Colors& colors) {
		const std::string chosen = exec.env().get("JQ_COLORS");
		if (!parseColors(chosen, colors)) std::fprintf(cmdErr(), "Failed to set $JQ_COLORS\n");
		if (wantsColor(exec, options)) options.style.colors = &colors;
	}

	// ---- the program ----

	/// The filter with everything it can name.
	class CompiledFilter {
	public:
		CompiledFilter(Executor& exec, const Options& options)
			: exec_(exec), options_(options), modules_(exec, program_, prelude_, options.library_paths) {
		}

		/// Zero, or the exit status after an error message.
		int compile();

		const Node* main() const { return compiled_.main; }
		ModuleTree& modules() { return modules_; }
		Value builtinNames() const;

	private:
		bool readSource(Source& source) const;
		void addConstant(const std::string& name, Value value, Names& names) const;

		Executor& exec_;
		const Options& options_;
		Program program_;
		Names prelude_;
		ModuleTree modules_;
		Compiled compiled_;
	};

	void CompiledFilter::addConstant(const std::string& name, Value value, Names& names) const {
		Name entry;
		entry.kind = Name::Kind::Constant;
		entry.name = name;
		entry.constant = std::move(value);
		names.push_back(std::move(entry));
	}

	// A `#!` line whose comment goes on in the next line belongs to the shell
	// that started the script, up to where the comment ends.
	static std::string withoutShebang(const std::string& text) {
		if (text.compare(0, 2, "#!") != 0) return text;

		const std::size_t first_end = text.find('\n');
		if (first_end == std::string::npos || first_end + 1 >= text.size()) return text;
		if (text[first_end + 1] != '#') return text;

		const std::size_t second_end = text.find('\n', first_end + 1);
		if (second_end == std::string::npos || second_end + 1 >= text.size()) return text;

		const bool continued = text[second_end - 1] == '\\' && text[second_end - 2] != '\\';
		if (!continued || text[second_end + 1] == '#') return text;

		const std::size_t third_end = text.find('\n', second_end + 1);
		return third_end == std::string::npos ? text : text.substr(third_end + 1);
	}

	bool CompiledFilter::readSource(Source& source) const {
		if (!options_.from_file) {
			source.text = repairUtf8(options_.program);
			source.origin = absolutePath(exec_, ".");
			return true;
		}

		std::string text;
		std::string problem;
		if (!readProgramFile(exec_, options_.program, text, problem)) {
			std::fprintf(cmdErr(), "jq: %s\n", problem.c_str());
			return false;
		}

		source.text = withoutShebang(text);
		source.origin = absolutePath(exec_, std::string(options_.program) + "/..");
		return true;
	}

	int CompiledFilter::compile() {
		Source source;
		if (!readSource(source)) return kSystemError;

		Source prelude;
		prelude.text = kPrelude;
		prelude.name = "<builtin>";
		Compiled builtins = jq_detail::compile(program_, prelude, {}, nullptr);
		reportErrors(builtins);
		prelude_ = std::move(builtins.definitions);

		Names names = prelude_;
		int errors = modules_.loadPersonalFile(names);
		Value arguments = Value::object();
		arguments.mutableFields().set("positional", Value::array(options_.arguments));
		arguments.mutableFields().set("named", options_.named);
		addConstant("JQ_BUILD_CONFIGURATION", Value::string("wbsh"), names);
		addConstant("ARGS", std::move(arguments), names);
		for (const Field& field : options_.named.fields()) addConstant(field.key, field.value, names);

		if (errors == 0) {
			compiled_ = jq_detail::compile(program_, source, names, &modules_);
			errors = reportErrors(compiled_);
		}

		if (errors == 0 && compiled_.main == nullptr) {
			std::fprintf(cmdErr(), "jq: error: Top-level program not given (try \".\")\n");
			errors = 1;
		}

		if (errors == 0) return 0;

		std::fprintf(cmdErr(), "jq: %d compile error%s\n", errors, errors > 1 ? "s" : "");
		return kCompileError;
	}

	Value CompiledFilter::builtinNames() const {
		Items names;
		for (const Name& name : prelude_) {
			if (name.name[0] == '_') continue;
			names.push_back(Value::string(name.name + "/" + std::to_string(name.arity)));
		}

		for (const std::string& name : nativeNames()) {
			if (name[0] != '_') names.push_back(Value::string(name));
		}

		return Value::array(std::move(names));
	}

	// ---- running ----

	class Session : public Host {
	public:
		Session(Executor& exec, const Options& options, CompiledFilter& filter)
			: exec_(exec), options_(options), filter_(filter),
			  input_(exec, options.input, options.files) {
		}

		int run(std::size_t stack_bytes);

		Value nextInput() override;
		Value inputFile() const override { return input_.fileName(); }
		double inputLine() const override { return input_.lineNumber(); }
		const Value& environment() override;
		Value searchList() const override { return filter_.modules().searchList(); }
		Value moduleInfo(const std::string& name) override { return filter_.modules().describe(name); }
		Value builtinNames() override { return filter_.builtinNames(); }
		void writeError(const std::string& text) override;

	private:
		/// How running the filter on one input ended.
		enum class Last { NoOutput, Falsy, Truthy };

		struct Outcome {
			Last last = Last::NoOutput;
			int status = 0;
			bool is_final = false;
		};

		Outcome process(Evaluator& evaluator, Value value);
		Flow write(const Value& value);
		void endOfOutput(const Evaluator& evaluator, Flow flow, Outcome& outcome);
		void reportRuntimeError(const Value& message) const;
		void writeHaltMessage(const Value& message);
		int runOnInputs(Evaluator& evaluator, Last& last);

		Executor& exec_;
		const Options& options_;
		CompiledFilter& filter_;
		InputReader input_;
		std::string text_;
		Value environment_;
		bool rejected_ = false;
	};

	Value Session::nextInput() {
		Value value;
		switch (input_.next(value)) {
			case InputReader::Result::Value:
				return value;
			case InputReader::Result::Error:
				return Value::error(value);
			default:
				return Value::error("break");
		}
	}

	const Value& Session::environment() {
		if (environment_.is(Kind::Object)) return environment_;

		environment_ = Value::object();
		for (const auto& variable : exec_.env().vars()) {
			if (!exec_.env().isExported(variable.first)) continue;
			environment_.mutableFields().set(variable.first, Value::string(repairUtf8(variable.second)));
		}

		return environment_;
	}

	void Session::writeError(const std::string& text) {
		std::fflush(cmdOut());
		std::fwrite(text.data(), 1, text.size(), cmdErr());
		std::fflush(cmdErr());
	}

	Flow Session::write(const Value& value) {
		const bool plain = options_.raw && value.is(Kind::String) && !options_.style.ascii;
		text_.clear();
		if (options_.input.json.sequence && !(options_.raw && value.is(Kind::String))) text_ = "\x1e";

		if (!plain) {
			dumpValue(value, options_.style, text_);
		} else if (options_.nul_separated && value.text().find('\0') != std::string::npos) {
			rejected_ = true;
			return Flow::Break;
		} else {
			text_ += value.text();
		}

		if (!options_.no_newline) text_.push_back('\n');
		if (options_.nul_separated) text_.push_back('\0');
		std::fwrite(text_.data(), 1, text_.size(), cmdOut());
		if (options_.unbuffered) std::fflush(cmdOut());
		return stdoutFailed() ? Flow::Break : Flow::Next;
	}

	void Session::reportRuntimeError(const Value& message) const {
		const bool is_text = message.is(Kind::String);
		const std::string text = is_text ? message.text() : dumpCompact(message);
		std::fflush(cmdOut());
		std::fprintf(cmdErr(), "jq: error (at %s)%s: %s\n", input_.position().c_str(),
			is_text ? "" : " (not a string)", text.c_str());
	}

	void Session::writeHaltMessage(const Value& message) {
		if (message.is(Kind::String)) writeError(message.text());
		else if (!message.is(Kind::Null)) writeError(dumpCompact(message) + "\n");
	}

	void Session::endOfOutput(const Evaluator& evaluator, Flow flow, Outcome& outcome) {
		if (flow == Flow::Halt) {
			if (evaluator.haltMessage().has_value()) writeHaltMessage(*evaluator.haltMessage());
			outcome.status = evaluator.haltCode();
			outcome.is_final = true;
			return;
		}

		if (rejected_) {
			reportRuntimeError(Value::string(
				"Cannot dump a string containing NUL with --raw-output0 option"));
			rejected_ = false;
			outcome.status = kRuntimeError;
			return;
		}

		if (stdoutFailed()) {
			outcome.is_final = true;
			return;
		}

		if (flow == Flow::Next) return;

		const Value message = flow == Flow::Break ? Value::string("break") : evaluator.errorMessage();
		reportRuntimeError(message);
		outcome.status = kRuntimeError;
	}

	Session::Outcome Session::process(Evaluator& evaluator, Value value) {
		Outcome outcome;
		const Flow flow = evaluator.run(filter_.main(), std::move(value), [&](Value result) {
			outcome.last = result.truthy() ? Last::Truthy : Last::Falsy;
			return write(result);
		});
		endOfOutput(evaluator, flow, outcome);
		return outcome;
	}

	int Session::runOnInputs(Evaluator& evaluator, Last& last) {
		int status = 0;
		while (input_.failures() == 0) {
			Value value;
			const InputReader::Result result = input_.next(value);
			if (result == InputReader::Result::End) break;

			if (result == InputReader::Result::Error) {
				const bool goes_on = options_.input.json.sequence;
				std::fflush(cmdOut());
				std::fprintf(cmdErr(), "jq: %s: %s\n",
					goes_on ? "ignoring parse error" : "parse error",
					value.text().c_str());
				if (goes_on) continue;
				return kRuntimeError;
			}

			const Outcome outcome = process(evaluator, std::move(value));
			status = outcome.status;
			if (status == 0 && outcome.last != Last::NoOutput) last = outcome.last;
			if (outcome.is_final) break;
		}

		return status;
	}

	int Session::run(std::size_t stack_bytes) {
		Evaluator evaluator(*this, stack_bytes);
		Last last = Last::NoOutput;
		int status = 0;
		if (options_.null_input) {
			const Outcome outcome = process(evaluator, Value());
			last = outcome.last;
			status = outcome.status;
		} else {
			status = runOnInputs(evaluator, last);
		}

		std::fflush(cmdOut());
		if (stdoutFailed()) return stdoutFailureStatus();
		if (input_.failures() > 0) return kSystemError;
		if (status != 0 || !options_.exit_status) return status;
		if (last == Last::NoOutput) return kNoOutput;
		return last == Last::Truthy ? 0 : 1;
	}

	// ---- the command ----

	struct Run {
		Session& session;
		std::size_t stack_bytes = 0;
		int status = 0;
		StandardStreams streams = commandStreams();
	};

#ifdef _WIN32
	// Reserved, not committed: a filter may recurse far deeper than the
	// shell's own thread allows.
	static const SIZE_T kStackBytes = SIZE_T{ 1 } << 30;
	static const std::size_t kStackReserve = 1 << 20;
	static const std::size_t kShellStackBytes = 1 << 19;

	static DWORD WINAPI sessionThread(LPVOID param) {
		Run& run = *static_cast<Run*>(param);
		const CommandStreams streams(run.streams);
		run.status = run.session.run(run.stack_bytes);
		return 0;
	}

	static int runOnLargeStack(Session& session) {
		Run run{ session, kStackBytes - kStackReserve };
		HANDLE thread = ::CreateThread(nullptr, kStackBytes, sessionThread, &run,
			STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
		if (thread == nullptr) return session.run(kShellStackBytes);

		::WaitForSingleObject(thread, INFINITE);
		::CloseHandle(thread);
		return run.status;
	}
#else
	static int runOnLargeStack(Session& session) {
		return session.run(1 << 22);
	}
#endif

	static void addDefaults(Options& options) {
		if (options.has_library_paths) return;
		options.library_paths = { "~/.jq", "$ORIGIN/../lib/jq", "$ORIGIN/../lib" };
	}

	static int builtin_jq(Executor& exec, const std::vector<std::string>& args) {
		Options options;
		options.style.pretty = true;
		Finished finished;
		if (!ArgumentReader(exec, args, options).read(finished)) return kSystemError;
		if (finished.done) return finished.status;

		if (options.program == nullptr) {
			if (isConsoleStream(cmdIn()) && isConsoleStream(cmdOut())) {
				showUsage(cmdErr());
				return kSystemError;
			}

			options.program = ".";
		}

		Colors colors;
		setUpColors(exec, options, colors);
		addDefaults(options);
		CompiledFilter filter(exec, options);
		const int status = filter.compile();
		if (status != 0) return status;

		Session session(exec, options, filter);
		return runOnLargeStack(session);
	}

}  // namespace wbsh::jq_detail

namespace wbsh {

	void registerJqBuiltin(Executor& exec) {
		exec.registerBuiltin("jq", jq_detail::builtin_jq);
	}

}  // namespace wbsh
