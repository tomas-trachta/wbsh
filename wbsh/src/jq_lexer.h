#pragma once

/**
 * @file jq_lexer.h
 * @brief Tokens of a jq program.
 */

#include <cstddef>
#include <string>
#include <vector>

namespace wbsh::jq_detail {

	enum class TokenKind {
		End, Invalid, Name, Keyword, Field, Variable, Format, Number, Operator,
		/// A string is Quote, then StringText and `\(` ... `)` parts, then EndQuote.
		Quote, StringText, OpenInterpolation, CloseInterpolation, EndQuote,
	};

	struct Token {
		TokenKind kind = TokenKind::End;
		std::string text;
		std::size_t offset = 0;
	};

	/// Every token of @p source, ending with End. A bad string escape sets
	/// @p error (and a mistake that the grammar reports gives Invalid).
	std::vector<Token> tokenize(const std::string& source, std::string& error);

}  // namespace wbsh::jq_detail
