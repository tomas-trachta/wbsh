#include "jq_value.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <utility>

#include "numparse.h"

namespace wbsh::jq_detail {

	// Up to here a double gives back every digit of an integer.
	static const std::size_t kExactDigits = 15;
	static const long long kExponentLimit = 1000000000000LL;

	// A written number: digits * 10^exponent, without leading zeros.
	struct Decimal {
		bool negative = false;
		std::string digits;
		long long exponent = 0;

		long long magnitude() const {
			return exponent + static_cast<long long>(digits.size()) - 1;
		}

		bool isZero() const { return digits == "0"; }
	};

	static bool isDigit(char c) {
		return c >= '0' && c <= '9';
	}

	static bool readSign(const std::string& text, std::size_t& at) {
		if (at >= text.size() || (text[at] != '-' && text[at] != '+')) return false;

		return text[at++] == '-';
	}

	static bool readMantissa(const std::string& text, std::size_t& at, Decimal& decimal) {
		bool any = false;
		bool fraction = false;
		for (; at < text.size(); ++at) {
			if (text[at] == '.' && !fraction) {
				fraction = true;
				continue;
			}

			if (!isDigit(text[at])) break;

			any = true;
			decimal.digits.push_back(text[at]);
			if (fraction) --decimal.exponent;
		}

		return any;
	}

	static bool readExponent(const std::string& text, std::size_t& at, Decimal& decimal) {
		if (at >= text.size()) return true;
		if (text[at] != 'e' && text[at] != 'E') return false;

		++at;
		const bool negative = readSign(text, at);
		if (at >= text.size()) return false;

		long long exponent = 0;
		for (; at < text.size(); ++at) {
			if (!isDigit(text[at])) return false;
			exponent = (std::min)(exponent * 10 + (text[at] - '0'), kExponentLimit);
		}

		decimal.exponent += negative ? -exponent : exponent;
		return true;
	}

	static bool parseDecimal(const std::string& text, Decimal& decimal) {
		std::size_t at = 0;
		decimal.negative = readSign(text, at);
		if (!readMantissa(text, at, decimal) || !readExponent(text, at, decimal)) return false;

		const std::size_t start = decimal.digits.find_first_not_of('0');
		decimal.digits = start == std::string::npos ? "0" : decimal.digits.substr(start);
		return at == text.size();
	}

	// The scientific form as soon as the plain one would need zeros that
	// nobody wrote, or more than five of them behind the point.
	static std::string decimalText(const Decimal& decimal) {
		std::string text = decimal.negative ? "-" : "";
		const long long magnitude = decimal.magnitude();
		if (decimal.exponent > 0 || magnitude < -6) {
			text += decimal.digits[0];
			if (decimal.digits.size() > 1) text += "." + decimal.digits.substr(1);
			return text + (magnitude < 0 ? "E-" : "E+") + std::to_string(std::llabs(magnitude));
		}

		if (decimal.exponent == 0) return text + decimal.digits;
		if (magnitude < 0) {
			return text + "0." + std::string(static_cast<std::size_t>(-magnitude - 1), '0')
				+ decimal.digits;
		}

		const std::size_t point = static_cast<std::size_t>(magnitude + 1);
		return text + decimal.digits.substr(0, point) + "." + decimal.digits.substr(point);
	}

	static bool parseNamedNumber(const std::string& text, Value& value) {
		std::string name;
		for (char c : text) name += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

		const bool negative = !name.empty() && name[0] == '-';
		if (negative || (!name.empty() && name[0] == '+')) name.erase(0, 1);

		if (name == "infinity" || name == "inf") {
			const double infinity = std::numeric_limits<double>::infinity();
			value = Value::number(negative ? -infinity : infinity);
			return true;
		}

		const bool is_nan = name.compare(0, 3, "nan") == 0
			&& std::all_of(name.begin() + 3, name.end(), isDigit);
		if (is_nan) value = Value::number(std::numeric_limits<double>::quiet_NaN());
		return is_nan;
	}

	static bool isPlainInteger(const std::string& text) {
		if (text.empty() || text.size() > kExactDigits) return false;
		if (text[0] == '0' && text.size() > 1) return false;

		return std::all_of(text.begin(), text.end(), isDigit);
	}

	bool parseNumber(const std::string& text, Value& value) {
		if (isPlainInteger(text)) {
			value = Value::number(static_cast<double>(std::strtoll(text.c_str(), nullptr, 10)));
			return true;
		}

		Decimal decimal;
		if (!parseDecimal(text, decimal)) return parseNamedNumber(text, value);

		value = Value::literal(std::strtod(text.c_str(), nullptr), decimalText(decimal));
		return true;
	}

