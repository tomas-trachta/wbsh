/**
 * @file fzf_options.cpp
 * @brief Option table and values of the built-in `fzf`, and the text of `fzf --bash`.
 */

#include "fzf_options.h"

#include <algorithm>
#include <limits>
#include <utility>

#include "coreutils_internal.h"
#include "commandio.h"
#include "executor.h"
#include "numparse.h"
#include "optscan.h"

namespace wbsh {

	namespace fzf_options_detail {

		enum OptionId {
			kFilter = 1, kQuery, kSelectOne, kExitZero, kMulti, kNoMulti, kExact, kNoExact,
			kExtended, kNoExtended, kIgnoreCase, kRespectCase, kSmartCase, kLiteral, kScheme,
			kTiebreak, kSort, kNoSort, kTac, kReadZero, kPrintZero, kPrintQuery, kAnsi, kHeight,
			kPrompt, kHeader, kHeaderLines, kCycle, kBash, kVersion, kHelp, kLooks,
		};

		/// Looks and previews: they change nothing about what is picked, so
		/// a line written for the real fzf still does its work without them.
		static void addLooks(std::vector<OptDef>& defs) {
			static const char* const kWithoutValue[] = {
				"no-color", "no-bold", "bold", "black", "no-mouse", "mouse", "no-border", "reverse",
				"no-reverse", "no-info", "inline-info", "no-separator", "no-scrollbar", "no-unicode",
				"unicode", "no-hscroll", "hscroll", "keep-right", "highlight-line", "header-first",
				"no-height", "no-preview", "no-clear", "filepath-word", "sync", "ambidouble", "track",
				"no-multi-line", "no-spinner",
			};
			static const char* const kWithValue[] = {
				"layout", "margin", "padding", "info", "border-label", "border-label-pos",
				"min-height", "scroll-off", "hscroll-off", "jump-labels", "pointer", "marker",
				"ellipsis", "tabstop", "separator", "preview", "preview-window", "preview-label",
				"preview-label-pos", "style", "spinner", "ghost", "gutter", "wrap-sign",
			};
			static const char* const kWithOptionalValue[] = {
				"border", "color", "scrollbar", "gap", "wrap", "preview-border", "list-border",
				"input-border", "header-border",
			};
			for (const char* name : kWithoutValue) defs.push_back({ kLooks, 0, name, OptArg::None });
			for (const char* name : kWithValue) defs.push_back({ kLooks, 0, name, OptArg::Required });
			for (const char* name : kWithOptionalValue) {
				defs.push_back({ kLooks, 0, name, OptArg::Optional });
			}
		}

		static std::vector<OptDef> buildDefs() {
			std::vector<OptDef> defs = {
				{ kFilter, 'f', "filter", OptArg::Required },
				{ kQuery, 'q', "query", OptArg::Required },
				{ kSelectOne, '1', "select-1", OptArg::None },
				{ kExitZero, '0', "exit-0", OptArg::None },
				{ kMulti, 'm', "multi", OptArg::Optional },
				{ kNoMulti, 0, "no-multi", OptArg::None },
				{ kExact, 'e', "exact", OptArg::None },
				{ kNoExact, 0, "no-exact", OptArg::None },
				{ kExtended, 'x', "extended", OptArg::None },
				{ kNoExtended, 0, "no-extended", OptArg::None },
				{ kIgnoreCase, 'i', "ignore-case", OptArg::None },
				{ kRespectCase, 0, "no-ignore-case", OptArg::None },
				{ kSmartCase, 0, "smart-case", OptArg::None },
				{ kLiteral, 0, "literal", OptArg::None },
				{ kScheme, 0, "scheme", OptArg::Required },
				{ kTiebreak, 0, "tiebreak", OptArg::Required },
				{ kSort, 's', "sort", OptArg::Optional },
				{ kNoSort, 0, "no-sort", OptArg::None },
				{ kTac, 0, "tac", OptArg::None },
				{ kReadZero, 0, "read0", OptArg::None },
				{ kPrintZero, 0, "print0", OptArg::None },
				{ kPrintQuery, 0, "print-query", OptArg::None },
				{ kAnsi, 0, "ansi", OptArg::None },
				{ kHeight, 0, "height", OptArg::Required },
				{ kPrompt, 0, "prompt", OptArg::Required },
				{ kHeader, 0, "header", OptArg::Required },
				{ kHeaderLines, 0, "header-lines", OptArg::Required },
				{ kCycle, 0, "cycle", OptArg::None },
				{ kBash, 0, "bash", OptArg::None },
				{ kVersion, 0, "version", OptArg::None },
				{ kHelp, 'h', "help", OptArg::None },
			};
			addLooks(defs);
			return defs;
		}

