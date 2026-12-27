#include "jq_json.h"

#include <cstring>
#include <utility>

#include "utf8.h"

namespace wbsh::jq_detail {

	static const char kRecordSeparator = '\x1e';
	static const char kByteOrderMark[] = "\xEF\xBB\xBF";
	static const std::size_t kMarkLength = 3;

	static bool isJsonSpace(char c) {
		return c == ' ' || c == '\t' || c == '\r' || c == '\n';
	}

	static bool isStructure(char c) {
		return c == '[' || c == ']' || c == '{' || c == '}' || c == ',' || c == ':';
	}

	JsonReader::JsonReader(const JsonOptions& options) : options_(options) {
		assembler_ = options.streaming ? makeStreamAssembler() : makeTreeAssembler();
		if (options.sequence) state_ = State::WaitingForSeparator;
	}

	void JsonReader::feed(const char* data, std::size_t length, bool is_last) {
		data_ = data;
		length_ = length;
		at_ = 0;
		is_last_ = is_last;
		skipByteOrderMark();
	}

	void JsonReader::skipByteOrderMark() {
		while (at_ < length_ && mark_bytes_ < kMarkLength) {
			if (data_[at_] != kByteOrderMark[mark_bytes_]) {
				has_broken_mark_ = mark_bytes_ > 0;
				mark_bytes_ = kMarkLength;
				return;
			}

			++at_;
			++mark_bytes_;
		}
	}

	void JsonReader::reset() {
		assembler_->reset();
		token_.clear();
		state_ = State::Normal;
	}

	void JsonReader::countPosition(char c) {
		++column_;
		if (c != '\n') return;

		++line_;
		column_ = 0;
	}

	static int hexDigit(char c) {
		if (c >= '0' && c <= '9') return c - '0';
		if (c >= 'a' && c <= 'f') return c - 'a' + 10;
		if (c >= 'A' && c <= 'F') return c - 'A' + 10;
		return -1;
	}

	static int hexUnit(const std::string& text, std::size_t at) {
		if (at + 4 > text.size()) return -1;

		int unit = 0;
		for (std::size_t i = at; i < at + 4; ++i) {
			const int digit = hexDigit(text[i]);
			if (digit < 0) return -1;
			unit = unit * 16 + digit;
		}

		return unit;
	}

	static const char* readUnicode(const std::string& token, std::size_t& at, std::string& text) {
		static const char kBadPair[] = "Invalid \\uXXXX\\uXXXX surrogate pair escape";
		if (at + 4 > token.size()) return "Invalid \\uXXXX escape";

		const int unit = hexUnit(token, at);
		if (unit < 0) return "Invalid characters in \\uXXXX escape";

		at += 4;
		char32_t code = static_cast<char32_t>(unit);
		if (unit >= 0xD800 && unit <= 0xDBFF) {
			if (token.compare(at, 2, "\\u") != 0) return kBadPair;

			const int low = hexUnit(token, at + 2);
			if (low < 0xDC00 || low > 0xDFFF) return kBadPair;

			at += 6;
			code = 0x10000 + ((code - 0xD800) << 10) + static_cast<char32_t>(low - 0xDC00);
		}

		const bool lone_half = code >= 0xDC00 && code <= 0xDFFF;
		appendUtf8(text, lone_half ? 0xFFFD : code);
		return nullptr;
	}

	static const char* readEscape(const std::string& token, std::size_t& at, std::string& text) {
		static const char kEscapes[] = "\"\"\\\\//b\bf\ft\tn\nr\r";
		if (at >= token.size()) return "Expected escape character at end of string";

		const char c = token[at++];
		if (c == 'u') return readUnicode(token, at, text);

		for (const char* pair = kEscapes; *pair != '\0'; pair += 2) {
			if (pair[0] != c) continue;

			text += pair[1];
			return nullptr;
		}

		return "Invalid escape";
	}

	static const char* decodeString(const std::string& token, std::string& text) {
		text.reserve(token.size());
		for (std::size_t at = 0; at < token.size();) {
			const char c = token[at++];
			if (c == '\\') {
				const char* message = readEscape(token, at, text);
				if (message != nullptr) return message;
				continue;
			}

			if (static_cast<unsigned char>(c) < 0x20) {
				return "Invalid string: control characters from U+0000 through U+001F "
					"must be escaped";
			}

			text += c;
		}

		return nullptr;
	}

	const char* JsonReader::finishString() {
		std::string text;
		const char* message = decodeString(token_, text);
		token_.clear();
		if (message != nullptr) return message;

		return assembler_->addValue(Value::string(repairUtf8(std::move(text))));
	}

	static const char* literalValue(const std::string& token, Value& value) {
		static const char kInvalid[] = "Invalid literal";
		if (token == "true" || token == "false") {
			value = Value::boolean(token == "true");
			return nullptr;
		}

		if (token == "null") {
			value = Value();
			return nullptr;
		}

		if (token[0] == 't' || token[0] == 'f' || token.compare(0, 2, "nu") == 0) return kInvalid;
		return parseNumber(token, value) ? nullptr : "Invalid numeric literal";
	}

	const char* JsonReader::finishLiteral() {
		if (token_.empty()) return nullptr;

		Value value;
		const char* message = literalValue(token_, value);
		token_.clear();
		return message != nullptr ? message : assembler_->addValue(std::move(value));
	}

