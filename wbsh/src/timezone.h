#pragma once

/**
 * @file timezone.h
 * @brief The time zones a TZ value can name.
 */

#include <memory>
#include <string>

namespace wbsh {

	struct ZoneOffset {
		long seconds = 0;   ///< East of UTC.
		bool daylight = false;
		std::string name;
	};

	class TimeZone {
	public:
		virtual ~TimeZone() = default;
		virtual ZoneOffset at(long long epoch) const = 0;
	};

	/**
	 * @brief The zone @p tz names.
	 *
	 * A POSIX rule (`EST5EDT`, `<+0330>-3:30`, `CET-1CEST,M3.5.0,M10.5.0/3`)
	 * or a name from the tz database (`Europe/Prague`). As in the C library
	 * of Linux, anything else is UTC.
	 */
	std::unique_ptr<TimeZone> timeZoneNamed(const std::string& tz);

}  // namespace wbsh
