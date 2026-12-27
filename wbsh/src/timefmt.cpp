/**
 * @file timefmt.cpp
 * @brief strftime with the GNU extensions shell scripts use.
 */

#include "timefmt.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>

#include "civiltime.h"
#include "numparse.h"

namespace wbsh::timefmt_detail {

	static const int kNanoDigits = 9;
	static const int kNoWidth = -1;
	static const int kMaxWidth = 4096;
	static const long long kNanosPerSecond = 1000000000LL;

	static const char* const kDayNames[] = {
		"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday",
	};
	static const char* const kMonthNames[] = {
		"January", "February", "March", "April", "May", "June", "July", "August",
		"September", "October", "November", "December",
	};

	enum class Dialect { CLibrary, GnuDate };

	struct Moment {
		std::tm parts{};
		long long epoch = 0;
		long nanos = 0;
		long offset_seconds = 0;
		bool utc = false;
		Dialect dialect = Dialect::CLibrary;
	};

	struct Spec {
		char pad = '\0';
		bool upper = false;
		bool swap_case = false;
		int width = kNoWidth;
		int colons = 0;
		char modifier = '\0';
		char conversion = '\0';
	};

	struct Number {
		long long value = 0;
		int digits = 2;
		char pad = '0';
		bool year_like = false;
	};

	struct IsoWeek {
		long long year = 0;
		int week = 0;
	};

	static std::string formatMoment(const std::string& format, const Moment& moment, bool upper);

	static long long fullYear(const Moment& moment) {
		return moment.parts.tm_year + 1900LL;
	}

	static bool isLeapYear(long long year) {
		return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
	}

	static int daysInYear(long long year) {
		return isLeapYear(year) ? 366 : 365;
	}

	// An ISO week belongs to the year its Thursday falls in.
	static IsoWeek isoWeekOf(const Moment& moment) {
		const int days_since_monday = (moment.parts.tm_wday + 6) % 7;
		int thursday = moment.parts.tm_yday - days_since_monday + 3;
		IsoWeek iso;
		iso.year = fullYear(moment);
		if (thursday < 0) {
			--iso.year;
			thursday += daysInYear(iso.year);
		} else if (thursday >= daysInYear(iso.year)) {
			thursday -= daysInYear(iso.year);
			++iso.year;
		}

		iso.week = thursday / 7 + 1;
		return iso;
	}

	static int weekOfYear(const std::tm& parts, int first_weekday) {
		const int days_into_week = (parts.tm_wday - first_weekday + 7) % 7;
		return (parts.tm_yday - days_into_week + 7) / 7;
	}

	static int twelveHour(int hour) {
		const int value = hour % 12;
		return value == 0 ? 12 : value;
	}

	static bool clockNumber(char conversion, const std::tm& parts, Number& number) {
		switch (conversion) {
			case 'H':
				number.value = parts.tm_hour;
				return true;
			case 'I':
				number.value = twelveHour(parts.tm_hour);
				return true;
			case 'k':
				number.value = parts.tm_hour;
				number.pad = '_';
				return true;
			case 'l':
				number.value = twelveHour(parts.tm_hour);
				number.pad = '_';
				return true;
			case 'M':
				number.value = parts.tm_min;
				return true;
			case 'S':
				number.value = parts.tm_sec;
				return true;
			default:
				return false;
		}
	}

	static bool dayNumber(char conversion, const Moment& moment, Number& number) {
		const std::tm& parts = moment.parts;
		switch (conversion) {
			case 'd':
				number.value = parts.tm_mday;
				return true;
			case 'e':
				number.value = parts.tm_mday;
				number.pad = '_';
				return true;
			case 'j':
				number.value = parts.tm_yday + 1;
				number.digits = 3;
				return true;
			case 'm':
				number.value = parts.tm_mon + 1;
				return true;
			case 'q':
				number.value = parts.tm_mon / 3 + 1;
				number.digits = 1;
				return moment.dialect == Dialect::GnuDate;
			case 'u':
				number.value = parts.tm_wday == 0 ? 7 : parts.tm_wday;
				number.digits = 1;
				return true;
			case 'w':
				number.value = parts.tm_wday;
				number.digits = 1;
				return true;
			default:
				return false;
		}
	}

	static bool weekNumber(char conversion, const Moment& moment, Number& number) {
		switch (conversion) {
			case 'U':
				number.value = weekOfYear(moment.parts, 0);
				return true;
			case 'V':
				number.value = isoWeekOf(moment).week;
				return true;
			case 'W':
				number.value = weekOfYear(moment.parts, 1);
				return true;
			default:
				return false;
		}
	}

