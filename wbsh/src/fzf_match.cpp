/**
 * @file fzf_match.cpp
 * @brief The scoring of fzf's FuzzyMatchV2, its exact kinds, and its extended syntax.
 */

#include "fzf_match.h"

#include <algorithm>
#include <cctype>
#include <limits>
#include <unordered_map>
#include <utility>

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  define NOMINMAX
#  include <windows.h>
#endif /* _WIN32 */

#include "utf8.h"

namespace wbsh {

	namespace fzf_match_detail {

		static const int kScoreMatch        = 16;
		static const int kGapStart          = -3;
		static const int kGapExtension      = -1;
		static const int kBonusBoundary     = kScoreMatch / 2;
		static const int kBonusNonWord      = kScoreMatch / 2;
		static const int kBonusCamel        = kBonusBoundary + kGapExtension;
		static const int kBonusConsecutive  = -(kGapStart + kGapExtension);
		static const int kFirstCharMultiple = 2;

		enum class CharKind { White, NonWord, Delimiter, Lower, Upper, Letter, Number };
		static const std::size_t kCharKinds = 7;

		struct SchemeBonuses {
			int after_white;
			int after_delimiter;
			const char* delimiters;
			CharKind before_line;
		};

		static const SchemeBonuses& bonusesOf(FzfScheme scheme) {
			static const SchemeBonuses kDefault = {
				kBonusBoundary + 2, kBonusBoundary + 1, "/,:;|", CharKind::White
			};
			static const SchemeBonuses kPath = {
				kBonusBoundary, kBonusBoundary + 1, "/\\", CharKind::Delimiter
			};
			static const SchemeBonuses kHistory = {
				kBonusBoundary, kBonusBoundary, "/,:;|", CharKind::White
			};
			switch (scheme) {
			case FzfScheme::Path:    return kPath;
			case FzfScheme::History: return kHistory;
			case FzfScheme::Default:
			default:                 return kDefault;
			}
		}

		static bool isWhite(char32_t code) {
			if (code < 0x80) return code == U' ' || (code >= 0x09 && code <= 0x0D);

			return code == 0x85 || code == 0xA0 || isInCharClass("space", code);
		}

		static CharKind wideKindOf(char32_t code) {
			if (upperCode(code) != code) return CharKind::Lower;
			if (lowerCode(code) != code) return CharKind::Upper;
			if (isWhite(code)) return CharKind::White;
			return isInCharClass("alnum", code) ? CharKind::Letter : CharKind::NonWord;
		}

		static CharKind asciiKindOf(char32_t code, const SchemeBonuses& bonuses) {
			if (code >= U'a' && code <= U'z') return CharKind::Lower;
			if (code >= U'A' && code <= U'Z') return CharKind::Upper;
			if (code >= U'0' && code <= U'9') return CharKind::Number;
			if (isWhite(code)) return CharKind::White;

			for (const char* mark = bonuses.delimiters; *mark != '\0'; ++mark) {
				if (code == static_cast<unsigned char>(*mark)) return CharKind::Delimiter;
			}

			return CharKind::NonWord;
		}

		static int bonusBetween(CharKind before, CharKind here, const SchemeBonuses& bonuses) {
			if (here >= CharKind::NonWord) {
				if (before == CharKind::White) return bonuses.after_white;
				if (before == CharKind::Delimiter) return bonuses.after_delimiter;
				if (before == CharKind::NonWord) return kBonusBoundary;
			}

			const bool hump = before == CharKind::Lower && here == CharKind::Upper;
			const bool number = before != CharKind::Number && here == CharKind::Number;
			if (hump || number) return kBonusCamel;
			if (here == CharKind::NonWord || here == CharKind::Delimiter) return kBonusNonWord;
			return here == CharKind::White ? bonuses.after_white : 0;
		}

		/// The answers of asciiKindOf() and bonusBetween(), looked up for every character.
		struct SchemeTables {
			std::array<CharKind, 0x80> kinds;
			std::array<std::array<int, kCharKinds>, kCharKinds> bonuses;
		};

