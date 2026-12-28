/**
 * @file completion_helpers.cpp
 * @brief The functions that tools' completion scripts expect to find:
 *        `_get_comp_words_by_ref`, `_init_completion`, `_filedir` and
 *        `__ltrim_colon_completions`.
 *
 * They answer as the functions of the same names in the bash-completion
 * project do. Being builtins, they give way to a user's own functions.
 */

#include "completion.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include "commandio.h"
#include "environment.h"
#include "executor.h"
#include "fnmatch.h"

namespace wbsh {

	namespace completion_helpers_detail {

		struct LineWords {
			std::vector<std::string> words;
			std::size_t cword = 0;
			std::string current;   ///< the word at the cursor, up to the cursor
		};

		struct VariableNames {
			std::string current;
			std::string previous;
			std::string words;
			std::string cword;
		};

		struct InitOptions {
			std::string joined = "<>&";
			std::string output_filter;
			std::string input_filter;
			std::string error_filter;
			bool splits_long_options = false;
		};

		struct Redirection {
			bool found = false;
			char direction = 0;
			std::string op;
			std::string target;
		};

		static std::size_t numberIn(const Environment& env, const char* name) {
			const long long value = std::strtoll(env.get(name).c_str(), nullptr, 10);
			return value < 0 ? 0 : static_cast<std::size_t>(value);
		}

		static std::vector<std::string> arrayValues(const Environment& env, const char* name) {
			std::vector<std::string> values;
			const auto* array = env.getIndexedArray(name);
			if (array == nullptr) return values;

			for (const auto& entry : *array) values.push_back(entry.second);
			return values;
		}

		static bool consistsOf(const std::string& word, const std::string& letters) {
			return !word.empty() && word.find_first_not_of(letters) == std::string::npos;
		}

	}  // namespace completion_helpers_detail

	namespace completion_helpers_detail {

		// Puts COMP_WORDS back together where bash cut them at a character
		// of `joined`. COMP_LINE tells what stood right next to each other.
		class WordJoiner {
		public:
			WordJoiner(const Environment& env, std::string joined)
				: pieces_(arrayValues(env, "COMP_WORDS")),
				  line_(env.get("COMP_LINE")),
				  joined_(std::move(joined)),
				  cursor_piece_(numberIn(env, "COMP_CWORD")),
				  point_(numberIn(env, "COMP_POINT")) {}

			LineWords run() {
				for (std::size_t i = 0; i < pieces_.size(); ++i) addPiece(i);
				if (cursor_piece_ >= pieces_.size()) result_.cword = result_.words.size();
				return result_;
			}

		private:
			void addPiece(std::size_t index) {
				const std::string& piece = pieces_[index];
				const std::size_t start = startOf(piece);
				const bool located = start != std::string::npos;
				const bool touches = located && start == position_;
				if (index >= 2 && touches && joinsPrevious(index)) {
					result_.words.back() += piece;
				} else {
					result_.words.push_back(piece);
					word_start_ = start;
				}

				if (located) position_ = start + piece.size();
				if (index == cursor_piece_) noteCurrent();
			}

			std::size_t startOf(const std::string& piece) const {
				std::size_t start = position_;
				while (start < line_.size() && isBlank(line_[start])) ++start;

				const bool matches = line_.compare((std::min)(start, line_.size()),
				                                   piece.size(), piece) == 0;
				return matches ? start : std::string::npos;
			}

			static bool isBlank(char letter) {
				return std::isspace(static_cast<unsigned char>(letter)) != 0;
			}

			bool joinsPrevious(std::size_t index) const {
				return consistsOf(pieces_[index], joined_)
					|| consistsOf(pieces_[index - 1], joined_);
			}

			void noteCurrent() {
				result_.cword = result_.words.size() - 1;
				result_.current = result_.words.back();
				if (word_start_ == std::string::npos || point_ > position_) return;

				const std::size_t length = point_ > word_start_ ? point_ - word_start_ : 0;
				result_.current.resize((std::min)(length, result_.current.size()));
			}

			std::vector<std::string> pieces_;
			std::string line_;
			std::string joined_;
			std::size_t cursor_piece_ = 0;
			std::size_t point_ = 0;
			std::size_t position_ = 0;
			std::size_t word_start_ = 0;
			LineWords result_;
		};

		static std::string previousWord(const LineWords& line) {
			return line.cword == 0 ? std::string() : line.words[line.cword - 1];
		}

		static void assignWords(Environment& env, const VariableNames& names,
		                        const LineWords& line) {
			if (!names.current.empty()) env.set(names.current, line.current);
			if (!names.previous.empty()) env.set(names.previous, previousWord(line));
			if (!names.words.empty()) env.setIndexedArrayFromList(names.words, line.words);
			if (!names.cword.empty()) env.set(names.cword, std::to_string(line.cword));
		}

	}  // namespace completion_helpers_detail

