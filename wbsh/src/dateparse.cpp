/**
 * @file dateparse.cpp
 * @brief The date strings `date -d`, `touch -d` and `touch -t` take.
 */

#include "dateparse.h"

#include <cctype>
#include <climits>
#include <cstdlib>
#include <ctime>
#include <string>
#include <vector>

#include "civiltime.h"
#include "dateparse_lexer.h"
#include "numparse.h"

namespace wbsh::dateparse_detail {

	static const long kNanosPerSecond = 1000000000L;
	static const int kMeridianNone = -1;
	static const long long kMaxZoneMinutes = 24 * 60;
	static const long long kMaxShift = LLONG_MAX / 1000000;

	struct Items {
		int dates = 0;
		int times = 0;
		int weekdays = 0;
		int zones = 0;
		int local_zones = 0;
		int relatives = 0;

		long long year = 0;
		int year_digits = 0;
		long long month = 0;
		long long day = 0;

		long long hour = 0;
		long long minute = 0;
		long long second = 0;
		long nanos = 0;
		long long meridian = kMeridianNone;

		long long weekday = 0;
		long long weekday_ordinal = 0;

		long long zone_minutes = 0;
		int local_daylight = -1;

		Shift shift;
	};

	struct Reader {
		std::vector<Token> tokens;
		std::size_t at = 0;
		Items items;

		const Token& peek(std::size_t ahead = 0) const {
			return tokens[at + ahead < tokens.size() ? at + ahead : tokens.size() - 1];
		}

		const Token& take() {
			const Token& token = peek();
			if (at + 1 < tokens.size()) ++at;
			return token;
		}

		bool nextIs(TokenKind kind, std::size_t ahead = 0) const {
			return peek(ahead).kind == kind;
		}

		bool nextIsSymbol(char symbol, std::size_t ahead = 0) const {
			return nextIs(TokenKind::Symbol, ahead) && peek(ahead).value == symbol;
		}
	};

	static bool scaled(long long unit, long long count, long long& total) {
		if (unit == 0) return true;
		if (std::llabs(count) > kMaxShift / unit) return false;

		total += unit * count;
		return std::llabs(total) <= kMaxShift;
	}

	static bool addShift(Items& items, const Shift& unit, long long count) {
		return scaled(unit.seconds, count, items.shift.seconds)
			&& scaled(unit.days, count, items.shift.days)
			&& scaled(unit.months, count, items.shift.months);
	}

	static bool takeRelative(Reader& reader, long long count) {
		const Shift unit = reader.take().unit;
		if (reader.nextIs(TokenKind::Ago)) count *= reader.take().value;

		++reader.items.relatives;
		return addShift(reader.items, unit, count);
	}

	// `1.5 seconds`: only seconds take a fraction.
	static bool takeDecimalSeconds(Reader& reader) {
		const Token amount = reader.take();
		if (!reader.nextIs(TokenKind::Unit) || reader.take().unit.seconds != 1) return false;

		const bool negate = reader.nextIs(TokenKind::Ago) && reader.take().value < 0;
		Shift& shift = reader.items.shift;
		shift.seconds += negate ? -amount.value : amount.value;
		shift.nanos += negate ? -amount.nanos : amount.nanos;
		++reader.items.relatives;
		return std::llabs(shift.seconds) <= kMaxShift;
	}

	static bool takeSignedRelative(Reader& reader) {
		const long long count = reader.take().value;
		return reader.nextIs(TokenKind::Unit) && takeRelative(reader, count);
	}

	// `+1`, `+0100` or `+01:00`.
	static bool takeZoneOffset(Reader& reader, long long& minutes) {
		const Token hours = reader.take();
		if (reader.nextIsSymbol(':') && reader.nextIs(TokenKind::Unsigned, 1)) {
			reader.take();
			const long long past_hour = reader.take().value;
			minutes = hours.value * 60 + (hours.value < 0 ? -past_hour : past_hour);
		} else if (hours.digits <= 2) {
			minutes = hours.value * 60;
		} else {
			minutes = hours.value / 100 * 60 + hours.value % 100;
		}

		return std::llabs(hours.value) <= 9999 && std::llabs(minutes) <= kMaxZoneMinutes;
	}

	static bool takeOptionalZoneOffset(Reader& reader) {
		if (!reader.nextIs(TokenKind::Signed)) return true;

		++reader.items.zones;
		return takeZoneOffset(reader, reader.items.zone_minutes);
	}

