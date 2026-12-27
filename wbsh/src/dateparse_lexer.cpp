/**
 * @file dateparse_lexer.cpp
 * @brief The words and numbers of a GNU date string.
 */

#include "dateparse_lexer.h"

#include <cctype>
#include <cstddef>
#include <string>
#include <vector>

#include "civiltime.h"
#include "numparse.h"

namespace wbsh::dateparse_detail {

	static const int kNanoDigits = 9;
	static const long kNanosPerSecond = 1000000000L;
	static const long long kMinutesPerHour = 60;

	struct NamedValue {
		const char* name;
		TokenKind kind;
		long long value;
	};

	static const NamedValue kMeridians[] = {
		{ "am",   TokenKind::Meridian, 0 },
		{ "a.m.", TokenKind::Meridian, 0 },
		{ "pm",   TokenKind::Meridian, 12 },
		{ "p.m.", TokenKind::Meridian, 12 },
	};

	static const NamedValue kCalendarNames[] = {
		{ "january",   TokenKind::Month,   1 },
		{ "february",  TokenKind::Month,   2 },
		{ "march",     TokenKind::Month,   3 },
		{ "april",     TokenKind::Month,   4 },
		{ "may",       TokenKind::Month,   5 },
		{ "june",      TokenKind::Month,   6 },
		{ "july",      TokenKind::Month,   7 },
		{ "august",    TokenKind::Month,   8 },
		{ "september", TokenKind::Month,   9 },
		{ "sept",      TokenKind::Month,   9 },
		{ "october",   TokenKind::Month,   10 },
		{ "november",  TokenKind::Month,   11 },
		{ "december",  TokenKind::Month,   12 },
		{ "sunday",    TokenKind::Weekday, 0 },
		{ "monday",    TokenKind::Weekday, 1 },
		{ "tuesday",   TokenKind::Weekday, 2 },
		{ "tues",      TokenKind::Weekday, 2 },
		{ "wednesday", TokenKind::Weekday, 3 },
		{ "wednes",    TokenKind::Weekday, 3 },
		{ "thursday",  TokenKind::Weekday, 4 },
		{ "thur",      TokenKind::Weekday, 4 },
		{ "thurs",     TokenKind::Weekday, 4 },
		{ "friday",    TokenKind::Weekday, 5 },
		{ "saturday",  TokenKind::Weekday, 6 },
	};

	static const NamedValue kUniversalZones[] = {
		{ "gmt", TokenKind::Zone, 0 },
		{ "ut",  TokenKind::Zone, 0 },
		{ "utc", TokenKind::Zone, 0 },
	};

