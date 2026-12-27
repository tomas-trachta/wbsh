/**
 * @file fuzzymatch.h
 * @brief The fuzzy matching of `fzf` and of the history list, and the
 *        search that ignores case until the query has a capital.
 */

#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace wbsh {

	/**
	 * Whether the characters of @p query occur in @p text in this order, case
	 * ignored. @p score is higher the closer together and the nearer to the
	 * starts of words they are; @p positions are their byte offsets.
	 */
	bool fuzzyMatch(const std::string& query, const std::string& text, int& score,
	                std::vector<std::size_t>& positions);

	/** True when @p query has an ASCII capital, which makes a search heed case. */
	bool hasCapital(const std::string& query);

	/**
	 * As `text.find(query, from)` and `text.rfind(query, from)`, but ASCII
	 * case counts only when @p query has a capital.
	 */
	std::size_t findSmartCase(const std::string& text, const std::string& query, std::size_t from);
	std::size_t rfindSmartCase(const std::string& text, const std::string& query, std::size_t from);

	/**
	 * What fits of @p text in @p cells cells, the characters at @p positions
	 * bright and control characters shown as spaces, which cannot move the
	 * cursor.
	 */
	std::string textWithMatches(const std::string& text, const std::vector<std::size_t>& positions,
	                            std::size_t cells);

}  // namespace wbsh
