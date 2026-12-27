/**
 * @file civiltime.cpp
 * @brief Epoch seconds to and from calendar fields, for any year.
 */

#include "civiltime.h"

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#endif

#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <ctime>
#include <string>

namespace wbsh::civiltime_detail {

	static const long long kSecondsPerDay = 86400;
	static const long long kDaysPerCycle = 146097;
	static const long long kYearsPerCycle = 400;
	static const long long kFirstRuntimeYear = 1971;
	static const long long kLastRuntimeYear = 2999;
	static const long long kTmYearBase = 1900;
	static const long long kEpochFromMarchYearZero = 719468;

	struct CivilDate {
		long long year = 0;
		int month = 0;
		int day = 0;
	};

	static long long floorDiv(long long value, long long divisor) {
		const long long quotient = value / divisor;
		return value % divisor < 0 ? quotient - 1 : quotient;
	}

	static long long floorMod(long long value, long long divisor) {
		return value - floorDiv(value, divisor) * divisor;
	}

	// The two conversions count from 0000-03-01, so that the leap day is the
	// last day of a year; month is 1 to 12.
	static long long daysFromCivil(const CivilDate& date) {
		const long long year = date.month <= 2 ? date.year - 1 : date.year;
		const long long cycle = floorDiv(year, kYearsPerCycle);
		const long long year_of_cycle = year - cycle * kYearsPerCycle;
		const long long month_from_march = (date.month + 9) % 12;
		const long long day_of_year = (153 * month_from_march + 2) / 5 + date.day - 1;
		const long long day_of_cycle = year_of_cycle * 365 + year_of_cycle / 4
			- year_of_cycle / 100 + day_of_year;

		return cycle * kDaysPerCycle + day_of_cycle - kEpochFromMarchYearZero;
	}

	static CivilDate civilFromDays(long long days) {
		const long long shifted = days + kEpochFromMarchYearZero;
		const long long cycle = floorDiv(shifted, kDaysPerCycle);
		const long long day_of_cycle = shifted - cycle * kDaysPerCycle;
		const long long year_of_cycle = (day_of_cycle - day_of_cycle / 1460 + day_of_cycle / 36524
			- day_of_cycle / 146096) / 365;
		const long long day_of_year = day_of_cycle
			- (365 * year_of_cycle + year_of_cycle / 4 - year_of_cycle / 100);
		const long long month_from_march = (5 * day_of_year + 2) / 153;

		CivilDate date;
		date.day = static_cast<int>(day_of_year - (153 * month_from_march + 2) / 5 + 1);
		date.month = static_cast<int>(month_from_march < 10 ? month_from_march + 3
			: month_from_march - 9);
		date.year = cycle * kYearsPerCycle + year_of_cycle + (date.month <= 2 ? 1 : 0);
		return date;
	}

	static long long dayNumberOf(const std::tm& parts) {
		CivilDate first_of_month;
		first_of_month.year = parts.tm_year + kTmYearBase + floorDiv(parts.tm_mon, 12);
		first_of_month.month = static_cast<int>(floorMod(parts.tm_mon, 12)) + 1;
		first_of_month.day = 1;
		return daysFromCivil(first_of_month) + parts.tm_mday - 1;
	}

	static bool fitsTmYear(long long year) {
		return year - kTmYearBase >= INT_MIN && year - kTmYearBase <= INT_MAX;
	}

	static bool setDate(long long days, std::tm& parts) {
		const CivilDate date = civilFromDays(days);
		if (!fitsTmYear(date.year)) return false;

		parts.tm_year = static_cast<int>(date.year - kTmYearBase);
		parts.tm_mon = date.month - 1;
		parts.tm_mday = date.day;
		parts.tm_wday = static_cast<int>(floorMod(days + 4, 7));
		parts.tm_yday = static_cast<int>(days - daysFromCivil({ date.year, 1, 1 }));
		return true;
	}