	static const NamedValue kZones[] = {
		{ "wet",  TokenKind::Zone,         0 },
		{ "west", TokenKind::DaylightZone, 0 },
		{ "bst",  TokenKind::DaylightZone, 0 },
		{ "art",  TokenKind::Zone,         -3 * 60 },
		{ "brt",  TokenKind::Zone,         -3 * 60 },
		{ "brst", TokenKind::DaylightZone, -3 * 60 },
		{ "nst",  TokenKind::Zone,         -(3 * 60 + 30) },
		{ "ndt",  TokenKind::DaylightZone, -(3 * 60 + 30) },
		{ "ast",  TokenKind::Zone,         -4 * 60 },
		{ "adt",  TokenKind::DaylightZone, -4 * 60 },
		{ "clt",  TokenKind::Zone,         -4 * 60 },
		{ "clst", TokenKind::DaylightZone, -4 * 60 },
		{ "est",  TokenKind::Zone,         -5 * 60 },
		{ "edt",  TokenKind::DaylightZone, -5 * 60 },
		{ "cst",  TokenKind::Zone,         -6 * 60 },
		{ "cdt",  TokenKind::DaylightZone, -6 * 60 },
		{ "mst",  TokenKind::Zone,         -7 * 60 },
		{ "mdt",  TokenKind::DaylightZone, -7 * 60 },
		{ "pst",  TokenKind::Zone,         -8 * 60 },
		{ "pdt",  TokenKind::DaylightZone, -8 * 60 },
		{ "akst", TokenKind::Zone,         -9 * 60 },
		{ "akdt", TokenKind::DaylightZone, -9 * 60 },
		{ "hst",  TokenKind::Zone,         -10 * 60 },
		{ "hast", TokenKind::Zone,         -10 * 60 },
		{ "hadt", TokenKind::DaylightZone, -10 * 60 },
		{ "sst",  TokenKind::Zone,         -12 * 60 },
		{ "wat",  TokenKind::Zone,         1 * 60 },
		{ "cet",  TokenKind::Zone,         1 * 60 },
		{ "cest", TokenKind::DaylightZone, 1 * 60 },
		{ "met",  TokenKind::Zone,         1 * 60 },
		{ "mez",  TokenKind::Zone,         1 * 60 },
		{ "mest", TokenKind::DaylightZone, 1 * 60 },
		{ "mesz", TokenKind::DaylightZone, 1 * 60 },
		{ "eet",  TokenKind::Zone,         2 * 60 },
		{ "eest", TokenKind::DaylightZone, 2 * 60 },
		{ "cat",  TokenKind::Zone,         2 * 60 },
		{ "sast", TokenKind::Zone,         2 * 60 },
		{ "eat",  TokenKind::Zone,         3 * 60 },
		{ "msk",  TokenKind::Zone,         3 * 60 },
		{ "msd",  TokenKind::DaylightZone, 3 * 60 },
		{ "ist",  TokenKind::Zone,         5 * 60 + 30 },
		{ "sgt",  TokenKind::Zone,         8 * 60 },
		{ "kst",  TokenKind::Zone,         9 * 60 },
		{ "jst",  TokenKind::Zone,         9 * 60 },
		{ "gst",  TokenKind::Zone,         10 * 60 },
		{ "nzst", TokenKind::Zone,         12 * 60 },
		{ "nzdt", TokenKind::DaylightZone, 12 * 60 },
	};

	static const NamedValue kRelativeWords[] = {
		{ "yesterday", TokenKind::DayShift, -1 },
		{ "today",     TokenKind::DayShift, 0 },
		{ "now",       TokenKind::DayShift, 0 },
		{ "tomorrow",  TokenKind::DayShift, 1 },
		{ "last",      TokenKind::Ordinal,  -1 },
		{ "this",      TokenKind::Ordinal,  0 },
		{ "next",      TokenKind::Ordinal,  1 },
		{ "first",     TokenKind::Ordinal,  1 },
		{ "third",     TokenKind::Ordinal,  3 },
		{ "fourth",    TokenKind::Ordinal,  4 },
		{ "fifth",     TokenKind::Ordinal,  5 },
		{ "sixth",     TokenKind::Ordinal,  6 },
		{ "seventh",   TokenKind::Ordinal,  7 },
		{ "eighth",    TokenKind::Ordinal,  8 },
		{ "ninth",     TokenKind::Ordinal,  9 },
		{ "tenth",     TokenKind::Ordinal,  10 },
		{ "eleventh",  TokenKind::Ordinal,  11 },
		{ "twelfth",   TokenKind::Ordinal,  12 },
		{ "ago",       TokenKind::Ago,      -1 },
		{ "hence",     TokenKind::Ago,      1 },
		{ "dst",       TokenKind::Dst,      0 },
	};

	struct UnitName {
		const char* name;
		Shift shift;
	};

	static const UnitName kUnits[] = {
		{ "sec",       { 1,    0, 0,  0 } },
		{ "second",    { 1,    0, 0,  0 } },
		{ "min",       { 60,   0, 0,  0 } },
		{ "minute",    { 60,   0, 0,  0 } },
		{ "hour",      { 3600, 0, 0,  0 } },
		{ "day",       { 0,    0, 1,  0 } },
		{ "week",      { 0,    0, 7,  0 } },
		{ "fortnight", { 0,    0, 14, 0 } },
		{ "month",     { 0,    0, 0,  1 } },
		{ "year",      { 0,    0, 0,  12 } },
	};

