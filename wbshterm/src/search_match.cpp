/**
 * @file search_match.cpp
 * @brief Case folding, and finding text or an expression in a whole line.
 */

#include "search_match.h"

#include "utf8.h"

#include <windows.h>

#include <algorithm>

namespace wbshterm {

	namespace match_detail {

		// A line that reaches out of the view may be megabytes long, and
		// this many of its rows on either side are looked at for a frame.
		static const int kRowsAroundView = 64;

		static const int kBmpSize = 0x10000;

		static bool mapCase(DWORD flags, const wchar_t* source, wchar_t* target, int count) {
			return ::LCMapStringEx(LOCALE_NAME_INVARIANT, flags, source, count, target, count,
				nullptr, nullptr, 0) == count;
		}

		static void foldRange(std::vector<wchar_t>& table, int first, int end) {
			const int count = end - first;
			std::vector<wchar_t> upper(static_cast<std::size_t>(count));
			std::vector<wchar_t> lower(static_cast<std::size_t>(count));
			if (!mapCase(LCMAP_UPPERCASE, &table[static_cast<std::size_t>(first)], upper.data(),
					count)) {
				return;
			}

			if (!mapCase(LCMAP_LOWERCASE, upper.data(), lower.data(), count)) return;
			std::copy(lower.begin(), lower.end(), table.begin() + first);
		}

		// Surrogate code units are left out: alone they are no characters
		// to map, and the call would refuse the whole range for them.
		static std::vector<wchar_t> buildBmpFolding() {
			std::vector<wchar_t> table(static_cast<std::size_t>(kBmpSize));
			for (int code = 0; code < kBmpSize; ++code) {
				table[static_cast<std::size_t>(code)] = static_cast<wchar_t>(code);
			}

			foldRange(table, 1, 0xD800);
			foldRange(table, 0xE000, kBmpSize);

			// The invariant locale has no upper case for final sigma, so the
			// round trip leaves it; Unicode case folding makes it sigma.
			table[0x03C2] = 0x03C3;
			return table;
		}

		static char32_t foldSupplementary(char32_t code) {
			const char32_t offset = code - 0x10000;
			const wchar_t pair[2] = { static_cast<wchar_t>(0xD800 + (offset >> 10)),
				static_cast<wchar_t>(0xDC00 + (offset & 0x3FF)) };
			wchar_t upper[2];
			wchar_t lower[2];
			if (!mapCase(LCMAP_UPPERCASE, pair, upper, 2)) return code;
			if (!mapCase(LCMAP_LOWERCASE, upper, lower, 2)) return code;

			const bool joined = lower[0] >= 0xD800 && lower[0] < 0xDC00
				&& lower[1] >= 0xDC00 && lower[1] < 0xE000;
			if (!joined) return code;
			return 0x10000 + ((static_cast<char32_t>(lower[0]) - 0xD800) << 10)
				+ (static_cast<char32_t>(lower[1]) - 0xDC00);
		}

		// Matching a back-reference can take exponential time, and a line
		// is matched in one go on the thread that draws the window.
		static bool hasBackReference(const std::u32string& query) {
			for (std::size_t at = 0; at + 1 < query.size(); ++at) {
				if (query[at] != U'\\') continue;

				++at;
				if (query[at] >= U'1' && query[at] <= U'9') return true;
			}

			return false;
		}

		static std::string toUtf8(const std::u32string& text) {
			std::string bytes;
			for (const char32_t code : text) appendUtf8(bytes, code);
			return bytes;
		}

	} /* namespace match_detail */

	char32_t foldCase(char32_t code) {
		if (code < 0x80) {
			if (code >= U'A' && code <= U'Z') return code + (U'a' - U'A');
			return code;
		}

		if (code >= 0xD800 && code < 0xE000) return code;
		if (code > 0x10FFFF) return code;
		if (code >= 0x10000) return match_detail::foldSupplementary(code);

		static const std::vector<wchar_t> table = match_detail::buildBmpFolding();
		return static_cast<char32_t>(table[static_cast<std::size_t>(code)]);
	}

	bool startsBefore(const SearchHit& hit, int row, int column) {
		return hit.row < row || (hit.row == row && hit.column < column);
	}

	int lineStartOf(const Screen& screen, int row, int most_rows) {
		int first = row;
		while (first > 0 && row - first < most_rows && screen.rowWraps(first - 1)) --first;
		return first;
	}