	static bool yearNumber(char conversion, const Moment& moment, Number& number) {
		number.year_like = true;
		switch (conversion) {
			case 'C':
				number.value = fullYear(moment) / 100;
				return true;
			case 'G':
				number.value = isoWeekOf(moment).year;
				number.digits = 4;
				return true;
			case 'g':
				number.value = std::llabs(isoWeekOf(moment).year % 100);
				return true;
			case 'Y':
				number.value = fullYear(moment);
				number.digits = 4;
				return true;
			case 'y':
				number.value = std::llabs(fullYear(moment) % 100);
				return true;
			default:
				number.year_like = false;
				return false;
		}
	}

	static bool numberConversion(char conversion, const Moment& moment, Number& number) {
		if (conversion == 's') {
			number.value = moment.epoch;
			number.digits = 1;
			return true;
		}

		return clockNumber(conversion, moment.parts, number)
			|| dayNumber(conversion, moment, number)
			|| weekNumber(conversion, moment, number)
			|| yearNumber(conversion, moment, number);
	}

	static std::string padNumber(const std::string& digits, char sign, const Spec& spec,
			std::size_t width) {
		const std::size_t length = digits.size() + (sign != '\0' ? 1 : 0);
		const std::size_t missing = spec.pad == '-' || length >= width ? 0 : width - length;
		const std::string sign_text = sign == '\0' ? std::string() : std::string(1, sign);
		if (spec.pad == '_') return std::string(missing, ' ') + sign_text + digits;
		return sign_text + std::string(missing, '0') + digits;
	}

	// The `+` flag shows a sign only where a year outgrows its usual digits.
	static bool wantsPlusSign(const Number& number, const Spec& spec) {
		if (!number.year_like || spec.pad != '+') return false;
		return number.value > (number.digits == 2 ? 99 : 9999) || spec.width > number.digits;
	}

	static std::string numberText(const Number& number, Spec spec) {
		if (spec.pad == '\0') spec.pad = number.pad;
		if (spec.width == kNoWidth) spec.width = number.digits;

		const unsigned long long magnitude = number.value < 0
			? 0ULL - static_cast<unsigned long long>(number.value)
			: static_cast<unsigned long long>(number.value);
		char sign = '\0';
		if (number.value < 0) sign = '-';
		else if (wantsPlusSign(number, spec)) sign = '+';

		return padNumber(std::to_string(magnitude), sign, spec, spec.width);
	}

	static std::string upperCase(std::string text) {
		for (char& c : text) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
		return text;
	}

	static std::string lowerCase(std::string text) {
		for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		return text;
	}

	static std::string padText(const std::string& text, const Spec& spec) {
		const std::size_t width = spec.width == kNoWidth ? 0 : spec.width;
		if (spec.pad == '-' || text.size() >= width) return text;

		const char fill = spec.pad == '0' || spec.pad == '+' ? '0' : ' ';
		return std::string(width - text.size(), fill) + text;
	}

	static std::string shortName(const char* name) {
		return std::string(name, 3);
	}

	static bool nameConversion(const Moment& moment, const Spec& spec, std::string& text) {
		switch (spec.conversion) {
			case 'a':
				text = shortName(kDayNames[moment.parts.tm_wday]);
				break;
			case 'A':
				text = kDayNames[moment.parts.tm_wday];
				break;
			case 'b':
			case 'h':
				text = shortName(kMonthNames[moment.parts.tm_mon]);
				break;
			case 'B':
				text = kMonthNames[moment.parts.tm_mon];
				break;
			default:
				return false;
		}

		if (spec.upper || spec.swap_case) text = upperCase(text);
		return true;
	}

	static std::string zoneText(const Moment& moment) {
		if (moment.utc) return "UTC";
		return timeZoneAbbreviation(moment.parts.tm_isdst > 0, moment.offset_seconds);
	}

	static bool wordConversion(const Moment& moment, const Spec& spec, std::string& text) {
		switch (spec.conversion) {
			case 'p':
				text = moment.parts.tm_hour < 12 ? "AM" : "PM";
				if (spec.swap_case) text = lowerCase(text);
				return true;
			case 'P':
				text = moment.parts.tm_hour < 12 ? "am" : "pm";
				return true;
			case 'Z':
				text = zoneText(moment);
				if (spec.swap_case) text = lowerCase(text);
				return true;
			case 'n':
				text = "\n";
				return true;
			case 't':
				text = "\t";
				return true;
			default:
				return nameConversion(moment, spec, text);
		}
	}