		static SchemeTables buildTables(const SchemeBonuses& bonuses) {
			SchemeTables tables;
			for (std::size_t code = 0; code < tables.kinds.size(); ++code) {
				tables.kinds[code] = asciiKindOf(static_cast<char32_t>(code), bonuses);
			}

			for (std::size_t before = 0; before < kCharKinds; ++before) {
				for (std::size_t here = 0; here < kCharKinds; ++here) {
					tables.bonuses[before][here] = bonusBetween(static_cast<CharKind>(before),
						static_cast<CharKind>(here), bonuses);
				}
			}

			return tables;
		}

		static const SchemeTables& tablesOf(FzfScheme scheme) {
			static const SchemeTables kDefault = buildTables(bonusesOf(FzfScheme::Default));
			static const SchemeTables kPath = buildTables(bonusesOf(FzfScheme::Path));
			static const SchemeTables kHistory = buildTables(bonusesOf(FzfScheme::History));
			switch (scheme) {
			case FzfScheme::Path:    return kPath;
			case FzfScheme::History: return kHistory;
			case FzfScheme::Default:
			default:                 return kDefault;
			}
		}

		static CharKind kindOf(char32_t code, const SchemeTables& tables) {
			return code < 0x80 ? tables.kinds[code] : wideKindOf(code);
		}

		static Utf8Char characterAt(const std::string& text, std::size_t at) {
			const auto byte = static_cast<unsigned char>(text[at]);
			if (byte < 0x80) return { byte, 1 };

			Utf8Char next = decodeUtf8(text, at);
			next.length = std::max<std::size_t>(next.length, 1);
			return next;
		}

		static void takeApart(const std::string& text, FzfScheme scheme, Line& line) {
			const SchemeTables& tables = tablesOf(scheme);
			line.original.resize(text.size());
			line.bytes.resize(text.size() + 1);
			line.bonuses.resize(text.size());

			CharKind before = bonusesOf(scheme).before_line;
			std::size_t count = 0;
			for (std::size_t at = 0; at < text.size(); ++count) {
				const Utf8Char next = characterAt(text, at);
				const CharKind here = kindOf(next.code, tables);
				line.original[count] = next.code;
				line.bytes[count] = at;
				line.bonuses[count] = tables.bonuses[static_cast<std::size_t>(before)]
					[static_cast<std::size_t>(here)];

				before = here;
				at += next.length;
			}

			line.original.resize(count);
			line.bytes[count] = text.size();
		}

		static char32_t loweredCode(char32_t code) {
			if (code < 0x80) return code >= U'A' && code <= U'Z' ? code - U'A' + U'a' : code;

			return lowerCode(code);
		}

		// Letters Unicode does not take apart into a base and a mark.
		static char32_t strokedBase(char32_t code) {
			switch (code) {
			case 0x00D8: return U'O';
			case 0x00F8: return U'o';
			case 0x0110: return U'D';
			case 0x0111: return U'd';
			case 0x0126: return U'H';
			case 0x0127: return U'h';
			case 0x0131: return U'i';
			case 0x0141: return U'L';
			case 0x0142: return U'l';
			case 0x0166: return U'T';
			case 0x0167: return U't';
			default:     return code;
			}
		}

		static char32_t decomposedBase(char32_t code) {
#ifdef _WIN32
			const WCHAR unit = static_cast<WCHAR>(code);
			WCHAR parts[8] = {};
			const int count = ::NormalizeString(NormalizationD, &unit, 1, parts, 8);
			const bool latin = count > 1 && parts[0] < 0x80 && std::isalpha(parts[0]) != 0;
			return latin ? static_cast<char32_t>(parts[0]) : strokedBase(code);
#else
			return strokedBase(code);
#endif /* _WIN32 */
		}

		/// A Latin letter without its accent; anything else as it is.
		static char32_t unaccented(char32_t code) {
			const bool latin = (code >= 0xC0 && code < 0x250) || (code >= 0x1E00 && code < 0x1F00);
			if (!latin) return code;

			static std::unordered_map<char32_t, char32_t> known;
			const auto found = known.find(code);
			if (found != known.end()) return found->second;

			const char32_t base = decomposedBase(code);
			known.emplace(code, base);
			return base;
		}

		static void foldFor(const Term& term, Line& line) {
			line.folded.resize(line.original.size());
			for (std::size_t i = 0; i < line.original.size(); ++i) {
				char32_t code = line.original[i];
				if (!term.case_sensitive) code = loweredCode(code);
				if (term.normalize && code >= 0x80) code = unaccented(code);
				line.folded[i] = code;
			}
		}

