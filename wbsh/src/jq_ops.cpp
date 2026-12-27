#include "jq_ops.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <utility>

namespace wbsh::jq_detail {

	static const std::size_t kLongestText = 1024u * 1024u * 1024u;

	static std::string described(const Value& value) {
		return std::string(kindName(value.kind())) + " (" + dumpShort(value) + ")";
	}

	Value typeError(const Value& value, const std::string& problem) {
		return Value::error(described(value) + " " + problem);
	}

	Value typeError(const Value& a, const Value& b, const std::string& problem) {
		return Value::error(described(a) + " and " + described(b) + " " + problem);
	}

	static bool areBoth(const Value& a, const Value& b, Kind kind) {
		return a.is(kind) && b.is(kind);
	}

	static Value concatenate(Value a, const Value& b) {
		Items& items = a.mutableItems();
		const Items added = b.items();
		items.insert(items.end(), added.begin(), added.end());
		return a;
	}

	static Value merge(Value a, const Value& b) {
		Fields& fields = a.mutableFields();
		for (const Field& field : b.fields()) fields.set(field.key, field.value);

		return a;
	}

	static Value add(Value a, const Value& b) {
		if (a.is(Kind::Null)) return b;
		if (b.is(Kind::Null)) return a;
		if (areBoth(a, b, Kind::Number)) return Value::number(a.asNumber() + b.asNumber());
		if (areBoth(a, b, Kind::Array)) return concatenate(std::move(a), b);
		if (areBoth(a, b, Kind::Object)) return merge(std::move(a), b);
		if (areBoth(a, b, Kind::String)) {
			a.mutableText() += b.text();
			return a;
		}

		return typeError(a, b, "cannot be added");
	}

	static Value subtractItems(const Items& items, const Items& removed) {
		Items kept;
		for (const Value& item : items) {
			const bool drop = std::any_of(removed.begin(), removed.end(),
				[&item](const Value& other) { return sameValue(item, other); });
			if (!drop) kept.push_back(item);
		}

		return Value::array(std::move(kept));
	}

	static Value subtract(const Value& a, const Value& b) {
		if (areBoth(a, b, Kind::Number)) return Value::number(a.asNumber() - b.asNumber());
		if (areBoth(a, b, Kind::Array)) return subtractItems(a.items(), b.items());
		return typeError(a, b, "cannot be subtracted");
	}

	static Value mergeDeep(Value a, const Value& b) {
		Fields& fields = a.mutableFields();
		for (const Field& field : b.fields()) {
			Value* current = fields.find(field.key);
			if (current != nullptr && areBoth(*current, field.value, Kind::Object)) {
				Value nested = std::move(*current);
				*current = Value();
				*fields.find(field.key) = mergeDeep(std::move(nested), field.value);
			} else {
				fields.set(field.key, field.value);
			}
		}

		return a;
	}

	static Value repeatText(const std::string& text, double count) {
		if (count < 0 || std::isnan(count)) return Value();
		if (count * static_cast<double>(text.size()) > static_cast<double>(kLongestText)) {
			return Value::error("Repeat string result too long");
		}

		std::string repeated;
		const std::size_t times = text.empty() ? 0 : static_cast<std::size_t>(count);
		repeated.reserve(times * text.size());
		for (std::size_t i = 0; i < times; ++i) repeated += text;

		return Value::string(std::move(repeated));
	}

	static Value multiply(Value a, const Value& b) {
		if (areBoth(a, b, Kind::Number)) return Value::number(a.asNumber() * b.asNumber());
		if (a.is(Kind::String) && b.is(Kind::Number)) return repeatText(a.text(), b.asNumber());
		if (a.is(Kind::Number) && b.is(Kind::String)) return repeatText(b.text(), a.asNumber());
		if (areBoth(a, b, Kind::Object)) return mergeDeep(std::move(a), b);
		return typeError(a, b, "cannot be multiplied");
	}

	static Value divide(const Value& a, const Value& b) {
		if (areBoth(a, b, Kind::String)) return splitText(a.text(), b.text());
		if (!areBoth(a, b, Kind::Number)) return typeError(a, b, "cannot be divided");
		if (b.asNumber() == 0) {
			return typeError(a, b, "cannot be divided because the divisor is zero");
		}

		return Value::number(a.asNumber() / b.asNumber());
	}

	static std::int64_t clampToInteger(double value) {
		const double limit = 9223372036854775808.0;
		if (value < -limit) return (std::numeric_limits<std::int64_t>::min)();
		if (value >= limit) return (std::numeric_limits<std::int64_t>::max)();
		return static_cast<std::int64_t>(value);
	}

