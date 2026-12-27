/**
 * @file jq_dates.cpp
 * @brief jq's date builtins. A "broken down time" is the array
 *        [year, month, day, hours, minutes, seconds, weekday, day of the year].
 */

#include "jq_natives.h"

#include <cctype>
#include <cmath>
#include <cstring>
#include <ctime>
#include <utility>

#include "civiltime.h"
#include "timefmt.h"

namespace wbsh::jq_detail {

	static const int kNoWeekday = 8;
	static const int kNoYearDay = 367;
	static const double kLatestSecond = 67767976233532799.0;

	static Value partsToArray(const std::tm& parts, double fraction) {
		return Value::array({
			Value::number(parts.tm_year + 1900.0), Value::number(parts.tm_mon),
			Value::number(parts.tm_mday), Value::number(parts.tm_hour), Value::number(parts.tm_min),
			Value::number(parts.tm_sec + fraction), Value::number(parts.tm_wday),
			Value::number(parts.tm_yday)
		});
	}

	static bool arrayToParts(const Value& value, std::tm& parts) {
		int* const fields[] = {
			&parts.tm_year, &parts.tm_mon, &parts.tm_mday, &parts.tm_hour, &parts.tm_min,
			&parts.tm_sec
		};
		const std::size_t count = std::size(fields);
		if (!value.is(Kind::Array) || value.items().size() < count) return false;

		for (std::size_t i = 0; i < count; ++i) {
			const Value& item = value.items()[i];
			const bool usable = item.is(Kind::Number) && std::fabs(item.asNumber()) < 1e9;
			if (!usable) return false;
			*fields[i] = static_cast<int>(item.asNumber());
		}

		parts.tm_year -= 1900;
		return true;
	}

	static bool splitTime(double when, bool utc, std::tm& parts) {
		if (!(std::fabs(when) <= kLatestSecond)) return false;

		const long long seconds = static_cast<long long>(std::floor(when));
		return utc ? utcTimeParts(seconds, parts) : localTimeParts(seconds, parts);
	}

	static Value breakDown(const Value& when, bool utc, const char* problem) {
		if (!when.is(Kind::Number)) return Value::error(problem);

		std::tm parts{};
		const double seconds = when.asNumber();
		if (splitTime(seconds, utc, parts)) return partsToArray(parts, seconds - std::floor(seconds));
		return Value::error("error converting number of seconds since epoch to datetime");
	}

	static Value utcParts(Host&, Value* args) {
		return breakDown(args[0], true, "gmtime() requires numeric inputs");
	}

	static Value localParts(Host&, Value* args) {
		return breakDown(args[0], false, "localtime() requires numeric inputs");
	}

	static Value epochOf(Host&, Value* args) {
		if (!args[0].is(Kind::Array)) return Value::error("mktime requires array inputs");

		std::tm parts{};
		if (!arrayToParts(args[0], parts)) return Value::error("mktime requires parsed datetime inputs");

		long long epoch = 0;
		if (!epochOfUtcTime(parts, epoch)) return Value::error("invalid gmtime representation");
		return Value::number(static_cast<double>(epoch));
	}

	static Value now(Host&, Value*) {
		const DateValue value = currentDateValue();
		return Value::number(static_cast<double>(value.seconds)
			+ static_cast<double>(value.nanos / 1000) / 1e6);
	}

	// ---- strftime ----

	static bool momentOf(const Value& value, bool utc, DateValue& moment) {
		if (value.is(Kind::Number)) {
			if (!(std::fabs(value.asNumber()) <= kLatestSecond)) return false;
			moment.seconds = static_cast<long long>(std::floor(value.asNumber()));
			return true;
		}

		std::tm parts{};
		parts.tm_isdst = -1;
		if (!arrayToParts(value, parts)) return false;
		return utc ? epochOfUtcTime(parts, moment.seconds) : epochOfLocalTime(parts, moment.seconds);
	}