		// Score of the run [begin, end), which holds the pattern in order.
		static int scoreOfRun(const std::u32string& pattern, const Line& line, std::size_t begin,
		                      std::size_t end) {
			int score = 0;
			int first_bonus = 0;
			std::size_t in_row = 0;
			std::size_t matched = 0;
			for (std::size_t at = begin; at < end; ++at) {
				if (matched >= pattern.size() || line.folded[at] != pattern[matched]) {
					score += in_row > 0 || matched == 0 ? kGapStart : kGapExtension;
					in_row = 0;
					first_bonus = 0;
					continue;
				}

				int bonus = line.bonuses[at];
				if (in_row == 0 || (bonus >= kBonusBoundary && bonus > first_bonus)) {
					first_bonus = bonus;
				}

				if (in_row > 0) bonus = std::max({ bonus, first_bonus, kBonusConsecutive });
				score += kScoreMatch + (matched == 0 ? bonus * kFirstCharMultiple : bonus);
				++in_row;
				++matched;
			}

			return score;
		}

		static bool holdsAt(const std::u32string& pattern, const Line& line, std::size_t at) {
			return line.folded.compare(at, pattern.size(), pattern) == 0;
		}

		static Span spanOf(const std::u32string& pattern, const Line& line, std::size_t begin) {
			Span span;
			span.begin = begin;
			span.end   = begin + pattern.size();
			span.score = scoreOfRun(pattern, line, span.begin, span.end);
			for (std::size_t at = span.begin; at < span.end; ++at) span.places.push_back(at);
			return span;
		}

		// Whether whole words stand at both ends of the pattern put at `at`.
		static bool betweenBoundaries(const std::u32string& pattern, const Line& line,
		                              std::size_t at) {
			const std::size_t end = at + pattern.size();
			const bool starts = line.bonuses[at] >= kBonusBoundary;
			const bool ends = end == line.original.size()
				|| kindOf(line.original[end], tablesOf(FzfScheme::Default)) <= CharKind::Delimiter;
			return starts && ends;
		}

		static std::size_t firstOccurrence(const std::u32string& pattern, const Line& line) {
			return line.from_end ? line.folded.rfind(pattern) : line.folded.find(pattern);
		}

		static std::size_t nextOccurrence(const std::u32string& pattern, const Line& line,
		                                  std::size_t at) {
			if (!line.from_end) return line.folded.find(pattern, at + 1);

			return at == 0 ? std::u32string::npos : line.folded.rfind(pattern, at - 1);
		}

		/// The occurrence whose first character has the best place.
		static bool matchExact(const Term& term, const Line& line, Span& out) {
			const std::u32string& pattern = term.text;
			if (pattern.size() > line.folded.size()) return false;

			int best_bonus = -1;
			std::size_t best = 0;
			std::size_t at = firstOccurrence(pattern, line);
			for (; at != std::u32string::npos; at = nextOccurrence(pattern, line, at)) {
				if (term.kind == TermKind::Boundary && !betweenBoundaries(pattern, line, at)) continue;
				if (line.bonuses[at] <= best_bonus) continue;

				best = at;
				best_bonus = line.bonuses[at];
				if (best_bonus >= kBonusBoundary) break;
			}

			if (best_bonus < 0) return false;

			out = spanOf(pattern, line, best);
			return true;
		}

		static std::size_t leadingWhite(const Line& line) {
			std::size_t count = 0;
			while (count < line.original.size() && isWhite(line.original[count])) ++count;
			return count;
		}

		static std::size_t endWithoutWhite(const Line& line) {
			std::size_t end = line.original.size();
			while (end > 0 && isWhite(line.original[end - 1])) --end;
			return end;
		}

		static bool matchPrefix(const Term& term, const Line& line, Span& out) {
			const std::size_t begin = isWhite(term.text.front()) ? 0 : leadingWhite(line);
			if (line.folded.size() - begin < term.text.size()) return false;
			if (!holdsAt(term.text, line, begin)) return false;

			out = spanOf(term.text, line, begin);
			return true;
		}

