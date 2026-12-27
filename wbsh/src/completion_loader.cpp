/**
 * @file completion_loader.cpp
 * @brief Runs a tool's own completion script the first time it is needed.
 */

#include "completion_tools.h"

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  define NOMINMAX
#  include <windows.h>
#endif

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "completion.h"
#include "environment.h"
#include "executor.h"
#include "pathconv.h"

namespace wbsh {

	namespace fs = std::filesystem;

	namespace completion_loader_detail {

		struct ToolScript {
			const char* command;
			const char* text;   ///< the command that prints the script, or the script
		};

		// Missing when the tool failed or was interrupted halfway.
		static const char* const kEndOfScript = "# wbsh: end of script";

		static const ToolScript kGenerated[] = {
			{ "gh",       "gh completion -s bash" },
			{ "docker",   "docker completion bash" },
			{ "kubectl",  "kubectl completion bash" },
			{ "helm",     "helm completion bash" },
			{ "minikube", "minikube completion bash" },
			{ "rustup",   "rustup completions bash" },
			{ "cargo",    "rustup completions bash cargo" },
			{ "pip",      "pip completion --bash" },
			{ "pip3",     "pip3 completion --bash" },
			{ "pnpm",     "pnpm completion bash" },
		};

		// These answer a line rather than print a script. The program's
		// answer is not cut to the word typed, compgen does that.
		static const ToolScript kAsked[] = {
			{ "dotnet",
			  "__wbsh_complete_dotnet() {\n"
			  "	local IFS=$'\\n'\n"
			  "	COMPREPLY=($(compgen -W \"$(command dotnet complete --position"
			  " \"$COMP_POINT\" \"$COMP_LINE\" 2> /dev/null | tr -d '\\r')\" -- \"$2\"))\n"
			  "}\n"
			  "complete -o default -F __wbsh_complete_dotnet dotnet\n" },
			{ "winget",
			  "__wbsh_complete_winget() {\n"
			  "	local IFS=$'\\n'\n"
			  "	COMPREPLY=($(command winget complete --word \"$2\" --commandline"
			  " \"$COMP_LINE\" --position \"$COMP_POINT\" 2> /dev/null | tr -d '\\r'))\n"
			  "}\n"
			  "complete -o default -F __wbsh_complete_winget winget\n" },
		};

		template <std::size_t Count>
		static const ToolScript* entryFor(const ToolScript (&table)[Count],
		                                  const std::string& command) {
			for (const ToolScript& tool : table) {
				if (command == tool.command) return &tool;
			}

			return nullptr;
		}

	}  // namespace completion_loader_detail

	namespace completion_loader_detail {

		// Runs shell text without a trace: nothing printed, `$?` as before.
		static void runQuietly(Executor& exec, const std::string& text) {
			const int status = exec.lastStatus();
			exec.executeText(text, "completion");
			exec.clearFlow();
			exec.setLastStatus(status);
		}

		static std::string singleQuoted(const std::string& text) {
			std::string quoted = "'";
			for (const char letter : text) {
				if (letter == '\'') quoted += "'\\'";
				quoted.push_back(letter);
			}

			return quoted + "'";
		}

		static void sourceFile(Executor& exec, const fs::path& file) {
			const std::string path = exec.pathConv().toPosix(pathToUtf8(file));
			runQuietly(exec, ". " + singleQuoted(path) + " > /dev/null 2>&1");
		}

		static fs::path cacheFile(Executor& exec, const std::string& command) {
			const std::string base = exec.env().get("LOCALAPPDATA");
			if (base.empty()) return {};

			return utf8ToPath(exec.pathConv().toWin32(base))
				/ "wbsh" / "completions" / (command + ".bash");
		}

		// The first line of a kept script: which program file printed it.
		static std::string programStamp(Executor& exec, const std::string& program) {
			const fs::path file = utf8ToPath(exec.pathConv().toWin32(program));
			std::error_code ec;
			const std::uintmax_t size = fs::file_size(file, ec);
			const auto written = fs::last_write_time(file, ec).time_since_epoch().count();
			return "# " + program + " " + std::to_string(size) + " " + std::to_string(written);
		}