	static void setClock(long long second_of_day, std::tm& parts) {
		parts.tm_hour = static_cast<int>(second_of_day / 3600);
		parts.tm_min = static_cast<int>(second_of_day / 60 % 60);
		parts.tm_sec = static_cast<int>(second_of_day % 60);
	}

	// How many 400-year cycles to add for the C runtime to accept the year.
	static long long cyclesIntoRuntimeRange(long long year) {
		if (year >= kFirstRuntimeYear && year < kLastRuntimeYear) return 0;
		return -floorDiv(year - kFirstRuntimeYear, kYearsPerCycle);
	}

	static bool runtimeLocalTime(long long epoch, std::tm& parts) {
#ifdef _WIN32
		const __time64_t value = epoch;
		return ::_localtime64_s(&parts, &value) == 0;
#else
		const std::time_t value = static_cast<std::time_t>(epoch);
		return localtime_r(&value, &parts) != nullptr;
#endif
	}

	static long long runtimeMakeTime(std::tm& parts) {
#ifdef _WIN32
		return ::_mktime64(&parts);
#else
		return std::mktime(&parts);
#endif
	}

	struct ZoneName {
		const wchar_t* windows_key;
		const char* standard;
		const char* daylight;
	};

	static const ZoneName kZoneNames[] = {
		{ L"UTC",                            "UTC",  "UTC" },
		{ L"GMT Standard Time",              "GMT",  "BST" },
		{ L"Greenwich Standard Time",        "GMT",  "GMT" },
		{ L"W. Europe Standard Time",        "CET",  "CEST" },
		{ L"Central Europe Standard Time",   "CET",  "CEST" },
		{ L"Central European Standard Time", "CET",  "CEST" },
		{ L"Romance Standard Time",          "CET",  "CEST" },
		{ L"E. Europe Standard Time",        "EET",  "EEST" },
		{ L"FLE Standard Time",              "EET",  "EEST" },
		{ L"GTB Standard Time",              "EET",  "EEST" },
		{ L"Middle East Standard Time",      "EET",  "EEST" },
		{ L"Egypt Standard Time",            "EET",  "EEST" },
		{ L"Kaliningrad Standard Time",      "EET",  "EET" },
		{ L"Israel Standard Time",           "IST",  "IDT" },
		{ L"Russian Standard Time",          "MSK",  "MSK" },
		{ L"South Africa Standard Time",     "SAST", "SAST" },
		{ L"E. Africa Standard Time",        "EAT",  "EAT" },
		{ L"W. Central Africa Standard Time", "WAT", "WAT" },
		{ L"India Standard Time",            "IST",  "IST" },
		{ L"Pakistan Standard Time",         "PKT",  "PKT" },
		{ L"China Standard Time",            "CST",  "CST" },
		{ L"Taipei Standard Time",           "CST",  "CST" },
		{ L"Tokyo Standard Time",            "JST",  "JST" },
		{ L"Korea Standard Time",            "KST",  "KST" },
		{ L"W. Australia Standard Time",     "AWST", "AWST" },
		{ L"AUS Central Standard Time",      "ACST", "ACST" },
		{ L"Cen. Australia Standard Time",   "ACST", "ACDT" },
		{ L"E. Australia Standard Time",     "AEST", "AEST" },
		{ L"AUS Eastern Standard Time",      "AEST", "AEDT" },
		{ L"Tasmania Standard Time",         "AEST", "AEDT" },
		{ L"New Zealand Standard Time",      "NZST", "NZDT" },
		{ L"Hawaiian Standard Time",         "HST",  "HST" },
		{ L"Alaskan Standard Time",          "AKST", "AKDT" },
		{ L"Pacific Standard Time",          "PST",  "PDT" },
		{ L"Pacific Standard Time (Mexico)", "PST",  "PDT" },
		{ L"US Mountain Standard Time",      "MST",  "MST" },
		{ L"Mountain Standard Time",         "MST",  "MDT" },
		{ L"Central Standard Time",          "CST",  "CDT" },
		{ L"Central Standard Time (Mexico)", "CST",  "CST" },
		{ L"Canada Central Standard Time",   "CST",  "CST" },
		{ L"Eastern Standard Time",          "EST",  "EDT" },
		{ L"US Eastern Standard Time",       "EST",  "EDT" },
		{ L"Atlantic Standard Time",         "AST",  "ADT" },
		{ L"Newfoundland Standard Time",     "NST",  "NDT" },
	};

