#pragma once

/**
 * @file sed_escapes.h
 * @brief The escapes of GNU sed that stand for a character: `\t`, `\r`,
 *        `\x41`, `\d065`, `\o101`, `\cA`.
 */

#include <cstddef>
#include <string>

namespace wbsh {

	/// Reads the escape whose letter, after the backslash, is at @p at, and
	/// moves past it. False, with @p at unchanged, when it names no character.
	bool takeSedCharacter(const std::string& text, std::size_t& at, char& out);

	/// @p pattern with those escapes replaced by their characters, also
	/// inside brackets. One that is special in a regex stays literal.
	std::string decodeSedPattern(const std::string& pattern, bool extended);

}  // namespace wbsh
