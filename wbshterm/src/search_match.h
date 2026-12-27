#pragma once

/**
 * @file search_match.h
 * @brief What the search box looks for, and every place a line has it.
 */

#include "screen.h"

#include "../../wbsh/src/posixregex.h"

#include <cstddef>
#include <string>
#include <vector>

namespace wbshterm {

	/** A match from its first glyph to its last, which may sit on a later row. */
	struct SearchHit {
		int row        = 0;
		int column     = 0;
		int end_row    = 0;
		int end_column = 0;
	};

	/** Whether a match at one place starts before another place. */
	bool startsBefore(const SearchHit& hit, int row, int column);

	/** @p code as caseless matching compares it: the lowercase of its uppercase. */
	char32_t foldCase(char32_t code);

	/** The first row of the line @p row belongs to, at most @p most_rows up. */
	int lineStartOf(const Screen& screen, int row, int most_rows);

	struct SearchOptions {
		bool match_case = false;
		bool regex      = false;
	};

	/**
	 * @brief One query and the line it is held against.
	 *
	 * Lines are whole: rows a soft wrap joins are one line, so a match may
	 * run across the wrap. Matches do not overlap. An expression is a POSIX
	 * extended one without back-references, which keeps matching linear in
	 * the line; the blanks a row is filled up with are no part of the line
	 * for it, so `$` means the end of the text.
	 */
	class SearchMatcher {
	public:
		void configure(const std::u32string& query, SearchOptions options);

		/** False for an empty query and for an expression that is not valid. */
		bool usable() const { return usable_; }

		/** Takes in the line that starts at @p first_row; returns its last row. */
		int gatherLine(const Screen& screen, int first_row, int end_row);

		/** The gathered line's matches from left to right. */
		const std::vector<SearchHit>& matches();

	private:
		struct Glyph {
			int      row;
			int      column;
			char32_t code;
		};

		void appendRowGlyphs(const Screen& screen, int row);
		void findText();
		void findExpression();
		void encodeLine();
		std::size_t glyphAtByte(std::size_t byte) const;
		void addMatch(std::size_t first, std::size_t last);
		bool textMatchesAt(std::size_t start) const;

		std::u32string           query_;
		SearchOptions            options_;
		bool                     usable_ = false;
		wbsh::PosixRegex         regex_;
		std::vector<Glyph>       line_;
		std::string              bytes_;
		std::vector<std::size_t> byte_starts_;
		std::vector<SearchHit>   matches_;
	};

	/** Every match that shows on the screenful from row @p top on. */
	std::vector<SearchHit> matchesInView(SearchMatcher& matcher, const Screen& screen, int top);

} /* namespace wbshterm */