		static const std::vector<OptDef>& optionDefs() {
			static const std::vector<OptDef> kDefs = buildDefs();
			return kDefs;
		}

		static bool complain(const std::string& message) {
			perr("fzf", message);
			return false;
		}

		static bool readCount(const std::string& name, const std::string& text, std::size_t& out) {
			long long value = 0;
			if (!parseLL(text, value) || value < 0) {
				return complain(name + " needs a number: " + text);
			}

			out = static_cast<std::size_t>(value);
			return true;
		}

		static bool readMulti(const OptHit& hit, FzfOptions& out) {
			out.most_chosen = (std::numeric_limits<std::size_t>::max)();
			return !hit.has_value || readCount("--multi", hit.value, out.most_chosen);
		}

		static bool readHeight(const std::string& text, FzfHeight& out) {
			std::string digits = text;
			out = FzfHeight();
			if (!digits.empty() && digits.front() == '~') digits.erase(0, 1);
			if (!digits.empty() && digits.front() == '-') {
				out.less_than_screen = true;
				digits.erase(0, 1);
			}

			if (!digits.empty() && digits.back() == '%') {
				out.percent = true;
				digits.pop_back();
			}

			if (!readCount("--height", digits, out.amount)) return false;
			if (out.percent && out.amount > 100) return complain("--height is over 100%: " + text);
			return true;
		}

		static bool readScheme(const std::string& name, FzfSearchOptions& out) {
			if (name == "default") {
				out.scheme = FzfScheme::Default;
				out.tiebreaks = { FzfTiebreak::Length };
			} else if (name == "path") {
				out.scheme = FzfScheme::Path;
				out.tiebreaks = { FzfTiebreak::Pathname, FzfTiebreak::Length };
			} else if (name == "history") {
				out.scheme = FzfScheme::History;
				out.tiebreaks.clear();
			} else {
				return complain("--scheme is default, path or history: " + name);
			}

			return true;
		}

		static bool tiebreakNamed(const std::string& name, FzfTiebreak& out) {
			static const std::pair<const char*, FzfTiebreak> kNames[] = {
				{ "length", FzfTiebreak::Length },     { "chunk", FzfTiebreak::Chunk },
				{ "pathname", FzfTiebreak::Pathname }, { "begin", FzfTiebreak::Begin },
				{ "end", FzfTiebreak::End },
			};
			for (const auto& entry : kNames) {
				if (name != entry.first) continue;

				out = entry.second;
				return true;
			}

			return false;
		}

		static bool readTiebreaks(const std::string& list, FzfSearchOptions& out) {
			out.tiebreaks.clear();
			std::size_t begin = 0;
			while (begin <= list.size()) {
				const std::size_t comma = (std::min)(list.find(',', begin), list.size());
				const std::string name = list.substr(begin, comma - begin);
				begin = comma + 1;
				if (name == "index") continue;

				FzfTiebreak tiebreak = FzfTiebreak::Length;
				if (!tiebreakNamed(name, tiebreak)) {
					return complain("--tiebreak does not know " + name);
				}

				out.tiebreaks.push_back(tiebreak);
			}

			return true;
		}

		static std::vector<std::string> linesOf(const std::string& text) {
			std::vector<std::string> lines(1);
			for (const char letter : text) {
				if (letter == '\n') lines.emplace_back();
				else lines.back().push_back(letter);
			}

			return lines;
		}

		static bool applySearch(const OptHit& hit, FzfSearchOptions& out) {
			switch (hit.id) {
			case kExact:       out.exact = true; return true;
			case kNoExact:     out.exact = false; return true;
			case kExtended:    out.extended = true; return true;
			case kNoExtended:  out.extended = false; return true;
			case kIgnoreCase:  out.letter_case = FzfCase::Ignore; return true;
			case kRespectCase: out.letter_case = FzfCase::Respect; return true;
			case kSmartCase:   out.letter_case = FzfCase::Smart; return true;
			case kLiteral:     out.literal = true; return true;
			case kScheme:      return readScheme(hit.value, out);
			case kTiebreak:    return readTiebreaks(hit.value, out);
			default:           return true;
			}
		}

