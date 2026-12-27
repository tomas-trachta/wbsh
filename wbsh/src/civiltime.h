#pragma once

/**
 * @file civiltime.h
 * @brief Epoch seconds to and from calendar fields, for any year.
 *
 * The C runtime refuses times before 1970 and after 3000. The Gregorian
 * calendar repeats every 400 years, weekdays included, so a year outside
 * that range is converted as the matching year inside it.
 */

#include <ctime>
#include <string>

namespace wbsh {

	bool localTimeParts(long long epoch, std::tm& parts);
	bool utcTimeParts(long long epoch, std::tm& parts);

	/// As mktime: out-of-range fields carry over and @p parts is normalised.
	/// False when the year does not fit into std::tm.
	bool epochOfLocalTime(std::tm& parts, long long& epoch);
	bool epochOfUtcTime(std::tm& parts, long long& epoch);

	/// `CET`, `EST`, or the offset (`+03`, `+0545`) where the time zone has
	/// no customary abbreviation. Windows itself only knows long names in
	/// the language of the system.
	std::string timeZoneAbbreviation(bool daylight, long offset_seconds);

}  // namespace wbsh