		static bool matchSuffix(const Term& term, const Line& line, Span& out) {
			const std::size_t end = isWhite(term.text.back())
				? line.folded.size() : endWithoutWhite(line);
			if (end < term.text.size()) return false;
			if (!holdsAt(term.text, line, end - term.text.size())) return false;

			out = spanOf(term.text, line, end - term.text.size());
			return true;
		}

		static bool matchEqual(const Term& term, const Line& line, Span& out) {
			const std::size_t begin = isWhite(term.text.front()) ? 0 : leadingWhite(line);
			const std::size_t end = isWhite(term.text.back())
				? line.folded.size() : endWithoutWhite(line);
			if (end < begin || end - begin != term.text.size()) return false;
			if (!holdsAt(term.text, line, begin)) return false;

			const int bonus = bonusesOf(FzfScheme::Default).after_white;
			const int length = static_cast<int>(term.text.size());
			out = spanOf(term.text, line, begin);
			out.score = (kScoreMatch + bonus) * length + (kFirstCharMultiple - 1) * bonus;
			return true;
		}

		/// Where each character of the pattern can be at the earliest; false when one cannot.
		static bool findFirsts(const std::u32string& pattern, Line& line) {
			line.firsts.clear();
			std::size_t at = 0;
			for (const char32_t wanted : pattern) {
				at = line.folded.find(wanted, at);
				if (at == std::u32string::npos) return false;

				line.firsts.push_back(at++);
			}

			return true;
		}

		/// The table of scores: a row per pattern character, a column per
		/// character of the line from the first that can match to the last.
		struct Grid {
			std::size_t from = 0;
			std::size_t width = 0;
			int best = 0;
			std::size_t best_at = 0;
		};

		static void fillFirstRow(char32_t wanted, Line& line, const Grid& grid) {
			int before = 0;
			bool in_gap = false;
			for (std::size_t column = 0; column < grid.width; ++column) {
				const std::size_t at = grid.from + column;
				const bool match = line.folded[at] == wanted;
				const int gap = std::max(before + (in_gap ? kGapExtension : kGapStart), 0);
				before = match ? kScoreMatch + line.bonuses[at] * kFirstCharMultiple : gap;
				in_gap = !match;

				line.scores[column] = before;
				line.runs[column] = match ? 1 : 0;
			}
		}

		struct Step {
			int score;
			int run;
		};

		/// Going on from the diagonal neighbour with one more matched character.
		static Step stepByMatch(const Line& line, std::size_t at, const Step& diagonal, int by_gap) {
			const int own = line.bonuses[at];
			int bonus = own;
			int run = diagonal.run + 1;
			if (run > 1) {
				const int first = line.bonuses[at + 1 - static_cast<std::size_t>(run)];
				if (own >= kBonusBoundary && own > first) run = 1;
				else bonus = std::max({ own, kBonusConsecutive, first });
			}

			const int score = diagonal.score + kScoreMatch;
			if (score + bonus < by_gap) return { score + own, 0 };
			return { score + bonus, run };
		}

		static void fillRow(std::size_t row, char32_t wanted, Line& line, const Grid& grid) {
			const std::size_t base = row * grid.width;
			const std::size_t begin = line.firsts[row] - grid.from;
			bool in_gap = false;
			for (std::size_t column = begin; column < grid.width; ++column) {
				const int left = column == begin ? 0 : line.scores[base + column - 1];
				const int by_gap = left + (in_gap ? kGapExtension : kGapStart);

				Step step = { 0, 0 };
				const std::size_t at = grid.from + column;
				if (line.folded[at] == wanted) {
					const std::size_t corner = base - grid.width + column - 1;
					step = stepByMatch(line, at, { line.scores[corner], line.runs[corner] }, by_gap);
				}

				in_gap = step.score < by_gap;
				line.runs[base + column] = step.run;
				line.scores[base + column] = std::max({ step.score, by_gap, 0 });
			}
		}

		/// A single character looks no further than the start of a word.
		static bool settlesAlone(const Line& line, const Grid& grid) {
			return !line.from_end && line.bonuses[grid.from + grid.best_at] >= kBonusBoundary
				&& line.runs[grid.best_at] > 0;
		}

