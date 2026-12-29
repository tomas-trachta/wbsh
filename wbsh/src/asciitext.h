#pragma once

/**
 * @file asciitext.h
 * @brief Byte-wise character tests and small string helpers. The process never
 *        leaves the C locale, so these see ASCII only.
 */

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <initializer_list>
#include <string>
#include <vector>

namespace wbsh {

	/** What isspace() accepts. */
	inline constexpr char kSpaceChars[] = " \t\n\v\f\r";

	inline bool isDigitChar(char c) {
		return c >= '0' && c <= '9';
	}

	inline bool isOctalDigit(char c) {
		return c >= '0' && c <= '7';
	}

	inline bool isLetterChar(char c) {
		return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
	}

	inline bool isWordChar(char c) {
		return isLetterChar(c) || isDigitChar(c) || c == '_';
	}

	inline bool isSpaceChar(char c) {
		return std::isspace(static_cast<unsigned char>(c)) != 0;
	}

	inline bool isBlankChar(char c) {
		return c == ' ' || c == '\t';
	}

	inline bool isPathSeparator(char c) {
		return c == '/' || c == '\\';
	}

	inline bool isUtf8Continuation(char c) {
		return (static_cast<unsigned char>(c) & 0xC0) == 0x80;
	}

	inline void popUtf8Character(std::string& text) {
		while (!text.empty() && isUtf8Continuation(text.back())) text.pop_back();
		if (!text.empty()) text.pop_back();
	}

	inline bool isAllDigits(const std::string& text) {
		return !text.empty() && text.find_first_not_of("0123456789") == std::string::npos;
	}

	inline bool isShellName(const std::string& name) {
		if (name.empty() || isDigitChar(name[0])) return false;

		for (const char c : name) {
			if (!isWordChar(c)) return false;
		}

		return true;
	}

	inline bool startsWith(const std::string& text, const std::string& prefix) {
		return text.compare(0, prefix.size(), prefix) == 0;
	}

	inline bool endsWith(const std::string& text, const std::string& suffix) {
		return text.size() >= suffix.size()
			&& text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
	}

	inline bool isAnyOf(const std::string& word, std::initializer_list<const char*> candidates) {
		for (const char* candidate : candidates) {
			if (word == candidate) return true;
		}

		return false;
	}

	/** The same for a list that ends with nullptr. */
	inline bool isAnyOf(const std::string& word, const char* const* candidates) {
		for (; *candidates != nullptr; ++candidates) {
			if (word == *candidates) return true;
		}

		return false;
	}

	/** Whether @p lower_word stands at @p pos of @p text in any case. */
	inline bool matchesAnyCase(const std::string& text, std::size_t pos, const char* lower_word) {
		for (std::size_t i = 0; lower_word[i] != '\0'; ++i) {
			if (pos + i >= text.size()) return false;
			if (std::tolower(static_cast<unsigned char>(text[pos + i])) != lower_word[i]) return false;
		}

		return true;
	}

	inline std::string lowerAscii(std::string text) {
		for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		return text;
	}

	inline std::string upperAscii(std::string text) {
		for (char& c : text) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
		return text;
	}

	inline void stripLineEnding(std::string& line) {
		while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
	}

	inline std::string inQuotes(const std::string& text) {
		return "'" + text + "'";
	}

	/** One shell word: single quotes around @p text, its own written as '\''. */
	inline std::string shellQuoteSingle(const std::string& text) {
		std::string quoted = "'";
		for (const char c : text) {
			if (c == '\'') quoted += "'\\''";
			else           quoted.push_back(c);
		}

		return quoted + "'";
	}

	inline std::string joinWords(const std::vector<std::string>& words) {
		std::string joined;
		for (std::size_t i = 0; i < words.size(); ++i) {
			if (i != 0) joined.push_back(' ');
			joined += words[i];
		}

		return joined;
	}

	/** The character `\n`, `\t` and the like stand for; any other letter is itself. */
	inline char backslashLetter(char letter) {
		switch (letter) {
		case 'a': return '\a';
		case 'b': return '\b';
		case 'f': return '\f';
		case 'n': return '\n';
		case 'r': return '\r';
		case 't': return '\t';
		case 'v': return '\v';
		default:  return letter;
		}
	}

	/** The name after the last slash, trailing slashes ignored: `b` of `a/b/`. */
	inline std::string lastPathComponent(const std::string& path) {
		std::size_t end = path.size();
		while (end > 0 && isPathSeparator(path[end - 1])) --end;

		std::size_t begin = end;
		while (begin > 0 && !isPathSeparator(path[begin - 1])) --begin;
		return path.substr(begin, end - begin);
	}

	/** What follows the last slash; empty for `a/b/`. */
	inline std::string textAfterLastSlash(const std::string& path) {
		return path.substr(path.find_last_of("/\\") + 1);
	}

	inline std::string joinPathText(const std::string& dir, const std::string& name) {
		if (!dir.empty() && isPathSeparator(dir.back())) return dir + name;
		return dir + "/" + name;
	}

	/** Empty pieces are kept, so there is always one more than there are separators. */
	inline std::vector<std::string> splitAtChar(const std::string& text, char separator) {
		std::vector<std::string> pieces;
		std::size_t start = 0;
		std::size_t end = text.find(separator);
		for (; end != std::string::npos; end = text.find(separator, start)) {
			pieces.push_back(text.substr(start, end - start));
			start = end + 1;
		}

		pieces.push_back(text.substr(start));
		return pieces;
	}

	/** The runs of @p text between characters of @p separators, none of them empty. */
	inline std::vector<std::string> splitWords(const std::string& text,
	                                           const char* separators = kSpaceChars) {
		std::vector<std::string> words;
		std::size_t start = text.find_first_not_of(separators);
		while (start != std::string::npos) {
			const std::size_t end = text.find_first_of(separators, start);
			words.push_back(text.substr(start, end - start));
			start = text.find_first_not_of(separators, end);
		}

		return words;
	}

	inline std::string trimText(const std::string& text, const char* blanks = kSpaceChars) {
		const std::size_t first = text.find_first_not_of(blanks);
		if (first == std::string::npos) return std::string();
		return text.substr(first, text.find_last_not_of(blanks) - first + 1);
	}

	inline std::string withoutOuterQuotes(const std::string& text) {
		const bool quoted = text.size() >= 2 && (text[0] == '"' || text[0] == '\'')
			&& text.back() == text[0];
		return quoted ? text.substr(1, text.size() - 2) : text;
	}

	inline void sortUnique(std::vector<std::string>& names) {
		std::sort(names.begin(), names.end());
		names.erase(std::unique(names.begin(), names.end()), names.end());
	}

	inline std::string toUnixLineEnds(const std::string& text) {
		std::string out;
		out.reserve(text.size());
		for (std::size_t i = 0; i < text.size(); ++i) {
			if (text[i] == '\r' && i + 1 < text.size() && text[i + 1] == '\n') continue;
			out.push_back(text[i]);
		}

		return out;
	}

	/** False for text without a newline. */
	inline bool everyNewlineHasReturn(const std::string& text) {
		std::size_t newlines = 0;
		std::size_t at = text.find('\n');
		for (; at != std::string::npos; at = text.find('\n', at + 1)) {
			if (at == 0 || text[at - 1] != '\r') return false;
			++newlines;
		}

		return newlines > 0;
	}

	inline bool endsInOddBackslashes(const std::string& text) {
		const std::size_t last = text.find_last_not_of('\\');
		const std::size_t start = last == std::string::npos ? 0 : last + 1;
		return (text.size() - start) % 2 == 1;
	}

} /* namespace wbsh */