	static std::string shortestDigits(double value, long long& magnitude) {
		char buffer[64];
		const std::to_chars_result end = std::to_chars(buffer, buffer + sizeof(buffer), value,
			std::chars_format::scientific);
		const std::string text(buffer, end.ptr);

		const std::size_t mark = text.find('e');
		parseLL(text.substr(mark + 1), magnitude);
		std::string digits = text.substr(0, mark);
		digits.erase(std::remove(digits.begin(), digits.end(), '.'), digits.end());
		return digits;
	}

	static std::string exponentText(const std::string& digits, long long magnitude) {
		std::string text = digits.substr(0, 1);
		if (digits.size() > 1) text += "." + digits.substr(1);

		const std::string exponent = std::to_string(std::llabs(magnitude));
		return text + (magnitude < 0 ? "e-" : "e+") + (exponent.size() < 2 ? "0" : "") + exponent;
	}

	static std::string doubleText(double value) {
		if (std::isnan(value)) return "null";
		if (value == 0) return std::signbit(value) ? "-0" : "0";

		const double largest = (std::numeric_limits<double>::max)();
		value = (std::max)(-largest, (std::min)(largest, value));

		long long magnitude = 0;
		const std::string sign = value < 0 ? "-" : "";
		const std::string digits = shortestDigits(std::fabs(value), magnitude);
		const long long point = magnitude + 1;
		const long long count = static_cast<long long>(digits.size());
		if (point <= -4 || point > count + 15) return sign + exponentText(digits, magnitude);
		if (point <= 0) return sign + "0." + std::string(static_cast<std::size_t>(-point), '0') + digits;
		if (point >= count) return sign + digits + std::string(static_cast<std::size_t>(point - count), '0');

		const std::size_t split = static_cast<std::size_t>(point);
		return sign + digits.substr(0, split) + "." + digits.substr(split);
	}

	std::string numberText(const Value& value) {
		const std::string* literal = value.literalText();
		return literal != nullptr ? *literal : doubleText(value.asNumber());
	}

	static int compareMagnitudes(const Decimal& a, const Decimal& b) {
		if (a.magnitude() != b.magnitude()) return a.magnitude() < b.magnitude() ? -1 : 1;

		std::string left = a.digits;
		std::string right = b.digits;
		const std::size_t length = (std::max)(left.size(), right.size());
		left.resize(length, '0');
		right.resize(length, '0');
		return left.compare(right);
	}

	static int compareLiterals(const std::string& left, const std::string& right) {
		Decimal a;
		Decimal b;
		parseDecimal(left, a);
		parseDecimal(right, b);

		const int sign_a = a.isZero() ? 0 : (a.negative ? -1 : 1);
		const int sign_b = b.isZero() ? 0 : (b.negative ? -1 : 1);
		if (sign_a != sign_b) return sign_a - sign_b;

		return sign_a * compareMagnitudes(a, b);
	}

	static int compareNumbers(const Value& a, const Value& b) {
		if (std::isnan(a.asNumber())) return -1;
		if (std::isnan(b.asNumber())) return 1;
		if (a.asNumber() != b.asNumber()) return a.asNumber() < b.asNumber() ? -1 : 1;
		if (a.literalText() == nullptr || b.literalText() == nullptr) return 0;
		return compareLiterals(*a.literalText(), *b.literalText());
	}

	static int compareItems(const Items& a, const Items& b) {
		const std::size_t shared = (std::min)(a.size(), b.size());
		for (std::size_t i = 0; i < shared; ++i) {
			const int order = compareValues(a[i], b[i]);
			if (order != 0) return order;
		}

		if (a.size() == b.size()) return 0;
		return a.size() < b.size() ? -1 : 1;
	}

	// The sets of keys decide first, then the values key by key.
	static int compareFields(const Fields& a, const Fields& b) {
		const std::vector<const Field*> left = a.sorted();
		const std::vector<const Field*> right = b.sorted();
		const std::size_t shared = (std::min)(left.size(), right.size());
		for (std::size_t i = 0; i < shared; ++i) {
			const int order = left[i]->key.compare(right[i]->key);
			if (order != 0) return order;
		}

		if (left.size() != right.size()) return left.size() < right.size() ? -1 : 1;

		for (std::size_t i = 0; i < shared; ++i) {
			const int order = compareValues(left[i]->value, right[i]->value);
			if (order != 0) return order;
		}

		return 0;
	}

	int compareValues(const Value& a, const Value& b) {
		if (a.kind() != b.kind()) return a.kind() < b.kind() ? -1 : 1;

		switch (a.kind()) {
			case Kind::Number:
				return compareNumbers(a, b);
			case Kind::String:
				return a.text().compare(b.text());
			case Kind::Array:
				return compareItems(a.items(), b.items());
			case Kind::Object:
				return compareFields(a.fields(), b.fields());
			default:
				return 0;
		}
	}

	bool sameValue(const Value& a, const Value& b) {
		return compareValues(a, b) == 0;
	}

}  // namespace wbsh::jq_detail
