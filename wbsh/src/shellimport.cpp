/**
 * @file shellimport.cpp
 * @brief `wbsh-import` copies the aliases and exports of ~/.bashrc into
 *        ~/.wbshrc and puts the history of bash and PowerShell in front of
 *        wbsh's own.
 *
 * Only plain `alias` and `export` commands are taken, as they are written;
 * one inside an `if` or a function depends on things a copy would lose.
 * What ~/.wbshrc and the history hold already is left as it is, so the
 * command can be run again.
 */

#include "shellimport.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <unordered_set>
#include <vector>

#include "coreutils_internal.h"
#include "commandio.h"
#include "executor.h"
#include "history.h"
#include "lexer.h"
#include "parser.h"
#include "pathconv.h"

namespace wbsh {

	namespace import_detail {

		static const int kUsageStatus = 2;
		static const char* const kUsage = "Usage: wbsh-import [-n] [settings] [history]";
		static const char* const kPowerShellHistory =
			"/Microsoft/Windows/PowerShell/PSReadLine/ConsoleHost_history.txt";

		struct Request {
			bool settings = false;
			bool history = false;
			bool dry_run = false;
		};

		/// An `alias` or `export` command of a startup file.
		struct Setting {
			bool alias = false;
			std::vector<std::string> names;
			std::string text;
		};

		static std::string homeFile(Executor& exec, const std::string& name) {
			return exec.env().get("HOME") + "/" + name;
		}

		static bool isFile(Executor& exec, const std::string& path) {
			std::error_code ec;
			return std::filesystem::is_regular_file(utf8ToPath(exec.pathConv().toWin32(path)), ec);
		}

		static std::string powerShellHistory(Executor& exec) {
			const std::string roaming = exec.env().get("APPDATA");
			return roaming.empty() ? std::string()
				: exec.pathConv().toPosix(roaming) + kPowerShellHistory;
		}

		static std::string fileText(Executor& exec, const std::string& path) {
			std::ifstream file(utf8ToPath(exec.pathConv().toWin32(path)), std::ios::binary);
			const std::istreambuf_iterator<char> end;
			std::string text{ std::istreambuf_iterator<char>(file), end };
			text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
			return text;
		}

		static bool definesSomething(const SimpleCommand& command) {
			if (command.words.size() < 2 || !command.redirs.empty()) return false;

			return command.words[0].raw == "alias" || command.words[0].raw == "export";
		}

		// `export NAME` alone says nothing about the value, and an option
		// changes what the command does.
		static bool takeSetting(const Node& node, Setting& setting) {
			if (node.kind != Node::Kind::SimpleCommand || node.source_text == nullptr) return false;

			const auto& command = static_cast<const SimpleCommand&>(node);
			if (!definesSomething(command)) return false;

			setting.alias = command.words[0].raw == "alias";
			for (std::size_t i = 1; i < command.words.size(); ++i) {
				const std::string& word = command.words[i].raw;
				const std::size_t equals = word.find('=');
				if (word[0] == '-' || equals == std::string::npos || equals == 0) return false;

				setting.names.push_back(word.substr(0, equals));
			}

			setting.text = node.source_text->substr(node.src_start, node.src_end - node.src_start);
			return true;
		}

		static const Node* onlyCommand(const Node* node) {
			if (node == nullptr || node->kind != Node::Kind::Pipeline) return node;

			const auto& pipeline = static_cast<const Pipeline&>(*node);
			const bool plain = pipeline.commands.size() == 1 && !pipeline.bang && !pipeline.timed;
			return plain ? pipeline.commands[0] : nullptr;
		}

		static std::vector<Setting> settingsIn(const std::string& text) {
			Lexer lexer(text);
			std::vector<Token> tokens = lexer.tokenize();
			Parser parser(std::move(tokens), lexer.source());
			const Node* root = parser.parseProgram();

			std::vector<Setting> settings;
			if (root == nullptr || root->kind != Node::Kind::List) return settings;

			for (const ListItem& item : static_cast<const List&>(*root).items) {
				const Node* command = item.background ? nullptr : onlyCommand(item.command);
				Setting setting;
				if (command != nullptr && takeSetting(*command, setting)) {
					settings.push_back(std::move(setting));
				}
			}

			return settings;
		}

		static std::string settingKey(const Setting& setting, const std::string& name) {
			return (setting.alias ? "alias " : "export ") + name;
		}

