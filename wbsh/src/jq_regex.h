#pragma once

/**
 * @file jq_regex.h
 * @brief Regular expressions with Perl's syntax, as jq's `match` uses them.
 *
 * A backtracking matcher: the first alternative that works wins. Positions
 * are characters, not bytes. Error texts are those of Oniguruma, the
 * library behind the original jq.
 */

#include <cstddef>
#include <deque>
#include <memory>
#include <string>
#include <vector>

namespace wbsh::jq_detail {

	struct RegexNode;

	struct RegexFlags {
		bool ignore_case = false;
		bool extended = false;
		bool dot_matches_newline = false;
		bool longest = false;
		bool not_empty = false;
	};

	struct RegexGroup {
		static constexpr std::size_t kUnset = static_cast<std::size_t>(-1);

		std::size_t start = kUnset;
		std::size_t end = kUnset;
	};

	class PerlRegex {
	public:
		PerlRegex();
		~PerlRegex();
		PerlRegex(const PerlRegex&) = delete;
		PerlRegex& operator=(const PerlRegex&) = delete;

		/// False, with error() set, when @p pattern is not valid.
		bool compile(const std::string& pattern, const RegexFlags& flags);
		bool isValid() const { return root_ != nullptr; }

		/// The first match from @p from on; groups[0] is the whole of it.
		/// False without a match, or with error() set when it took too long.
		bool search(const std::vector<char32_t>& text, std::size_t from,
		            std::vector<RegexGroup>& groups);

		/// The name of each group, empty for one without; [0] is unused.
		const std::vector<std::string>& groupNames() const { return names_; }
		const std::string& error() const { return error_; }

	private:
		std::unique_ptr<std::deque<RegexNode>> nodes_;
		const RegexNode* root_ = nullptr;
		std::vector<std::string> names_;
		RegexFlags flags_;
		std::string error_;
	};

	std::vector<char32_t> decodeText(const std::string& text);

}  // namespace wbsh::jq_detail
