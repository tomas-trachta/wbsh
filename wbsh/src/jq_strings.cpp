/**
 * @file jq_strings.cpp
 * @brief The jq builtins on strings and the `@name` formats.
 */

#include "jq_natives.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <utility>

#include "base64.h"
#include "jq_ops.h"
#include "jq_regex.h"
#include "utf8.h"

namespace wbsh::jq_detail {

	// ---- formats ----

	struct Escape {
		char from;
		const char* to;
	};

	static void appendEscaped(const std::string& text, const std::vector<Escape>& escapes,
	                          std::string& out) {
		for (const char c : text) {
			const char* replacement = nullptr;
			for (const Escape& escape : escapes) {
				if (escape.from == c) replacement = escape.to;
			}

			if (replacement != nullptr) out += replacement;
			else out.push_back(c);
		}
	}

	static std::string plainText(const Value& value) {
		return value.is(Kind::String) ? value.text() : dumpCompact(value);
	}

	struct RowStyle {
		const char* name;
		const char* quote;
		const char* separator;
		std::vector<Escape> escapes;
	};

	static bool appendCell(const Value& cell, const RowStyle& style, std::string& row) {
		switch (cell.kind()) {
			case Kind::Null:
				return true;
			case Kind::Number:
				if (!std::isnan(cell.asNumber())) row += dumpCompact(cell);
				return true;
			case Kind::False:
			case Kind::True:
				row += dumpCompact(cell);
				return true;
			case Kind::String:
				row += style.quote;
				appendEscaped(cell.text(), style.escapes, row);
				row += style.quote;
				return true;
			default:
				return false;
		}
	}

	static Value formatRow(const Value& value, const RowStyle& style) {
		if (!value.is(Kind::Array)) {
			return typeError(value, std::string("cannot be ") + style.name + "-formatted, only array");
		}

		std::string row;
		bool first = true;
		for (const Value& cell : value.items()) {
			if (!first) row += style.separator;
			if (!appendCell(cell, style, row)) return typeError(cell, "is not valid in a csv row");
			first = false;
		}

		return Value::string(std::move(row));
	}

	static Value formatHtml(const Value& value) {
		static const std::vector<Escape> escapes = {
			{ '&', "&amp;" }, { '<', "&lt;" }, { '>', "&gt;" }, { '\'', "&apos;" }, { '"', "&quot;" }
		};
		std::string out;
		appendEscaped(plainText(value), escapes, out);
		return Value::string(std::move(out));
	}

	static Value formatUri(const Value& value) {
		static const char kHex[] = "0123456789ABCDEF";
		static const char kUnreserved[] =
			"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.~";
		std::string out;
		for (const char c : plainText(value)) {
			if (c != '\0' && std::strchr(kUnreserved, c) != nullptr) {
				out.push_back(c);
				continue;
			}

			const unsigned byte = static_cast<unsigned char>(c);
			out += { '%', kHex[byte >> 4], kHex[byte & 15] };
		}

		return Value::string(std::move(out));
	}

	static bool appendShellWord(const Value& value, std::string& out) {
		static const std::vector<Escape> escapes = { { '\'', "'\\''" } };
		if (value.is(Kind::Array) || value.is(Kind::Object)) return false;

		if (!value.is(Kind::String)) {
			out += dumpCompact(value);
			return true;
		}

		out += "'";
		appendEscaped(value.text(), escapes, out);
		out += "'";
		return true;
	}

	static Value formatShell(const Value& value) {
		const Items single = { value };
		const Items& words = value.is(Kind::Array) ? value.items() : single;
		std::string out;
		for (std::size_t i = 0; i < words.size(); ++i) {
			if (i > 0) out += " ";
			if (!appendShellWord(words[i], out)) {
				return typeError(words[i], "can not be escaped for shell");
			}
		}

		return Value::string(std::move(out));
	}

	static Value formatBase64(const Value& value) {
		const std::string text = plainText(value);
		return Value::string(base64Encode(std::vector<unsigned char>(text.begin(), text.end())));
	}