		static std::set<std::string> definedKeys(const std::vector<Setting>& settings) {
			std::set<std::string> keys;
			for (const Setting& setting : settings) {
				for (const std::string& name : setting.names) {
					keys.insert(settingKey(setting, name));
				}
			}

			return keys;
		}

		// PATH and other variables are often extended step by step, so all
		// steps are taken or, when ~/.wbshrc sets the variable, none.
		static std::vector<Setting> newSettings(Executor& exec) {
			const std::set<std::string> defined =
				definedKeys(settingsIn(fileText(exec, homeFile(exec, ".wbshrc"))));
			std::vector<Setting> fresh;
			for (const char* file : { ".bashrc", ".bash_aliases" }) {
				for (Setting& setting : settingsIn(fileText(exec, homeFile(exec, file)))) {
					const bool known = std::any_of(setting.names.begin(), setting.names.end(),
						[&](const std::string& name) {
							return defined.count(settingKey(setting, name)) != 0;
						});
					if (!known) fresh.push_back(std::move(setting));
				}
			}

			return fresh;
		}

		static std::string joinedText(const std::vector<Setting>& settings) {
			std::string text;
			for (const Setting& setting : settings) text += setting.text + "\n";

			return text;
		}

		static bool appendToStartupFile(Executor& exec, const std::string& settings) {
			const std::string path = homeFile(exec, ".wbshrc");
			const std::string before = fileText(exec, path);
			std::string text;
			if (!before.empty()) text = before.back() == '\n' ? "\n" : "\n\n";
			text += "# Copied from ~/.bashrc and ~/.bash_aliases by wbsh-import\n" + settings;

			std::ofstream file(utf8ToPath(exec.pathConv().toWin32(path)),
				std::ios::binary | std::ios::app);
			file << text;
			file.close();
			return !file.fail();
		}

		static int importSettings(Executor& exec, bool dry_run) {
			const std::vector<Setting> settings = newSettings(exec);
			const std::string text = joinedText(settings);
			if (settings.empty()) {
				std::fprintf(cmdOut(), "settings: nothing new in ~/.bashrc and ~/.bash_aliases\n");
				return 0;
			}

			std::fprintf(cmdOut(),
				"settings: %zu from ~/.bashrc and ~/.bash_aliases to ~/.wbshrc\n",
				settings.size());
			if (dry_run) {
				std::fputs(text.c_str(), cmdOut());
				return 0;
			}

			if (!appendToStartupFile(exec, text)) {
				perr("wbsh-import", "~/.wbshrc: cannot write");
				return 1;
			}

			std::fflush(cmdOut());
			exec.executeText(text, "wbsh-import");
			return 0;
		}

		// PSReadLine writes a command of several lines with a backtick at
		// the end of each but the last.
		static HistoryList powerShellCommands(Executor& exec) {
			HistoryList list;
			const std::string text = fileText(exec, powerShellHistory(exec));
			std::string command;
			std::size_t start = 0;
			while (start < text.size()) {
				const std::size_t end = (std::min)(text.find('\n', start), text.size());
				command += text.substr(start, end - start);
				start = end + 1;
				if (!command.empty() && command.back() == '`') {
					command.back() = '\n';
					continue;
				}

				if (!command.empty()) addToHistoryList(list, command, 0, 0);
				command.clear();
			}

			return list;
		}

		static HistoryList bashCommands(Executor& exec) {
			HistoryList list;
			const std::string path = homeFile(exec, ".bash_history");
			readHistoryFile(exec.pathConv().toWin32(path), list, true);
			return list;
		}

		// The newest copy of each command that `seen` does not have yet, in
		// the order of the file.
		static HistoryList unseenCommands(const HistoryList& from,
		                                  std::unordered_set<std::string>& seen) {
			std::vector<std::size_t> kept;
			for (std::size_t i = from.commands.size(); i > 0; --i) {
				const std::string& command = from.commands[i - 1];
				if (!command.empty() && seen.insert(command).second) kept.push_back(i - 1);
			}

			HistoryList list;
			for (auto at = kept.rbegin(); at != kept.rend(); ++at) {
				addToHistoryList(list, from.commands[*at], 0, from.times[*at]);
			}

			return list;
		}

		static void appendList(HistoryList& list, const HistoryList& more) {
			for (std::size_t i = 0; i < more.commands.size(); ++i) {
				addToHistoryList(list, more.commands[i], more.statuses[i], more.times[i],
					more.runs[i]);
			}
		}