	namespace completion_helpers_detail {

		static int usageError(const char* name, const std::string& argument) {
			std::fprintf(cmdErr(), "%s: `%s': unknown argument\n", name, argument.c_str());
			return 1;
		}

		// The next option letter with its value, given as `-n x` or `-nx`.
		static char takeOption(const std::vector<std::string>& args, std::size_t& i,
		                       const std::string& with_value, std::string& value) {
			const std::string& arg = args[i];
			if (arg.size() < 2 || arg[0] != '-') return 0;
			if (with_value.find(arg[1]) == std::string::npos) return arg.size() == 2 ? arg[1] : 0;

			value = arg.substr(2);
			if (value.empty() && i + 1 < args.size()) value = args[++i];
			return arg[1];
		}

		static bool nameWanted(const std::string& argument, VariableNames& names) {
			if (argument == "cur") names.current = argument;
			else if (argument == "prev") names.previous = argument;
			else if (argument == "words") names.words = argument;
			else if (argument == "cword") names.cword = argument;
			else return false;

			return true;
		}

		static bool nameGiven(char option, const std::string& value, VariableNames& names) {
			switch (option) {
				case 'c': names.current = value; return true;
				case 'p': names.previous = value; return true;
				case 'w': names.words = value; return true;
				case 'i': names.cword = value; return true;
				default: return false;
			}
		}

		static int getCompWordsByRef(Executor& exec, const std::vector<std::string>& args) {
			std::string joined;
			VariableNames names;
			for (std::size_t i = 0; i < args.size(); ++i) {
				if (nameWanted(args[i], names)) continue;

				std::string value;
				const char option = takeOption(args, i, "ncpwi", value);
				if (option == 'n') {
					joined += value;
				} else if (!nameGiven(option, value, names)) {
					return usageError("_get_comp_words_by_ref", args[i]);
				}
			}

			assignWords(exec.env(), names, WordJoiner(exec.env(), joined).run());
			return 0;
		}

	}  // namespace completion_helpers_detail

	namespace completion_helpers_detail {

		static std::string withoutQuotes(const std::string& word) {
			std::string text;
			char quote = 0;
			for (std::size_t i = 0; i < word.size(); ++i) {
				const char letter = word[i];
				if (letter == '\\' && quote != '\'' && i + 1 < word.size()) {
					text.push_back(word[++i]);
				} else if (quote == 0 && (letter == '\'' || letter == '"')) {
					quote = letter;
				} else if (letter == quote) {
					quote = 0;
				} else {
					text.push_back(letter);
				}
			}

			return text;
		}

		static std::string upperCase(std::string text) {
			for (char& letter : text) {
				letter = static_cast<char>(std::toupper(static_cast<unsigned char>(letter)));
			}

			return text;
		}

		static std::vector<std::string> filesFor(Executor& exec, const std::string& word,
		                                         const char* action) {
			CompletionSpec spec;
			spec.actions.push_back(action);
			CompletionRequest request;
			request.word = word;
			return generateCompletions(exec, spec, request).matches;
		}

		// All directories, and the files whose extension matches `filter`
		// as written or in capitals.
		static void replyWithFiles(Executor& exec, const std::string& current,
		                           const std::string& filter, bool directories_only) {
			const std::string word = withoutQuotes(current);
			std::vector<std::string> reply = arrayValues(exec.env(), "COMPREPLY");
			const std::vector<std::string> directories = filesFor(exec, word, "directory");
			reply.insert(reply.end(), directories.begin(), directories.end());

			const std::string pattern = "*.@(" + filter + "|" + upperCase(filter) + ")";
			const std::vector<std::string> files =
				directories_only ? std::vector<std::string>() : filesFor(exec, word, "file");
			for (const std::string& name : files) {
				if (std::find(reply.begin(), reply.end(), name) != reply.end()) continue;
				if (filter.empty() || fnmatchFull(pattern, name, true)) reply.push_back(name);
			}

			if (!reply.empty()) setRunningCompletionOption("filenames");
			exec.env().setIndexedArrayFromList("COMPREPLY", reply);
		}

		static int fileDir(Executor& exec, const std::vector<std::string>& args) {
			const std::string filter = args.empty() ? std::string() : args[0];
			const bool directories_only = filter == "-d";
			if (!directories_only && filter[0] == '-') return usageError("_filedir", filter);

			replyWithFiles(exec, exec.env().get("cur"), filter, directories_only);
			return 0;
		}

	}  // namespace completion_helpers_detail

	namespace completion_helpers_detail {

		static Redirection redirectionIn(const std::string& word) {
			std::size_t i = 0;
			while (i < word.size() && std::isdigit(static_cast<unsigned char>(word[i]))) ++i;
			if (i == 0 && !word.empty() && word[0] == '&') i = 1;

			Redirection redirection;
			const std::size_t op = i;
			while (i < word.size() && (word[i] == '<' || word[i] == '>')) ++i;
			if (i == op) return redirection;

			if (i < word.size() && word[i] == '&') ++i;
			redirection.found = true;
			redirection.op = word.substr(0, i);
			redirection.direction = word[op];
			redirection.target = word.substr(i);
			return redirection;
		}