	static bool isDigit(char c) {
		return std::isdigit(static_cast<unsigned char>(c)) != 0;
	}

	static bool isLetter(char c) {
		return std::isalpha(static_cast<unsigned char>(c)) != 0;
	}

	static bool isSpace(char c) {
		return std::isspace(static_cast<unsigned char>(c)) != 0;
	}

	static std::string lowered(std::string text) {
		for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		return text;
	}

	static Token makeToken(TokenKind kind, long long value) {
		Token token;
		token.kind = kind;
		token.value = value;
		return token;
	}

	template <std::size_t N>
	static bool findNamed(const NamedValue (&table)[N], const std::string& word, Token& token) {
		for (const NamedValue& entry : table) {
			if (word != entry.name) continue;

			token = makeToken(entry.kind, entry.value);
			return true;
		}

		return false;
	}

	// The full name, or its first three letters with or without a period.
	static bool findCalendarName(const std::string& word, Token& token) {
		if (findNamed(kCalendarNames, word, token)) return true;

		const bool with_period = word.size() == 4 && word[3] == '.';
		if (word.size() != 3 && !with_period) return false;

		for (const NamedValue& entry : kCalendarNames) {
			if (word.compare(0, 3, entry.name, 3) != 0) continue;

			token = makeToken(entry.kind, entry.value);
			return true;
		}

		return false;
	}

	static bool findUnit(const std::string& word, Token& token) {
		for (const UnitName& unit : kUnits) {
			if (word != unit.name && word != std::string(unit.name) + 's') continue;

			token = makeToken(TokenKind::Unit, 0);
			token.unit = unit.shift;
			return true;
		}

		return false;
	}

	static bool findLocalZone(const std::string& word, Token& token) {
		for (int daylight = 1; daylight >= 0; --daylight) {
			if (word != lowered(timeZoneAbbreviation(daylight != 0, 0))) continue;

			token = makeToken(TokenKind::LocalZone, daylight);
			return true;
		}

		return false;
	}

	// The one-letter zones: a to m (without j, the local time) lie east of
	// UTC, n to y west of it.
	static Token militaryZone(char letter) {
		if (letter == 't') return makeToken(TokenKind::Symbol, letter);
		if (letter == 'j') return makeToken(TokenKind::LocalZone, -1);
		if (letter == 'z') return makeToken(TokenKind::Zone, 0);
		if (letter >= 'n') return makeToken(TokenKind::Zone, ('n' - letter - 1) * kMinutesPerHour);

		const int hours = letter - 'a' + (letter < 'j' ? 1 : 0);
		return makeToken(TokenKind::Zone, hours * kMinutesPerHour);
	}

	static bool findMilitaryZone(const std::string& word, Token& token) {
		if (word.size() != 1) return false;

		token = militaryZone(word[0]);
		return true;
	}

	static bool findZone(const std::string& word, bool utc, Token& token) {
		return findNamed(kUniversalZones, word, token) || (!utc && findLocalZone(word, token))
			|| findNamed(kZones, word, token);
	}

	static std::string withoutPeriods(const std::string& word) {
		std::string out;
		for (const char c : word) {
			if (c != '.') out.push_back(c);
		}

		return out;
	}

	static Token wordToken(const std::string& word, bool utc) {
		Token token;
		if (findNamed(kMeridians, word, token) || findCalendarName(word, token)
				|| findZone(word, utc, token) || findUnit(word, token)
				|| findNamed(kRelativeWords, word, token) || findMilitaryZone(word, token)
				|| findZone(withoutPeriods(word), utc, token)) {
			return token;
		}

		return makeToken(TokenKind::Invalid, 0);
	}

