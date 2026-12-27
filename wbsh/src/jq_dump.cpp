#include "jq_value.h"

#include <cstdio>

#include "utf8.h"

namespace wbsh::jq_detail {

	static const char kReset[] = "\x1b[0m";

	class Dumper {
	public:
		Dumper(const DumpStyle& style, std::string& out) : style_(style), out_(out) {}

		void dump(const Value& value, int depth) {
			switch (value.kind()) {
				case Kind::Array:
					dumpItems(value.items(), depth);
					break;
				case Kind::Object:
					dumpFields(value.fields(), depth);
					break;
				default:
					dumpScalar(value);
					break;
			}
		}

	private:
		void dumpScalar(const Value& value) {
			const std::string& color = colorOf(value.kind());
			out_ += color;
			if (value.is(Kind::String)) dumpString(value.text());
			else if (value.is(Kind::Number)) out_ += numberText(value);
			else out_ += value.is(Kind::Null) ? "null" : (value.is(Kind::True) ? "true" : "false");
			if (!color.empty()) out_ += kReset;
		}

		const std::string& colorOf(Kind kind) const {
			static const std::string plain;
			if (style_.colors == nullptr) return plain;

			switch (kind) {
				case Kind::Null:
					return style_.colors->null;
				case Kind::False:
					return style_.colors->falsity;
				case Kind::True:
					return style_.colors->truth;
				case Kind::Number:
					return style_.colors->number;
				case Kind::String:
					return style_.colors->string;
				case Kind::Array:
					return style_.colors->array;
				default:
					return style_.colors->object;
			}
		}

		void reset() {
			if (style_.colors != nullptr) out_ += kReset;
		}

		void startLine(int depth) {
			if (!style_.pretty) return;

			out_ += '\n';
			const std::size_t width = static_cast<std::size_t>(style_.tabs ? 1 : style_.indent);
			out_.append(width * static_cast<std::size_t>(depth), style_.tabs ? '\t' : ' ');
		}

		void dumpItems(const Items& items, int depth) {
			const std::string& color = colorOf(Kind::Array);
			out_ += color;
			out_ += '[';
			bool first = true;
			for (const Value& item : items) {
				if (!first) out_ += ',';
				first = false;
				startLine(depth + 1);
				dump(item, depth + 1);
				out_ += color;
			}

			closeWith(']', color, items.empty(), depth);
		}

		void closeWith(char bracket, const std::string& color, bool empty, int depth) {
			if (!empty) {
				startLine(depth);
				out_ += color;
			}

			out_ += bracket;
			reset();
		}

		void dumpFields(const Fields& fields, int depth) {
			out_ += colorOf(Kind::Object);
			out_ += '{';
			bool first = true;
			if (style_.sorted) {
				for (const Field* field : fields.sorted()) dumpField(*field, first, depth);
			} else {
				for (const Field& field : fields) dumpField(field, first, depth);
			}

			closeWith('}', colorOf(Kind::Object), fields.empty(), depth);
		}

		void dumpField(const Field& field, bool& first, int depth) {
			const std::string& color = colorOf(Kind::Object);
			if (!first) out_ += ',';
			first = false;
			startLine(depth + 1);
			reset();

			if (style_.colors != nullptr) out_ += style_.colors->key;
			dumpString(field.key);
			reset();

			out_ += color;
			out_ += style_.pretty ? ": " : ":";
			reset();
			dump(field.value, depth + 1);
			out_ += color;
		}

		void dumpString(const std::string& text) {
			out_ += '"';
			std::size_t plain = 0;
			for (std::size_t at = 0; at < text.size();) {
				const std::size_t length = escapeAt(text, at, plain);
				at += length;
			}

			out_.append(text, plain, std::string::npos);
			out_ += '"';
		}

		// Characters that stay as they are pile up from @p plain on and are
		// copied together. Returns the length of the character at @p at.
		std::size_t escapeAt(const std::string& text, std::size_t at, std::size_t& plain) {
			const unsigned char c = static_cast<unsigned char>(text[at]);
			if (c >= 0x80) {
				if (!style_.ascii) return 1;

				const Utf8Char next = decodeUtf8(text, at);
				out_.append(text, plain, at - plain);
				plain = at + next.length;
				appendUtf16Escapes(next.code);
				return next.length;
			}

			if (c >= 0x20 && c != '"' && c != '\\' && c != 0x7F) return 1;

			out_.append(text, plain, at - plain);
			plain = at + 1;
			appendAsciiEscape(c);
			return 1;
		}

		void appendAsciiEscape(unsigned char c) {
			static const std::string kNames = "\"\"\\\\\bb\tt\rr\nn\ff";
			for (std::size_t i = 0; i < kNames.size(); i += 2) {
				if (kNames[i] != static_cast<char>(c)) continue;

				out_ += '\\';
				out_ += kNames[i + 1];
				return;
			}

			appendUnit(c);
		}

		void appendUnit(unsigned unit) {
			char buffer[8];
			std::snprintf(buffer, sizeof(buffer), "\\u%04x", unit);
			out_ += buffer;
		}

		void appendUtf16Escapes(char32_t code) {
			if (code < 0x10000) {
				appendUnit(static_cast<unsigned>(code));
				return;
			}

			const unsigned offset = static_cast<unsigned>(code) - 0x10000;
			appendUnit(0xD800 + (offset >> 10));
			appendUnit(0xDC00 + (offset & 0x3FF));
		}

		const DumpStyle& style_;
		std::string& out_;
	};

	void dumpValue(const Value& value, const DumpStyle& style, std::string& out) {
		Dumper(style, out).dump(value, 0);
	}

	std::string dumpCompact(const Value& value) {
		std::string text;
		dumpValue(value, DumpStyle(), text);
		return text;
	}

	static bool continuesCharacter(char c) {
		return (static_cast<unsigned char>(c) & 0xC0) == 0x80;
	}

	std::string dumpShort(const Value& value, std::size_t limit) {
		std::string text = dumpCompact(value);
		if (text.size() <= limit) return text;

		std::size_t end = limit - 3;
		while (end > 0 && continuesCharacter(text[end])) --end;
		return text.substr(0, end) + "...";
	}

}  // namespace wbsh::jq_detail
