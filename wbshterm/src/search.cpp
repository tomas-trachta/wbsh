/**
 * @file search.cpp
 * @brief Walking the session for the next match, a slice at a time, and what
 *        the box says about it.
 */

#include "search.h"

#include <algorithm>
#include <limits>

namespace wbshterm {

	static int wholeLineStart(const Screen& screen, int row) {
		return lineStartOf(screen, row, std::numeric_limits<int>::max());
	}

	void SearchBox::open() {
		active_ = true;
		changeScreen();
	}

	void SearchBox::changeScreen() {
		searching_   = false;
		missed_      = false;
		have_hit_    = false;
		have_anchor_ = false;
		counter_.restart();
	}

	void SearchBox::close() {
		active_    = false;
		searching_ = false;
	}

	void SearchBox::queryChanged() {
		missed_    = false;
		have_hit_  = false;
		searching_ = false;
		matcher_.configure(query_, options_);
		counter_.restart();
	}

	void SearchBox::typeCharacter(char32_t character) {
		if (character < 0x20 || character == 0x7F) return;

		query_.push_back(character);
		queryChanged();
	}

	void SearchBox::typeText(const std::u32string& text) {
		for (const char32_t character : text) {
			if (character >= 0x20 && character != 0x7F) query_.push_back(character);
		}

		queryChanged();
	}

	void SearchBox::backspace() {
		if (query_.empty()) return;

		query_.pop_back();
		queryChanged();
	}

	void SearchBox::toggleCase() {
		options_.match_case = !options_.match_case;
		queryChanged();
	}

	void SearchBox::toggleRegex() {
		options_.regex = !options_.regex;
		queryChanged();
	}

	static void appendUtf16(std::wstring& text, char32_t code) {
		if (code < 0x10000) {
			text.push_back(static_cast<wchar_t>(code));
			return;
		}

		const char32_t offset = code - 0x10000;
		text.push_back(static_cast<wchar_t>(0xD800 + (offset >> 10)));
		text.push_back(static_cast<wchar_t>(0xDC00 + (offset & 0x3FF)));
	}

	std::wstring SearchBox::shownQuery(std::size_t cells) const {
		const bool cut = query_.size() > cells;
		std::wstring text = cut ? L"\u2026" : L"";
		for (std::size_t at = cut ? query_.size() - cells : 0; at < query_.size(); ++at) {
			appendUtf16(text, query_[at]);
		}

		return text;
	}

	std::wstring SearchBox::countText(const Screen& screen) const {
		std::wstring text = std::to_wstring(counter_.total(screen));
		if (counter_.stoppedEarly()) return text + L"+";

		return counter_.pending() ? text + L"\u2026" : text;
	}

	std::wstring SearchBox::statusText(const Screen& screen) const {
		if (query_.empty()) return std::wstring();
		if (!matcher_.usable()) return L"not a valid expression";
		if (searching_) return L"searching " + std::to_wstring(progress_) + L"%";

		const std::size_t total = counter_.total(screen);
		if (missed_ && total != 0) return L"no more, " + countText(screen) + L" in all";
		if (missed_) return L"no match";
		if (total == 0) return counter_.pending() ? L"" : L"no match";

		SearchHit hit = last_hit_;
		hit.row -= static_cast<int>(screen.forgottenRows() - hit_forgotten_);
		const std::size_t number = have_hit_ ? counter_.numberOf(screen, hit) : 0;
		if (number == 0) return countText(screen) + L" in all";

		return std::to_wstring(number) + L" of " + countText(screen);
	}

	std::wstring SearchBox::caption(const Screen& screen, std::size_t query_cells) const {
		const std::wstring status = statusText(screen);
		const std::wstring text = L"find: " + shownQuery(query_cells);
		return status.empty() ? text : text + L"  (" + status + L")";
	}

	void SearchBox::forgetStaleHit(const Screen& screen) {
		if (!have_hit_) return;

		last_hit_.row     -= static_cast<int>(screen.forgottenRows() - hit_forgotten_);
		last_hit_.end_row -= static_cast<int>(screen.forgottenRows() - hit_forgotten_);
		hit_forgotten_ = screen.forgottenRows();
		if (last_hit_.row < 0 || hit_columns_ != screen.columns()) have_hit_ = false;
	}

	SearchBox::Position SearchBox::startPosition(const Screen& screen,
			const TerminalView& view) const {
		if (have_hit_) {
			const int column = backwards_ ? last_hit_.column - 1 : last_hit_.column + 1;
			return { last_hit_.row, column };
		}

		const int top = view.topRow(screen);
		if (backwards_) return { top + screen.rows() - 1, screen.columns() };
		return { top, 0 };
	}

	// Typing began at the bottom of the view, or at the match Enter went to
	// since. The view itself moves with every letter, so it cannot serve.
	SearchBox::Position SearchBox::typingPosition(const Screen& screen,
			const TerminalView& view) {
		const bool stale = anchor_columns_ != screen.columns()
			|| anchor_row_ < screen.forgottenRows();
		if (!have_anchor_ || stale) {
			anchor_row_ = screen.forgottenRows()
				+ static_cast<std::uint64_t>(view.topRow(screen) + screen.rows() - 1);
			anchor_column_  = screen.columns();
			anchor_columns_ = screen.columns();
			have_anchor_    = true;
		}

		return { static_cast<int>(anchor_row_ - screen.forgottenRows()), anchor_column_ };
	}

