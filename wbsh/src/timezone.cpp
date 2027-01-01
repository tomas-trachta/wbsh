/**
 * @file timezone.cpp
 * @brief The time zones a TZ value can name.
 */

#include "timezone.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <cstddef>
#include <memory>
#include <string>
#include <utility>

#include "asciitext.h"
#include "civiltime.h"
#include "cron_internal.h"
#include "pathconv.h"

namespace wbsh::timezone_detail {

	static const long kSecondsPerHour = 3600;
	static const long kSecondsPerDay = 86400;
	static const long kDefaultChangeTime = 2 * kSecondsPerHour;
	static const std::size_t kShortestName = 3;

	enum class DayKind { JulianWithoutLeapDay, DayOfYear, WeekdayOfMonth };

	struct RuleDay {
		DayKind kind = DayKind::WeekdayOfMonth;
		int month = 0;
		int week = 0;
		int day = 0;
		long seconds = kDefaultChangeTime;
	};

	struct PosixRules {
		ZoneOffset standard;
		ZoneOffset daylight;
		bool has_daylight = false;
		RuleDay start{ DayKind::WeekdayOfMonth, 3, 2, 0, kDefaultChangeTime };
		RuleDay end{ DayKind::WeekdayOfMonth, 11, 1, 0, kDefaultChangeTime };
	};

	class FixedZone : public TimeZone {
	public:
		explicit FixedZone(ZoneOffset offset) : offset_(std::move(offset)) {}
		ZoneOffset at(long long) const override { return offset_; }

	private:
		ZoneOffset offset_;
	};

	class PosixZone : public TimeZone {
	public:
		explicit PosixZone(PosixRules rules) : rules_(std::move(rules)) {}
		ZoneOffset at(long long epoch) const override;

	private:
		PosixRules rules_;
	};

	static std::string leadingLetters(const std::string& tz) {
		std::size_t length = 0;
		while (length < tz.size() && isLetterChar(tz[length])) ++length;
		return length < kShortestName ? "UTC" : tz.substr(0, length);
	}

	class RuleParser {
	public:
		explicit RuleParser(const std::string& text) : text_(text) {}

		bool parse(PosixRules& rules);

	private:
		bool take(char wanted);
		bool number(int limit, int& value);
		bool name(std::string& out);
		bool quotedName(std::string& out);
		bool clock(int hour_limit, long& seconds);
		bool signedClock(int hour_limit, long& seconds);
		bool day(RuleDay& out);
		bool weekdayOfMonth(RuleDay& out);
		bool changes(PosixRules& rules);
		bool atEnd() const { return at_ == text_.size(); }
		char peek() const { return atEnd() ? '\0' : text_[at_]; }

		const std::string& text_;
		std::size_t at_ = 0;
	};

	bool RuleParser::take(char wanted) {
		if (peek() != wanted) return false;

		++at_;
		return true;
	}

	bool RuleParser::number(int limit, int& value) {
		if (!isDigitChar(peek())) return false;

		value = 0;
		while (isDigitChar(peek())) {
			value = value * 10 + (text_[at_++] - '0');
			if (value > limit) return false;
		}

		return true;
	}

	bool RuleParser::quotedName(std::string& out) {
		const std::size_t close = text_.find('>', at_);
		if (close == std::string::npos) return false;

		out = text_.substr(at_ + 1, close - at_ - 1);
		at_ = close + 1;
		return out.size() >= kShortestName;
	}

	bool RuleParser::name(std::string& out) {
		if (peek() == '<') return quotedName(out);

		const std::size_t start = at_;
		while (isLetterChar(peek())) ++at_;
		out = text_.substr(start, at_ - start);
		return out.size() >= kShortestName;
	}

	bool RuleParser::clock(int hour_limit, long& seconds) {
		int hours = 0;
		int minutes = 0;
		int rest = 0;
		if (!number(hour_limit, hours)) return false;
		if (take(':') && !number(59, minutes)) return false;
		if (take(':') && !number(59, rest)) return false;

		seconds = hours * kSecondsPerHour + minutes * 60L + rest;
		return true;
	}

