#pragma once

/**
 * @file search.h
 * @brief Finding text anywhere in a session, disk history included.
 */

#include "screen.h"
#include "search_count.h"
#include "search_match.h"
#include "view.h"

#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

namespace wbshterm {

	enum class SearchStep {
		kFound,
		kMissed,
		kPending,
	};

	/**
	 * @brief The search prompt's state and the search it drives.
	 *
	 * A search walks history a line at a time and a slice at a time with
	 * step(), so the window stays responsive and can cancel it; rows that
	 * scroll out of history meanwhile are followed, a new width starts the
	 * search over. start() goes on from the last hit. startTyped() is for
	 * a query being typed: it looks from the place typing began at, so a
	 * letter more narrows the hit down and a letter less goes back to it.
	 */
	class SearchBox {
	public:
		void open();
		void close();
		bool active() const { return active_; }

		void typeCharacter(char32_t character);
		void typeText(const std::u32string& text);
		void backspace();
		bool empty() const { return query_.empty(); }

		const SearchOptions& options() const { return options_; }
		void toggleCase();
		void toggleRegex();

		/**
		 * @brief What the box shows: the query, how the search stands, the count.
		 *
		 * Of a query longer than @p query_cells the end is shown.
		 */
		std::wstring caption(const Screen& screen,
			std::size_t query_cells = std::wstring::npos) const;

		void start(const Screen& screen, const TerminalView& view, bool backwards);
		void startTyped(const Screen& screen, const TerminalView& view);
		bool searching() const { return searching_; }
		void cancel() { searching_ = false; }

		/** Searches on for about @p budget; kPending means call again. */
		SearchStep step(const Screen& screen, const TerminalView& view,
			std::chrono::milliseconds budget, SearchHit& out_hit);

		/** start() and step() until the search ends. */
		bool find(const Screen& screen, const TerminalView& view, bool backwards,
			SearchHit& out_hit);

		/** The query stays; where it was found belongs to the screen before. */
		void changeScreen();

		void noteOutput() { counter_.noteChange(); }
		bool counting() const { return active_ && counter_.pending(); }
		void countOn(const Screen& screen, std::chrono::milliseconds budget);

		/** The matches a frame shows, from the row at the top of the view. */
		std::vector<SearchHit> hitsInView(const Screen& screen, int top);

	private:
		struct Position {
			int row    = 0;
			int column = 0;
		};

		void queryChanged();
		void forgetStaleHit(const Screen& screen);
		void begin(const Screen& screen, Position from, bool backwards);
		Position startPosition(const Screen& screen, const TerminalView& view) const;
		Position typingPosition(const Screen& screen, const TerminalView& view);
		bool followScreen(const Screen& screen, const TerminalView& view);
		SearchStep scanLine(const Screen& screen, SearchHit& out_hit);
		bool findInLine(SearchHit& out_hit);
		bool startAllowed(const SearchHit& hit) const;
		SearchStep finish(bool found, const SearchHit& hit);
		void noteProgress(const Screen& screen);
		std::wstring shownQuery(std::size_t cells) const;
		std::wstring statusText(const Screen& screen) const;
		std::wstring countText(const Screen& screen) const;

		std::u32string        query_;
		SearchOptions         options_;
		SearchMatcher         matcher_;
		SearchCounter         counter_;
		bool                  active_   = false;
		bool                  missed_   = false;
		bool                  have_hit_ = false;
		SearchHit             last_hit_;
		std::uint64_t         hit_forgotten_ = 0;
		int                   hit_columns_   = 0;

		bool                  searching_ = false;
		bool                  backwards_ = false;
		bool                  typed_     = false;
		Position              from_;
		int                   next_row_   = 0;
		int                   origin_row_ = 0;
		int                   columns_    = 0;
		std::uint64_t         forgotten_  = 0;
		int                   progress_   = 0;

		bool                  have_anchor_ = false;
		std::uint64_t         anchor_row_  = 0;
		int                   anchor_column_  = 0;
		int                   anchor_columns_ = 0;
	};

} /* namespace wbshterm */