		static bool applyList(const OptHit& hit, FzfOptions& out) {
			switch (hit.id) {
			case kMulti:       return readMulti(hit, out);
			case kNoMulti:     out.most_chosen = 1; return true;
			case kSort:        out.sort = true; return true;
			case kNoSort:      out.sort = false; return true;
			case kTac:         out.tac = true; return true;
			case kReadZero:    out.read_zero = true; return true;
			case kPrintZero:   out.print_zero = true; return true;
			case kPrintQuery:  out.print_query = true; return true;
			case kSelectOne:   out.select_one = true; return true;
			case kExitZero:    out.exit_zero = true; return true;
			case kAnsi:        out.ansi = true; return true;
			case kCycle:       out.cycle = true; return true;
			case kPrompt:      out.prompt = hit.value; return true;
			case kHeader:      out.header = linesOf(hit.value); return true;
			case kHeaderLines: return readCount("--header-lines", hit.value, out.header_lines);
			case kHeight:      return readHeight(hit.value, out.height);
			default:           return true;
			}
		}

		static void applyAction(const OptHit& hit, FzfOptions& out) {
			switch (hit.id) {
			case kFilter:
				out.action = FzfOptions::Action::Filter;
				out.query = hit.value;
				break;
			case kQuery:   out.query = hit.value; break;
			case kBash:    out.action = FzfOptions::Action::ShowBashSetup; break;
			case kVersion: out.action = FzfOptions::Action::ShowVersion; break;
			case kHelp:    out.action = FzfOptions::Action::ShowHelp; break;
			default:       break;
			}
		}

		/// `+s`, `+m`, `+i` and `+x` turn off what the option with a dash turns on.
		static bool applyPlus(const std::string& operand, FzfOptions& out) {
			if (operand == "+s") out.sort = false;
			else if (operand == "+m") out.most_chosen = 1;
			else if (operand == "+i") out.search.letter_case = FzfCase::Respect;
			else if (operand == "+x") out.search.extended = false;
			else return complain("unknown option: " + operand);

			return true;
		}

		static bool applyArguments(const std::vector<std::string>& args, FzfOptions& out) {
			OptScanResult scanned;
			if (!scanOptions("fzf", args, optionDefs(), scanned)) {
				std::fputs("The built-in fzf has the options in `fzf --help`; with an fzf.exe on PATH "
					"that one runs instead.\n", cmdErr());
				return false;
			}

			for (const OptHit& hit : scanned.hits) {
				applyAction(hit, out);
				if (!applySearch(hit, out.search) || !applyList(hit, out)) return false;
			}

			for (const std::string& operand : scanned.operands) {
				if (!applyPlus(operand, out)) return false;
			}

			return true;
		}

		/// Words as a shell divides them, with quotes and backslashes but no expansion.
		static std::vector<std::string> wordsOf(const std::string& text) {
			std::vector<std::string> words;
			bool in_word = false;
			char quote = 0;
			for (std::size_t i = 0; i < text.size(); ++i) {
				const char letter = text[i];
				const bool blank = letter == ' ' || letter == '\t' || letter == '\n' || letter == '\r';
				if (quote == 0 && blank) {
					in_word = false;
					continue;
				}

				if (!in_word) words.emplace_back();
				in_word = true;

				const bool escape = letter == '\\' && quote != '\'' && i + 1 < text.size();
				if (escape) words.back().push_back(text[++i]);
				else if (quote == 0 && (letter == '\'' || letter == '"')) quote = letter;
				else if (letter == quote) quote = 0;
				else words.back().push_back(letter);
			}

			return words;
		}

		static bool isKnownOption(const std::string& word) {
			const bool is_long = word.compare(0, 2, "--") == 0;
			const std::string name = is_long ? word.substr(2, word.find('=') - 2) : word.substr(1, 1);
			for (const OptDef& def : optionDefs()) {
				const bool same = is_long ? def.long_name == name : name[0] == def.short_name;
				if (same) return true;
			}

			return false;
		}

		/// The variable was written for the real fzf, so what is not known
		/// here goes, together with a value in a word of its own.
		static std::vector<std::string> knownWords(const std::vector<std::string>& words) {
			std::vector<std::string> known;
			bool dropping = false;
			for (const std::string& word : words) {
				const bool option = word.size() > 1 && word[0] == '-';
				if (option) dropping = !isKnownOption(word);
				if (!dropping) known.push_back(word);
				if (!option) dropping = false;
			}

			return known;
		}

	}  // namespace fzf_options_detail

