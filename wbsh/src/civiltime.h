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

	class Environment;

	/// From here on local time on this thread follows the exported TZ of
	/// @p env, as a program bash starts would, and without one the zone
	/// Windows is set to. @p env has to outlive the conversions.
	void followTimeZoneOf(const Environment& env);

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

	/// The abbreviation in force at @p epoch.
	std::string timeZoneAbbreviationAt(long long epoch);

	/// The offset alone: `+03`, `-0330`.
	std::string offsetAbbreviation(long offset_seconds);

	/// The abbreviation of a Windows time zone key such as
	/// `Central Europe Standard Time`, empty when it has none.
	std::string windowsZoneAbbreviation(const std::wstring& key, bool daylight);

}  // namespace wbsh
