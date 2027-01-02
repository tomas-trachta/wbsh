#pragma once

/**
 * @file numparse.h
 * @brief Error-as-value numeric parsing helpers.
 *
 * Thin wrappers over the C `strto*` family with the semantics of the
 * throwing `std::stoi` / `std::stoll` / `std::stoul` / `std::stod`
 * calls they replace: leading whitespace and sign are accepted and a
 * numeric prefix is parsed. They return false (instead of throwing)
 * when no conversion is possible or the value is out of range, and
 * leave `out` untouched in that case.
 *
 * Pass @p consumed to detect trailing garbage: it receives the number
 * of characters consumed, so `consumed == s.size()` means the whole
 * string was numeric (the idiom previously written as
 * `std::stoll(s, &idx); idx == s.size()`).
 */

#include <cerrno>
#include <charconv>
#include <climits>
#include <cstdlib>
#include <string>
#include <system_error>

namespace wbsh {

	/// The usual case without strtoll's locale lookup: a decimal number and
	/// nothing else. A leading zero would make it octal in base 0.
	inline bool parsePlainDecimal(const std::string& s, long long& out) {
		const std::size_t first_digit = !s.empty() && s[0] == '-' ? 1 : 0;
		if (s.size() > first_digit + 1 && s[first_digit] == '0') return false;

		const char* end = s.data() + s.size();
		long long value = 0;
		const std::from_chars_result result = std::from_chars(s.data(), end, value);
		if (result.ec != std::errc() || result.ptr != end) return false;

		out = value;
		return true;
	}

	inline bool parseLL(const std::string& s, long long& out, int base = 10,
	                    std::size_t* consumed = nullptr) {
		if ((base == 10 || base == 0) && parsePlainDecimal(s, out)) {
			if (consumed != nullptr) *consumed = s.size();
			return true;
		}

		const char* begin = s.c_str();
		char* end = nullptr;
		errno = 0;
		const long long value = std::strtoll(begin, &end, base);
		if (end == begin || errno == ERANGE) return false;

		out = value;
		if (consumed != nullptr) *consumed = static_cast<std::size_t>(end - begin);
		return true;
	}

	inline bool parseInt(const std::string& s, int& out, int base = 10,
	                     std::size_t* consumed = nullptr) {
		long long value = 0;
		if (!parseLL(s, value, base, consumed)) return false;
		if (value < INT_MIN || value > INT_MAX) return false;

		out = static_cast<int>(value);
		return true;
	}

	inline bool parseUL(const std::string& s, unsigned long& out, int base = 10,
	                    std::size_t* consumed = nullptr) {
		const char* begin = s.c_str();
		char* end = nullptr;
		errno = 0;
		const unsigned long value = std::strtoul(begin, &end, base);
		if (end == begin || errno == ERANGE) return false;

		out = value;
		if (consumed != nullptr) *consumed = static_cast<std::size_t>(end - begin);
		return true;
	}

	inline bool parseULL(const std::string& s, unsigned long long& out,
	                     std::size_t* consumed = nullptr, int base = 10) {
		const char* begin = s.c_str();
		char* end = nullptr;
		errno = 0;
		const unsigned long long value = std::strtoull(begin, &end, base);
		if (end == begin || errno == ERANGE) return false;
		out = value;
		if (consumed != nullptr) *consumed = static_cast<std::size_t>(end - begin);
		return true;
	}

	inline bool parseDouble(const std::string& s, double& out,
	                        std::size_t* consumed = nullptr) {
		const char* begin = s.c_str();
		char* end = nullptr;
		errno = 0;
		const double value = std::strtod(begin, &end);
		if (end == begin || errno == ERANGE) return false;

		out = value;
		if (consumed != nullptr) *consumed = static_cast<std::size_t>(end - begin);
		return true;
	}

}  // namespace wbsh