	static const char* compositeFormat(char conversion) {
		switch (conversion) {
			case 'c':
				return "%a %b %e %H:%M:%S %Y";
			case 'D':
			case 'x':
				return "%m/%d/%y";
			case 'r':
				return "%I:%M:%S %p";
			case 'R':
				return "%H:%M";
			case 'T':
			case 'X':
				return "%H:%M:%S";
			default:
				return nullptr;
		}
	}

	// `%F` hands its padding to the year, less the six characters of `-mm-dd`.
	static std::string isoDateText(const Moment& moment, const Spec& spec) {
		static const int kMonthAndDayLength = 6;
		Spec year_spec = spec;
		year_spec.conversion = 'Y';
		if (spec.pad == '\0' && spec.width == kNoWidth) {
			year_spec.pad = '+';
			year_spec.width = 4;
		} else {
			year_spec.width = std::max(0, spec.width - kMonthAndDayLength);
		}

		Number year;
		yearNumber('Y', moment, year);
		return numberText(year, year_spec) + formatMoment("-%m-%d", moment, false);
	}

	// With a width below nine, the first digits.
	static std::string nanosText(const Moment& moment, const Spec& spec) {
		const int width = spec.width <= 0 ? kNanoDigits : spec.width;
		char digits[16];
		std::snprintf(digits, sizeof(digits), "%09ld", moment.nanos);

		std::string text(digits, std::min(width, kNanoDigits));
		if (spec.pad == '-') return text;

		const char fill = spec.pad == '_' ? ' ' : '0';
		while (text.size() > 1 && text.back() == '0') text.pop_back();
		text.append(width - text.size(), fill);
		return text;
	}

	static std::string offsetDigits(long seconds, int colons) {
		char text[32];
		const long hours = seconds / 3600;
		const long minutes = seconds / 60 % 60;
		if (colons == 0) std::snprintf(text, sizeof(text), "%ld", hours * 100 + minutes);
		else if (colons == 1) std::snprintf(text, sizeof(text), "%ld:%02ld", hours, minutes);
		else if (colons == 2) std::snprintf(text, sizeof(text), "%ld:%02ld:%02ld", hours, minutes,
			seconds % 60);
		else std::snprintf(text, sizeof(text), "%ld", hours);
		return text;
	}

	static int shortestExactColons(long seconds) {
		if (seconds % 60 != 0) return 2;
		return seconds / 60 % 60 != 0 ? 1 : 3;
	}

	static std::string offsetText(const Moment& moment, Spec spec) {
		static const int kDefaultWidths[] = { 5, 6, 9, 3 };
		const long seconds = std::labs(moment.offset_seconds);
		const int colons = spec.colons == 3 ? shortestExactColons(seconds) : spec.colons;
		if (spec.width == kNoWidth) spec.width = kDefaultWidths[colons];

		const char sign = moment.offset_seconds < 0 ? '-' : '+';
		return padNumber(offsetDigits(seconds, colons), sign, spec, spec.width);
	}

	static bool modifierFits(char modifier, char conversion) {
		if (modifier == '\0') return true;

		const char* const fitting = modifier == 'E' ? "cCnNpPrRstTxXyYzZ"
			: "CdegGHIjklmMnNpPqrRsStTuUVwWyzZ";
		return std::strchr(fitting, conversion) != nullptr;
	}

	static bool paddedTextConversion(const Moment& moment, const Spec& spec, std::string& text) {
		const char* const composite = compositeFormat(spec.conversion);
		if (composite != nullptr) text = formatMoment(composite, moment, spec.upper);
		else if (!wordConversion(moment, spec, text)) return false;

		text = padText(text, spec);
		return true;
	}

	static bool selfPaddedConversion(const Moment& moment, const Spec& spec, std::string& text) {
		switch (spec.conversion) {
			case 'F':
				text = isoDateText(moment, spec);
				return true;
			case 'N':
				text = nanosText(moment, spec);
				return moment.dialect == Dialect::GnuDate;
			case 'z':
				text = offsetText(moment, spec);
				return true;
			default:
				return false;
		}
	}

	static bool conversionText(const Moment& moment, const Spec& spec, std::string& text) {
		if (spec.conversion == '\0' || !modifierFits(spec.modifier, spec.conversion)) return false;

		Number number;
		if (numberConversion(spec.conversion, moment, number)) {
			text = numberText(number, spec);
			return true;
		}

		return paddedTextConversion(moment, spec, text)
			|| selfPaddedConversion(moment, spec, text);
	}