	struct Lexer {
		const std::string& text;
		bool utc = false;
		std::size_t at = 0;

		char peek(std::size_t ahead = 0) const {
			return at + ahead < text.size() ? text[at + ahead] : '\0';
		}
	};

	static void skipSpaces(Lexer& lexer) {
		while (isSpace(lexer.peek())) ++lexer.at;
	}

	static std::string takeDigits(Lexer& lexer) {
		const std::size_t start = lexer.at;
		while (isDigit(lexer.peek())) ++lexer.at;
		return lexer.text.substr(start, lexer.at - start);
	}

	// Digits past nanoseconds round towards minus infinity, as GNU date does.
	static void takeFraction(Lexer& lexer, bool negative, Token& token) {
		std::string digits = takeDigits(lexer);
		const bool inexact = digits.size() > kNanoDigits
			&& digits.find_first_not_of('0', kNanoDigits) != std::string::npos;
		digits.resize(kNanoDigits, '0');

		int nanos = 0;
		parseInt(digits, nanos);
		if (!negative) {
			token.nanos = nanos;
			return;
		}

		if (inexact) ++nanos;
		if (nanos == 0) return;

		--token.value;
		token.nanos = kNanosPerSecond - nanos;
	}

	static Token numberToken(Lexer& lexer, char sign) {
		const std::string digits = takeDigits(lexer);
		Token token = makeToken(sign == '\0' ? TokenKind::Unsigned : TokenKind::Signed, 0);
		token.digits = static_cast<int>(digits.size());
		if (!parseLL((sign == '-' ? "-" : "") + digits, token.value)) {
			return makeToken(TokenKind::Invalid, 0);
		}

		const bool fraction = lexer.peek() == '.' || lexer.peek() == ',';
		if (!fraction || !isDigit(lexer.peek(1))) return token;

		++lexer.at;
		token.kind = sign == '\0' ? TokenKind::Decimal : TokenKind::SignedDecimal;
		takeFraction(lexer, sign == '-', token);
		return token;
	}

	// A sign that no number follows is skipped, which reads `26-Dec-2026`.
	static bool takeSign(Lexer& lexer, char& sign) {
		sign = '\0';
		if (lexer.peek() != '+' && lexer.peek() != '-') return true;

		sign = lexer.peek();
		++lexer.at;
		skipSpaces(lexer);
		return isDigit(lexer.peek());
	}

	static Token takeWord(Lexer& lexer) {
		const std::size_t start = lexer.at;
		while (isLetter(lexer.peek()) || lexer.peek() == '.') ++lexer.at;
		return wordToken(lowered(lexer.text.substr(start, lexer.at - start)), lexer.utc);
	}

	static void skipComment(Lexer& lexer) {
		int depth = 0;
		do {
			if (lexer.peek() == '(') ++depth;
			if (lexer.peek() == ')') --depth;
			++lexer.at;
		} while (depth > 0 && lexer.at < lexer.text.size());
	}

	static bool takeToken(Lexer& lexer, Token& token) {
		char sign = '\0';
		if (!takeSign(lexer, sign)) return false;
		if (isDigit(lexer.peek())) {
			token = numberToken(lexer, sign);
			return true;
		}

		if (lexer.peek() == '(') {
			skipComment(lexer);
			return false;
		}

		token = isLetter(lexer.peek()) ? takeWord(lexer)
			: makeToken(TokenKind::Symbol, lexer.text[lexer.at++]);
		return true;
	}

	std::vector<Token> tokenizeDate(const std::string& text, bool utc) {
		std::vector<Token> tokens;
		Lexer lexer{ text, utc };
		for (skipSpaces(lexer); lexer.at < text.size(); skipSpaces(lexer)) {
			Token token;
			if (takeToken(lexer, token)) tokens.push_back(token);
		}

		tokens.push_back(Token());
		return tokens;
	}

}  // namespace wbsh::dateparse_detail
