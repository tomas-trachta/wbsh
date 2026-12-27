/**
 * @file search_count.cpp
 * @brief Counting matches in the background while output goes on arriving.
 */

#include "search_count.h"

#include <algorithm>
#include <limits>

namespace wbshterm {

	namespace count_detail {

		static std::uint64_t gridStart(const Screen& screen) {
			return screen.forgottenRows() + static_cast<std::uint64_t>(screen.scrollbackRows());
		}

	} /* namespace count_detail */

	void SearchCounter::restart() {
		marks_.clear();
		next_row_    = 0;
		settled_row_ = 0;
		columns_     = 0;
		changed_     = false;
		finished_    = false;
	}

	bool SearchCounter::markBefore(const Mark& left, const Mark& right) {
		return left.row < right.row || (left.row == right.row && left.column < right.column);
	}

	std::size_t SearchCounter::firstKept(const Screen& screen) const {
		const Mark oldest = { screen.forgottenRows(), 0 };
		return static_cast<std::size_t>(
			std::lower_bound(marks_.begin(), marks_.end(), oldest, &markBefore) - marks_.begin());
	}

	std::size_t SearchCounter::total(const Screen& screen) const {
		return marks_.size() - firstKept(screen);
	}

	std::size_t SearchCounter::numberOf(const Screen& screen, const SearchHit& hit) const {
		const Mark wanted = { screen.forgottenRows() + static_cast<std::uint64_t>(hit.row),
			hit.column };
		const auto at = std::lower_bound(marks_.begin(), marks_.end(), wanted, &markBefore);
		if (at == marks_.end() || markBefore(wanted, *at)) return 0;

		return static_cast<std::size_t>(at - marks_.begin()) - firstKept(screen) + 1;
	}

	void SearchCounter::followScreen(const Screen& screen) {
		if (columns_ != screen.columns()) {
			restart();
			columns_ = screen.columns();
			rows_    = screen.rows();
			return;
		}

		if (changed_ || rows_ != screen.rows()) recountFromGrid(screen);
		rows_     = screen.rows();
		changed_  = false;
		next_row_ = std::max(next_row_, screen.forgottenRows());
	}

	// What was history at the last look, and still is, cannot have changed
	// since, except that its last line may go on into the grid.
	void SearchCounter::recountFromGrid(const Screen& screen) {
		if (stoppedEarly()) return;

		const std::uint64_t forgotten = screen.forgottenRows();
		const std::uint64_t settled =
			std::max(std::min(settled_row_, count_detail::gridStart(screen)), forgotten);
		const int line = lineStartOf(screen, static_cast<int>(settled - forgotten),
			std::numeric_limits<int>::max());

		const Mark first = { forgotten + static_cast<std::uint64_t>(line), 0 };
		marks_.erase(std::lower_bound(marks_.begin(), marks_.end(), first, &markBefore),
			marks_.end());
		next_row_ = std::min(next_row_, first.row);
		finished_ = false;
	}

	void SearchCounter::countLine(SearchMatcher& matcher, const Screen& screen) {
		const std::uint64_t forgotten = screen.forgottenRows();
		const int row = static_cast<int>(next_row_ - forgotten);
		if (row >= screen.totalRows() || stoppedEarly()) {
			finished_ = true;
			return;
		}

		next_row_ = forgotten
			+ static_cast<std::uint64_t>(matcher.gatherLine(screen, row, screen.totalRows())) + 1;
		for (const SearchHit& hit : matcher.matches()) {
			if (stoppedEarly()) return;
			marks_.push_back({ forgotten + static_cast<std::uint64_t>(hit.row), hit.column });
		}
	}

	void SearchCounter::step(SearchMatcher& matcher, const Screen& screen,
			std::chrono::milliseconds budget) {
		if (!matcher.usable()) {
			finished_ = true;
			changed_  = false;
			return;
		}

		followScreen(screen);

		const auto deadline = std::chrono::steady_clock::now() + budget;
		do {
			countLine(matcher, screen);
		} while (!finished_ && std::chrono::steady_clock::now() < deadline);

		settled_row_ = count_detail::gridStart(screen);
	}

} /* namespace wbshterm */