	void SearchBox::begin(const Screen& screen, Position from, bool backwards) {
		const int total = screen.totalRows();
		searching_ = matcher_.usable() && total > 0;
		if (!searching_) return;

		backwards_ = backwards;
		columns_   = screen.columns();
		forgotten_ = screen.forgottenRows();
		progress_  = 0;

		from_       = from;
		from_.row   = std::min(std::max(from_.row, 0), total - 1);
		origin_row_ = from_.row;
		next_row_   = wholeLineStart(screen, from_.row);
	}

	void SearchBox::start(const Screen& screen, const TerminalView& view, bool backwards) {
		typed_     = false;
		backwards_ = backwards;
		forgetStaleHit(screen);
		begin(screen, startPosition(screen, view), backwards);
	}

	void SearchBox::startTyped(const Screen& screen, const TerminalView& view) {
		typed_ = true;
		begin(screen, typingPosition(screen, view), true);
	}

	// Rows scrolled out of history renumber every row below them, and a
	// new width rewraps every line, so the search starts over then.
	bool SearchBox::followScreen(const Screen& screen, const TerminalView& view) {
		if (screen.columns() != columns_) {
			have_hit_ = false;
			if (typed_) startTyped(screen, view);
			else start(screen, view, backwards_);
			return searching_;
		}

		const int shift = static_cast<int>(screen.forgottenRows() - forgotten_);
		forgotten_ = screen.forgottenRows();
		next_row_   -= shift;
		from_.row   -= shift;
		origin_row_ -= shift;

		if (next_row_ >= 0) return true;
		next_row_ = 0;
		return !backwards_;
	}

	bool SearchBox::startAllowed(const SearchHit& hit) const {
		if (!backwards_) return !startsBefore(hit, from_.row, from_.column);
		return hit.row < from_.row || (hit.row == from_.row && hit.column <= from_.column);
	}

	bool SearchBox::findInLine(SearchHit& out_hit) {
		bool found = false;
		for (const SearchHit& hit : matcher_.matches()) {
			if (!startAllowed(hit)) continue;

			out_hit = hit;
			found   = true;
			if (!backwards_) return true;
		}

		return found;
	}

	SearchStep SearchBox::scanLine(const Screen& screen, SearchHit& out_hit) {
		if (next_row_ < 0 || next_row_ >= screen.totalRows()) return SearchStep::kMissed;

		const int last_row = matcher_.gatherLine(screen, next_row_, screen.totalRows());
		if (findInLine(out_hit)) return SearchStep::kFound;

		if (!backwards_) next_row_ = last_row + 1;
		else if (next_row_ == 0) next_row_ = -1;
		else next_row_ = wholeLineStart(screen, next_row_ - 1);
		return SearchStep::kPending;
	}

	SearchStep SearchBox::finish(bool found, const SearchHit& hit) {
		searching_ = false;
		missed_    = !found;
		if (!found) return SearchStep::kMissed;

		last_hit_      = hit;
		have_hit_      = true;
		hit_forgotten_ = forgotten_;
		hit_columns_   = columns_;
		if (typed_) return SearchStep::kFound;

		have_anchor_    = true;
		anchor_row_     = forgotten_ + static_cast<std::uint64_t>(hit.row);
		anchor_column_  = hit.column;
		anchor_columns_ = columns_;
		return SearchStep::kFound;
	}

	void SearchBox::noteProgress(const Screen& screen) {
		const long long done = backwards_ ? origin_row_ - next_row_ : next_row_ - origin_row_;
		const long long span = backwards_ ? origin_row_ + 1 : screen.totalRows() - origin_row_;
		const long long percent = done * 100 / std::max(1LL, span);
		progress_ = static_cast<int>(std::min(99LL, std::max(0LL, percent)));
	}

	SearchStep SearchBox::step(const Screen& screen, const TerminalView& view,
			std::chrono::milliseconds budget, SearchHit& out_hit) {
		if (!searching_) return SearchStep::kMissed;
		if (!followScreen(screen, view)) return finish(false, out_hit);

		const auto deadline = std::chrono::steady_clock::now() + budget;
		do {
			const SearchStep result = scanLine(screen, out_hit);
			if (result == SearchStep::kFound) return finish(true, out_hit);
			if (result == SearchStep::kMissed) return finish(false, out_hit);
		} while (std::chrono::steady_clock::now() < deadline);

		noteProgress(screen);
		return SearchStep::kPending;
	}

	bool SearchBox::find(const Screen& screen, const TerminalView& view, bool backwards,
			SearchHit& out_hit) {
		start(screen, view, backwards);

		SearchStep result = SearchStep::kPending;
		while (result == SearchStep::kPending) {
			result = step(screen, view, std::chrono::milliseconds(1000), out_hit);
		}

		return result == SearchStep::kFound;
	}

	void SearchBox::countOn(const Screen& screen, std::chrono::milliseconds budget) {
		counter_.step(matcher_, screen, budget);
	}

	std::vector<SearchHit> SearchBox::hitsInView(const Screen& screen, int top) {
		if (!active_) return {};
		return matchesInView(matcher_, screen, top);
	}

} /* namespace wbshterm */