	const char* JsonReader::scanSeparator() {
		if (assembler_->isTruncated(after_space_, !token_.empty())) {
			const bool number = finishLiteral() == nullptr && assembler_->holdsTopNumber();
			return number ? "Potentially truncated top-level numeric value" : "Truncated value";
		}

		const char* message = finishLiteral();
		if (message == nullptr && (assembler_->isOpen() || state_ != State::Normal)) reset();
		return message;
	}

	// `1[2]` is two values: the bracket has to wait until the first is taken.
	const char* JsonReader::readAgain() {
		--at_;
		--column_;
		return nullptr;
	}

	const char* JsonReader::scanToken(char c) {
		after_space_ = isJsonSpace(c);
		if (!after_space_ && !isStructure(c) && c != '"') {
			token_ += c;
			return nullptr;
		}

		const bool ends_literal = !token_.empty();
		const char* message = finishLiteral();
		if (message != nullptr) return message;
		if (after_space_) return nullptr;
		if (ends_literal && !assembler_->isOpen()) return readAgain();

		if (c == '"') {
			state_ = State::String;
			return nullptr;
		}

		return assembler_->addStructure(c);
	}

	const char* JsonReader::scanString(char c) {
		if (c == '"' && state_ == State::String) {
			state_ = State::Normal;
			return finishString();
		}

		token_ += c;
		state_ = c == '\\' && state_ == State::String ? State::Escape : State::String;
		return nullptr;
	}

	// The bytes up to the next one that means something, all at once.
	void JsonReader::appendStringRun() {
		const std::size_t start = at_;
		while (at_ < length_) {
			const char c = data_[at_];
			if (c == '"' || c == '\\' || c == '\n' || c == kRecordSeparator) break;
			++at_;
		}

		token_.append(data_ + start, at_ - start);
		column_ += static_cast<int>(at_ - start);
	}

	const char* JsonReader::scan(char c) {
		countPosition(c);
		if (options_.sequence && c == kRecordSeparator) return scanSeparator();
		return state_ == State::Normal ? scanToken(c) : scanString(c);
	}

	void JsonReader::resynchronize(char c) {
		countPosition(c);
		if (c == kRecordSeparator) state_ = State::Normal;
	}

	JsonReader::Result JsonReader::report(const char* message, const char* suffix, Value& out) {
		const std::string text = std::string(message) + " at " + (ended_ ? "EOF at " : "") + "line "
			+ std::to_string(line_) + ", column " + std::to_string(column_) + suffix;
		const Value path = assembler_->path();
		reset();
		if (!options_.errors_as_values) {
			out = Value::string(text);
			return Result::Error;
		}

		out = Value::array({ Value::string(text), path });
		return Result::Value;
	}

	JsonReader::Result JsonReader::breakOff(const char* message, Value& out) {
		ended_ = true;
		out = Value::string(message);
		return Result::Error;
	}

	JsonReader::Result JsonReader::finish(Value& out) {
		ended_ = true;
		if (state_ == State::WaitingForSeparator) {
			return report("Unfinished abandoned text", "", out);
		}

		if (state_ != State::Normal) return report("Unfinished string", "", out);

		const char* message = finishLiteral();
		if (message != nullptr) return report(message, "", out);
		if (assembler_->isOpen()) return report("Unfinished JSON term", "", out);
		if (options_.sequence && !after_space_ && assembler_->holdsTopNumber()) {
			return report("Potentially truncated top-level numeric value", "", out);
		}

		return assembler_->takeLast(out) ? Result::Value : Result::End;
	}

	JsonReader::Result JsonReader::next(Value& out) {
		if (assembler_->take(out)) return Result::Value;
		if (ended_) return Result::End;
		if (has_broken_mark_ && !options_.sequence) return breakOff("Malformed BOM", out);

		while (at_ < length_) {
			if (state_ == State::String) appendStringRun();
			if (at_ >= length_) break;

			const char c = data_[at_++];
			if (state_ == State::WaitingForSeparator) {
				resynchronize(c);
				continue;
			}

			const char* message = scan(c);
			if (message != nullptr) {
				const bool resynchronizes = options_.sequence && c != kRecordSeparator;
				const Result result = report(message, resynchronizes ? " (need RS to resync)" : "", out);
				if (!options_.sequence) ended_ = true;
				if (resynchronizes) state_ = State::WaitingForSeparator;
				return result;
			}

			if (assembler_->take(out)) return Result::Value;
		}

		return is_last_ ? finish(out) : Result::NeedMore;
	}

	Value parseJson(const std::string& text) {
		JsonReader reader{ JsonOptions() };
		reader.feed(text.data(), text.size(), true);

		Value value;
		std::string message;
		const JsonReader::Result result = reader.next(value);
		if (result == JsonReader::Result::Value) {
			Value extra;
			const JsonReader::Result rest = reader.next(extra);
			if (rest == JsonReader::Result::End) return value;

			message = rest == JsonReader::Result::Error ? extra.text() : "Unexpected extra JSON values";
		} else {
			message = result == JsonReader::Result::Error ? value.text() : "Expected JSON value";
		}

		return Value::error(message + " (while parsing '" + text + "')");
	}

}  // namespace wbsh::jq_detail