		static void findBest(const Line& line, std::size_t last_row, Grid& grid) {
			const std::size_t base = last_row * grid.width;
			for (std::size_t column = line.firsts[last_row] - grid.from; column < grid.width; ++column) {
				const int score = line.scores[base + column];
				if (score < grid.best || (score == grid.best && !line.from_end)) continue;

				grid.best = score;
				grid.best_at = column;
				if (last_row == 0 && settlesAlone(line, grid)) break;
			}
		}

		static bool runGoesOn(const Line& line, const Grid& grid, std::size_t cell) {
			if (line.runs[cell] > 1) return true;

			const std::size_t next = cell + grid.width + 1;
			return next < line.runs.size() && line.runs[next] > 0;
		}

		/// Back from the best cell to the characters that led to it.
		static void traceBack(const Line& line, std::size_t last_row, const Grid& grid, Span& out) {
			std::size_t row = last_row;
			std::size_t column = grid.best_at;
			bool prefer_match = true;
			for (;;) {
				const std::size_t cell = row * grid.width + column;
				const std::size_t first = line.firsts[row] - grid.from;
				const int score = line.scores[cell];
				const int diagonal = row > 0 && column >= first && column > 0
					? line.scores[cell - grid.width - 1] : 0;
				const int left = column > first ? line.scores[cell - 1] : 0;

				const bool taken = score > diagonal
					&& (score > left || (score == left && prefer_match));
				if (taken) out.places.push_back(grid.from + column);
				if ((taken && row == 0) || column == 0) break;

				if (taken) --row;
				prefer_match = runGoesOn(line, grid, cell);
				--column;
			}

			std::reverse(out.places.begin(), out.places.end());
		}

		static bool matchFuzzy(const Term& term, Line& line, Span& out) {
			if (!findFirsts(term.text, line)) return false;

			Grid grid;
			grid.from = line.firsts.front();
			grid.width = line.folded.rfind(term.text.back()) + 1 - grid.from;
			line.scores.assign(grid.width * term.text.size(), 0);
			line.runs.assign(grid.width * term.text.size(), 0);

			fillFirstRow(term.text.front(), line, grid);
			for (std::size_t row = 1; row < term.text.size(); ++row) {
				fillRow(row, term.text[row], line, grid);
			}

			const std::size_t last_row = term.text.size() - 1;
			findBest(line, last_row, grid);
			out = Span();
			traceBack(line, last_row, grid, out);
			out.begin = out.places.empty() ? grid.from : out.places.front();
			out.end   = grid.from + grid.best_at + 1;
			out.score = grid.best;
			return true;
		}

		static bool matchTerm(const Term& term, Line& line, Span& out) {
			foldFor(term, line);
			switch (term.kind) {
			case TermKind::Exact:
			case TermKind::Boundary: return matchExact(term, line, out);
			case TermKind::Prefix:   return matchPrefix(term, line, out);
			case TermKind::Suffix:   return matchSuffix(term, line, out);
			case TermKind::Equal:    return matchEqual(term, line, out);
			case TermKind::Fuzzy:
			default:                 return matchFuzzy(term, line, out);
			}
		}

		static std::u32string codesOf(const std::string& text) {
			std::u32string codes;
			for (std::size_t at = 0; at < text.size();) {
				const Utf8Char next = characterAt(text, at);
				codes.push_back(next.code);
				at += next.length;
			}

			return codes;
		}

		static bool startsWith(const std::u32string& text, char32_t code) {
			return !text.empty() && text.front() == code;
		}

		static bool endsWith(const std::u32string& text, char32_t code) {
			return !text.empty() && text.back() == code;
		}

		/// Takes the marks off the term: !x x$ 'x' 'x ^x.
		static void readMarks(bool exact, Term& term) {
			std::u32string& text = term.text;
			term.kind = exact ? TermKind::Exact : TermKind::Fuzzy;
			if (startsWith(text, U'!')) {
				term.inverse = true;
				term.kind = TermKind::Exact;
				text.erase(0, 1);
			}

			if (text != U"$" && endsWith(text, U'$')) {
				term.kind = TermKind::Suffix;
				text.pop_back();
			}

			if (text.size() > 2 && startsWith(text, U'\'') && endsWith(text, U'\'')) {
				term.kind = TermKind::Boundary;
				text = text.substr(1, text.size() - 2);
			} else if (startsWith(text, U'\'')) {
				term.kind = exact || term.inverse ? TermKind::Fuzzy : TermKind::Exact;
				text.erase(0, 1);
			} else if (startsWith(text, U'^')) {
				term.kind = term.kind == TermKind::Suffix ? TermKind::Equal : TermKind::Prefix;
				text.erase(0, 1);
			}
		}