	bool RuleParser::signedClock(int hour_limit, long& seconds) {
		const bool negative = take('-');
		if (!negative) take('+');
		if (!clock(hour_limit, seconds)) return false;

		if (negative) seconds = -seconds;
		return true;
	}

	bool RuleParser::weekdayOfMonth(RuleDay& out) {
		out.kind = DayKind::WeekdayOfMonth;
		return number(12, out.month) && out.month > 0 && take('.')
			&& number(5, out.week) && out.week > 0 && take('.') && number(6, out.day);
	}

	bool RuleParser::day(RuleDay& out) {
		bool valid = false;
		if (take('M')) {
			valid = weekdayOfMonth(out);
		} else if (take('J')) {
			out.kind = DayKind::JulianWithoutLeapDay;
			valid = number(365, out.day) && out.day > 0;
		} else {
			out.kind = DayKind::DayOfYear;
			valid = number(365, out.day);
		}

		if (!valid) return false;

		out.seconds = kDefaultChangeTime;
		return !take('/') || signedClock(167, out.seconds);
	}

	bool RuleParser::changes(PosixRules& rules) {
		return take(',') && day(rules.start) && take(',') && day(rules.end) && atEnd();
	}

	// POSIX counts offsets west of UTC as positive.
	bool RuleParser::parse(PosixRules& rules) {
		long west = 0;
		if (!name(rules.standard.name) || !signedClock(24, west)) return false;

		rules.standard.seconds = -west;
		if (atEnd()) return true;
		if (!name(rules.daylight.name)) return false;

		rules.has_daylight = true;
		rules.daylight.daylight = true;
		rules.daylight.seconds = rules.standard.seconds + kSecondsPerHour;
		if (atEnd()) return true;
		if (peek() == ',') return changes(rules);
		if (!signedClock(24, west)) return false;

		rules.daylight.seconds = -west;
		return atEnd() || changes(rules);
	}

	static std::tm dayInYear(int year, int month, int day) {
		std::tm parts{};
		parts.tm_year = year;
		parts.tm_mon = month;
		parts.tm_mday = day;
		return parts;
	}

	static long long epochOfDay(int year, int month, int day) {
		std::tm parts = dayInYear(year, month, day);
		long long epoch = 0;
		epochOfUtcTime(parts, epoch);
		return epoch;
	}

	static bool isLeapYear(int year) {
		return epochOfDay(year + 1, 0, 1) - epochOfDay(year, 0, 1) == 366LL * kSecondsPerDay;
	}

	static long long weekdayInMonth(int year, const RuleDay& rule) {
		std::tm first = dayInYear(year, rule.month - 1, 1);
		long long epoch = 0;
		epochOfUtcTime(first, epoch);

		epoch += ((rule.day - first.tm_wday + 7) % 7 + (rule.week - 1) * 7LL) * kSecondsPerDay;
		const long long next_month = epochOfDay(year, rule.month, 1);
		return epoch >= next_month ? epoch - 7LL * kSecondsPerDay : epoch;
	}

	// The change as the wall clock before it shows it, counted as if in UTC.
	static long long changeInYear(int year, const RuleDay& rule) {
		if (rule.kind == DayKind::WeekdayOfMonth) return weekdayInMonth(year, rule) + rule.seconds;

		int day = rule.day;
		if (rule.kind == DayKind::JulianWithoutLeapDay && (day < 60 || !isLeapYear(year))) --day;
		return epochOfDay(year, 0, 1) + static_cast<long long>(day) * kSecondsPerDay + rule.seconds;
	}

	ZoneOffset PosixZone::at(long long epoch) const {
		std::tm local{};
		if (!rules_.has_daylight || !utcTimeParts(epoch + rules_.standard.seconds, local)) {
			return rules_.standard;
		}

		const long long start = changeInYear(local.tm_year, rules_.start) - rules_.standard.seconds;
		const long long end = changeInYear(local.tm_year, rules_.end) - rules_.daylight.seconds;
		const bool daylight = start < end ? epoch >= start && epoch < end
			: epoch >= start || epoch < end;
		return daylight ? rules_.daylight : rules_.standard;
	}

