/**
 * @file sed_escapes.cpp
 * @brief The escapes of GNU sed that stand for a character.
 */

#include "sed_escapes.h"

#include <cctype>
#include <cstddef>
#include <cstring>
#include <string>

namespace wbsh::sed_escapes_detail {

	struct NumberForm {
		char letter;
		int base;
		std::size_t digits;
	};

	static const NumberForm kNumberForms[] = {
		{ 'd', 10, 3 },
		{ 'o', 8,  3 },
		{ 'x', 16, 2 },
	};

	static int digitValue(char c) {
		if (c >= '0' && c <= '9') return c - '0';

		const int letter = std::tolower(static_cast<unsigned char>(c));
		return letter >= 'a' && letter <= 'f' ? letter - 'a' + 10 : 16;
	}

	static bool takeNumber(const std::string& text, std::size_t& at, const NumberForm& form,
	                       char& out) {
		std::size_t used = 0;
		int value = 0;
		while (used < form.digits && at + 1 + used < text.size()) {
			const int digit = digitValue(text[at + 1 + used]);
			if (digit >= form.base) break;

			value = value * form.base + digit;
			++used;
		}

		if (used == 0) return false;

		at += 1 + used;
		out = static_cast<char>(value & 0xFF);
		return true;
	}

	static bool takeControl(const std::string& text, std::size_t& at, char& out) {
		if (at + 1 >= text.size() || text[at + 1] == '\\') return false;

		out = static_cast<char>(std::toupper(static_cast<unsigned char>(text[at + 1])) ^ 0x40);
		at += 2;
		return true;
	}

	static bool takeNamed(char letter, std::size_t& at, char& out) {
		static const char kLetters[] = "afnrtv";
		static const char kCharacters[] = "\a\f\n\r\t\v";
		const char* const found = letter == '\0' ? nullptr : std::strchr(kLetters, letter);
		if (found == nullptr) return false;

		out = kCharacters[found - kLetters];
		++at;
		return true;
	}

	static std::string literalInPattern(char c, bool extended) {
		const char* const special = extended ? "*.[]\\^$+?(){}|" : "*.[]\\^$";
		const bool quote = c != '\0' && std::strchr(special, c) != nullptr;
		return quote ? std::string("\\") + c : std::string(1, c);
	}

	/// Copies the bracket expression at @p at up to its closing bracket.
	static void decodeBracket(const std::string& pattern, std::size_t& at, std::string& out) {
		out.push_back(pattern[at++]);
		if (at < pattern.size() && pattern[at] == '^') out.push_back(pattern[at++]);
		if (at < pattern.size() && pattern[at] == ']') out.push_back(pattern[at++]);

		while (at < pattern.size() && pattern[at] != ']') {
			const char next = at + 1 < pattern.size() ? pattern[at + 1] : '\0';
			if (pattern[at] == '[' && (next == ':' || next == '.' || next == '=')) {
				const char close[] = { next, ']', '\0' };
				const std::size_t end = pattern.find(close, at + 2);
				const std::size_t past = end == std::string::npos ? pattern.size() : end + 2;
				out.append(pattern, at, past - at);
				at = past;
				continue;
			}

			if (pattern[at] == '\\' && next == '\\') {
				out.append(pattern, at, 2);
				at += 2;
				continue;
			}

			char decoded = 0;
			std::size_t letter = at + 1;
			if (pattern[at] == '\\' && takeSedCharacter(pattern, letter, decoded)) {
				out.push_back(decoded);
				at = letter;
				continue;
			}

			out.push_back(pattern[at++]);
		}
	}

}  // namespace wbsh::sed_escapes_detail

namespace wbsh {

	using namespace sed_escapes_detail;

	bool takeSedCharacter(const std::string& text, std::size_t& at, char& out) {
		if (at >= text.size()) return false;
		if (takeNamed(text[at], at, out)) return true;
		if (text[at] == 'c') return takeControl(text, at, out);

		for (const NumberForm& form : kNumberForms) {
			if (text[at] == form.letter) return takeNumber(text, at, form, out);
		}

		return false;
	}

	std::string decodeSedPattern(const std::string& pattern, bool extended) {
		std::string out;
		std::size_t at = 0;
		while (at < pattern.size()) {
			if (pattern[at] == '[') {
				decodeBracket(pattern, at, out);
				continue;
			}

			if (pattern[at] != '\\' || at + 1 >= pattern.size()) {
				out.push_back(pattern[at++]);
				continue;
			}

			char decoded = 0;
			std::size_t letter = at + 1;
			if (takeSedCharacter(pattern, letter, decoded)) {
				out += literalInPattern(decoded, extended);
				at = letter;
				continue;
			}

			out.append(pattern, at, 2);
			at += 2;
		}

		return out;
	}

}  // namespace wbsh