		static std::size_t reportFound(const char* where, const HistoryList& list) {
			std::fprintf(cmdOut(), "history: %zu %s from %s\n", list.commands.size(),
				list.commands.size() == 1 ? "command" : "commands", where);
			return list.commands.size();
		}

		// The commands typed in wbsh stay the newest, so the limit on the
		// history cuts the imported ones first.
		static int importHistory(Executor& exec, bool dry_run) {
			const std::string histfile = exec.env().get("HISTFILE");
			const std::string path = histfile.empty() ? std::string()
				: exec.pathConv().toWin32(histfile);
			HistoryList own;
			if (!path.empty()) readHistoryFile(path, own);

			std::unordered_set<std::string> seen(own.commands.begin(), own.commands.end());
			seen.insert(exec.history().begin(), exec.history().end());
			const HistoryList bash = unseenCommands(bashCommands(exec), seen);
			HistoryList imported = unseenCommands(powerShellCommands(exec), seen);
			const std::size_t found = reportFound("PowerShell", imported)
				+ reportFound("~/.bash_history", bash);
			if (dry_run || found == 0) return 0;

			appendList(imported, bash);
			exec.prependHistory(imported);
			if (path.empty()) return 0;

			appendList(imported, own);
			if (writeHistoryFile(path, imported, 0)) return 0;

			perr("wbsh-import", histfile + ": cannot write");
			return 1;
		}

		static bool parseArguments(const std::vector<std::string>& args, Request& request) {
			for (const std::string& arg : args) {
				if (arg == "-n" || arg == "--dry-run") request.dry_run = true;
				else if (arg == "settings") request.settings = true;
				else if (arg == "history") request.history = true;
				else return false;
			}

			if (!request.settings && !request.history) request.settings = request.history = true;
			return true;
		}

		static void printUsage(std::FILE* out) {
			std::fprintf(out, "%s\n"
				"Copies aliases and exports from ~/.bashrc and ~/.bash_aliases to ~/.wbshrc\n"
				"(settings), and the history of bash and PowerShell in front of wbsh's own\n"
				"(history).\n"
				"  -n, --dry-run   only show what there is\n", kUsage);
		}

	}  // namespace import_detail

	static int builtin_wbsh_import(Executor& exec, const std::vector<std::string>& args) {
		if (args.size() == 1 && args[0] == "--help") {
			import_detail::printUsage(cmdOut());
			return 0;
		}

		import_detail::Request request;
		if (!import_detail::parseArguments(args, request)) {
			import_detail::printUsage(cmdErr());
			return import_detail::kUsageStatus;
		}

		if (exec.env().get("HOME").empty()) {
			perr("wbsh-import", "HOME not set");
			return 1;
		}

		int status = 0;
		if (request.settings) status = import_detail::importSettings(exec, request.dry_run);
		if (request.history) {
			status = (std::max)(status, import_detail::importHistory(exec, request.dry_run));
		}

		return status;
	}

	std::string importHint(Executor& exec) {
		const std::string histfile = exec.env().get("HISTFILE");
		const bool first_start = !exec.env().get("HOME").empty() && !histfile.empty()
			&& !import_detail::isFile(exec, import_detail::homeFile(exec, ".wbshrc"))
			&& !import_detail::isFile(exec, histfile);
		if (!first_start) return {};

		std::vector<std::string> found;
		for (const char* name : { ".bashrc", ".bash_history" }) {
			if (import_detail::isFile(exec, import_detail::homeFile(exec, name))) {
				found.push_back(std::string("~/") + name);
			}
		}

		const std::string powershell = import_detail::powerShellHistory(exec);
		if (!powershell.empty() && import_detail::isFile(exec, powershell)) {
			found.push_back("a PowerShell history");
		}

		if (found.empty()) return {};

		std::string text = "Found " + found[0];
		for (std::size_t i = 1; i < found.size(); ++i) {
			text += (i + 1 == found.size() ? " and " : ", ") + found[i];
		}

		return text + ": `wbsh-import` brings them over, `wbsh-import -n` shows what it would do.";
	}

	static int builtin_import_hint(Executor& exec, const std::vector<std::string>&) {
		std::fprintf(cmdOut(), "[%s]\n", importHint(exec).c_str());
		return 0;
	}

	void registerImportBuiltin(Executor& exec) {
		exec.registerBuiltin("wbsh-import", builtin_wbsh_import);
		exec.registerBuiltin("__importhint", builtin_import_hint);
	}

}  // namespace wbsh