	static bool applyFlag(char flag, Dialect dialect, Spec& spec) {
		switch (flag) {
			case '-':
			case '_':
			case '0':
				spec.pad = flag;
				return true;
			case '+':
				if (dialect != Dialect::GnuDate) return false;
				spec.pad = flag;
				return true;
			case '^':
				spec.upper = true;
				return true;
			case '#':
				spec.swap_case = true;
				return true;
			default:
				return false;
		}
	}

	static bool isDigitAt(const std::string& text, std::size_t at) {
		return at < text.size() && std::isdigit(static_cast<unsigned char>(text[at])) != 0;
	}

	static int parseWidth(const std::string& format, std::size_t& at) {
		if (!isDigitAt(format, at)) return kNoWidth;

		const std::size_t start = at;
		while (isDigitAt(format, at)) ++at;

		int width = kMaxWidth;
		parseInt(format.substr(start, at - start), width);
		return std::min(width, kMaxWidth);
	}

	static int parseColons(const std::string& format, Dialect dialect, std::size_t& at) {
		if (dialect != Dialect::GnuDate) return 0;

		std::size_t end = at;
		while (end < format.size() && format[end] == ':') ++end;
		const std::size_t count = end - at;
		if (count > 3 || end >= format.size() || format[end] != 'z') return 0;

		at = end;
		return static_cast<int>(count);
	}

	// @p at is past the `%` and is left past the conversion character.
	static Spec parseSpec(const std::string& format, Dialect dialect, std::size_t& at) {
		Spec spec;
		while (at < format.size() && applyFlag(format[at], dialect, spec)) ++at;

		spec.width = parseWidth(format, at);
		spec.colons = parseColons(format, dialect, at);
		if (at < format.size() && (format[at] == 'E' || format[at] == 'O')) {
			spec.modifier = format[at++];
		}

		if (at < format.size()) spec.conversion = format[at++];
		return spec;
	}

	static std::string formatMoment(const std::string& format, const Moment& moment, bool upper) {
		std::string out;
		std::size_t at = 0;
		while (at < format.size()) {
			if (format[at] != '%') {
				out.push_back(format[at++]);
				continue;
			}

			const std::size_t start = at++;
			Spec spec = parseSpec(format, moment.dialect, at);
			spec.upper = spec.upper || upper;
			std::string text;
			if (at - start == 2 && spec.conversion == '%') text = "%";
			else if (!conversionText(moment, spec, text)) {
				text = padText(format.substr(start, at - start), spec);
			}

			out += text;
		}

		return out;
	}

	static bool momentAt(const DateValue& when, bool utc, Dialect dialect, Moment& moment) {
		moment.epoch = when.seconds;
		moment.nanos = when.nanos;
		moment.dialect = dialect;
		moment.utc = utc;
		if (utc) return utcTimeParts(when.seconds, moment.parts);
		if (!localTimeParts(when.seconds, moment.parts)) return false;

		std::tm as_utc = moment.parts;
		long long civil_seconds = 0;
		if (!epochOfUtcTime(as_utc, civil_seconds)) return false;

		moment.offset_seconds = static_cast<long>(civil_seconds - when.seconds);
		return true;
	}

}  // namespace wbsh::timefmt_detail

namespace wbsh {

	std::time_t currentEpochTime() {
		return std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
	}

	DateValue currentDateValue() {
		using namespace std::chrono;

		const auto since_epoch = system_clock::now().time_since_epoch();
		const long long nanos = duration_cast<nanoseconds>(since_epoch).count();
		DateValue now;
		now.seconds = nanos / timefmt_detail::kNanosPerSecond;
		now.nanos = static_cast<long>(nanos % timefmt_detail::kNanosPerSecond);
		return now;
	}

	bool formatGnuTime(const std::string& format, const DateValue& when, bool utc,
	                   std::string& out) {
		using namespace timefmt_detail;

		Moment moment;
		if (!momentAt(when, utc, Dialect::GnuDate, moment)) return false;

		out = formatMoment(format, moment, false);
		return true;
	}

	std::string formatLocalTime(const std::string& format, std::time_t epoch) {
		using namespace timefmt_detail;

		DateValue when;
		when.seconds = epoch;
		Moment moment;
		if (!momentAt(when, false, Dialect::CLibrary, moment)) return {};

		return formatMoment(format, moment, false);
	}

	std::string formatFullIsoTime(const DateValue& value) {
		std::string text;
		formatGnuTime("%Y-%m-%d %H:%M:%S.%N %z", value, false, text);
		return text;
	}

}  // namespace wbsh