	static std::string systemZoneAbbreviation(bool daylight) {
#ifdef _WIN32
		DYNAMIC_TIME_ZONE_INFORMATION info{};
		if (::GetDynamicTimeZoneInformation(&info) == TIME_ZONE_ID_INVALID) return {};

		for (const ZoneName& zone : kZoneNames) {
			if (std::wcscmp(zone.windows_key, info.TimeZoneKeyName) == 0) {
				return daylight ? zone.daylight : zone.standard;
			}
		}
#endif
		return {};
	}

	static std::string environmentZoneAbbreviation(bool daylight) {
#ifdef _WIN32
		char text[64] = "";
		std::size_t length = 0;
		if (::_get_tzname(&length, text, sizeof(text), daylight ? 1 : 0) != 0) return {};
		return text;
#else
		return ::tzname[daylight ? 1 : 0];
#endif
	}

	static bool environmentNamesZone() {
		const char* zone = std::getenv("TZ");
		return zone != nullptr && zone[0] != '\0';
	}

	static std::string offsetAbbreviation(long offset_seconds) {
		const long minutes = std::labs(offset_seconds) / 60;
		const char sign = offset_seconds < 0 ? '-' : '+';
		char text[16];
		if (minutes % 60 == 0) std::snprintf(text, sizeof(text), "%c%02ld", sign, minutes / 60);
		else std::snprintf(text, sizeof(text), "%c%02ld%02ld", sign, minutes / 60, minutes % 60);
		return text;
	}

}  // namespace wbsh::civiltime_detail

namespace wbsh {

	using namespace civiltime_detail;

	bool utcTimeParts(long long epoch, std::tm& parts) {
		parts = std::tm{};
		setClock(floorMod(epoch, kSecondsPerDay), parts);
		return setDate(floorDiv(epoch, kSecondsPerDay), parts);
	}

	bool localTimeParts(long long epoch, std::tm& parts) {
		std::tm utc{};
		if (!utcTimeParts(epoch, utc)) return false;

		const long long cycles = cyclesIntoRuntimeRange(utc.tm_year + kTmYearBase);
		const long long shift = cycles * kDaysPerCycle * kSecondsPerDay;
		if (!runtimeLocalTime(epoch + shift, parts)) return false;

		const long long year = parts.tm_year + kTmYearBase - cycles * kYearsPerCycle;
		if (!fitsTmYear(year)) return false;

		parts.tm_year = static_cast<int>(year - kTmYearBase);
		return true;
	}

	bool epochOfUtcTime(std::tm& parts, long long& epoch) {
		epoch = dayNumberOf(parts) * kSecondsPerDay + parts.tm_hour * 3600LL
			+ parts.tm_min * 60LL + parts.tm_sec;
		return utcTimeParts(epoch, parts);
	}

	bool epochOfLocalTime(std::tm& parts, long long& epoch) {
		if (!setDate(dayNumberOf(parts), parts)) return false;

		const long long cycles = cyclesIntoRuntimeRange(parts.tm_year + kTmYearBase);
		parts.tm_year = static_cast<int>(parts.tm_year + cycles * kYearsPerCycle);
		const long long shifted = runtimeMakeTime(parts);
		if (shifted == -1) return false;

		epoch = shifted - cycles * kDaysPerCycle * kSecondsPerDay;
		return localTimeParts(epoch, parts);
	}

	std::string timeZoneAbbreviation(bool daylight, long offset_seconds) {
		const std::string name = environmentNamesZone() ? environmentZoneAbbreviation(daylight)
			: systemZoneAbbreviation(daylight);
		return name.empty() ? offsetAbbreviation(offset_seconds) : name;
	}

}  // namespace wbsh