	static Value decodeBase64(const Value& value) {
		static const char kAlphabet[] =
			"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
		const std::string text = plainText(value);
		const std::string digits = text.substr(0, text.find('='));
		const bool valid = digits.find_first_not_of(kAlphabet) == std::string::npos;
		if (!valid) return typeError(value, "is not valid base64 data");
		if (digits.size() % 4 == 1) return typeError(value, "trailing base64 byte found");

		bool ok = true;
		const std::vector<unsigned char> bytes = base64Decode(digits, ok);
		return Value::string(repairUtf8(std::string(bytes.begin(), bytes.end())));
	}

	static const char kBase32Alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";

	static Value formatBase32(const Value& value) {
		std::string out;
		std::uint32_t pending = 0;
		int bits = 0;
		for (const char c : plainText(value)) {
			pending = (pending << 8) | static_cast<unsigned char>(c);
			for (bits += 8; bits >= 5; bits -= 5) out.push_back(kBase32Alphabet[pending >> (bits - 5) & 31]);
		}

		if (bits > 0) out.push_back(kBase32Alphabet[pending << (5 - bits) & 31]);
		while (out.size() % 8 != 0) out.push_back('=');
		return Value::string(std::move(out));
	}

	static Value decodeBase32(const Value& value) {
		std::string out;
		std::uint32_t pending = 0;
		int bits = 0;
		for (const char c : plainText(value)) {
			if (c == '=') break;

			const char* const at = c == '\0' ? nullptr : std::strchr(kBase32Alphabet, c);
			if (at == nullptr) return typeError(value, "is not valid base32 data");

			pending = (pending << 5) | static_cast<std::uint32_t>(at - kBase32Alphabet);
			bits += 5;
			if (bits < 8) continue;

			bits -= 8;
			out.push_back(static_cast<char>(pending >> bits & 255));
		}

		return Value::string(repairUtf8(std::move(out)));
	}

	Value formatValue(const Value& value, const std::string& format) {
		static const RowStyle csv = { "csv", "\"", ",", { { '"', "\"\"" } } };
		static const RowStyle tsv = { "tsv", "", "\t",
			{ { '\t', "\\t" }, { '\r', "\\r" }, { '\n', "\\n" }, { '\\', "\\\\" } } };

		if (format == "text") return value.is(Kind::String) ? value : Value::string(dumpCompact(value));
		if (format == "json") return Value::string(dumpCompact(value));
		if (format == "csv") return formatRow(value, csv);
		if (format == "tsv") return formatRow(value, tsv);
		if (format == "html") return formatHtml(value);
		if (format == "uri") return formatUri(value);
		if (format == "sh") return formatShell(value);
		if (format == "base64") return formatBase64(value);
		if (format == "base64d") return decodeBase64(value);
		if (format == "base32") return formatBase32(value);
		if (format == "base32d") return decodeBase32(value);
		return Value::error(format + " is not a valid format");
	}

	static Value format(Host&, Value* args) {
		if (!args[1].is(Kind::String)) return typeError(args[1], "is not a valid format");
		return formatValue(args[0], args[1].text());
	}

	// ---- affixes and blanks ----

	static bool areStrings(const Value* args) {
		return args[0].is(Kind::String) && args[1].is(Kind::String);
	}

	static bool beginsWith(const std::string& text, const std::string& prefix) {
		return text.compare(0, prefix.size(), prefix) == 0;
	}

	static bool finishesWith(const std::string& text, const std::string& suffix) {
		return text.size() >= suffix.size()
			&& text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
	}

	static Value startsWith(Host&, Value* args) {
		if (!areStrings(args)) return Value::error("startswith() requires string inputs");
		return Value::boolean(beginsWith(args[0].text(), args[1].text()));
	}

	static Value endsWith(Host&, Value* args) {
		if (!areStrings(args)) return Value::error("endswith() requires string inputs");
		return Value::boolean(finishesWith(args[0].text(), args[1].text()));
	}

