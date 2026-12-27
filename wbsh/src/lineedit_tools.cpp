/**
 * @file lineedit_tools.cpp
 * @brief What Tab makes of a word before its command's own completion is
 *        asked: variables, aliases, `sudo CMD`, and the tools it knows.
 */

#include "lineedit.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <initializer_list>
#include <string>
#include <vector>

#include "completion.h"
#include "completion_tools.h"
#include "environment.h"
#include "executor.h"
#include "man_pages.h"
#include "pathconv.h"
#include "utils.h"

namespace wbsh {

	namespace tools_detail {

		static bool isOneOf(const std::string& word, std::initializer_list<const char*> names) {
			return std::any_of(names.begin(), names.end(),
				[&word](const char* name) { return word == name; });
		}

		static bool isVariableByte(char letter) {
			return std::isalnum(static_cast<unsigned char>(letter)) != 0 || letter == '_';
		}

		static bool isEscaped(const std::string& text, std::size_t at) {
			std::size_t backslashes = 0;
			while (backslashes < at && text[at - 1 - backslashes] == '\\') ++backslashes;
			return backslashes % 2 != 0;
		}

		static bool insideSingleQuotes(const std::string& text, std::size_t end) {
			char quote = 0;
			for (std::size_t i = 0; i < end; ++i) {
				const bool opens = quote == 0 && (text[i] == '\'' || text[i] == '"');
				if (opens && !isEscaped(text, i)) {
					quote = text[i];
				} else if (text[i] == quote && (quote == '\'' || !isEscaped(text, i))) {
					quote = 0;
				}
			}

			return quote == '\'';
		}

		struct TypedVariable {
			bool found = false;
			std::size_t dollar = 0;
			bool braced = false;
			std::string name;
		};

		// The `$NAME` or `${NAME` that ends at `end`.
		static TypedVariable variableBefore(const std::string& text, std::size_t end) {
			std::size_t start = end;
			while (start > 0 && isVariableByte(text[start - 1])) --start;

			TypedVariable variable;
			variable.name = text.substr(start, end - start);
			variable.braced = start > 0 && text[start - 1] == '{';
			if (variable.braced) --start;
			if (start == 0 || text[start - 1] != '$') return variable;

			variable.dollar = start - 1;
			const bool is_name = variable.name.empty()
				|| std::isdigit(static_cast<unsigned char>(variable.name[0])) == 0;
			variable.found = is_name && !isEscaped(text, variable.dollar)
				&& !insideSingleQuotes(text, variable.dollar);
			return variable;
		}

		static bool isDirectory(Executor& exec, const std::string& path) {
			std::error_code ec;
			return !path.empty()
				&& std::filesystem::is_directory(utf8ToPath(exec.pathConv().toWin32(path)), ec);
		}

	}  // namespace tools_detail

	// The match replaces the line from the `$` on, as it stands; one whose
	// value is a directory gets a slash, ready for the next Tab.
	std::vector<std::string> LineEditor::variableCompletions(Tok& tok) {
		const tools_detail::TypedVariable typed =
			tools_detail::variableBefore(buffer_, tok.end);
		if (!typed.found) return {};

		CompletionSpec spec;
		spec.actions.push_back("variable");
		CompletionRequest request;
		request.word = typed.name;

		std::vector<std::string> matches;
		for (const std::string& name : generateCompletions(exec_, spec, request).matches) {
			const std::string match = typed.braced ? "${" + name + "}" : "$" + name;
			const bool directory = tools_detail::isDirectory(exec_, env_.get(name));
			matches.push_back(directory ? match + "/" : match);
		}

		if (matches.empty()) return matches;

		filename_matches_ = false;
		command_matches_ = false;
		typed_directory_ = TypedDirectory();
		match_descriptions_.clear();
		completion_nospace_ = tok.quote != 0;
		tok.insert_start = typed.dollar;
		tok.word = buffer_.substr(typed.dollar, tok.end - typed.dollar);
		tok.quote = 0;
		return matches;
	}

	namespace tools_detail {