	static Value formatTime(const Value* args, bool utc, const std::string& name) {
		const bool is_time = args[0].is(Kind::Number) || args[0].is(Kind::Array);
		if (!is_time) return Value::error(name + " requires parsed datetime inputs");
		if (!args[1].is(Kind::String)) return Value::error(name + " requires a string format");

		DateValue moment;
		if (!momentOf(args[0], utc, moment)) return Value::error(name + " requires parsed datetime inputs");

		std::string text;
		if (formatGnuTime(args[1].text(), moment, utc, text) && !text.empty()) {
			return Value::string(repairUtf8(std::move(text)));
		}

		return Value::error(name + ": unknown system failure");
	}

	static Value formatUtc(Host&, Value* args) {
		return formatTime(args, true, "strftime/1");
	}

	static Value formatLocal(Host&, Value* args) {
		return formatTime(args, false, "strflocaltime/1");
	}

	// ---- strptime ----

	/// Reads a time as glibc's strptime does.
	class TimeReader {
	public:
		TimeReader(const std::string& text, std::tm& parts) : text_(text), parts_(parts) {}

		bool read(const std::string& format);

		/// What the format left over.
		std::string rest() const { return text_.substr(at_); }

	private:
		bool readConversion(char letter);
		bool readDatePart(char letter);
		bool readTimePart(char letter);
		bool readComposite(char letter);
		bool readLiteral(char c);
		bool readNumber(int lowest, int highest, int digits, int& value);
		bool readName(const char* const* names, int count, int& index);
		bool readHalfDay();
		bool readOffset();
		bool readEpoch();
		void skipSpace();
		void skipWord();
		void complete();
		void findMonth(int year_day);

		const std::string& text_;
		std::tm& parts_;
		std::size_t at_ = 0;
		int century_ = -1;
		bool has_date_ = false;
		bool has_month_ = false;
		bool has_day_ = false;
		bool has_weekday_ = false;
		bool has_year_day_ = false;
		bool afternoon_ = false;
		bool twelve_hours_ = false;
	};

	static const char* const kMonths[] = {
		"January", "February", "March", "April", "May", "June", "July", "August", "September",
		"October", "November", "December"
	};

	static const char* const kWeekdays[] = {
		"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"
	};

	static bool isBlank(char c) {
		return std::isspace(static_cast<unsigned char>(c)) != 0;
	}

	static bool isDigit(char c) {
		return c >= '0' && c <= '9';
	}

	void TimeReader::skipSpace() {
		while (at_ < text_.size() && isBlank(text_[at_])) ++at_;
	}

	void TimeReader::skipWord() {
		skipSpace();
		while (at_ < text_.size() && !isBlank(text_[at_])) ++at_;
	}

	bool TimeReader::readLiteral(char c) {
		if (at_ >= text_.size() || text_[at_] != c) return false;

		++at_;
		return true;
	}

	bool TimeReader::readNumber(int lowest, int highest, int digits, int& value) {
		while (at_ < text_.size() && text_[at_] == ' ') ++at_;
		if (at_ >= text_.size() || !isDigit(text_[at_])) return false;

		int number = 0;
		for (int i = 0; i < digits && at_ < text_.size() && isDigit(text_[at_]); ++i) {
			number = number * 10 + (text_[at_++] - '0');
		}

		if (number < lowest || number > highest) return false;

		value = number;
		return true;
	}

	static bool startsWithName(const std::string& text, std::size_t at, const char* name,
	                           std::size_t length) {
		if (text.size() - at < length) return false;

		for (std::size_t i = 0; i < length; ++i) {
			const int have = std::tolower(static_cast<unsigned char>(text[at + i]));
			if (have != std::tolower(static_cast<unsigned char>(name[i]))) return false;
		}

		return true;
	}

	bool TimeReader::readName(const char* const* names, int count, int& index) {
		static const std::size_t kShortName = 3;
		for (int i = 0; i < count; ++i) {
			for (const std::size_t length : { std::strlen(names[i]), kShortName }) {
				if (!startsWithName(text_, at_, names[i], length)) continue;

				at_ += length;
				index = i;
				return true;
			}
		}

		return false;
	}