	// The part of ICU's C interface that Windows 10 1903 and later carry in
	// icu.dll. It is loaded only when a TZ names a zone of the tz database.
	struct IcuCalendar;
	using IcuStatus = int;

	static const int kIcuGregorian = 1;
	static const int kIcuZoneOffset = 15;
	static const int kIcuDaylightOffset = 16;
	static const int kIcuNameLimit = 128;

	struct IcuFunctions {
		IcuCalendar* (*open)(const char16_t*, int, const char*, int, IcuStatus*) = nullptr;
		void (*close)(IcuCalendar*) = nullptr;
		void (*set_millis)(IcuCalendar*, double, IcuStatus*) = nullptr;
		int (*get)(const IcuCalendar*, int, IcuStatus*) = nullptr;
		int (*canonical_id)(const char16_t*, int, char16_t*, int, signed char*,
			IcuStatus*) = nullptr;
		int (*windows_id)(const char16_t*, int, char16_t*, int, IcuStatus*) = nullptr;
	};

	template <typename Function>
	static bool bindIcu(HMODULE library, const char* name, Function& out) {
		out = reinterpret_cast<Function>(reinterpret_cast<void*>(::GetProcAddress(library, name)));
		return out != nullptr;
	}

	static const IcuFunctions* loadIcu() {
		static IcuFunctions functions;
		const HMODULE library = ::LoadLibraryExW(L"icu.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
		if (library == nullptr) return nullptr;

		const bool bound = bindIcu(library, "ucal_open", functions.open)
			&& bindIcu(library, "ucal_close", functions.close)
			&& bindIcu(library, "ucal_setMillis", functions.set_millis)
			&& bindIcu(library, "ucal_get", functions.get)
			&& bindIcu(library, "ucal_getCanonicalTimeZoneID", functions.canonical_id)
			&& bindIcu(library, "ucal_getWindowsTimeZoneID", functions.windows_id);
		return bound ? &functions : nullptr;
	}

	static const IcuFunctions* icu() {
		static const IcuFunctions* const functions = loadIcu();
		return functions;
	}

	// Windows keeps its own rules up to date, but they reach back only a few
	// years; the copy of the tz database in ICU has the history and may miss
	// what has changed since the system was released.
	static const long long kWindowsRulesSince = 1420070400;   // 2015-01-01
	static const long long kEndOfWindowsTime = 253402300800;  // year 10000

	class DatabaseZone : public TimeZone {
	public:
		DatabaseZone(const IcuFunctions& icu, IcuCalendar* calendar, std::string name,
				std::wstring windows_key)
			: icu_(icu), calendar_(calendar), name_(std::move(name)),
			  windows_key_(std::move(windows_key)),
			  windows_rules_(namedCronZone(wideToUtf8(windows_key_))) {}
		~DatabaseZone() override { icu_.close(calendar_); }
		DatabaseZone(const DatabaseZone&) = delete;
		DatabaseZone& operator=(const DatabaseZone&) = delete;

		ZoneOffset at(long long epoch) const override;

	private:
		ZoneOffset historicOffset(long long epoch) const;
		ZoneOffset windowsOffset(long long epoch) const;
		long windowsSeconds(long long epoch) const;
		std::string abbreviation(const ZoneOffset& offset) const;

		const IcuFunctions& icu_;
		IcuCalendar* calendar_;
		std::string name_;
		std::wstring windows_key_;
		std::unique_ptr<CronZone> windows_rules_;
	};

	ZoneOffset DatabaseZone::historicOffset(long long epoch) const {
		IcuStatus status = 0;
		icu_.set_millis(calendar_, static_cast<double>(epoch) * 1000.0, &status);
		const int daylight = icu_.get(calendar_, kIcuDaylightOffset, &status);
		const int standard = icu_.get(calendar_, kIcuZoneOffset, &status);
		if (status > 0) return {};

		ZoneOffset offset;
		offset.seconds = (standard + daylight) / 1000;
		offset.daylight = daylight != 0;
		return offset;
	}

	long DatabaseZone::windowsSeconds(long long epoch) const {
		return static_cast<long>(secondsFromCivil(windows_rules_->civilAt(epoch)) - epoch);
	}

	// Standard time is the smallest offset of the seasons around the moment.
	ZoneOffset DatabaseZone::windowsOffset(long long epoch) const {
		const long long season = 91LL * kSecondsPerDay;
		ZoneOffset offset;
		offset.seconds = windowsSeconds(epoch);
		for (int step = -2; step <= 2 && !offset.daylight; ++step) {
			offset.daylight = offset.seconds > windowsSeconds(epoch + step * season);
		}

		return offset;
	}

	// `CET`, `EST` and the like are their own abbreviation, with an S before
	// the T in summer.
	std::string DatabaseZone::abbreviation(const ZoneOffset& offset) const {
		const bool own_name = (name_.size() == 3 || name_.size() == 4) && name_.back() == 'T'
			&& leadingLetters(name_) == name_;
		if (own_name && !offset.daylight) return name_;
		if (own_name) return name_.substr(0, name_.size() - 1) + "ST";

		const std::string known = windowsZoneAbbreviation(windows_key_, offset.daylight);
		return known.empty() ? offsetAbbreviation(offset.seconds) : known;
	}

	ZoneOffset DatabaseZone::at(long long epoch) const {
		const bool current = windows_rules_ != nullptr && epoch >= kWindowsRulesSince
			&& epoch < kEndOfWindowsTime;
		ZoneOffset offset = current ? windowsOffset(epoch) : historicOffset(epoch);
		offset.name = abbreviation(offset);
		return offset;
	}

	static std::wstring windowsKeyOf(const IcuFunctions& functions, const std::u16string& id) {
		char16_t key[kIcuNameLimit] = {};
		IcuStatus status = 0;
		const int length = functions.windows_id(id.data(), static_cast<int>(id.size()), key,
			kIcuNameLimit, &status);
		return status > 0 ? std::wstring() : std::wstring(key, key + length);
	}

	static bool knownToIcu(const IcuFunctions& functions, const std::u16string& id) {
		char16_t canonical[kIcuNameLimit] = {};
		signed char system_id = 0;
		IcuStatus status = 0;
		functions.canonical_id(id.data(), static_cast<int>(id.size()), canonical, kIcuNameLimit,
			&system_id, &status);
		return status <= 0 && system_id != 0;
	}

	static std::unique_ptr<TimeZone> databaseZone(const std::string& tz) {
		const IcuFunctions* const functions = icu();
		const std::u16string id(tz.begin(), tz.end());
		if (functions == nullptr || !knownToIcu(*functions, id)) return nullptr;

		IcuStatus status = 0;
		IcuCalendar* const calendar = functions->open(id.data(), static_cast<int>(id.size()), "en",
			kIcuGregorian, &status);
		if (status > 0 || calendar == nullptr) return nullptr;

		return std::make_unique<DatabaseZone>(*functions, calendar, tz, windowsKeyOf(*functions, id));
	}

	static bool namesUtc(const std::string& tz) {
		for (const char* name : { "UTC", "Etc/UTC", "UCT", "Etc/UCT", "Universal", "Zulu" }) {
			if (tz == name) return true;
		}

		return tz.empty();
	}

	static std::unique_ptr<TimeZone> utcZone(const std::string& name) {
		ZoneOffset offset;
		offset.name = name;
		return std::make_unique<FixedZone>(offset);
	}

}  // namespace wbsh::timezone_detail

namespace wbsh {

	std::unique_ptr<TimeZone> timeZoneNamed(const std::string& tz) {
		using namespace timezone_detail;

		const std::string name = tz.compare(0, 1, ":") == 0 ? tz.substr(1) : tz;
		if (namesUtc(name)) return utcZone("UTC");

		PosixRules rules;
		if (RuleParser(name).parse(rules)) return std::make_unique<PosixZone>(rules);

		std::unique_ptr<TimeZone> zone = databaseZone(name);
		return zone != nullptr ? std::move(zone) : utcZone(leadingLetters(name));
	}

}  // namespace wbsh