		static std::string valueAt(const std::string& text, std::size_t& i, std::size_t end,
		                           const Environment& env) {
			const bool braced = i + 1 < end && text[i + 1] == '{';
			std::size_t stop = i + (braced ? 2 : 1);
			const std::size_t start = stop;
			while (stop < end && isVariableByte(text[stop])) ++stop;
			if (stop == start || (braced && (stop >= end || text[stop] != '}'))) return {};

			i = braced ? stop : stop - 1;
			return env.get(text.substr(start, stop - start));
		}

	}  // namespace tools_detail

	// `$HOME/Do`, `"$HOME/My Do` or `$HOME/My\ Do`: the directory is looked
	// up with its variables expanded and stays in the line as typed.
	LineEditor::TypedDirectory LineEditor::directoryWithVariables(const Tok& tok) const {
		TypedDirectory typed;
		TypedDirectory current;
		bool expanded = false;
		char quote = 0;
		for (std::size_t i = tok.insert_start; i < tok.end; ++i) {
			const char letter = buffer_[i];
			const std::size_t from = i;
			std::string word(1, letter);
			std::string value = word;
			if (letter == '\\' && quote != '\'' && i + 1 < tok.end) {
				word = value = std::string(1, buffer_[++i]);
			} else if (letter == quote || (quote == 0 && (letter == '\'' || letter == '"'))) {
				quote = quote == 0 ? letter : static_cast<char>(0);
				word.clear();
				value.clear();
			} else if (letter == '$' && quote != '\'') {
				value = tools_detail::valueAt(buffer_, i, tok.end, env_);
				if (value.empty()) return {};

				word = buffer_.substr(from, i + 1 - from);
				expanded = true;
			}

			current.in_line += buffer_.substr(from, i + 1 - from);
			current.word += word;
			current.expanded += value;
			if (letter == '/' && expanded) typed = current;
		}

		return typed;
	}

	namespace tools_detail {

		// Lets a completion see another line than the one typed.
		class LineInstead {
		public:
			LineInstead(std::string& line, std::size_t& cursor)
				: line_(line), cursor_(cursor), saved_line_(line), saved_cursor_(cursor) {}

			~LineInstead() {
				line_ = saved_line_;
				cursor_ = saved_cursor_;
			}

			LineInstead(const LineInstead&) = delete;
			LineInstead& operator=(const LineInstead&) = delete;

		private:
			std::string& line_;
			std::size_t& cursor_;
			std::string saved_line_;
			std::size_t saved_cursor_;
		};

		static bool isPlainCommand(const std::string& text) {
			return !text.empty() && text.find_first_of("|&;<>()$`\n") == std::string::npos;
		}

	}  // namespace tools_detail

	std::vector<std::string> LineEditor::completionsForCurrentToken() {
		const Tok token = currentToken();
		return completionsFor(token.word, token.first);
	}

	// `g ch` with `alias g=git` is completed as `git ch`.
	std::vector<std::string> LineEditor::aliasCompletions(const std::string& alias,
	                                                      std::size_t command_start) {
		const auto found = exec_.aliases().find(alias);
		const bool usable = found != exec_.aliases().end()
			&& tools_detail::isPlainCommand(found->second)
			&& expanded_aliases_.insert(alias).second;
		if (!usable) return {};

		const tools_detail::LineInstead restore(buffer_, cursor_);
		buffer_.replace(command_start, alias.size(), found->second);
		cursor_ = cursor_ + found->second.size() - alias.size();
		const std::vector<std::string> matches = completionsForCurrentToken();
		expanded_aliases_.erase(alias);
		return matches;
	}

	bool LineEditor::wrapsCommand(const std::string& command) {
		return tools_detail::isOneOf(command,
			{ "sudo", "command", "nohup", "time", "exec", "env", "xargs", "winpty" });
	}

	// `sudo git ch` is completed as `git ch`: the words before the command
	// are blanked out, so that every position stays what it was.
	std::vector<std::string> LineEditor::wrappedCommandCompletions(const std::string& wrapper,
	                                                               std::size_t command_start) {
		const tools_detail::LineInstead restore(buffer_, cursor_);
		std::size_t end = command_start + wrapper.size();
		for (;;) {
			std::size_t next = end;
			while (next < cursor_ && buffer_[next] == ' ') ++next;
			const std::size_t stop = buffer_.find(' ', next);
			const bool option = next < cursor_ && buffer_[next] == '-';
			if (!option || stop == std::string::npos || stop >= cursor_) break;

			end = stop;
		}

		std::fill(buffer_.begin() + static_cast<std::ptrdiff_t>(command_start),
		          buffer_.begin() + static_cast<std::ptrdiff_t>(end), ' ');
		return completionsForCurrentToken();
	}