	static Value modulo(const Value& a, const Value& b) {
		if (!areBoth(a, b, Kind::Number)) return typeError(a, b, "cannot be divided (remainder)");
		if (std::isnan(a.asNumber()) || std::isnan(b.asNumber())) {
			return Value::number(std::numeric_limits<double>::quiet_NaN());
		}

		const std::int64_t divisor = clampToInteger(b.asNumber());
		if (divisor == 0) {
			return typeError(a, b, "cannot be divided (remainder) because the divisor is zero");
		}

		const std::int64_t rest = divisor == -1 ? 0 : clampToInteger(a.asNumber()) % divisor;
		return Value::number(static_cast<double>(rest));
	}

	Value applyBinary(Binary op, Value a, const Value& b) {
		switch (op) {
			case Binary::Add:
				return add(std::move(a), b);
			case Binary::Subtract:
				return subtract(a, b);
			case Binary::Multiply:
				return multiply(std::move(a), b);
			case Binary::Divide:
				return divide(a, b);
			case Binary::Modulo:
				return modulo(a, b);
			case Binary::Equal:
				return Value::boolean(compareValues(a, b) == 0);
			case Binary::NotEqual:
				return Value::boolean(compareValues(a, b) != 0);
			case Binary::Less:
				return Value::boolean(compareValues(a, b) < 0);
			case Binary::LessEqual:
				return Value::boolean(compareValues(a, b) <= 0);
			case Binary::Greater:
				return Value::boolean(compareValues(a, b) > 0);
			default:
				return Value::boolean(compareValues(a, b) >= 0);
		}
	}

	Value negate(const Value& value) {
		if (!value.is(Kind::Number)) return typeError(value, "cannot be negated");
		return Value::number(-value.asNumber());
	}

	static bool startsCharacter(char c) {
		return (static_cast<unsigned char>(c) & 0xC0) != 0x80;
	}

	std::size_t characterCount(const std::string& text) {
		return static_cast<std::size_t>(std::count_if(text.begin(), text.end(), startsCharacter));
	}

	std::size_t skipCharacters(const std::string& text, std::size_t start, std::size_t count) {
		std::size_t at = start;
		for (; count > 0 && at < text.size(); --count) {
			++at;
			while (at < text.size() && !startsCharacter(text[at])) ++at;
		}

		return at;
	}

	Value splitText(const std::string& text, const std::string& separator) {
		Items parts;
		if (text.empty()) return Value::array();

		if (separator.empty()) {
			for (std::size_t at = 0; at < text.size();) {
				const std::size_t next = skipCharacters(text, at, 1);
				parts.push_back(Value::string(text.substr(at, next - at)));
				at = next;
			}

			return Value::array(std::move(parts));
		}

		std::size_t start = 0;
		for (std::size_t at = text.find(separator); at != std::string::npos;) {
			parts.push_back(Value::string(text.substr(start, at - start)));
			start = at + separator.size();
			at = text.find(separator, start);
		}

		parts.push_back(Value::string(text.substr(start)));
		return Value::array(std::move(parts));
	}

	Value itemIndexes(const Items& items, const Items& wanted) {
		Items found;
		if (wanted.empty()) return Value();

		for (std::size_t at = 0; at + wanted.size() <= items.size(); ++at) {
			const auto start = items.begin() + static_cast<std::ptrdiff_t>(at);
			if (!std::equal(wanted.begin(), wanted.end(), start, sameValue)) continue;
			found.push_back(Value::number(static_cast<double>(at)));
		}

		return Value::array(std::move(found));
	}

	Value textIndexes(const std::string& text, const std::string& wanted) {
		Items found;
		if (wanted.empty()) return Value::array();

		std::size_t counted = 0;
		std::size_t characters = 0;
		for (std::size_t at = text.find(wanted); at != std::string::npos;) {
			characters += characterCount(text.substr(counted, at - counted));
			counted = at;
			found.push_back(Value::number(static_cast<double>(characters)));
			at = text.find(wanted, at + 1);
		}

		return Value::array(std::move(found));
	}

	static bool containsItems(const Items& a, const Items& b) {
		return std::all_of(b.begin(), b.end(), [&a](const Value& wanted) {
			return std::any_of(a.begin(), a.end(),
				[&wanted](const Value& item) { return containsValue(item, wanted); });
		});
	}

	static bool containsFields(const Fields& a, const Fields& b) {
		return std::all_of(b.begin(), b.end(), [&a](const Field& wanted) {
			const Value* value = a.find(wanted.key);
			return value != nullptr && containsValue(*value, wanted.value);
		});
	}

	bool containsValue(const Value& a, const Value& b) {
		if (a.kind() != b.kind()) return false;

		switch (a.kind()) {
			case Kind::Object:
				return containsFields(a.fields(), b.fields());
			case Kind::Array:
				return containsItems(a.items(), b.items());
			case Kind::String:
				return a.text().find(b.text()) != std::string::npos;
			default:
				return sameValue(a, b);
		}
	}

}  // namespace wbsh::jq_detail