	static void setClock(Items& items, long long hour, long long minute) {
		++items.times;
		items.hour = hour;
		items.minute = minute;
		items.second = 0;
		items.nanos = 0;
		items.meridian = kMeridianNone;
	}

	static bool takeSeconds(Reader& reader) {
		if (!reader.nextIs(TokenKind::Unsigned) && !reader.nextIs(TokenKind::Decimal)) return false;

		const Token& seconds = reader.take();
		reader.items.second = seconds.value;
		reader.items.nanos = seconds.nanos;
		return true;
	}

	// `10:00`, `10:00:00.5`, each with `pm` or a zone offset after it.
	static bool takeClock(Reader& reader) {
		const long long hour = reader.take().value;
		reader.take();
		if (!reader.nextIs(TokenKind::Unsigned)) return false;

		setClock(reader.items, hour, reader.take().value);
		if (reader.nextIsSymbol(':')) {
			reader.take();
			if (!takeSeconds(reader)) return false;
		}

		if (!reader.nextIs(TokenKind::Meridian)) return takeOptionalZoneOffset(reader);

		reader.items.meridian = reader.take().value;
		return true;
	}

	static bool takeHourWithOffset(Reader& reader) {
		setClock(reader.items, reader.take().value, 0);
		return takeOptionalZoneOffset(reader);
	}

	static bool takeIsoTime(Reader& reader) {
		if (!reader.nextIs(TokenKind::Unsigned)) return false;
		if (reader.nextIsSymbol(':', 1)) return takeClock(reader);
		return reader.nextIs(TokenKind::Signed, 1) && takeHourWithOffset(reader);
	}

	static void setDate(Items& items, const Token& year, long long month, long long day) {
		++items.dates;
		items.year = year.value;
		items.year_digits = year.digits;
		items.month = month;
		items.day = day;
	}

	static void setMonthDay(Items& items, long long month, long long day) {
		++items.dates;
		items.month = month;
		items.day = day;
	}

	static Token withoutSign(Token token) {
		token.value = -token.value;
		return token;
	}

	// 2026-12-26 reads as 2026, -12 and -26.
	static bool takeIsoDate(Reader& reader) {
		const Token year = reader.take();
		const long long month = -reader.take().value;
		const long long day = -reader.take().value;
		setDate(reader.items, year, month, day);
		if (!reader.nextIsSymbol('t')) return true;

		reader.take();
		return takeIsoTime(reader);
	}

	// 12/26, 12/26/2026 or, with a first number of four digits, 2026/12/26.
	static bool takeSlashDate(Reader& reader) {
		const Token first = reader.take();
		reader.take();
		if (!reader.nextIs(TokenKind::Unsigned)) return false;

		const Token second = reader.take();
		if (!reader.nextIsSymbol('/')) {
			setMonthDay(reader.items, first.value, second.value);
			return true;
		}

		reader.take();
		if (!reader.nextIs(TokenKind::Unsigned)) return false;

		const Token third = reader.take();
		if (first.digits >= 4) setDate(reader.items, first, second.value, third.value);
		else setDate(reader.items, third, first.value, second.value);
		return true;
	}

	// 26 Dec, 26 Dec 2026 or 26-Dec-2026.
	static bool takeDayMonth(Reader& reader) {
		const long long day = reader.take().value;
		const long long month = reader.take().value;
		if (reader.nextIs(TokenKind::Unsigned)) {
			setDate(reader.items, reader.take(), month, day);
		} else if (reader.nextIs(TokenKind::Signed)) {
			setDate(reader.items, withoutSign(reader.take()), month, day);
		} else {
			setMonthDay(reader.items, month, day);
		}

		return true;
	}

	// Dec 26, Dec 26, 2026 or Dec-26-2026; a year after a space alone is
	// left to takeLoneNumber, since a time may stand before it.
	static bool takeMonthDay(Reader& reader) {
		const long long month = reader.take().value;
		if (reader.nextIs(TokenKind::Signed) && reader.nextIs(TokenKind::Signed, 1)) {
			const long long day = -reader.take().value;
			setDate(reader.items, withoutSign(reader.take()), month, day);
			return true;
		}

		if (!reader.nextIs(TokenKind::Unsigned)) return false;

		const long long day = reader.take().value;
		if (!reader.nextIsSymbol(',')) {
			setMonthDay(reader.items, month, day);
			return true;
		}

		reader.take();
		if (!reader.nextIs(TokenKind::Unsigned)) return false;

		setDate(reader.items, reader.take(), month, day);
		return true;
	}

