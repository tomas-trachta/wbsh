#pragma once

/**
 * @file dateparse.h
 * @brief The date strings `date -d`, `touch -d` and `touch -t` take.
 */

#include <string>

namespace wbsh {

	/// A point in time: epoch seconds plus nanoseconds.
	struct DateValue {
		long long seconds = 0;
		long nanos = 0;
	};

	/**
	 * @brief Parse a GNU-style date string relative to @p now.
	 *
	 * Takes what GNU date takes, apart from a `TZ="..."` prefix: calendar
	 * dates (`2026-12-26`, `20261226`, `12/26/2026`, `26 Dec 2026`), times
	 * (`10:00`, `10:00:00.5`, `10pm`), both joined by `T`, zones (`Z`, `CET`,
	 * `+01:00`), weekdays (`next friday`), relative items (`2 days ago`,
	 * `+3 hours`, `yesterday`) and `@EPOCH[.frac]`. The items may come in any
	 * order. As in GNU date, a signed number right after a time is a zone:
	 * `10:00 +2 days` is a day after 10:00 at +02:00. With @p utc the string
	 * is read as UTC instead of local time.
	 */
	bool parseDateString(const std::string& text, const DateValue& now, bool utc,
	                     DateValue& out);

	/// Parse a `touch -t` stamp, `[[CC]YY]MMDDhhmm[.ss]`, as local time.
	bool parseTouchStamp(const std::string& text, const DateValue& now, DateValue& out);

}  // namespace wbsh
