#pragma once

/**
 * @file jq_json.h
 * @brief The JSON reader of the bundled `jq`.
 *
 * Fed piece by piece, it hands out each top-level value as soon as its last
 * byte is there, so `tail -f log | jq .` keeps up. With @ref
 * JsonOptions::streaming it hands out `[path, leaf]` events instead of whole
 * values (`--stream`).
 */

#include <cstddef>
#include <memory>
#include <string>

#include "jq_value.h"

namespace wbsh::jq_detail {

	struct JsonOptions {
		bool streaming = false;
		/// Report errors as `[message, path]` values.
		bool errors_as_values = false;
		/// RFC 7464 text sequences: a value after each RS character.
		bool sequence = false;
	};

	/// Puts tokens together. Both kinds report a misplaced token by returning
	/// a message, nullptr otherwise.
	class JsonAssembler {
	public:
		virtual ~JsonAssembler() = default;
		virtual const char* addValue(Value value) = 0;
		virtual const char* addStructure(char token) = 0;
		virtual bool take(Value& out) = 0;
		/// The last value of the input, which nothing closes.
		virtual bool takeLast(Value& out) { return take(out); }
		virtual bool isOpen() const = 0;
		virtual bool isTruncated(bool after_space, bool in_token) const = 0;
		virtual bool holdsTopNumber() const = 0;
		virtual Value path() const = 0;
		virtual void reset() = 0;
	};

	class JsonReader {
	public:
		enum class Result { Value, NeedMore, Error, End };

		explicit JsonReader(const JsonOptions& options);

		/// @p data has to stay valid until next() asks for more.
		void feed(const char* data, std::size_t length, bool is_last);

		bool hasInput() const { return at_ < length_; }

		/// The next value, or the message of an error, in @p out.
		Result next(Value& out);

	private:
		enum class State { Normal, String, Escape, WaitingForSeparator };

		const char* scan(char c);
		const char* scanSeparator();
		const char* scanToken(char c);
		const char* scanString(char c);
		const char* readAgain();
		void appendStringRun();
		const char* finishLiteral();
		const char* finishString();
		void skipByteOrderMark();
		void countPosition(char c);
		void resynchronize(char c);
		Result finish(Value& out);
		Result breakOff(const char* message, Value& out);
		Result report(const char* message, const char* suffix, Value& out);
		void reset();

		JsonOptions options_;
		std::unique_ptr<JsonAssembler> assembler_;
		State state_ = State::Normal;
		std::string token_;
		const char* data_ = "";
		std::size_t length_ = 0;
		std::size_t at_ = 0;
		std::size_t mark_bytes_ = 0;
		bool has_broken_mark_ = false;
		bool is_last_ = false;
		bool ended_ = false;
		bool after_space_ = false;
		int line_ = 1;
		int column_ = 0;
	};

	/// The one JSON value @p text holds, or an error value that quotes it.
	Value parseJson(const std::string& text);

	std::unique_ptr<JsonAssembler> makeTreeAssembler();
	std::unique_ptr<JsonAssembler> makeStreamAssembler();

}  // namespace wbsh::jq_detail