	static bool takeWeekday(Reader& reader, long long ordinal) {
		++reader.items.weekdays;
		reader.items.weekday_ordinal = ordinal;
		reader.items.weekday = reader.take().value;
		return true;
	}

	static bool takeBareWeekday(Reader& reader) {
		takeWeekday(reader, 0);
		if (reader.nextIsSymbol(',')) reader.take();
		return true;
	}

	// A year after a date without one, else YYYYMMDD, else HH or HHMM.
	static void takeLoneNumber(Reader& reader) {
		Items& items = reader.items;
		const Token number = reader.take();
		const bool year_missing = items.dates > 0 && items.year_digits == 0;
		if (year_missing && items.relatives == 0 && (items.times > 0 || number.digits > 2)) {
			items.year = number.value;
			items.year_digits = number.digits;
			return;
		}

		if (number.digits > 4) {
			Token year;
			year.value = number.value / 10000;
			year.digits = number.digits - 4;
			setDate(items, year, number.value / 100 % 100, number.value % 100);
			return;
		}

		if (number.digits <= 2) setClock(items, number.value, 0);
		else setClock(items, number.value / 100, number.value % 100);
	}

	static bool takeNumber(Reader& reader) {
		const Token& next = reader.peek(1);
		switch (next.kind) {
			case TokenKind::Meridian:
				setClock(reader.items, reader.take().value, 0);
				reader.items.meridian = reader.take().value;
				return true;
			case TokenKind::Month:
				return takeDayMonth(reader);
			case TokenKind::Weekday:
				return takeWeekday(reader, reader.take().value);
			case TokenKind::Unit:
				return takeRelative(reader, reader.take().value);
			case TokenKind::Signed:
				if (reader.nextIs(TokenKind::Signed, 2)) return takeIsoDate(reader);
				if (!reader.nextIs(TokenKind::Unit, 2)) return takeHourWithOffset(reader);
				break;
			default:
				if (reader.nextIsSymbol(':', 1)) return takeClock(reader);
				if (reader.nextIsSymbol('/', 1)) return takeSlashDate(reader);
				break;
		}

		takeLoneNumber(reader);
		return true;
	}

	// `UTC`, `EST DST`, `UTC+2`; `UTC +2 days` is the zone and two days.
	static bool takeZone(Reader& reader, long long minutes) {
		static const long long kDaylightMinutes = 60;
		Items& items = reader.items;
		++items.zones;
		const TokenKind kind = reader.take().kind;
		if (kind != TokenKind::Zone) {
			items.zone_minutes = minutes + (kind == TokenKind::DaylightZone ? kDaylightMinutes : 0);
			return true;
		}

		if (reader.nextIs(TokenKind::Dst)) {
			reader.take();
			minutes += kDaylightMinutes;
		} else if (reader.nextIs(TokenKind::Signed) && !reader.nextIs(TokenKind::Unit, 1)) {
			long long offset = 0;
			if (!takeZoneOffset(reader, offset)) return false;
			minutes += offset;
		}

		items.zone_minutes = minutes;
		return true;
	}

	static bool takeLocalZone(Reader& reader) {
		++reader.items.local_zones;
		reader.items.local_daylight = static_cast<int>(reader.take().value);
		if (!reader.nextIs(TokenKind::Dst)) return true;

		reader.take();
		reader.items.local_daylight = 1;
		return true;
	}

	static bool takeOrdinal(Reader& reader) {
		const long long ordinal = reader.take().value;
		if (reader.nextIs(TokenKind::Weekday)) return takeWeekday(reader, ordinal);
		return reader.nextIs(TokenKind::Unit) && takeRelative(reader, ordinal);
	}

	static bool takeDayShift(Reader& reader) {
		++reader.items.relatives;
		reader.items.shift.days += reader.take().value;
		return true;
	}

	static bool takeItem(Reader& reader) {
		static const long long kMilitaryT = -7 * 60;
		switch (reader.peek().kind) {
			case TokenKind::Unsigned:
				return takeNumber(reader);
			case TokenKind::Signed:
				return takeSignedRelative(reader);
			case TokenKind::Decimal:
			case TokenKind::SignedDecimal:
				return takeDecimalSeconds(reader);
			case TokenKind::Month:
				return takeMonthDay(reader);
			case TokenKind::Weekday:
				return takeBareWeekday(reader);
			case TokenKind::Zone:
			case TokenKind::DaylightZone:
				return takeZone(reader, reader.peek().value);
			case TokenKind::LocalZone:
				return takeLocalZone(reader);
			case TokenKind::Unit:
				return takeRelative(reader, 1);
			case TokenKind::Ordinal:
				return takeOrdinal(reader);
			case TokenKind::DayShift:
				return takeDayShift(reader);
			case TokenKind::Symbol:
				return reader.nextIsSymbol('t') && takeZone(reader, kMilitaryT);
			default:
				return false;
		}
	}

