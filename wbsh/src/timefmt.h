#pragma once

/**
 * @file timefmt.h
 * @brief strftime with the GNU extensions shell scripts use.
 */

#include <ctime>
#include <string>

#include "dateparse.h"

namespace wbsh {

	/// Now, from the clock behind $EPOCHSECONDS. std::time reads the coarse
	/// system tick, which can still report the previous second after that one
	/// has moved on.
	std::time_t currentEpochTime();

	/// The same clock with its fraction of a second (100 ns steps on Windows).
	DateValue currentDateValue();

	/**
	 * @brief Format @p when as GNU date does, in the C locale.
	 *
	 * Every conversion of strftime plus `%N`, `%q`, `%P`, `%k`, `%l`, `%s`
	 * and `%:z` to `%:::z`; after the `%` any of the flags `-` `_` `0` `+`
	 * `^` `#`, a field width and an E or O modifier. What is not a
	 * conversion stays as written. False when the year does not fit.
	 */
	bool formatGnuTime(const std::string& format, const DateValue& when, bool utc,
	                   std::string& out);

	/**
	 * @brief Format @p epoch as local time as the C library's strftime does.
	 *
	 * Like formatGnuTime, without date's own `%N`, `%q`, `%:z` and `+` flag,
	 * which stay as written. Empty when the year does not fit.
	 */
	std::string formatLocalTime(const std::string& format, std::time_t epoch);

	/// `2023-11-14 23:13:20.123456700 +0100`, what `ls --full-time` and `stat` show.
	std::string formatFullIsoTime(const DateValue& value);

}  // namespace wbsh
