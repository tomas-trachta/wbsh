/**
 * @file agent_setup.cpp
 * @brief `wbsh setup claude-code`: makes wbsh the shell of Claude Code's Bash tool.
 *
 * Claude Code accepts only a program called bash or sh, so it gets a copy of
 * wbsh.exe in a folder of its own. The installers run `--refresh` to keep that
 * copy at their version, and `--undo` when wbsh is uninstalled.
 */

#include "agent_setup.h"

#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#include "asciitext.h"
#include "commandio.h"
#include "cron_internal.h"
#include "diagnostics.h"
#include "environment.h"
#include "jq_json.h"
#include "jq_value.h"
#include "optscan.h"
#include "pathconv.h"
#include "setup.h"
#include "update_install.h"

namespace wbsh {

	namespace fs = std::filesystem;

	namespace agent_setup_detail {

		enum SetupOption { kOptUndo, kOptRefresh };

		struct Settings {
			fs::path         file;
			jq_detail::Value content = jq_detail::Value::object();
		};

	}  // namespace agent_setup_detail

	using agent_setup_detail::Settings;
	using jq_detail::Fields;
	using jq_detail::Kind;
	using jq_detail::Value;

	static const char* const kClaudeCode = "claude-code";
	static const char* const kShellVariable = "CLAUDE_CODE_GIT_BASH_PATH";

	static int setupError(const std::string& message) {
		std::fprintf(cmdErr(), "wbsh: setup: %s\n", message.c_str());
		return 1;
	}

	static std::string nativeText(fs::path path) {
		return pathToUtf8(path.make_preferred());
	}

	static fs::path agentShell(const fs::path& self) {
		if (lowerAscii(pathToUtf8(self.filename())) == "bash.exe") return self;

		return self.parent_path() / "agents" / "bash.exe";
	}

	static fs::path settingsFile(const Environment& env) {
		const PathConv path_conv;
		const std::string config = env.get("CLAUDE_CONFIG_DIR");
		const fs::path folder = config.empty()
			? utf8ToPath(path_conv.toWin32(env.get("USERPROFILE"))) / ".claude"
			: utf8ToPath(path_conv.toWin32(config));

		// Saving replaces the file, which would cut a link into a dotfiles folder.
		std::error_code ec;
		const fs::path file = folder / "settings.json";
		return fs::is_symlink(file, ec) ? fs::canonical(file, ec) : file;
	}

	static bool holdsSettings(const Value& content) {
		if (!content.is(Kind::Object)) return false;

		const Value* variables = content.fields().find("env");
		return variables == nullptr || variables->is(Kind::Object);
	}

	static bool readSettings(Settings& settings) {
		std::error_code ec;
		if (!fs::exists(settings.file, ec)) return true;

		std::string text;
		if (!readWholeFile(settings.file, text, ec)) {
			setupError("cannot read " + nativeText(settings.file));
			return false;
		}

		if (trimText(text).empty()) return true;

		settings.content = jq_detail::parseJson(text);
		if (holdsSettings(settings.content)) return true;

		setupError(nativeText(settings.file)
			+ " is not a valid settings file; nothing was changed");
		return false;
	}

	static bool writeSettings(const Settings& settings) {
		jq_detail::DumpStyle style;
		style.pretty = true;
		std::string text;
		jq_detail::dumpValue(settings.content, style, text);

		std::error_code ec;
		if (writeWholeFile(settings.file, text + "\n", ec)) return true;

		setupError("cannot write " + nativeText(settings.file));
		return false;
	}

	static std::string chosenShell(const Value& content) {
		const Value* variables = content.fields().find("env");
		if (variables == nullptr) return {};

		const Value* shell = variables->fields().find(kShellVariable);
		return shell != nullptr && shell->is(Kind::String) ? shell->text() : std::string();
	}

	static void chooseShell(Value& content, const fs::path& shell) {
		Fields& fields = content.mutableFields();
		if (fields.find("env") == nullptr) fields.set("env", Value::object());

		fields.find("env")->mutableFields().set(kShellVariable, Value::string(nativeText(shell)));
	}

	static void forgetShell(Value& content) {
		Fields& fields = content.mutableFields();
		Fields& variables = fields.find("env")->mutableFields();
		variables.remove(kShellVariable);
		if (variables.empty()) fields.remove("env");
	}