	static bool eachItemOnce(const Items& items) {
		return items.dates <= 1 && items.times <= 1 && items.weekdays <= 1
			&& items.zones + items.local_zones <= 1;
	}

	static bool readItems(Reader& reader) {
		while (!reader.nextIs(TokenKind::End)) {
			if (!takeItem(reader)) return false;
		}

		return eachItemOnce(reader.items);
	}

	static bool hourOf(const Items& items, int& hour) {
		if (items.meridian == kMeridianNone) {
			hour = static_cast<int>(items.hour);
			return items.hour >= 0 && items.hour < 24;
		}

		hour = static_cast<int>(items.hour % 12 + items.meridian);
		return items.hour > 0 && items.hour <= 12;
	}

	static long long fullYear(const Items& items) {
		if (items.year_digits != 2) return items.year;
		return items.year + (items.year < 69 ? 2000 : 1900);
	}

	static bool applyDate(const Items& items, std::tm& tm) {
		if (items.dates == 0) return true;

		const long long year = items.year_digits == 0 ? tm.tm_year : fullYear(items) - 1900;
		const bool possible = std::llabs(year) <= INT_MAX && items.month >= 1 && items.month <= 12
			&& items.day >= 1 && items.day <= 31;
		if (!possible) return false;

		tm.tm_year = static_cast<int>(year);
		tm.tm_mon = static_cast<int>(items.month) - 1;
		tm.tm_mday = static_cast<int>(items.day);
		return true;
	}

	// Relative items alone keep the time of day; a date or weekday without a
	// time means midnight.
	static bool applyTime(const Items& items, std::tm& tm, long& nanos) {
		if (items.times > 0) {
			nanos = items.nanos;
			tm.tm_min = static_cast<int>(items.minute);
			tm.tm_sec = static_cast<int>(items.second);
			return hourOf(items, tm.tm_hour) && items.minute < 60 && items.second < 60;
		}

		if (items.relatives > 0 && items.dates == 0 && items.weekdays == 0) return true;

		nanos = 0;
		tm.tm_hour = 0;
		tm.tm_min = 0;
		tm.tm_sec = 0;
		return true;
	}

	struct Clock {
		bool utc = false;

		bool partsOf(long long epoch, std::tm& tm) const {
			return utc ? utcTimeParts(epoch, tm) : localTimeParts(epoch, tm);
		}

		bool epochOf(std::tm& tm, long long& epoch) const {
			return utc ? epochOfUtcTime(tm, epoch) : epochOfLocalTime(tm, epoch);
		}
	};

	// False for a day or time the calendar does not have: February 30, or
	// the hour a change to daylight-saving time skips.
	static bool existsUnchanged(const Clock& clock, std::tm& tm, long long& epoch) {
		const std::tm wanted = tm;
		return clock.epochOf(tm, epoch) && tm.tm_year == wanted.tm_year
			&& tm.tm_mon == wanted.tm_mon && tm.tm_mday == wanted.tm_mday
			&& tm.tm_hour == wanted.tm_hour && tm.tm_min == wanted.tm_min;
	}

	static bool moveToWeekday(const Items& items, const Clock& clock, std::tm& tm,
			long long& epoch) {
		if (items.weekdays == 0 || items.dates > 0) return true;

		const long long ahead = (items.weekday - tm.tm_wday + 7) % 7;
		const bool skips_this_week = items.weekday_ordinal > 0 && ahead != 0;
		const long long weeks = items.weekday_ordinal - (skips_this_week ? 1 : 0);
		if (std::llabs(weeks) > INT_MAX / 14) return false;

		tm.tm_mday += static_cast<int>(ahead + 7 * weeks);
		tm.tm_isdst = -1;
		return clock.epochOf(tm, epoch);
	}

