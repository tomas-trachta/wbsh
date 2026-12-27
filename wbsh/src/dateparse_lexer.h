#pragma once

/**
 * @file dateparse_lexer.h
 * @brief The words and numbers of a GNU date string.
 */

#include <string>
#include <vector>

namespace wbsh::dateparse_detail {

	/// How far one unit of a relative item moves the time.
	struct Shift {
		long long seconds = 0;
		long nanos = 0;
		long long days = 0;
		long long months = 0;
	};

	enum class TokenKind {
		End,
		Invalid,
		Symbol,       ///< value is the character; a lone `t` is one too
		Unsigned,
		Signed,       ///< written with a sign, as in `+1` or the `-12` of 2026-12-26
		Decimal,
		SignedDecimal,
		Meridian,     ///< value is the hours to add: 0 for am, 12 for pm
		Month,        ///< 1 to 12
		Weekday,      ///< 0 is Sunday
		Zone,         ///< minutes east of UTC
		DaylightZone, ///< minutes east of UTC in standard time
		LocalZone,    ///< value as in tm_isdst
		Dst,
		Unit,
		Ordinal,      ///< last, this, next, third, ...
		DayShift,     ///< today, yesterday, tomorrow
		Ago,          ///< value is the sign it gives: -1, or 1 for `hence`
	};

	struct Token {
		TokenKind kind = TokenKind::End;
		long long value = 0;
		long nanos = 0;
		int digits = 0;
		Shift unit;
	};

	/// The tokens of @p text, always closed by one of kind End. The names of
	/// the local time zone mean local time unless @p utc.
	std::vector<Token> tokenizeDate(const std::string& text, bool utc);

}  // namespace wbsh::dateparse_detail