		static bool isCurrent(const fs::path& file, const std::string& stamp) {
			std::ifstream kept(file, std::ios::binary);
			std::string line;
			return std::getline(kept, line) && line == stamp;
		}

		static bool keepScript(const fs::path& file, const std::string& stamp,
		                       const std::string& script) {
			std::error_code ec;
			fs::create_directories(file.parent_path(), ec);

			// Another shell can be reading or writing the same file.
			fs::path unfinished = file;
			unfinished += "." + std::to_string(::GetCurrentProcessId());
			std::ofstream out(unfinished, std::ios::binary);
			out << stamp << "\n" << script;
			out.close();
			if (out.fail()) return false;

			fs::rename(unfinished, file, ec);
			return !ec;
		}

		static void loadGenerated(Executor& exec, const ToolScript& tool,
		                          const std::string& program) {
			const fs::path file = cacheFile(exec, tool.command);
			if (file.empty()) return;

			const std::string stamp = programStamp(exec, program);
			if (!isCurrent(file, stamp)) {
				const int status = exec.lastStatus();
				const std::string script = exec.runRaw("command " + std::string(tool.text)
					+ " 2> /dev/null && printf '\\n%s\\n' '" + kEndOfScript + "'");
				exec.setLastStatus(status);
				if (script.find(kEndOfScript) == std::string::npos) return;
				if (!keepScript(file, stamp, script)) return;
			}

			sourceFile(exec, file);
		}

	}  // namespace completion_loader_detail

	namespace completion_loader_detail {

		// Git for Windows has it under mingw64 (or clangarm64), a few levels
		// up from whichever git.exe is on PATH.
		static fs::path gitCompletionFile(Executor& exec, const std::string& program) {
			const char* const kFolders[] = { "mingw64", "clangarm64", "mingw32", "." };
			const fs::path relative = "share/git/completion/git-completion.bash";
			fs::path folder = utf8ToPath(exec.pathConv().toWin32(program)).parent_path();
			for (int level = 0; level < 3; ++level) {
				for (const char* const name : kFolders) {
					const fs::path file = folder / name / relative;
					std::error_code ec;
					if (fs::is_regular_file(file, ec)) return file;
				}

				folder = folder.parent_path();
			}

			return {};
		}

		static void load(Executor& exec, const std::string& command, const std::string& program) {
			const ToolScript* const generated = entryFor(kGenerated, command);
			const ToolScript* const asked = entryFor(kAsked, command);
			if (generated != nullptr) loadGenerated(exec, *generated, program);
			if (asked != nullptr) runQuietly(exec, asked->text);
			if (command != "git") return;

			const fs::path file = gitCompletionFile(exec, program);
			if (!file.empty()) sourceFile(exec, file);
		}

		static void markLoaded(Executor& exec, const std::string& command) {
			const CompletionSpec* const spec = exec.completionSpec(command);
			if (spec == nullptr) return;

			CompletionSpec marked = *spec;
			marked.loaded_by_tab = true;
			exec.setCompletionSpec(command, marked);
		}

		static bool isKnown(const std::string& command) {
			return command == "git" || entryFor(kGenerated, command) != nullptr
				|| entryFor(kAsked, command) != nullptr;
		}

	}  // namespace completion_loader_detail

	void loadToolCompletion(Executor& exec, const std::string& command) {
		namespace detail = completion_loader_detail;
		if (!detail::isKnown(command) || exec.isFunction(command)) return;
		if (!exec.env().get("WBSH_NO_COMPLETION_SCRIPTS").empty()) return;

		const std::string program = exec.findExecutable(command);
		if (program.empty()) return;

		detail::load(exec, command, program);
		detail::markLoaded(exec, command);
	}

}  // namespace wbsh
