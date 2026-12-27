#pragma once

/**
 * @file search_count.h
 * @brief How many matches the whole session holds, counted a slice at a time.
 */

#include "search_match.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace wbshterm {

	/**
	 * @brief Counts matches from the oldest line down and keeps the count true.
	 *
	 * Rows are remembered by a number that stays theirs while history is
	 * forgotten above them. Lines in history no longer change, so output
	 * only has the lines from the live grid on counted again; a new width
	 * rewraps everything and starts the count over. Past kMost matches it
	 * stops, and the count reads "at least".
	 */
	class SearchCounter {
	public:
		static const std::size_t kMost = 100000;

		/** The query changed: nothing counted so far holds. */
		void restart();

		/** The grid changed; the next step() counts its lines again. */
		void noteChange() { changed_ = true; }

		bool pending() const { return !finished_ || changed_; }

		/** Counts on for about @p budget; pending() tells whether more is left. */
		void step(SearchMatcher& matcher, const Screen& screen, std::chrono::milliseconds budget);

		std::size_t total(const Screen& screen) const;
		bool stoppedEarly() const { return marks_.size() >= kMost; }

		/** Which match @p hit is, the oldest being 1; 0 when it is not counted. */
		std::size_t numberOf(const Screen& screen, const SearchHit& hit) const;

	private:
		struct Mark {
			std::uint64_t row    = 0;
			int           column = 0;
		};

		static bool markBefore(const Mark& left, const Mark& right);
		std::size_t firstKept(const Screen& screen) const;
		void followScreen(const Screen& screen);
		void recountFromGrid(const Screen& screen);
		void countLine(SearchMatcher& matcher, const Screen& screen);

		std::vector<Mark> marks_;
		std::uint64_t     next_row_     = 0;
		std::uint64_t     settled_row_  = 0;
		int               columns_      = 0;
		int               rows_         = 0;
		bool              changed_      = false;
		bool              finished_     = true;
	};

} /* namespace wbshterm */