	namespace tools_detail {

		static bool namesCommands(const std::string& command) {
			return isOneOf(command, { "man", "type", "which", "where", "whatis" });
		}

		static std::vector<std::string> onlyDirectories(std::vector<std::string> paths) {
			const auto is_file = [](const std::string& path) {
				return path.empty() || path.back() != '/';
			};
			paths.erase(std::remove_if(paths.begin(), paths.end(), is_file), paths.end());
			return paths;
		}

		static std::vector<std::string> matching(std::vector<std::string> words,
		                                         const std::string& prefix) {
			const auto differs = [&prefix](const std::string& word) {
				return !completionMatches(word, prefix);
			};
			words.erase(std::remove_if(words.begin(), words.end(), differs), words.end());
			return words;
		}

		static bool isRemotePath(const std::string& word) {
			return word.find_first_of(":/\\") != std::string::npos;
		}

		static std::vector<std::string> withUser(const std::string& prefix,
		                                         std::vector<std::string> hosts) {
			const std::size_t at = prefix.find('@');
			if (at == std::string::npos) return hosts;

			for (std::string& host : hosts) host.insert(0, prefix, 0, at + 1);
			return hosts;
		}

	}  // namespace tools_detail

	std::vector<std::string> LineEditor::hostCompletions(const std::string& command,
	                                                     const std::string& prefix) {
		if (tools_detail::isRemotePath(prefix)) return {};

		std::vector<std::string> hosts = tools_detail::matching(
			tools_detail::withUser(prefix, sshHosts(exec_)), prefix);
		if (command != "scp" || hosts.empty()) return hosts;

		for (std::string& host : hosts) host += ":";
		const std::vector<std::string> paths = pathCompletions(prefix);
		hosts.insert(hosts.end(), paths.begin(), paths.end());
		completion_nospace_ = hosts.size() == 1;
		return hosts;
	}

	std::vector<std::string> LineEditor::processCompletions(const std::string& command,
	                                                        const std::string& prefix) {
		if (command != "kill") return tools_detail::matching(processNames(), prefix);
		if (!prefix.empty() && prefix[0] == '-') {
			return tools_detail::matching(signalOptions(), prefix);
		}

		return tools_detail::matching(takeDescriptions(describedProcessIds()), prefix);
	}

	// Words for the commands whose arguments are not file names, or not
	// only; empty leaves the word to what comes next.
	std::vector<std::string> LineEditor::knownCommandCompletions(
		const std::string& prefix, const std::vector<std::string>& words) {
		using tools_detail::isOneOf;
		using tools_detail::matching;

		const std::string& command = words.front();
		if (isOneOf(command, { "cd", "pushd", "rmdir" })) {
			spec_answered_ = true;
			return tools_detail::onlyDirectories(pathCompletions(prefix));
		}

		if (isOneOf(command, { "kill", "pkill", "killall" })) {
			spec_answered_ = true;
			return processCompletions(command, prefix);
		}

		if (isOneOf(command, { "ssh", "sftp", "scp" })) return hostCompletions(command, prefix);
		if (isOneOf(command, { "make", "gmake" })) {
			return matching(makeTargets(exec_, words), prefix);
		}

		if (command == "scoop") return matching(scoopWords(exec_, words), prefix);
		if (tools_detail::namesCommands(command) && prefix.find('/') == std::string::npos) {
			command_matches_ = true;
			return commandCompletions(prefix);
		}

		return {};
	}

	std::vector<std::string> LineEditor::optionCompletions(const std::string& prefix,
	                                                       const std::string& command) const {
		const bool option = !prefix.empty() && prefix[0] == '-';
		if (!option || !exec_.isBuiltin(command)) return {};

		return tools_detail::matching(carriedCommandOptions(command), prefix);
	}

}  // namespace wbsh
