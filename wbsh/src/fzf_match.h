#pragma once

/**
 * @file fzf_match.h
 * @brief fzf's search: which lines a query matches, where, and which is best.
 *
 * The rules and the scores are those of junegunn/fzf, so that
 * `fzf --filter` answers as it does.
 */

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace wbsh {

	enum class FzfCase { Smart, Ignore, Respect };
	enum class FzfScheme { Default, Path, History };
	enum class FzfTiebreak { Length, Chunk, Pathname, Begin, End };

	struct FzfSearchOptions {
		bool exact = false;
		bool extended = true;
		bool literal = false;
		FzfCase letter_case = FzfCase::Smart;
		FzfScheme scheme = FzfScheme::Default;
		std::vector<FzfTiebreak> tiebreaks = { FzfTiebreak::Length };
	};

	struct FzfMatch {
		std::size_t index = 0;
		std::array<std::uint16_t, 4> rank{};      ///< the lower the better, first to last
		std::vector<std::size_t> positions;       ///< byte offsets of what matched, ascending
	};

	namespace fzf_match_detail {

		enum class TermKind { Fuzzy, Exact, Boundary, Prefix, Suffix, Equal };

		struct Term {
			TermKind kind = TermKind::Fuzzy;
			bool inverse = false;
			bool case_sensitive = false;
			bool normalize = false;
			std::u32string text;
		};

		/// One line taken apart, and the room its scores are worked out in.
		struct Line {
			std::u32string original;
			std::u32string folded;
			bool from_end = false;    ///< of equally good places the last counts, not the first
			std::vector<std::size_t> bytes;
			std::vector<int> bonuses;
			std::vector<int> scores;
			std::vector<int> runs;
			std::vector<std::size_t> firsts;
		};

		struct Span {
			std::size_t begin = 0;
			std::size_t end = 0;
			int score = 0;
			std::vector<std::size_t> places;
		};

	}  // namespace fzf_match_detail

	/**
	 * @brief A query in fzf's extended syntax, ready to be tried on lines.
	 *
	 * Terms divided by spaces all have to match; `a | b` is either. `'a` is
	 * exact, `^a` a beginning, `a$` an end, and `!a` must not be there.
	 */
	class FzfQuery {
	public:
		FzfQuery() = default;
		FzfQuery(const std::string& text, const FzfSearchOptions& options);

		/// Fills all but the index of @p out.
		bool matches(const std::string& line, FzfMatch& out);

		/// Without a term that has to be there, lines keep their order.
		bool ranks() const { return ranks_; }

		/// Whether what this matches is sure to be among what @p earlier matched.
		bool narrows(const FzfQuery& earlier) const;

	private:
		using TermSet = std::vector<fzf_match_detail::Term>;

		void chooseDirection();
		void addExtendedTerms(const std::string& text);
		void addPlainTerm(const std::string& text);
		bool matchSet(const TermSet& set, std::vector<fzf_match_detail::Span>& spans);
		void rank(const std::vector<fzf_match_detail::Span>& spans, FzfMatch& out) const;

		std::string text_;
		FzfSearchOptions options_;
		std::vector<TermSet> sets_;
		bool ranks_ = false;
		fzf_match_detail::Line line_;
	};

}  // namespace wbsh