	bool TimeReader::readHalfDay() {
		if (startsWithName(text_, at_, "PM", 2)) afternoon_ = true;
		else if (!startsWithName(text_, at_, "AM", 2)) return false;

		at_ += 2;
		return true;
	}

	// The offset has to be well formed, but a broken down time has no place for it.
	bool TimeReader::readOffset() {
		skipSpace();
		if (readLiteral('Z')) return true;
		if (!readLiteral('+') && !readLiteral('-')) return false;

		int hours = 0;
		if (!readNumber(0, 24, 2, hours)) return false;

		const bool colon = readLiteral(':');
		int minutes = 0;
		if (at_ < text_.size() && isDigit(text_[at_])) return readNumber(0, 59, 2, minutes);
		return !colon;
	}

	bool TimeReader::readEpoch() {
		if (at_ >= text_.size() || !isDigit(text_[at_])) return false;

		long long seconds = 0;
		while (at_ < text_.size() && isDigit(text_[at_])) {
			seconds = seconds * 10 + (text_[at_++] - '0');
			if (static_cast<double>(seconds) > kLatestSecond) return false;
		}

		has_weekday_ = true;
		has_year_day_ = true;
		return localTimeParts(seconds, parts_);
	}

	bool TimeReader::readDatePart(char letter) {
		int value = 0;
		has_date_ = true;
		switch (letter) {
			case 'Y':
				if (!readNumber(0, 9999, 4, value)) return false;
				parts_.tm_year = value - 1900;
				return true;
			case 'y':
				if (!readNumber(0, 99, 2, value)) return false;
				parts_.tm_year = value >= 69 ? value : value + 100;
				return true;
			case 'C':
				return readNumber(0, 99, 2, century_);
			case 'm':
				if (!readNumber(1, 12, 2, value)) return false;
				parts_.tm_mon = value - 1;
				has_month_ = true;
				return true;
			case 'b':
			case 'B':
			case 'h':
				has_month_ = true;
				return readName(kMonths, 12, parts_.tm_mon);
			case 'd':
			case 'e':
				has_day_ = true;
				return readNumber(1, 31, 2, parts_.tm_mday);
			default:
				if (!readNumber(1, 366, 3, value)) return false;
				parts_.tm_yday = value - 1;
				has_year_day_ = true;
				return true;
		}
	}

	bool TimeReader::readTimePart(char letter) {
		switch (letter) {
			case 'H':
			case 'k':
				twelve_hours_ = false;
				return readNumber(0, 23, 2, parts_.tm_hour);
			case 'I':
			case 'l':
				if (!readNumber(1, 12, 2, parts_.tm_hour)) return false;
				parts_.tm_hour %= 12;
				twelve_hours_ = true;
				return true;
			case 'M':
				return readNumber(0, 59, 2, parts_.tm_min);
			case 'S':
				return readNumber(0, 61, 2, parts_.tm_sec);
			case 'p':
			case 'P':
				return readHalfDay();
			case 'Z':
				skipWord();
				return true;
			case 'z':
				return readOffset();
			default:
				return readEpoch();
		}
	}

	bool TimeReader::readComposite(char letter) {
		switch (letter) {
			case 'c':
				return read("%a %b %e %H:%M:%S %Y");
			case 'D':
			case 'x':
				return read("%m/%d/%y");
			case 'F':
				return read("%Y-%m-%d");
			case 'R':
				return read("%H:%M");
			case 'r':
				return read("%I:%M:%S %p");
			default:
				return read("%H:%M:%S");
		}
	}

