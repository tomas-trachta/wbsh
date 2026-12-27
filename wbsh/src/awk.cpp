/**
 * @file awk.cpp
 * @brief Built-in awk(1): command-line handling and the run of one program.
 *
 * The language lives in awk_lexer.cpp, awk_parser.cpp and the awk_interp.h
 * interpreter (awk_interp.cpp, awk_fields.cpp, awk_builtins.cpp, awk_io.cpp).
 */

#include "awk.h"

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  define NOMINMAX
#  include <windows.h>
#endif

#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "awk_interp.h"
#include "commandio.h"
#include "environment.h"
#include "executor.h"
#include "optscan.h"

namespace wbsh {

	namespace awk_detail {

		struct Invocation {
			std::string program_text;
			std::string field_separator;
			bool has_field_separator = false;
			std::vector<std::string> operands;
			std::vector<std::string> var_assigns;
			bool have_program = false;
			bool program_from_file = false;
		};

		static void addProgramText(const std::string& text, Invocation& invocation) {
			if (invocation.program_from_file) invocation.program_text += "\n";
			invocation.program_text += text;
			invocation.have_program = true;
			invocation.program_from_file = true;
		}

		static bool loadProgramFile(Executor& exec, const std::string& path,
				Invocation& invocation) {
			const std::string native = exec.pathConv().toWin32(path);
			std::ifstream file(utf8ToPath(native), std::ios::binary);
			if (!file) {
				std::fprintf(cmdErr(), "awk: cannot open program file: %s\n", path.c_str());
				return false;
			}

			std::ostringstream contents;
			contents << file.rdbuf();
			addProgramText(contents.str(), invocation);
			return true;
		}

		static bool addVarAssign(const std::string& assignment, Invocation& invocation) {
			if (!isAssignmentOperand(assignment)) {
				std::fprintf(cmdErr(), "awk: invalid -v argument: %s\n", assignment.c_str());
				return false;
			}

			invocation.var_assigns.push_back(assignment);
			return true;
		}

		static void takeProgramOrOperand(const std::string& arg, Invocation& invocation) {
			if (invocation.have_program) {
				invocation.operands.push_back(arg);
				return;
			}

			invocation.program_text = arg;
			invocation.have_program = true;
		}

		static void setFieldSeparator(const std::string& value, Invocation& invocation) {
			invocation.field_separator = value;
			invocation.has_field_separator = true;
		}

		static bool applyOption(Executor& exec, const OptHit& hit, Invocation& invocation) {
			switch (hit.id) {
				case 'e':
					addProgramText(hit.value, invocation);
					return true;
				case 'f':
					return loadProgramFile(exec, hit.value, invocation);
				case 'F':
					setFieldSeparator(hit.value, invocation);
					return true;
				case 'v':
					return addVarAssign(hit.value, invocation);
				default:
					return true;
			}
		}

		static const std::vector<OptDef> kAwkOptions = {
			{ 'e', 'e', "source",          OptArg::Required },
			{ 'f', 'f', "file",            OptArg::Required },
			{ 'F', 'F', "field-separator", OptArg::Required },
			{ 'O', 'O', "optimize",        OptArg::None },
			{ 'P', 'P', "posix",           OptArg::None },
			{ 'r', 'r', "re-interval",     OptArg::None },
			{ 'v', 'v', "assign",          OptArg::Required },
		};

		// Options come first; the program text (unless -f gave one) and the
		// operands follow.
		static int parseArgs(Executor& exec, const std::vector<std::string>& args,
				Invocation& invocation) {
			OptScanResult scan;
			if (!scanOptions("awk", args, kAwkOptions, scan, OptOrder::StopAtOperand)) {
				return kUsageError;
			}

			for (const OptHit& hit : scan.hits) {
				if (!applyOption(exec, hit, invocation)) return kUsageError;
			}

			for (const std::string& operand : scan.operands) {
				takeProgramOrOperand(operand, invocation);
			}

			return 0;
		}