	static bool moveByCalendar(const Shift& shift, const Clock& clock, std::tm& tm,
			long long& epoch) {
		static const long long kMaxCalendarShift = INT_MAX / 2;
		if (shift.days == 0 && shift.months == 0) return true;
		if (std::llabs(shift.days) > kMaxCalendarShift) return false;

		const long long years = shift.months / 12;
		if (std::llabs(tm.tm_year + years) > INT_MAX) return false;

		tm.tm_year += static_cast<int>(years);
		tm.tm_mon += static_cast<int>(shift.months % 12);
		tm.tm_mday += static_cast<int>(shift.days);
		tm.tm_isdst = -1;
		return clock.epochOf(tm, epoch);
	}

	static DateValue normalized(long long seconds, long long nanos) {
		long long carry = nanos / kNanosPerSecond;
		long long rest = nanos % kNanosPerSecond;
		if (rest < 0) {
			rest += kNanosPerSecond;
			--carry;
		}

		DateValue value;
		value.seconds = seconds + carry;
		value.nanos = static_cast<long>(rest);
		return value;
	}

	static bool resolve(const Items& items, const DateValue& now, bool utc, DateValue& out) {
		const Clock now_clock{ utc };
		const Clock clock{ utc || items.zones > 0 };
		std::tm tm{};
		long nanos = now.nanos;
		if (!now_clock.partsOf(now.seconds, tm)) return false;
		if (!applyDate(items, tm) || !applyTime(items, tm, nanos)) return false;

		const bool absolute = items.dates + items.times + items.weekdays > 0;
		if (absolute) tm.tm_isdst = -1;
		if (items.local_zones > 0) tm.tm_isdst = items.local_daylight;

		long long epoch = 0;
		if (!existsUnchanged(clock, tm, epoch)) return false;
		if (!moveToWeekday(items, clock, tm, epoch)) return false;
		if (!moveByCalendar(items.shift, clock, tm, epoch)) return false;

		out = normalized(epoch - items.zone_minutes * 60 + items.shift.seconds,
			static_cast<long long>(nanos) + items.shift.nanos);
		return true;
	}

	static bool parseEpoch(const std::vector<Token>& tokens, DateValue& out) {
		const Token& number = tokens[1];
		const bool numeric = number.kind == TokenKind::Unsigned || number.kind == TokenKind::Signed
			|| number.kind == TokenKind::Decimal || number.kind == TokenKind::SignedDecimal;
		if (!numeric || tokens[2].kind != TokenKind::End) return false;

		out.seconds = number.value;
		out.nanos = number.nanos;
		return true;
	}

	static bool isDigits(const std::string& text) {
		if (text.empty()) return false;

		for (const char c : text) {
			if (std::isdigit(static_cast<unsigned char>(c)) == 0) return false;
		}

		return true;
	}

	static long long twoDigits(const std::string& digits, std::size_t at) {
		return (digits[at] - '0') * 10LL + (digits[at + 1] - '0');
	}

	// A stamp may name a leap second, 60, which is the next minute.
	static bool readStampSeconds(const std::string& text, Items& items) {
		if (text.size() != 2 || !isDigits(text)) return false;

		items.second = twoDigits(text, 0);
		if (items.second == 60) {
			items.second = 59;
			items.shift.seconds = 1;
		}

		return true;
	}

}  // namespace wbsh::dateparse_detail

namespace wbsh {

	bool parseDateString(const std::string& text, const DateValue& now, bool utc,
	                     DateValue& out) {
		using namespace dateparse_detail;

		Reader reader;
		reader.tokens = tokenizeDate(text, utc);
		if (reader.nextIsSymbol('@')) return parseEpoch(reader.tokens, out);
		return readItems(reader) && resolve(reader.items, now, utc, out);
	}

	bool parseTouchStamp(const std::string& text, const DateValue& now, DateValue& out) {
		using namespace dateparse_detail;

		const std::size_t dot = text.find('.');
		const std::string digits = text.substr(0, dot);
		const bool known_length = digits.size() == 8 || digits.size() == 10 || digits.size() == 12;
		if (!isDigits(digits) || !known_length) return false;

		Items items;
		items.dates = 1;
		items.times = 1;
		items.year_digits = static_cast<int>(digits.size()) - 8;
		if (items.year_digits > 0) parseLL(digits.substr(0, items.year_digits), items.year);

		const std::string rest = digits.substr(items.year_digits);
		items.month = twoDigits(rest, 0);
		items.day = twoDigits(rest, 2);
		items.hour = twoDigits(rest, 4);
		items.minute = twoDigits(rest, 6);
		const bool has_seconds = dot != std::string::npos;
		if (has_seconds && !readStampSeconds(text.substr(dot + 1), items)) return false;

		return resolve(items, now, false, out);
	}

}  // namespace wbsh