		static void removeWord(LineWords& line, std::size_t index) {
			line.words.erase(line.words.begin() + static_cast<std::ptrdiff_t>(index));
			if (index < line.cword) --line.cword;
		}

		static void removeRedirections(LineWords& line) {
			std::size_t i = 1;
			while (i < line.words.size()) {
				const Redirection redirection = redirectionIn(line.words[i]);
				if (!redirection.found) {
					++i;
					continue;
				}

				removeWord(line, i);
				if (redirection.target.empty() && i < line.words.size()) removeWord(line, i);
			}
		}

		static const std::string& filterFor(const Redirection& redirection,
		                                    const InitOptions& options) {
			if (redirection.direction == '<') return options.input_filter;
			return redirection.op[0] == '2' ? options.error_filter : options.output_filter;
		}

		static bool repliedToRedirection(Executor& exec, const LineWords& line,
		                                 const InitOptions& options) {
			const Redirection here = redirectionIn(line.current);
			const Redirection before = redirectionIn(previousWord(line));
			const bool after_operator = before.found && before.target.empty();
			if (!here.found && !after_operator) return false;

			const Redirection& redirection = here.found ? here : before;
			const std::string word = here.found ? here.target : line.current;
			replyWithFiles(exec, word, filterFor(redirection, options), false);
			return true;
		}

	}  // namespace completion_helpers_detail

	namespace completion_helpers_detail {

		static bool parseInitOptions(const std::vector<std::string>& args, InitOptions& options) {
			for (std::size_t i = 0; i < args.size(); ++i) {
				std::string value;
				switch (takeOption(args, i, "neoi", value)) {
					case 'n':
						options.joined += value;
						break;
					case 'e':
						options.error_filter = value;
						break;
					case 'o':
						options.output_filter = value;
						break;
					case 'i':
						options.input_filter = value;
						break;
					case 's':
						options.splits_long_options = true;
						options.joined += "=";
						break;
					default:
						usageError("_init_completion", args[i]);
						return false;
				}
			}

			return true;
		}

		// `--name=value` as the word `value` after `--name`; `split` tells
		// the script so.
		static void splitLongOption(Environment& env) {
			const std::string current = env.get("cur");
			const std::size_t equals = current.find('=');
			const bool splits = current.compare(0, 2, "--") == 0 && equals != std::string::npos
				&& equals > 2;
			env.set("split", splits ? "true" : "false");
			if (!splits) return;

			env.set("prev", current.substr(0, equals));
			env.set("cur", current.substr(equals + 1));
		}

		static int initCompletion(Executor& exec, const std::vector<std::string>& args) {
			InitOptions options;
			if (!parseInitOptions(args, options)) return 1;

			Environment& env = exec.env();
			env.setIndexedArrayFromList("COMPREPLY", {});
			LineWords line = WordJoiner(env, options.joined).run();
			const VariableNames names = { "cur", "prev", "words", "cword" };
			assignWords(env, names, line);
			if (repliedToRedirection(exec, line, options)) return 1;

			removeRedirections(line);
			assignWords(env, names, line);
			if (line.cword == 0) return 1;

			if (options.splits_long_options) splitLongOption(env);
			return 0;
		}

		// With `:` among COMP_WORDBREAKS only the text after the last one is
		// replaced, so what stands before it must not be in the reply.
		static int ltrimColonCompletions(Executor& exec, const std::vector<std::string>& args) {
			Environment& env = exec.env();
			const std::string word = args.empty() ? std::string() : args[0];
			const std::size_t colon = word.rfind(':');
			const bool breaks = env.get("COMP_WORDBREAKS").find(':') != std::string::npos;
			if (colon == std::string::npos || !breaks) return 0;

			const std::string before = word.substr(0, colon + 1);
			std::vector<std::string> reply = arrayValues(env, "COMPREPLY");
			for (std::string& match : reply) {
				if (match.compare(0, before.size(), before) == 0) match.erase(0, before.size());
			}

			env.setIndexedArrayFromList("COMPREPLY", reply);
			return 0;
		}

	}  // namespace completion_helpers_detail

	void registerCompletionHelpers(Executor& exec) {
		namespace detail = completion_helpers_detail;
		exec.registerBuiltin("_get_comp_words_by_ref", detail::getCompWordsByRef);
		exec.registerBuiltin("_init_completion", detail::initCompletion);
		exec.registerBuiltin("_filedir", detail::fileDir);
		exec.registerBuiltin("__ltrim_colon_completions", detail::ltrimColonCompletions);
	}

}  // namespace wbsh
