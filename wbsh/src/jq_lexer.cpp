#include "jq_lexer.h"

#include <cctype>
#include <cstring>

#include "jq_json.h"

namespace wbsh::jq_detail {

	static const char* const kKeywords[] = {
		"as", "import", "include", "module", "def", "if", "then", "else", "elif", "and", "or",
		"end", "reduce", "foreach", "try", "catch", "label", "break",
	};

	static const char* const kOperators[] = {
		"?//", "//=", "!=", "==", "//", "|=", "+=", "-=", "*=", "/=", "%=", "<=", ">=", "..",
		".", "?", "=", ";", ",", ":", "|", "+", "-", "*", "/", "%", "<", ">", "$",
	};

	static bool isNameStart(char c) {
		return std::isalpha(static_cast<unsigned char>(c)) != 0 || c == '_';
	}

	static bool isNameChar(char c) {
		return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
	}

	static bool isDigit(char c) {
		return c >= '0' && c <= '9';
	}

	class Lexer {
	public:
		Lexer(const std::string& source, std::string& error) : source_(source), error_(error) {}

		std::vector<Token> run() {
			while (at_ < source_.size()) {
				if (!open_.empty() && open_.back() == '"') lexStringPart();
				else lexCode();
			}

			add(TokenKind::End, "", source_.size());
			return std::move(tokens_);
		}

	private:
		char peek(std::size_t ahead = 0) const {
			return at_ + ahead < source_.size() ? source_[at_ + ahead] : '\0';
		}

		void add(TokenKind kind, const std::string& text, std::size_t offset) {
			tokens_.push_back({ kind, text, offset });
		}

		void lexCode() {
			const char c = peek();
			if (std::isspace(static_cast<unsigned char>(c)) != 0) ++at_;
			else if (c == '#') skipComment();
			else if (c == '"') openQuote();
			else if (isDigit(c) || (c == '.' && isDigit(peek(1)))) lexNumber();
			else if (c == '.' && isNameStart(peek(1))) lexPrefixed(TokenKind::Field, false);
			else if (c == '$' && isNameStart(peek(1))) lexPrefixed(TokenKind::Variable, true);
			else if (c == '@' && isNameChar(peek(1))) lexPrefixed(TokenKind::Format, false);
			else if (isNameStart(c)) lexName();
			else if (std::strchr("([{", c) != nullptr) openBracket(c);
			else if (std::strchr(")]}", c) != nullptr) closeBracket(c);
			else lexOperator();
		}

		void skipComment() {
			while (at_ < source_.size() && peek() != '\n') ++at_;
		}

		void openQuote() {
			add(TokenKind::Quote, "\"", at_++);
			open_.push_back('"');
		}

		std::string readName(bool qualified) {
			const std::size_t start = at_;
			while (isNameChar(peek())) ++at_;
			while (qualified && peek() == ':' && peek(1) == ':' && isNameStart(peek(2))) {
				at_ += 2;
				while (isNameChar(peek())) ++at_;
			}

			return source_.substr(start, at_ - start);
		}

		void lexPrefixed(TokenKind kind, bool qualified) {
			const std::size_t offset = at_++;
			add(kind, readName(qualified), offset);
		}

		void lexName() {
			const std::size_t offset = at_;
			const std::string name = readName(true);
			for (const char* keyword : kKeywords) {
				if (name != keyword) continue;

				add(TokenKind::Keyword, name, offset);
				return;
			}

			add(TokenKind::Name, name, offset);
		}

		void skipDigits() {
			while (isDigit(peek())) ++at_;
		}

		void lexNumber() {
			const std::size_t offset = at_;
			skipDigits();
			if (peek() == '.') {
				++at_;
				skipDigits();
			}

			const std::size_t sign = peek(1) == '+' || peek(1) == '-' ? 1 : 0;
			if ((peek() == 'e' || peek() == 'E') && isDigit(peek(1 + sign))) {
				at_ += 1 + sign;
				skipDigits();
			}

			add(TokenKind::Number, source_.substr(offset, at_ - offset), offset);
		}

		void openBracket(char c) {
			add(TokenKind::Operator, std::string(1, c), at_++);
			open_.push_back(c);
		}

		static char closing(char open) {
			switch (open) {
				case '(':
				case '\\':
					return ')';
				case '[':
					return ']';
				default:
					return '}';
			}
		}

		void closeBracket(char c) {
			const std::size_t offset = at_++;
			if (open_.empty() || closing(open_.back()) != c) {
				add(TokenKind::Invalid, std::string(1, c), offset);
				return;
			}

			const bool interpolation = open_.back() == '\\';
			open_.pop_back();
			add(interpolation ? TokenKind::CloseInterpolation : TokenKind::Operator,
				std::string(1, c), offset);
		}

		void lexOperator() {
			for (const char* name : kOperators) {
				if (source_.compare(at_, std::strlen(name), name) != 0) continue;

				add(TokenKind::Operator, name, at_);
				at_ += std::strlen(name);
				return;
			}

			add(TokenKind::Invalid, std::string(1, peek()), at_);
			++at_;
		}

		void lexStringPart() {
			if (peek() == '"') {
				add(TokenKind::EndQuote, "\"", at_++);
				open_.pop_back();
				return;
			}

			if (peek() == '\\' && peek(1) == '(') {
				add(TokenKind::OpenInterpolation, "\\(", at_);
				at_ += 2;
				open_.push_back('\\');
				return;
			}

			lexStringText();
		}

		// Escapes are JSON's; line breaks and tabs may stand for themselves.
		void lexStringText() {
			const std::size_t offset = at_;
			std::string json = "\"";
			while (at_ < source_.size() && peek() != '"') {
				if (peek() == '\\' && peek(1) == '(') break;
				if (peek() == '\\') json += source_[at_++];
				appendRaw(json);
			}

			const Value text = parseJson(json + "\"");
			if (text.is(Kind::Error)) error_ = text.errorMessage().text();
			add(TokenKind::StringText, text.is(Kind::String) ? text.text() : "", offset);
		}

		void appendRaw(std::string& json) {
			static const char kHex[] = "0123456789abcdef";
			if (at_ >= source_.size()) return;

			const unsigned char c = static_cast<unsigned char>(source_[at_++]);
			if (c >= 0x20) {
				json += static_cast<char>(c);
				return;
			}

			json += "\\u00";
			json += kHex[c >> 4];
			json += kHex[c & 15];
		}

		const std::string& source_;
		std::string& error_;
		std::size_t at_ = 0;
		std::vector<Token> tokens_;
		std::string open_;
	};

	std::vector<Token> tokenize(const std::string& source, std::string& error) {
		return Lexer(source, error).run();
	}

}  // namespace wbsh::jq_detail