		static Term termOf(const std::string& text, const FzfSearchOptions& options) {
			Term term;
			term.text = codesOf(text);
			std::u32string lowered = term.text;
			for (char32_t& code : lowered) code = loweredCode(code);

			term.case_sensitive = options.letter_case == FzfCase::Respect
				|| (options.letter_case == FzfCase::Smart && lowered != term.text);
			const bool plain_letters = std::all_of(lowered.begin(), lowered.end(),
				[](char32_t code) { return unaccented(code) == code; });
			term.normalize = !options.literal && plain_letters;
			if (!term.case_sensitive) term.text = std::move(lowered);
			return term;
		}

		/// The words of a query; `\ ` is a space inside one.
		static std::vector<std::string> queryWords(const std::string& text) {
			std::vector<std::string> words(1);
			for (std::size_t i = 0; i < text.size(); ++i) {
				const bool escaped = text[i] == '\\' && i + 1 < text.size() && text[i + 1] == ' ';
				if (escaped) words.back().push_back(text[++i]);
				else if (text[i] != ' ') words.back().push_back(text[i]);
				else if (!words.back().empty()) words.emplace_back();
			}

			if (words.back().empty()) words.pop_back();
			return words;
		}

		static std::uint16_t clamped(std::size_t value) {
			const std::size_t limit = std::numeric_limits<std::uint16_t>::max();
			return static_cast<std::uint16_t>(std::min(value, limit));
		}

		struct Bounds {
			bool known = false;
			std::size_t begin = std::numeric_limits<std::size_t>::max();
			std::size_t first_end = std::numeric_limits<std::size_t>::max();
			std::size_t end = 0;
		};

		static Bounds boundsOf(const std::vector<Span>& spans) {
			Bounds bounds;
			for (const Span& span : spans) {
				if (span.begin >= span.end) continue;

				bounds.known = true;
				bounds.begin = std::min(bounds.begin, span.begin);
				bounds.first_end = std::min(bounds.first_end, span.end);
				bounds.end = std::max(bounds.end, span.end);
			}

			return bounds;
		}

		static std::size_t trimmedLength(const Line& line) {
			const std::size_t end = endWithoutWhite(line);
			return end == 0 ? 0 : end - leadingWhite(line);
		}

		static std::uint16_t chunkRank(const Line& line, Bounds bounds) {
			while (bounds.begin > 0 && !isWhite(line.original[bounds.begin - 1])) --bounds.begin;
			while (bounds.end < line.original.size() && !isWhite(line.original[bounds.end])) ++bounds.end;
			return clamped(bounds.end - bounds.begin);
		}

		static std::uint16_t pathnameRank(const Line& line, const Bounds& bounds) {
			const std::size_t slash = line.original.find_last_of(U"/\\");
			const std::size_t name = slash == std::u32string::npos ? 0 : slash + 1;
			const bool in_name = name <= bounds.begin + 1;
			return in_name ? clamped(bounds.begin + 1 - name)
				: std::numeric_limits<std::uint16_t>::max();
		}

		static std::uint16_t endRank(const Line& line, const Bounds& bounds, std::size_t white) {
			const std::size_t limit = std::numeric_limits<std::uint16_t>::max();
			const std::size_t part = limit * (bounds.end - white) / (trimmedLength(line) + 1);
			return clamped(limit - std::min(part, limit));
		}

		static std::uint16_t tiebreakRank(FzfTiebreak tiebreak, const Line& line,
		                                  const Bounds& bounds) {
			if (tiebreak == FzfTiebreak::Length) return clamped(trimmedLength(line));
			if (!bounds.known) return std::numeric_limits<std::uint16_t>::max();

			const std::size_t white = std::min(leadingWhite(line), bounds.begin);
			switch (tiebreak) {
			case FzfTiebreak::Chunk:    return chunkRank(line, bounds);
			case FzfTiebreak::Pathname: return pathnameRank(line, bounds);
			case FzfTiebreak::End:      return endRank(line, bounds, white);
			case FzfTiebreak::Begin:
			default:                    return clamped(bounds.first_end - white);
			}
		}

	}  // namespace fzf_match_detail