	static Value withoutPrefix(Host&, Value* args) {
		if (areStrings(args) && beginsWith(args[0].text(), args[1].text())) {
			args[0].mutableText().erase(0, args[1].text().size());
		}

		return std::move(args[0]);
	}

	static Value withoutSuffix(Host&, Value* args) {
		if (areStrings(args) && finishesWith(args[0].text(), args[1].text())) {
			const std::size_t length = args[0].text().size() - args[1].text().size();
			args[0].mutableText().resize(length);
		}

		return std::move(args[0]);
	}

	static Value trimmed(Value& value, bool left, bool right) {
		static const char kBlanks[] = " \t\n\v\f\r";
		if (!value.is(Kind::String)) return Value::error("trim input must be a string");

		const std::string& text = value.text();
		const std::size_t start = left ? text.find_first_not_of(kBlanks) : 0;
		if (start == std::string::npos) return Value::string("");

		const std::size_t end = right ? text.find_last_not_of(kBlanks) + 1 : text.size();
		return Value::string(text.substr(start, end - start));
	}

	static Value trim(Host&, Value* args) {
		return trimmed(args[0], true, true);
	}

	static Value trimLeft(Host&, Value* args) {
		return trimmed(args[0], true, false);
	}

	static Value trimRight(Host&, Value* args) {
		return trimmed(args[0], false, true);
	}

	// ---- characters ----

	static Value split(Host&, Value* args) {
		if (!areStrings(args)) return Value::error("split input and separator must be strings");
		return splitText(args[0].text(), args[1].text());
	}

	static Value explode(Host&, Value* args) {
		if (!args[0].is(Kind::String)) return Value::error("explode input must be a string");

		Items codes;
		for (const char32_t code : decodeText(args[0].text())) {
			codes.push_back(Value::number(static_cast<double>(code)));
		}

		return Value::array(std::move(codes));
	}

	static char32_t validCode(double number) {
		const bool surrogate = number >= 0xD800 && number < 0xE000;
		if (number <= -1 || number >= 0x110000 || surrogate) return 0xFFFD;
		return static_cast<char32_t>(number);
	}

	static Value implode(Host&, Value* args) {
		if (!args[0].is(Kind::Array)) return Value::error("implode input must be an array");

		std::string text;
		for (const Value& code : args[0].items()) {
			if (!code.is(Kind::Number) || std::isnan(code.asNumber())) {
				return typeError(code, "can't be imploded, unicode codepoint needs to be numeric");
			}

			appendUtf8(text, validCode(code.asNumber()));
		}

		return Value::string(std::move(text));
	}

	static Value changeCase(Value& value, char first, char last, int distance) {
		if (!value.is(Kind::String)) return Value::error("explode input must be a string");

		for (char& c : value.mutableText()) {
			if (c >= first && c <= last) c = static_cast<char>(c + distance);
		}

		return std::move(value);
	}

	static Value asciiDowncase(Host&, Value* args) {
		return changeCase(args[0], 'A', 'Z', 'a' - 'A');
	}

	static Value asciiUpcase(Host&, Value* args) {
		return changeCase(args[0], 'a', 'z', 'A' - 'a');
	}

	static Value stringIndexes(Host&, Value* args) {
		return textIndexes(args[0].text(), args[1].text());
	}

	const NativeTable& textNatives() {
		static const NativeTable table = {
			{ "format", 1, format },
			{ "startswith", 1, startsWith },
			{ "endswith", 1, endsWith },
			{ "ltrimstr", 1, withoutPrefix },
			{ "rtrimstr", 1, withoutSuffix },
			{ "trim", 0, trim },
			{ "ltrim", 0, trimLeft },
			{ "rtrim", 0, trimRight },
			{ "split", 1, split },
			{ "explode", 0, explode },
			{ "implode", 0, implode },
			{ "ascii_downcase", 0, asciiDowncase },
			{ "ascii_upcase", 0, asciiUpcase },
			{ "_strindices", 1, stringIndexes },
			{ "_match_impl", 3, matchRegex },
		};
		return table;
	}

}  // namespace wbsh::jq_detail
