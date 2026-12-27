#pragma once

/**
 * @file promptadvice.h
 * @brief What the shell says at the prompt after a common mistake: the
 *        command that was probably meant, a directory with one letter
 *        wrong, a Windows path that lost its backslashes.
 */

#include <string>
#include <vector>

namespace wbsh {

	class PathConv;

	/**
	 * The name of @p names nearest to @p typed, the earlier one of equals, or
	 * empty when none is near: two letters swapped, or one letter wrong,
	 * missing or too many -- two in a word of six letters or more.
	 */
	std::string nearestName(const std::string& typed, const std::vector<std::string>& names);

	/**
	 * @p path with each part that does not exist replaced by the directory
	 * entry one mistake away from it, as bash's cdspell; empty when some part
	 * has none.
	 */
	std::string correctedPath(const PathConv& paths, const std::string& path);

	/**
	 * How to write the word @p raw, typed as an unquoted `C:\dir\file`, so
	 * that its backslashes survive; empty for any other word.
	 */
	std::string backslashAdvice(const std::string& raw);

}  // namespace wbsh