	bool TimeReader::readConversion(char letter) {
		int ignored = 0;
		if (std::strchr("YyCmbBhdej", letter) != nullptr) return readDatePart(letter);
		if (std::strchr("HkIlMSpPZzs", letter) != nullptr) return readTimePart(letter);
		if (std::strchr("cDxFRrTX", letter) != nullptr) return readComposite(letter);

		switch (letter) {
			case '%':
				return readLiteral('%');
			case 'n':
			case 't':
				skipSpace();
				return true;
			case 'a':
			case 'A':
				has_weekday_ = true;
				return readName(kWeekdays, 7, parts_.tm_wday);
			case 'u':
				has_weekday_ = true;
				if (!readNumber(1, 7, 1, parts_.tm_wday)) return false;
				parts_.tm_wday %= 7;
				return true;
			case 'w':
				has_weekday_ = true;
				return readNumber(0, 6, 1, parts_.tm_wday);
			case 'U':
			case 'V':
			case 'W':
				return readNumber(0, 53, 2, ignored);
			case 'g':
				return readNumber(0, 99, 2, ignored);
			case 'G':
				return readNumber(0, 9999, 4, ignored);
			default:
				return false;
		}
	}

	bool TimeReader::read(const std::string& format) {
		static const char kFlagsAndModifiers[] = "-_0^#EO";
		for (std::size_t i = 0; i < format.size(); ++i) {
			if (isBlank(format[i])) {
				skipSpace();
				continue;
			}

			if (format[i] != '%') {
				if (!readLiteral(format[i])) return false;
				continue;
			}

			i = format.find_first_not_of(kFlagsAndModifiers, i + 1);
			if (i == std::string::npos || !readConversion(format[i])) return false;
		}

		complete();
		return true;
	}

	void TimeReader::findMonth(int year_day) {
		std::tm whole{};
		whole.tm_year = parts_.tm_year;
		whole.tm_mday = year_day + 1;
		long long epoch = 0;
		if (!epochOfUtcTime(whole, epoch)) return;

		if (!has_month_) parts_.tm_mon = whole.tm_mon;
		if (!has_day_) parts_.tm_mday = whole.tm_mday;
	}

	void TimeReader::complete() {
		static const int kDaysBefore[] = { 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334 };
		if (twelve_hours_ && afternoon_) parts_.tm_hour += 12;
		twelve_hours_ = false;

		if (century_ >= 0) parts_.tm_year = (century_ - 19) * 100 + parts_.tm_year % 100;
		century_ = -1;
		if (!has_date_) return;

		if (has_year_day_ && !(has_month_ && has_day_)) findMonth(parts_.tm_yday);

		std::tm day{};
		day.tm_year = parts_.tm_year;
		day.tm_mon = parts_.tm_mon;
		day.tm_mday = parts_.tm_mday;
		long long epoch = 0;
		if (!epochOfUtcTime(day, epoch)) return;

		if (!has_weekday_) parts_.tm_wday = day.tm_wday;
		if (has_year_day_) return;

		const int year = parts_.tm_year + 1900;
		const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
		const int leap_day = leap && parts_.tm_mon > 1 ? 1 : 0;
		parts_.tm_yday = kDaysBefore[parts_.tm_mon] + leap_day + parts_.tm_mday - 1;
	}

	static Value parseTime(Host&, Value* args) {
		if (!args[0].is(Kind::String) || !args[1].is(Kind::String)) {
			return Value::error("strptime/1 requires string inputs and arguments");
		}

		std::tm parts{};
		parts.tm_wday = kNoWeekday;
		parts.tm_yday = kNoYearDay;
		TimeReader reader(args[0].text(), parts);
		const bool matches = reader.read(args[1].text());
		const std::string rest = matches ? reader.rest() : "";
		if (!matches || (!rest.empty() && !isBlank(rest[0]))) {
			return Value::error("date \"" + args[0].text() + "\" does not match format \""
				+ args[1].text() + "\"");
		}

		Value result = partsToArray(parts, 0);
		if (!rest.empty()) result.mutableItems().push_back(Value::string(rest));
		return result;
	}

	const NativeTable& dateNatives() {
		static const NativeTable table = {
			{ "gmtime", 0, utcParts },
			{ "localtime", 0, localParts },
			{ "mktime", 0, epochOf },
			{ "now", 0, now },
			{ "strftime", 1, formatUtc },
			{ "strflocaltime", 1, formatLocal },
			{ "strptime", 1, parseTime },
		};
		return table;
	}

}  // namespace wbsh::jq_detail