	FzfQuery::FzfQuery(const std::string& text, const FzfSearchOptions& options)
		: text_(text), options_(options) {
		chooseDirection();
		if (options.extended) addExtendedTerms(text);
		else addPlainTerm(text);

		for (const TermSet& set : sets_) {
			for (const fzf_match_detail::Term& term : set) ranks_ = ranks_ || !term.inverse;
		}
	}

	void FzfQuery::chooseDirection() {
		for (const FzfTiebreak tiebreak : options_.tiebreaks) {
			line_.from_end = tiebreak == FzfTiebreak::End || tiebreak == FzfTiebreak::Pathname;
			if (line_.from_end || tiebreak == FzfTiebreak::Begin) return;
		}
	}

	void FzfQuery::addPlainTerm(const std::string& text) {
		if (text.empty()) return;

		fzf_match_detail::Term term = fzf_match_detail::termOf(text, options_);
		term.kind = options_.exact ? fzf_match_detail::TermKind::Exact
			: fzf_match_detail::TermKind::Fuzzy;
		sets_.push_back({ std::move(term) });
	}

	void FzfQuery::addExtendedTerms(const std::string& text) {
		bool after_bar = false;
		bool set_is_done = true;
		for (const std::string& word : fzf_match_detail::queryWords(text)) {
			if (word == "|" && !sets_.empty() && !after_bar) {
				after_bar = true;
				set_is_done = false;
				continue;
			}

			after_bar = false;
			fzf_match_detail::Term term = fzf_match_detail::termOf(word, options_);
			fzf_match_detail::readMarks(options_.exact, term);
			if (term.text.empty()) continue;

			if (set_is_done) sets_.emplace_back();
			sets_.back().push_back(std::move(term));
			set_is_done = true;
		}
	}

	// The first of the alternatives that is there counts; one that must not
	// be there and is not counts as a match of nothing.
	bool FzfQuery::matchSet(const TermSet& set, std::vector<fzf_match_detail::Span>& spans) {
		bool matched = false;
		fzf_match_detail::Span found;
		for (const fzf_match_detail::Term& term : set) {
			fzf_match_detail::Span span;
			const bool there = fzf_match_detail::matchTerm(term, line_, span);
			if (there == term.inverse) continue;

			matched = true;
			found = std::move(span);
			if (there) break;
		}

		if (matched) spans.push_back(std::move(found));
		return matched;
	}

	bool FzfQuery::matches(const std::string& line, FzfMatch& out) {
		out.positions.clear();
		if (sets_.empty()) return true;

		fzf_match_detail::takeApart(line, options_.scheme, line_);
		std::vector<fzf_match_detail::Span> spans;
		for (const TermSet& set : sets_) {
			if (!matchSet(set, spans)) return false;
		}

		rank(spans, out);
		return true;
	}

	void FzfQuery::rank(const std::vector<fzf_match_detail::Span>& spans, FzfMatch& out) const {
		std::size_t score = 0;
		for (const fzf_match_detail::Span& span : spans) {
			score += static_cast<std::size_t>(std::max(span.score, 0));
			for (const std::size_t place : span.places) out.positions.push_back(line_.bytes[place]);
		}

		std::sort(out.positions.begin(), out.positions.end());
		out.rank.fill(0);
		if (!ranks_) return;

		out.rank[0] = static_cast<std::uint16_t>(std::numeric_limits<std::uint16_t>::max()
			- fzf_match_detail::clamped(score));

		const fzf_match_detail::Bounds bounds = fzf_match_detail::boundsOf(spans);
		const std::size_t used = std::min(options_.tiebreaks.size(), out.rank.size() - 1);
		for (std::size_t i = 0; i < used; ++i) {
			out.rank[i + 1] = fzf_match_detail::tiebreakRank(options_.tiebreaks[i], line_, bounds);
		}
	}

	// With a mark in it a longer query can match lines the shorter one did not.
	bool FzfQuery::narrows(const FzfQuery& earlier) const {
		const bool longer = text_.compare(0, earlier.text_.size(), earlier.text_) == 0;
		const bool plain = text_.find_first_of("!|$^'\\") == std::string::npos;
		return longer && plain;
	}

}  // namespace wbsh