	static bool isSameShell(const std::string& chosen, const fs::path& shell) {
		if (chosen.empty()) return false;

		std::error_code ec;
		return lowerAscii(chosen) == lowerAscii(nativeText(shell))
			|| fs::equivalent(utf8ToPath(chosen), shell, ec);
	}

	static bool isManagedByInstaller(const fs::path& program) {
		for (const InstalledProduct& product : installedProducts()) {
			if (isInsideFolder(program, product.folder)) return true;
		}

		return false;
	}

	static void reportShell(const Settings& settings, const fs::path& shell,
			const std::string& before) {
		std::FILE* out = cmdOut();
		std::fprintf(out, "Claude Code runs its commands in wbsh %s from its next start.\n",
			programVersion(shell).c_str());
		std::fprintf(out, "  shell:    %s\n", nativeText(shell).c_str());
		std::fprintf(out, "  settings: %s\n", nativeText(settings.file).c_str());
		if (!before.empty() && !isSameShell(before, shell)) {
			std::fprintf(out, "  before:   %s\n", before.c_str());
		}

		std::fputs("To check, ask it to run: echo $WBSH_VERSION\n"
			"To go back: wbsh setup claude-code --undo\n", out);
		if (!isManagedByInstaller(shell)) {
			std::fputs("No installer updates this copy: "
				"after replacing wbsh.exe, run this again.\n", out);
		}
	}

	static int useWbsh(Settings& settings, const fs::path& self) {
		const fs::path shell = agentShell(self);
		if (shell != self && !copyAsBash(self, shell)) {
			return setupError("cannot copy wbsh to " + nativeText(shell));
		}

		const std::string before = chosenShell(settings.content);
		if (!isSameShell(before, shell)) {
			chooseShell(settings.content, shell);
			if (!writeSettings(settings)) return 1;
		}

		reportShell(settings, shell, before);
		return 0;
	}

	static int stopUsingWbsh(Settings& settings, const fs::path& shell) {
		const std::string chosen = chosenShell(settings.content);
		if (chosen.empty()) {
			std::fputs("Claude Code is not set to use wbsh.\n", cmdOut());
			return 0;
		}

		if (!isSameShell(chosen, shell)) {
			return setupError("Claude Code uses " + chosen
				+ ", not this wbsh; nothing was changed");
		}

		forgetShell(settings.content);
		if (!writeSettings(settings)) return 1;

		std::fputs("Claude Code looks for Git Bash again from its next start.\n", cmdOut());
		return 0;
	}

	static int refreshShell(const fs::path& self) {
		const fs::path shell = agentShell(self);
		std::error_code ec;
		if (shell == self || !fs::exists(shell, ec)) return 0;

		return copyAsBash(self, shell) ? 0 : setupError("cannot update " + nativeText(shell));
	}

	static bool namesClaudeCode(const std::vector<std::string>& operands) {
		if (operands.size() == 1 && operands.front() == kClaudeCode) return true;

		if (operands.size() > 1) setupError("extra operand '" + operands[1] + "'");
		else if (!operands.empty()) setupError("cannot set up '" + operands.front() + "'");
		std::fputs("Usage: wbsh setup claude-code [--undo]\n", cmdErr());
		return false;
	}

	static bool hasOption(const OptScanResult& scan, int id) {
		for (const OptHit& hit : scan.hits) {
			if (hit.id == id) return true;
		}

		return false;
	}

	int runSetup(const std::vector<std::string>& args) {
		static const std::vector<OptDef> kOptions = {
			{ agent_setup_detail::kOptUndo, 0, "undo", OptArg::None },
			{ agent_setup_detail::kOptRefresh, 0, "refresh", OptArg::None },
		};
		Environment env;
		prepareEnv(env);
		const DiagnosticsBinding diagnostics(env);

		OptScanResult scan;
		if (!scanOptions("setup", args, kOptions, scan)) return 2;
		if (!namesClaudeCode(scan.operands)) return 2;

		const fs::path self = utf8ToPath(selfExecutablePath());
		if (hasOption(scan, agent_setup_detail::kOptRefresh)) return refreshShell(self);

		Settings settings;
		settings.file = settingsFile(env);
		if (!readSettings(settings)) return 1;
		if (hasOption(scan, agent_setup_detail::kOptUndo)) {
			return stopUsingWbsh(settings, agentShell(self));
		}

		return useWbsh(settings, self);
	}

}  // namespace wbsh