	void SearchMatcher::configure(const std::u32string& query, SearchOptions options) {
		options_ = options;
		query_   = query;
		usable_  = !query.empty();
		matches_.clear();
		if (!usable_) return;

		if (!options.regex) {
			if (options.match_case) return;
			for (char32_t& code : query_) code = foldCase(code);
			return;
		}

		wbsh::RegexOptions rules;
		rules.syntax      = wbsh::RegexSyntax::Extended;
		rules.ignore_case = !options.match_case;
		usable_ = !match_detail::hasBackReference(query)
			&& regex_.compile(match_detail::toUtf8(query), rules);
	}

	void SearchMatcher::appendRowGlyphs(const Screen& screen, int row) {
		const bool folds = !options_.regex && !options_.match_case;
		for (int column = 0; column < screen.columns(); ++column) {
			const Cell& cell = screen.cellAt(row, column);
			if ((cell.attributes & kAttrWideTail) != 0) continue;

			const char32_t code = screen.baseCodeOf(cell);
			line_.push_back({ row, column, folds ? foldCase(code) : code });
		}
	}

	int SearchMatcher::gatherLine(const Screen& screen, int first_row, int end_row) {
		line_.clear();

		int row = first_row;
		appendRowGlyphs(screen, row);
		while (row + 1 < end_row && screen.rowWraps(row)) {
			++row;
			appendRowGlyphs(screen, row);
		}

		return row;
	}

	const std::vector<SearchHit>& SearchMatcher::matches() {
		matches_.clear();
		if (!usable_) return matches_;

		if (options_.regex) findExpression();
		else findText();
		return matches_;
	}

	void SearchMatcher::addMatch(std::size_t first, std::size_t last) {
		matches_.push_back({ line_[first].row, line_[first].column, line_[last].row,
			line_[last].column });
	}

	bool SearchMatcher::textMatchesAt(std::size_t start) const {
		for (std::size_t i = 0; i < query_.size(); ++i) {
			if (line_[start + i].code != query_[i]) return false;
		}

		return true;
	}

	void SearchMatcher::findText() {
		std::size_t start = 0;
		while (start + query_.size() <= line_.size()) {
			if (!textMatchesAt(start)) {
				++start;
				continue;
			}

			addMatch(start, start + query_.size() - 1);
			start += query_.size();
		}
	}

	void SearchMatcher::encodeLine() {
		std::size_t length = line_.size();
		while (length > 0 && line_[length - 1].code == U' ') --length;

		bytes_.clear();
		byte_starts_.clear();
		for (std::size_t index = 0; index < length; ++index) {
			byte_starts_.push_back(bytes_.size());
			appendUtf8(bytes_, line_[index].code);
		}
	}

	std::size_t SearchMatcher::glyphAtByte(std::size_t byte) const {
		const auto after = std::upper_bound(byte_starts_.begin(), byte_starts_.end(), byte);
		return static_cast<std::size_t>(after - byte_starts_.begin()) - 1;
	}

	// An expression may match nothing at all, as `x*` does between any two
	// characters; there is nothing to show for that, so it is passed over.
	void SearchMatcher::findExpression() {
		encodeLine();

		wbsh::RegexMatch match;
		std::size_t from = 0;
		while (from < bytes_.size() && regex_.search(bytes_, from, match)) {
			if (match.start(0) >= bytes_.size()) return;

			const std::size_t first = glyphAtByte(match.start(0));
			if (match.end(0) == match.start(0)) {
				if (first + 1 >= byte_starts_.size()) return;
				from = byte_starts_[first + 1];
				continue;
			}

			addMatch(first, glyphAtByte(match.end(0) - 1));
			from = match.end(0);
		}
	}

	std::vector<SearchHit> matchesInView(SearchMatcher& matcher, const Screen& screen, int top) {
		std::vector<SearchHit> shown;
		if (!matcher.usable()) return shown;

		const int bottom = std::min(top + screen.rows(), screen.totalRows());
		const int end = std::min(bottom + match_detail::kRowsAroundView, screen.totalRows());
		int row = lineStartOf(screen, top, match_detail::kRowsAroundView);
		while (row < bottom) {
			row = matcher.gatherLine(screen, row, end) + 1;
			for (const SearchHit& hit : matcher.matches()) {
				if (hit.end_row >= top && hit.row < bottom) shown.push_back(hit);
			}
		}

		return shown;
	}

} /* namespace wbshterm */