	bool FzfOptions::plain() const {
		const bool list_only = !multi() && !select_one && !exit_zero && !print_query && !cycle
			&& sort && !tac && !search.exact;
		const bool looks_only = prompt == "> " && header.empty() && header_lines == 0
			&& height.amount == 0;
		return query.empty() && list_only && looks_only;
	}

	bool parseFzfOptions(Executor& exec, const std::vector<std::string>& args, FzfOptions& out) {
		const std::vector<std::string> defaults = fzf_options_detail::wordsOf(
			exec.env().get("FZF_DEFAULT_OPTS"));
		if (!fzf_options_detail::applyArguments(fzf_options_detail::knownWords(defaults), out)) {
			return false;
		}

		return fzf_options_detail::applyArguments(args, out);
	}

	std::string fzfHelpText() {
		return
			"Usage: fzf [options]\n"
			"\n"
			"Picks lines of the standard input, or files under the current directory.\n"
			"\n"
			"  -f, --filter=QUERY     print the lines that match, best first, and end\n"
			"  -q, --query=QUERY      start with this query\n"
			"  -m, --multi[=MAX]      Tab marks several lines\n"
			"  -1, --select-1         take the only match without asking\n"
			"  -0, --exit-0           end at once when nothing matches\n"
			"  -e, --exact            match the words of the query as they are\n"
			"  +x, --no-extended      no special characters in the query\n"
			"  -i, --ignore-case      +i, --no-ignore-case; otherwise a capital decides\n"
			"      --literal          accents have to match\n"
			"      --scheme=NAME      default, path or history\n"
			"      --tiebreak=LIST    length, chunk, pathname, begin, end, index\n"
			"  +s, --no-sort          keep the order of the input\n"
			"      --tac              turn the order of the input around\n"
			"      --read0, --print0  lines end with a NUL character\n"
			"      --print-query      print the query first\n"
			"      --ansi             take colour sequences out of the lines\n"
			"      --height=N[%]      rows on the screen\n"
			"      --prompt=TEXT, --header=TEXT, --header-lines=N, --cycle\n"
			"      --bash             print key bindings: eval \"$(fzf --bash)\"\n"
			"      --version, --help\n"
			"\n"
			"In a query, 'word is exact, ^word begins and word$ ends a line, !word must\n"
			"not be there, and a | b is either.\n"
			"\n"
			"Options about colours, borders and previews are taken and change nothing.\n"
			"With an fzf.exe on PATH, that one runs instead of this.\n";
	}

	std::string fzfBashSetup() {
		return R"(# Key bindings for the fzf built into wbsh: Ctrl-T puts paths on the
# command line, Alt-C changes the directory.
__fzf_insert_paths__() {
	local picked path words=
	if [ -n "${FZF_CTRL_T_COMMAND-}" ]; then
		picked=$(eval "$FZF_CTRL_T_COMMAND" | FZF_DEFAULT_OPTS="${FZF_DEFAULT_OPTS-} ${FZF_CTRL_T_OPTS-}" fzf --multi)
	else
		picked=$(FZF_DEFAULT_OPTS="${FZF_DEFAULT_OPTS-} ${FZF_CTRL_T_OPTS-}" fzf --multi)
	fi
	[ -n "$picked" ] || return 0
	while IFS= read -r path; do
		printf -v path '%q ' "$path"
		words+=$path
	done <<< "$picked"
	READLINE_LINE=${READLINE_LINE:0:READLINE_POINT}$words${READLINE_LINE:READLINE_POINT}
	READLINE_POINT=$((READLINE_POINT + ${#words}))
}
__fzf_directories__() {
	if [ -n "${FZF_ALT_C_COMMAND-}" ]; then
		eval "$FZF_ALT_C_COMMAND"
	else
		find . -mindepth 1 \( -name .git -o -name node_modules \) -prune -o -type d -printf '%P\n' 2> /dev/null
	fi
}
__fzf_change_directory__() {
	local picked
	picked=$(__fzf_directories__ | FZF_DEFAULT_OPTS="${FZF_DEFAULT_OPTS-} ${FZF_ALT_C_OPTS-}" fzf --no-multi)
	[ -z "$picked" ] || builtin cd -- "$picked"
}
if [[ $- == *i* ]]; then
	bind -x '"\C-t": __fzf_insert_paths__'
	bind -x '"\ec": __fzf_change_directory__'
fi
)";
	}

}  // namespace wbsh