		static void populateEnviron(Executor& exec, Interpreter& interp) {
			const Environment& env = exec.env();
			AwkArray& environ_array = interp.globalArray(kENVIRON);
			for (const auto& var : env.vars()) {
				if (!env.isExported(var.first)) continue;

				environ_array[var.first] = AwkValue::input(var.second);
			}
		}

		static void populateArgv(const Invocation& invocation, Interpreter& interp) {
			AwkArray& argv = interp.globalArray(kARGV);
			argv["0"] = AwkValue::str("awk");
			for (std::size_t i = 0; i < invocation.operands.size(); ++i) {
				argv[std::to_string(i + 1)] = AwkValue::input(invocation.operands[i]);
			}

			const auto argc = static_cast<double>(invocation.operands.size() + 1);
			interp.setGlobal(kARGC, AwkValue::num(argc));
		}

		// POSIX: `-F t` means a tab; other values get the string escapes.
		static std::string fieldSeparatorValue(const std::string& raw) {
			if (raw == "t") return "\t";
			return expandEscapes(raw);
		}

		static void applyInvocation(const Invocation& invocation, Interpreter& interp) {
			if (invocation.has_field_separator) {
				const std::string separator = fieldSeparatorValue(invocation.field_separator);
				interp.setGlobal(kFS, AwkValue::str(separator));
			}

			for (const auto& assignment : invocation.var_assigns) {
				applyAssignmentOperand(interp, assignment);
			}
		}

		// A program made only of BEGIN blocks (and functions) never reads its input.
		static bool readsInput(const AwkProgram& program) {
			for (const auto& rule : program.rules) {
				if (rule.pattern.kind != AwkPattern::Begin) return true;
			}

			return false;
		}

		static int runProgram(Executor& exec, const Invocation& invocation, AwkProgram& program) {
			Interpreter interp(program, exec);
			populateEnviron(exec, interp);
			populateArgv(invocation, interp);
			applyInvocation(invocation, interp);

			interp.runBegins();
			if (!interp.exiting && readsInput(program)) interp.runMainInput();
			interp.runEnds();
			interp.closeAllStreams();

			if (interp.input_error && interp.exit_status == 0) return kUsageError;
			return interp.exit_status;
		}

		struct ProgramRun {
			Executor& exec;
			const Invocation& invocation;
			AwkProgram& program;
			StandardStreams streams = commandStreams();
			int status = 0;
		};

#ifdef _WIN32
		// Reserved, not committed: deep awk recursion needs far more than the
		// default 1 MB stack of the shell's own thread.
		static const SIZE_T kInterpreterStackBytes = 512u * 1024u * 1024u;

		static DWORD WINAPI programThread(LPVOID param) {
			ProgramRun& run = *static_cast<ProgramRun*>(param);
			const CommandStreams streams(run.streams);
			run.status = runProgram(run.exec, run.invocation, run.program);
			return 0;
		}

		static int runOnLargeStack(ProgramRun& run) {
			HANDLE thread = ::CreateThread(nullptr, kInterpreterStackBytes, programThread, &run,
				STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
			if (thread == nullptr) return runProgram(run.exec, run.invocation, run.program);

			::WaitForSingleObject(thread, INFINITE);
			::CloseHandle(thread);
			return run.status;
		}
#else
		static int runOnLargeStack(ProgramRun& run) {
			return runProgram(run.exec, run.invocation, run.program);
		}
#endif

	}  // namespace awk_detail

	int builtin_awk(Executor& exec, const std::vector<std::string>& args) {
		using namespace awk_detail;

		Invocation invocation;
		const int status = parseArgs(exec, args, invocation);
		if (status != 0) return status;
		if (!invocation.have_program) {
			std::fprintf(cmdErr(), "awk: missing program text\n");
			return kUsageError;
		}

		AwkProgram program;
		std::string error;
		if (!parseAwkProgram(invocation.program_text, program, error)) {
			std::fprintf(cmdErr(), "%s\n", error.c_str());
			return kUsageError;
		}

		ProgramRun run{ exec, invocation, program };
		return runOnLargeStack(run);
	}

}  // namespace wbsh
