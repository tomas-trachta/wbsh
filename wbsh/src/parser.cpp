/**
 * @file parser.cpp
 * @brief Recursive-descent parser from tokens to AST.
 */

#include "parser.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <utility>

#include "numparse.h"

namespace wbsh {

	static const char* const kReservedTerminators[] = {
		"then", "elif", "else", "fi", "do", "done", "esac", "in", "}"
	};

	static const char kDBracketUnaryOps[] = "abcdefghknoprstuvwxzGLNORSU";

	namespace parser_detail {

		// Where a `name[subscript]=value` token's subscript starts and
		// ends, as (segment index, offset within that segment) pairs.
		struct SubscriptSpan {
			std::size_t open_seg = 0;
			std::size_t open_pos = 0;
			std::size_t close_seg = 0;
			std::size_t close_pos = 0;
		};

	}  // namespace parser_detail

	using parser_detail::SubscriptSpan;

	const char* redirOpName(RedirOp o) {
		switch (o) {
		case RedirOp::Less: return "<";
		case RedirOp::Great: return ">";
		case RedirOp::DGreat: return ">>";
		case RedirOp::LessAnd: return "<&";
		case RedirOp::GreatAnd: return ">&";
		case RedirOp::LessGreat: return "<>";
		case RedirOp::Clobber: return ">|";
		case RedirOp::AmpGreat: return "&>";
		case RedirOp::AmpDGreat: return "&>>";
		case RedirOp::DLess: return "<<";
		case RedirOp::DLessDash: return "<<-";
		case RedirOp::TLess: return "<<<";
		}

		return "?";
	}

	const char* nodeKindName(Node::Kind k) {
		switch (k) {
		case Node::Kind::SimpleCommand: return "SimpleCommand";
		case Node::Kind::Pipeline: return "Pipeline";
		case Node::Kind::AndOr: return "AndOr";
		case Node::Kind::List: return "List";
		case Node::Kind::BraceGroup: return "BraceGroup";
		case Node::Kind::Subshell: return "Subshell";
		case Node::Kind::IfClause: return "IfClause";
		case Node::Kind::WhileClause: return "WhileClause";
		case Node::Kind::ForClause: return "ForClause";
		case Node::Kind::CaseClause: return "CaseClause";
		case Node::Kind::FunctionDef: return "FunctionDef";
		case Node::Kind::DBracket: return "DBracket";
		case Node::Kind::ArithCommand: return "ArithCommand";
		case Node::Kind::Coproc: return "Coproc";
		}

		return "?";
	}

	static RedirOp redirOpForToken(TokKind kind) {
		switch (kind) {
		case TokKind::Less:       return RedirOp::Less;
		case TokKind::Great:      return RedirOp::Great;
		case TokKind::DGreat:     return RedirOp::DGreat;
		case TokKind::LessAnd:    return RedirOp::LessAnd;
		case TokKind::GreatAnd:   return RedirOp::GreatAnd;
		case TokKind::LessGreat:  return RedirOp::LessGreat;
		case TokKind::Clobber:    return RedirOp::Clobber;
		case TokKind::AmpGreat:   return RedirOp::AmpGreat;
		case TokKind::AmpDGreat:  return RedirOp::AmpDGreat;
		case TokKind::DLess:      return RedirOp::DLess;
		case TokKind::DLessDash:  return RedirOp::DLessDash;
		case TokKind::TLess:      return RedirOp::TLess;
		default:                  return RedirOp::Less;
		}
	}

	static bool isLiteralOnlyWord(const Token& token) {
		return token.kind == TokKind::Word
			&& token.segments.size() == 1
			&& token.segments[0].kind == WordSegment::Kind::Literal;
	}

	static void appendLiteralSegment(Word& word, std::string text) {
		if (text.empty()) return;

		WordSegment segment;
		segment.kind = WordSegment::Kind::Literal;
		segment.text = std::move(text);
		word.segments.push_back(std::move(segment));
	}

	Parser::Parser(std::vector<Token> tokens) : toks_(std::move(tokens)) {}

	Parser::Parser(std::vector<Token> tokens, std::string source_text)
		: toks_(std::move(tokens))
		, source_(arena_.make<std::string>(std::move(source_text))) {}

	const Token& Parser::peek(std::size_t n) const {
		if (pos_ + n >= toks_.size()) return toks_.back();
		return toks_[pos_ + n];
	}

	const Token& Parser::advance() {
		const Token& token = toks_[pos_];
		if (pos_ + 1 < toks_.size()) ++pos_;
		return token;
	}

	bool Parser::atEnd() const {
		return peek().kind == TokKind::EndOfInput;
	}

	bool Parser::check(TokKind k) const {
		return peek().kind == k;
	}

	bool Parser::match(TokKind k) {
		if (!check(k)) return false;

		advance();
		return true;
	}

	bool Parser::isReserved(const Token& t, const char* word) const {
		if (!isLiteralOnlyWord(t)) return false;
		return t.segments[0].text == word;
	}

	bool Parser::checkReserved(const char* word) const {
		return isReserved(peek(), word);
	}

	bool Parser::matchReserved(const char* word) {
		if (!checkReserved(word)) return false;

		advance();
		return true;
	}

	bool Parser::checkAnyReserved(std::initializer_list<const char*> words) const {
		for (const char* word : words) {
			if (checkReserved(word)) return true;
		}

		return false;
	}

	bool Parser::tokenIsReservedTerminator(const Token& t) const {
		for (const char* word : kReservedTerminators) {
			if (isReserved(t, word)) return true;
		}

		return false;
	}

	void Parser::error(const Token& at, std::string msg) {
		errors_.push_back({ at.loc, std::move(msg) });
	}

	void Parser::expect(TokKind k, const char* msg) {
		if (!match(k)) error(peek(), msg);
	}

	Parser::OpenerScope::OpenerScope(Parser& parser, const char* keyword, std::size_t line)
		: owner(parser) {
		owner.openers_.push_back({ keyword, line });
	}

	Parser::OpenerScope::~OpenerScope() {
		owner.openers_.pop_back();
	}

	static bool endsInEscape(const std::string& text) {
		std::size_t backslashes = 0;
		while (backslashes < text.size() && text[text.size() - 1 - backslashes] == '\\') {
			++backslashes;
		}

		return backslashes % 2 == 1;
	}

	// bash counts a last line without its newline as ended, so the end of
	// such input is one line further on; a backslash before that newline
	// continues the line once more.
	std::size_t Parser::endOfInputLine() const {
		const std::size_t line = peek().loc.line;
		const bool unterminated = source_ != nullptr && !source_->empty()
			&& source_->back() != '\n';
		if (!unterminated) return line;

		return endsInEscape(*source_) ? line + 2 : line + 1;
	}

	// bash names the token its grammar could not take, or the end of the
	// input and the compound command still open there.
	void Parser::reportUnexpected() {
		if (!atEnd()) {
			error(peek(), "syntax error near unexpected token `" + tokenSpelling(peek()) + "'");
			return;
		}

		SourceLoc at = peek().loc;
		at.line = endOfInputLine();
		if (openers_.empty()) {
			errors_.push_back({ at, "syntax error: unexpected end of file" });
			return;
		}

		const Opener& opener = openers_.back();
		errors_.push_back({ at, std::string("syntax error: unexpected end of file from `")
			+ opener.keyword + "' command on line " + std::to_string(opener.line) });
	}

	// bash's grammar still reads to the end of the input after some `[[`
	// errors, and reports the end there too.
	void Parser::reportEndOfFileAfter() {
		reportUnexpected();
		errors_.back().follows_previous = true;
	}

	// Where bash's grammar does not skip newlines, the end of an
	// unterminated last line is the newline bash reads there.
	void Parser::reportUnexpectedAtLineEnd() {
		if (!atEnd()) {
			reportUnexpected();
			return;
		}

		error(peek(), "syntax error near unexpected token `newline'");
	}

	// bash drops only the command a stray token in an array literal breaks
	// and reads on from the next line.
	void Parser::reportUnclosedArrayLiteral() {
		if (atEnd()) {
			error(peek(), "unexpected EOF while looking for matching `)'");
			return;
		}

		error(peek(), "syntax error near unexpected token `" + tokenSpelling(peek()) + "'");
		errors_.back().discards_command = true;
	}

	void Parser::expectClosing(const char* word) {
		if (!matchReserved(word)) reportUnexpected();
	}

	void Parser::expectClosingParen() {
		if (!match(TokKind::RParen)) reportUnexpected();
	}

	void Parser::skipNewlines() {
		while (match(TokKind::Newline)) {}
	}

	bool Parser::atRedirOp() const {
		switch (peek().kind) {
		case TokKind::Less: case TokKind::Great: case TokKind::DGreat:
		case TokKind::LessAnd: case TokKind::GreatAnd: case TokKind::LessGreat:
		case TokKind::Clobber: case TokKind::AmpGreat: case TokKind::AmpDGreat:
		case TokKind::DLess: case TokKind::DLessDash: case TokKind::TLess:
			return true;
		default:
			return false;
		}
	}

	bool Parser::atListSeparator() const {
		return check(TokKind::Semi) || check(TokKind::Amp) || check(TokKind::Newline);
	}

	std::size_t Parser::srcOffsetHere() const {
		return peek().loc.offset;
	}

	std::size_t Parser::srcOffsetEnd() const {
		if (pos_ == 0) return peek().loc.offset;

		const Token& previous = toks_[pos_ - 1];
		return previous.loc.offset + previous.text.size();
	}

	void Parser::stampSpan(Node& node, std::size_t start_offset) {
		node.src_start = start_offset;
		node.src_end = srcOffsetEnd();
		if (node.src_end < node.src_start) node.src_end = node.src_start;
		node.source_text = source_;
	}

	bool Parser::atCommandStart() const {
		if (atEnd()) return false;
		if (tokenIsReservedTerminator(peek())) return false;

		switch (peek().kind) {
		case TokKind::Newline:
		case TokKind::Semi:
		case TokKind::Amp:
		case TokKind::DSemi:
		case TokKind::SemiAmp:
		case TokKind::DSemiAmp:
		case TokKind::RParen:
			return false;
		default:
			return true;
		}
	}

	bool Parser::atFunctionNameParens() const {
		if (peek().kind != TokKind::Word) return false;
		if (peek(1).kind != TokKind::LParen) return false;
		if (peek(2).kind != TokKind::RParen) return false;

		Assignment probe;
		return !tryExtractAssignment(peek(), probe);
	}

	Word Parser::tokenToWord(const Token& t) {
		checkSubstitutions(t, t.segments);

		Word word;
		word.segments = t.segments;
		word.raw = t.text;
		word.loc = t.loc;
		return word;
	}

	// bash parses a `$(...)` or `${ ...; }` body along with the command
	// around it, so a syntax error inside stops that command before it
	// runs. Backquotes are parsed only when they run, and so is a body with
	// aliases in it, which only the lexer had the alias table for.
	static bool isParsedEarly(const WordSegment& segment) {
		if (segment.unterminated || segment.aliased) return false;
		if (segment.kind == WordSegment::Kind::CmdSubst) return !segment.backquoted;
		return segment.kind == WordSegment::Kind::ParamExp && segment.funsub;
	}

	static std::string substitutionCommands(const WordSegment& segment) {
		const bool value_sub = segment.funsub && !segment.text.empty() && segment.text[0] == '|';
		return value_sub ? segment.text.substr(1) : segment.text;
	}

	void Parser::checkSubstitutions(const Token& t, const std::vector<WordSegment>& segments) {
		for (const WordSegment& segment : segments) {
			if (segment.kind == WordSegment::Kind::DoubleQuoted) checkSubstitutions(t, segment.nested);
			if (isParsedEarly(segment)) checkSubstitutionBody(t, segment);
		}
	}

	void Parser::checkSubstitutionBody(const Token& t, const WordSegment& segment) {
		const std::string body = substitutionCommands(segment);
		Lexer lexer(body);
		lexer.lexSubstitutionBody();
		std::vector<Token> tokens = lexer.tokenize();
		if (!lexer.errors().empty()) return;

		Parser inner(std::move(tokens), body);
		inner.parseProgram();
		if (!inner.errors().empty()) reportSubstitutionError(t, segment, inner.errors().front());
	}

	// The body ending inside a command is the closing `)` or `}` coming too
	// early; a stray token is reported with the closer bash was looking
	// for. An error from a substitution nested deeper keeps its wording.
	void Parser::reportSubstitutionError(const Token& t, const WordSegment& segment,
			const ParseError& inner) {
		const std::string closer = segment.funsub ? "}" : ")";
		const std::string& body = segment.text;
		ParseError error;
		error.loc = t.loc;
		error.in_substitution = true;
		if (!inner.in_substitution
				&& inner.message.rfind("syntax error: unexpected end of file", 0) == 0) {
			error.loc.line += static_cast<std::size_t>(std::count(body.begin(), body.end(), '\n'));
			error.message = "syntax error near unexpected token `" + closer + "'";
			errors_.push_back(error);
			return;
		}

		error.loc.line += inner.loc.line - 1;
		error.message = inner.message;
		const bool stray_token = error.message.rfind("syntax error near unexpected token", 0) == 0;
		if (stray_token && !inner.in_substitution) {
			error.message += " while looking for matching `" + closer + "'";
		}

		errors_.push_back(error);
	}

	void Parser::parseTrailingRedirections(std::vector<Redirection>& redirs) {
		Redirection redir;
		while (tryParseRedirection(redir)) redirs.push_back(std::move(redir));
	}

	NodePtr Parser::parseProgram() {
		NodePtr program = parseList(true);
		if (!atEnd() && errors_.empty()) {
			error(peek(), "syntax error near unexpected token `" + tokenSpelling(peek()) + "'");
		}

		return program;
	}

	std::string Parser::tokenSpelling(const Token& token) const {
		return token.kind == TokKind::Newline ? std::string("newline") : token.text;
	}

	NodePtr Parser::parseList(bool top_level) {
		const std::size_t start = srcOffsetHere();
		auto list = arena_.make<List>();
		list->loc = peek().loc;
		skipNewlines();

		while (!atEnd()) {
			auto andor = parseAndOr();
			if (andor == nullptr) break;

			ListItem item;
			item.command = andor;
			const bool had_separator = matchListSeparator(item);
			list->items.push_back(std::move(item));
			if (!had_separator) break;

			skipNewlines();
			if (top_level) recordLineEnd(list->items.size());
		}

		stampSpan(*list, start);
		return list;
	}

	// A compound command needs a command in each of its lists: bash rejects
	// `if then fi`, `while do done` and `{ }` instead of running nothing.
	NodePtr Parser::parseCompoundList() {
		NodePtr list = parseList(false);
		if (static_cast<const List*>(list)->items.empty() && !atEnd()) {
			error(peek(), "syntax error near unexpected token `" + tokenSpelling(peek()) + "'");
		}

		return list;
	}

	void Parser::recordLineEnd(std::size_t complete_items) {
		if (pos_ == 0) return;

		const Token& previous = toks_[pos_ - 1];
		if (previous.kind != TokKind::Newline) return;

		line_ends_.push_back({ complete_items, previous.loc.offset });
	}

	std::size_t Parser::completeCommandsBefore(std::size_t offset) const {
		std::size_t complete = 0;
		for (const LineEnd& line_end : line_ends_) {
			if (line_end.offset >= offset) break;

			complete = line_end.complete_items;
		}

		return complete;
	}

	std::size_t firstSyntaxErrorOffset(const std::vector<LexError>& lex_errors,
	                                   const std::vector<ParseError>& parse_errors) {
		std::size_t first = std::string::npos;
		for (const LexError& error : lex_errors) first = std::min(first, error.loc.offset);
		for (const ParseError& error : parse_errors) first = std::min(first, error.loc.offset);
		return first;
	}

	bool firstSyntaxError(const std::vector<LexError>& lex_errors,
	                      const std::vector<ParseError>& parse_errors, ParseError& out_error) {
		const std::size_t first = firstSyntaxErrorOffset(lex_errors, parse_errors);
		if (first == std::string::npos) return false;

		for (const LexError& error : lex_errors) {
			if (error.loc.offset != first) continue;

			out_error = { error.loc, error.message };
			return true;
		}

		for (const ParseError& error : parse_errors) {
			if (error.loc.offset != first) continue;

			out_error = error;
			return true;
		}

		return false;
	}

	bool firstErrorInSubstitution(const std::vector<LexError>& lex_errors,
	                              const std::vector<ParseError>& parse_errors) {
		ParseError error;
		return firstSyntaxError(lex_errors, parse_errors, error) && error.in_substitution;
	}

	bool followUpSyntaxError(const std::vector<ParseError>& parse_errors, const ParseError& first,
	                         ParseError& out_error) {
		for (std::size_t i = 0; i + 1 < parse_errors.size(); ++i) {
			const ParseError& error = parse_errors[i];
			if (error.loc.offset != first.loc.offset || error.message != first.message) continue;
			if (!parse_errors[i + 1].follows_previous) return false;

			out_error = parse_errors[i + 1];
			return true;
		}

		return false;
	}

	std::size_t discardResumeOffset(const std::string& source,
	                                const std::vector<LexError>& lex_errors,
	                                const std::vector<ParseError>& parse_errors) {
		ParseError error;
		if (!firstSyntaxError(lex_errors, parse_errors, error)) return std::string::npos;
		if (!error.discards_command) return std::string::npos;

		const std::size_t newline = source.find('\n', error.loc.offset);
		return newline == std::string::npos ? source.size() : newline + 1;
	}

	void truncateAtSyntaxError(Node& program, const Parser& parser, std::size_t error_offset) {
		if (error_offset == std::string::npos || program.kind != Node::Kind::List) return;

		List& list = static_cast<List&>(program);
		const std::size_t keep = parser.completeCommandsBefore(error_offset);
		if (keep < list.items.size()) list.items.resize(keep);
	}

	bool Parser::matchListSeparator(ListItem& item) {
		if (match(TokKind::Amp)) {
			item.background = true;
			return true;
		}

		return match(TokKind::Semi) || match(TokKind::Newline);
	}

	NodePtr Parser::parseAndOr() {
		const std::size_t start = srcOffsetHere();
		NodePtr left = parsePipeline();
		if (left == nullptr) return nullptr;

		while (check(TokKind::AndIf) || check(TokKind::OrIf)) {
			const auto op = check(TokKind::AndIf) ? AndOr::Op::AndIf : AndOr::Op::OrIf;
			advance();
			skipNewlines();

			auto right = parsePipeline();
			if (right == nullptr) {
				reportUnexpected();
				break;
			}

			auto andor = arena_.make<AndOr>();
			andor->op = op;
			andor->loc = left->loc;
			andor->left = left;
			andor->right = right;
			andor->src_start = start;
			andor->src_end = srcOffsetEnd();
			left = andor;
		}

		if (left != nullptr && left->src_end == 0) left->src_end = srcOffsetEnd();
		return left;
	}

	// `time` is the keyword when a command follows or when nothing does
	// (`time` alone times a null command); before a redirection it is an
	// ordinary argv[0].
	bool Parser::matchTimePrefix() {
		if (!checkReserved("time")) return false;

		const std::size_t saved = pos_;
		advance();
		if (atCommandStart() || checkReserved("!")) return true;
		if (atListSeparator() || atEnd()) return true;

		pos_ = saved;
		return false;
	}

	bool Parser::matchTimePosixOption() {
		if (!check(TokKind::Word) || peek().text != "-p") return false;

		advance();
		return true;
	}

	NodePtr Parser::makeNullCommand() {
		auto command = arena_.make<SimpleCommand>();
		command->loc = peek().loc;
		stampSpan(*command, srcOffsetHere());
		return command;
	}

	bool Parser::matchTimeDashDash() {
		if (!check(TokKind::Word) || peek().text != "--") return false;

		advance();
		return true;
	}

	// bash's pipeline_command takes any run of `!` (each one toggles the
	// negation, so `! !` cancels out) and `time [-p] [--]`.
	void Parser::matchPipelinePrefixes(PipelinePrefixes& out) {
		for (;;) {
			if (matchReserved("!")) {
				out.bang = !out.bang;
				out.saw_bang = true;
				continue;
			}

			if (!matchTimePrefix()) return;

			out.timed = true;
			if (matchTimePosixOption()) out.time_posix = true;
			matchTimeDashDash();
		}
	}

	// bash takes `!` or `time` right before `;`, a newline or the end of
	// the input as negating resp. timing an empty command.
	bool Parser::atBareListTerminator() const {
		return check(TokKind::Semi) || check(TokKind::Amp) || check(TokKind::Newline) || atEnd();
	}

	NodePtr Parser::parsePipeline() {
		const std::size_t start = srcOffsetHere();
		PipelinePrefixes prefixes;
		matchPipelinePrefixes(prefixes);
		const bool timed = prefixes.timed;
		const bool saw_bang = prefixes.saw_bang;
		const bool bang = prefixes.bang;

		auto first = parseCommand();
		if (first == nullptr && timed && !saw_bang) first = makeNullCommand();
		if (first == nullptr && saw_bang && atBareListTerminator()) first = makeNullCommand();
		if (first == nullptr) {
			if (saw_bang || timed) reportUnexpected();
			return nullptr;
		}

		if (!bang && !timed && !check(TokKind::Pipe) && !check(TokKind::PipeAmp)) {
			return first;
		}

		auto pipe = arena_.make<Pipeline>();
		pipe->bang = bang;
		pipe->timed = timed;
		pipe->time_posix = prefixes.time_posix;
		pipe->loc = first->loc;
		pipe->commands.push_back(first);

		while (check(TokKind::Pipe) || check(TokKind::PipeAmp)) {
			const bool merge_stderr = check(TokKind::PipeAmp);
			advance();
			skipNewlines();

			auto next = parseCommand();
			if (next == nullptr) {
				reportUnexpected();
				break;
			}

			pipe->stderr_to_stdout.push_back(merge_stderr);
			pipe->commands.push_back(next);
		}

		stampSpan(*pipe, start);
		return pipe;
	}

	NodePtr Parser::parseCommand() {
		if (!atCommandStart()) return nullptr;

		if (checkReserved("{"))        return parseBraceGroup();
		if (checkReserved("if"))       return parseIf();
		if (checkReserved("while"))    return parseWhileUntil(false);
		if (checkReserved("until"))    return parseWhileUntil(true);
		if (checkReserved("for"))      return parseFor();
		if (checkReserved("select"))   return parseSelect();
		if (checkReserved("case"))     return parseCase();
		if (checkReserved("[["))       return parseDBracket();
		if (check(TokKind::DArithCmd)) return parseArithCommand();
		if (checkReserved("function")) return parseFunctionKeyword();
		if (checkReserved("coproc"))   return parseCoproc();
		if (check(TokKind::LParen))    return parseSubshell();

		if (atFunctionNameParens()) {
			std::string name = peek().text;
			const SourceLoc loc = peek().loc;
			advance();
			advance();
			advance();
			return parseFunctionRest(std::move(name), loc);
		}

		return parseSimpleCommand();
	}

	static bool isShellName(const std::string& text) {
		if (text.empty() || std::isdigit(static_cast<unsigned char>(text[0]))) return false;

		for (char c : text) {
			if (c != '_' && !std::isalnum(static_cast<unsigned char>(c))) return false;
		}

		return true;
	}

	// A NAME is taken only before a compound command; before a simple
	// command the word is the command's own name, as in bash. Any word
	// will do here; one that is no identifier fails when the coproc runs.
	bool Parser::atCoprocName() const {
		const Token& next = peek(1);
		if (peek().kind != TokKind::Word) return false;
		if (next.kind == TokKind::LParen || next.kind == TokKind::DArithCmd) return true;

		static const char* const kCompoundStarts[] = {
			"{", "if", "while", "until", "for", "select", "case", "[[",
		};
		for (const char* word : kCompoundStarts) {
			if (isReserved(next, word)) return true;
		}

		return false;
	}

	NodePtr Parser::parseCoproc() {
		const std::size_t start = srcOffsetHere();
		auto node = arena_.make<CoprocCommand>();
		node->loc = peek().loc;
		advance();

		if (atCoprocName()) node->name = advance().text;

		node->command = parseCommand();
		if (node->command == nullptr) reportUnexpectedAtLineEnd();

		stampSpan(*node, start);
		return node;
	}

	NodePtr Parser::parseFunctionKeyword() {
		const SourceLoc loc = peek().loc;
		advance();
		if (peek().kind != TokKind::Word) {
			reportUnexpected();
			return nullptr;
		}

		std::string name = peek().text;
		advance();
		if (match(TokKind::LParen)) {
			if (!match(TokKind::RParen)) error(peek(), "expected `)`");
		}

		return parseFunctionRest(std::move(name), loc);
	}

	NodePtr Parser::parseBraceGroup() {
		const std::size_t start = srcOffsetHere();
		const SourceLoc loc = peek().loc;
		const OpenerScope opener(*this, "{", loc.line);
		advance();

		auto body = parseCompoundList();
		expectClosing("}");

		auto group = arena_.make<BraceGroup>();
		group->loc = loc;
		group->body = body;
		parseTrailingRedirections(group->redirs);
		stampSpan(*group, start);
		return group;
	}

	NodePtr Parser::parseSubshell() {
		const std::size_t start = srcOffsetHere();
		const SourceLoc loc = peek().loc;
		const OpenerScope opener(*this, "(", loc.line);
		advance();

		auto body = parseCompoundList();
		expectClosingParen();

		auto subshell = arena_.make<Subshell>();
		subshell->loc = loc;
		subshell->body = body;
		parseTrailingRedirections(subshell->redirs);
		stampSpan(*subshell, start);
		return subshell;
	}

	NodePtr Parser::parseArithCommand() {
		const std::size_t start = srcOffsetHere();
		auto node = arena_.make<ArithCommand>();
		node->loc = peek().loc;
		node->expr = peek().text;
		advance();

		parseTrailingRedirections(node->redirs);
		stampSpan(*node, start);
		return node;
	}

	NodePtr Parser::parseIf() {
		const std::size_t start = srcOffsetHere();
		const SourceLoc loc = peek().loc;
		const OpenerScope opener(*this, "if", loc.line);
		advance();

		auto cond = parseCompoundList();
		expectClosing("then");
		auto then_body = parseCompoundList();

		auto node = arena_.make<IfClause>();
		node->loc = loc;
		node->branches.push_back({ cond, then_body });

		while (matchReserved("elif")) {
			auto elif_cond = parseCompoundList();
			expectClosing("then");
			auto elif_body = parseCompoundList();
			node->branches.push_back({ elif_cond, elif_body });
		}

		if (matchReserved("else")) node->else_body = parseCompoundList();

		expectClosing("fi");
		parseTrailingRedirections(node->redirs);
		stampSpan(*node, start);
		return node;
	}

	NodePtr Parser::parseDoGroup() {
		if (matchReserved("{")) {
			auto body = parseCompoundList();
			expectClosing("}");
			return body;
		}

		if (!matchReserved("do")) {
			reportUnexpected();
			return nullptr;
		}

		auto body = parseCompoundList();
		expectClosing("done");
		return body;
	}

	NodePtr Parser::parseWhileUntil(bool until) {
		const std::size_t start = srcOffsetHere();
		const SourceLoc loc = peek().loc;
		const OpenerScope opener(*this, until ? "until" : "while", loc.line);
		advance();

		auto cond = parseCompoundList();
		auto body = parseDoGroup();

		auto node = arena_.make<WhileClause>();
		node->loc = loc;
		node->until = until;
		node->cond = cond;
		node->body = body;
		parseTrailingRedirections(node->redirs);
		stampSpan(*node, start);
		return node;
	}

	// The end of the `$(...)` or `${...}` at body[i], whose `;` and
	// parentheses (`$(case x in x) esac)`) are not the header's.
	static std::size_t arithForSubstitutionEnd(const std::string& body, std::size_t i) {
		if (body[i + 1] == '(') {
			const std::size_t close = Lexer::commandSubstitutionEnd(body, i + 2);
			return close == std::string::npos ? body.size() : close + 1;
		}

		int depth = 0;
		for (std::size_t k = i + 1; k < body.size(); ++k) {
			if (body[k] == '{') ++depth;
			if (body[k] == '}' && --depth == 0) return k + 1;
		}

		return body.size();
	}

	static bool atArithForSubstitution(const std::string& body, std::size_t i) {
		return body[i] == '$' && i + 1 < body.size() && (body[i + 1] == '(' || body[i + 1] == '{');
	}

	// Splits the raw body of a `for (( init; cond; update ))` header on its
	// top-level semicolons, respecting nested parens and substitutions.
	static std::vector<std::string> splitArithForHeader(const std::string& body) {
		std::vector<std::string> parts;
		std::string part;
		int depth = 0;
		std::size_t i = 0;
		while (i < body.size()) {
			if (atArithForSubstitution(body, i)) {
				const std::size_t end = arithForSubstitutionEnd(body, i);
				part += body.substr(i, end - i);
				i = end;
				continue;
			}

			const char c = body[i++];
			if (c == '(') ++depth;
			else if (c == ')') --depth;

			if (c == ';' && depth == 0) {
				parts.push_back(std::move(part));
				part.clear();
				continue;
			}

			part.push_back(c);
		}

		parts.push_back(std::move(part));
		return parts;
	}

	// Trailing blanks stay, as bash keeps them: `set -x` shows `(( i++  ))`.
	static std::string trimArith(const std::string& text) {
		const std::size_t begin = text.find_first_not_of(" \t");
		if (begin == std::string::npos) return "";

		return text.substr(begin);
	}

	// bash names what is wrong, then shows the whole header.
	void Parser::reportArithForHeader(const Token& header, std::size_t parts) {
		const std::string what = parts < 3
			? "syntax error: arithmetic expression required"
			: "syntax error: `;' unexpected";
		error(header, what + "\nsyntax error: `((" + header.text + "))'");
	}

	NodePtr Parser::parseForArith(std::size_t start, SourceLoc loc) {
		const Token header = peek();
		const std::vector<std::string> parts = splitArithForHeader(header.text);
		advance();
		skipNewlines();
		match(TokKind::Semi);
		skipNewlines();

		auto node = arena_.make<ForClause>();
		node->loc = loc;
		node->is_arith = true;
		if (parts.size() != 3) {
			reportArithForHeader(header, parts.size());
		} else {
			node->arith_init = trimArith(parts[0]);
			node->arith_cond = trimArith(parts[1]);
			node->arith_update = trimArith(parts[2]);
		}

		node->body = parseDoGroup();
		parseTrailingRedirections(node->redirs);
		stampSpan(*node, start);
		return node;
	}

	// Parses the `var [in word...]` header shared by `for var ...` and
	// `select var ...`, up through (but not including) the `do` group.
	// Returns false (with an error already recorded) if there's no
	// variable name to read.
	bool Parser::parseInWordListHeader(std::string& var, bool& has_in,
	                                   std::vector<Word>& items) {
		if (peek().kind != TokKind::Word) {
			reportUnexpected();
			return false;
		}

		var = peek().text;
		advance();
		skipNewlines();

		has_in = matchReserved("in");
		if (has_in) {
			parseInWordList(items);
			return true;
		}

		if (match(TokKind::Semi) || match(TokKind::Newline)) skipNewlines();
		return true;
	}

	void Parser::parseInWordList(std::vector<Word>& items) {
		while (peek().kind == TokKind::Word) items.push_back(tokenToWord(advance()));

		if (!match(TokKind::Semi) && !match(TokKind::Newline)) reportUnexpected();

		skipNewlines();
	}

	NodePtr Parser::parseWordListLoop(std::size_t start, SourceLoc loc, bool is_select) {
		std::string var;
		bool has_in = false;
		std::vector<Word> items;
		if (!parseInWordListHeader(var, has_in, items)) return nullptr;

		auto body = parseDoGroup();

		auto node = arena_.make<ForClause>();
		node->loc = loc;
		node->var = std::move(var);
		node->has_in = has_in;
		node->items = std::move(items);
		node->body = body;
		node->is_select = is_select;
		parseTrailingRedirections(node->redirs);
		stampSpan(*node, start);
		return node;
	}

	NodePtr Parser::parseFor() {
		const std::size_t start = srcOffsetHere();
		const SourceLoc loc = peek().loc;
		const OpenerScope opener(*this, "for", loc.line);
		advance();

		if (check(TokKind::DArithCmd)) return parseForArith(start, loc);
		return parseWordListLoop(start, loc, false);
	}

	NodePtr Parser::parseSelect() {
		const std::size_t start = srcOffsetHere();
		const SourceLoc loc = peek().loc;
		const OpenerScope opener(*this, "select", loc.line);
		advance();

		return parseWordListLoop(start, loc, true);
	}

	NodePtr Parser::parseCase() {
		const std::size_t start = srcOffsetHere();
		const SourceLoc loc = peek().loc;
		const OpenerScope opener(*this, "case", loc.line);
		advance();
		if (peek().kind != TokKind::Word) {
			reportUnexpected();
			return nullptr;
		}

		Word subject = tokenToWord(advance());
		skipNewlines();
		expectClosing("in");
		skipNewlines();

		auto node = arena_.make<CaseClause>();
		node->loc = loc;
		node->subject = std::move(subject);

		while (!atEnd() && !checkReserved("esac")) {
			// After a syntax error the next token can be one that no item
			// starts with (`||` after the pattern `a`); the loop then added
			// empty items until memory ran out.
			if (!check(TokKind::Word) && !check(TokKind::LParen)) break;

			CaseClause::Item item;
			parseCaseItem(item);
			node->items.push_back(std::move(item));
		}

		expectClosing("esac");
		parseTrailingRedirections(node->redirs);
		stampSpan(*node, start);
		return node;
	}

	void Parser::parseCaseItem(CaseClause::Item& item) {
		match(TokKind::LParen);
		while (peek().kind == TokKind::Word) {
			item.patterns.push_back(tokenToWord(advance()));
			if (!match(TokKind::Pipe)) break;
		}

		expectClosingParen();
		skipNewlines();

		const bool has_body = !checkReserved("esac")
			&& !check(TokKind::DSemi)
			&& !check(TokKind::SemiAmp)
			&& !check(TokKind::DSemiAmp);
		if (has_body) item.body = parseList(false);

		const bool terminated = check(TokKind::DSemi) || check(TokKind::SemiAmp)
			|| check(TokKind::DSemiAmp);
		if (!terminated && !checkReserved("esac")) reportUnexpected();

		item.term = matchCaseTerminator();
		skipNewlines();
	}

	CaseClause::Term Parser::matchCaseTerminator() {
		if (match(TokKind::DSemi))    return CaseClause::Term::DSemi;
		if (match(TokKind::SemiAmp))  return CaseClause::Term::SemiAmp;
		if (match(TokKind::DSemiAmp)) return CaseClause::Term::DSemiAmp;
		return CaseClause::Term::DSemi;
	}

	bool Parser::atDBracketEnd() const {
		return isReserved(peek(), "]]");
	}

	DBracketCond::Expr* Parser::parseDBracketExpr() {
		auto left = parseDBracketAnd();
		while (!atDBracketEnd() && check(TokKind::OrIf)) {
			advance();
			auto right = parseDBracketAnd();

			auto expr = arena_.make<DBracketCond::Expr>();
			expr->k = DBracketCond::Expr::K::Or;
			expr->a = left;
			expr->b = right;
			left = expr;
		}

		return left;
	}

	DBracketCond::Expr* Parser::parseDBracketAnd() {
		auto left = parseDBracketUnary();
		while (!atDBracketEnd() && check(TokKind::AndIf)) {
			advance();
			auto right = parseDBracketUnary();

			auto expr = arena_.make<DBracketCond::Expr>();
			expr->k = DBracketCond::Expr::K::And;
			expr->a = left;
			expr->b = right;
			left = expr;
		}

		return left;
	}

	DBracketCond::Expr* Parser::parseDBracketUnary() {
		skipNewlines();
		if (!matchReserved("!")) return parseDBracketPrimary();

		auto inner = parseDBracketUnary();
		auto expr = arena_.make<DBracketCond::Expr>();
		expr->k = DBracketCond::Expr::K::Not;
		expr->a = inner;
		return expr;
	}

	static bool isDBracketUnaryOp(const std::string& text) {
		if (text.size() != 2 || text[0] != '-') return false;

		for (char op : kDBracketUnaryOps) {
			if (op == text[1]) return true;
		}

		return false;
	}

	static bool isDBracketBinaryOp(const std::string& text) {
		return text == "==" || text == "!=" || text == "=" || text == "=~"
		    || text == "-eq" || text == "-ne" || text == "-lt" || text == "-le"
		    || text == "-gt" || text == "-ge"
		    || text == "-ef" || text == "-nt" || text == "-ot";
	}

	static std::string dBracketOpAsString(const Token& token) {
		if (token.kind == TokKind::Less)  return "<";
		if (token.kind == TokKind::Great) return ">";
		if (isLiteralOnlyWord(token)) return token.segments[0].text;
		return {};
	}

	bool Parser::atDBracketUnaryTest() const {
		return isLiteralOnlyWord(peek()) && isDBracketUnaryOp(peek().segments[0].text);
	}

	// As in bash, an unquoted unary operator always takes the next word:
	// `[[ -x == y ]]` tests a file named `==` and then fails on `y`, and
	// `[[ -n ]]` is an error, not a test of the string "-n".
	bool Parser::tryParseDBracketUnary(DBracketCond::Expr& e) {
		if (!atDBracketUnaryTest()) return false;

		const Token& operand = peek(1);
		if (operand.kind != TokKind::Word || isReserved(operand, "]]")) {
			condError("unexpected argument `" + tokenSpelling(operand)
				+ "' to conditional unary operator", operand);
			e.lhs = tokenToWord(advance());
			return true;
		}

		e.op = peek().segments[0].text;
		advance();
		e.lhs = tokenToWord(advance());
		return true;
	}

	// Like bash, newlines may sit between the terms of `[[ ... ]]` but
	// not inside one: a newline between `a` and `==` is an error.
	DBracketCond::Expr* Parser::parseDBracketGroup() {
		advance();
		auto inner = parseDBracketExpr();
		if (atEnd()) {
			error(peek(), "unexpected token `EOF', expected `)'");
			reportEndOfFileAfter();
		} else if (!match(TokKind::RParen)) {
			condError("unexpected token `" + tokenSpelling(peek()) + "', expected `)'", peek());
		}

		skipNewlines();
		return inner;
	}

	DBracketCond::Expr* Parser::parseDBracketPrimary() {
		if (check(TokKind::LParen)) return parseDBracketGroup();

		auto expr = arena_.make<DBracketCond::Expr>();
		expr->k = DBracketCond::Expr::K::Prim;
		if (tryParseDBracketUnary(*expr)) {
			skipNewlines();
			return expr;
		}

		if (!atDBracketOperand()) {
			const bool operator_token = peek().kind != TokKind::Word && !atEnd();
			condError(operator_token ? "unexpected token `" + tokenSpelling(peek())
				+ "' in conditional command" : std::string(), peek());
			return expr;
		}

		expr->lhs = tokenToWord(advance());
		parseDBracketBinaryRest(*expr);
		return expr;
	}

	// What may follow a complete term of `[[ ... ]]`.
	bool Parser::atDBracketTermEnd() const {
		return atEnd() || atDBracketEnd() || check(TokKind::AndIf) || check(TokKind::OrIf)
			|| check(TokKind::RParen) || check(TokKind::Newline);
	}

	bool Parser::atDBracketOperand() const {
		return peek().kind == TokKind::Word && !isReserved(peek(), "]]");
	}

	void Parser::parseDBracketBinaryRest(DBracketCond::Expr& expr) {
		const std::string op_text = dBracketOpAsString(peek());
		const bool is_binary_op = !op_text.empty()
		    && (op_text == "<" || op_text == ">" || isDBracketBinaryOp(op_text))
		    && !isReserved(peek(), "]]");
		if (!is_binary_op) {
			if (!atDBracketTermEnd()) {
				condError("unexpected token `" + tokenSpelling(peek())
					+ "', conditional binary operator expected", peek());
			}

			return;
		}

		expr.op = op_text;
		advance();
		if (!atDBracketOperand()) {
			condError("unexpected argument `" + tokenSpelling(peek())
				+ "' to conditional binary operator", peek());
			return;
		}

		expr.rhs = tokenToWord(advance());
		skipNewlines();
	}

	// bash reports what it expected, if anything, then where it stopped,
	// and quotes the line.
	void Parser::condError(const std::string& detail, const Token& at) {
		const std::string near = "syntax error near `" + tokenSpelling(at) + "'";
		error(at, detail.empty() ? near : detail + "\n" + near);
	}

	NodePtr Parser::parseDBracket() {
		const std::size_t start = srcOffsetHere();
		auto node = arena_.make<DBracketCond>();
		node->loc = peek().loc;
		const OpenerScope opener(*this, "[[", node->loc.line);
		advance();

		const std::size_t errors_before = errors_.size();
		if (atDBracketEnd()) {
			condError("", peek());
		} else {
			node->root = parseDBracketExpr();
		}

		if (errors_.size() == errors_before) reportDBracketLeftover();
		expectClosing("]]");

		parseTrailingRedirections(node->redirs);
		stampSpan(*node, start);
		return node;
	}

	// After a whole expression only `]]` may come.
	void Parser::reportDBracketLeftover() {
		if (atDBracketEnd()) return;

		if (atEnd()) {
			error(peek(), "unexpected EOF while looking for `]]'");
			reportEndOfFileAfter();
			return;
		}

		condError("syntax error in conditional expression: unexpected token `"
			+ tokenSpelling(peek()) + "'", peek());
	}

	// A function body is a compound command; `f() echo hi` is an error.
	bool Parser::atCompoundCommand() const {
		static const char* const kCompoundStarts[] = {
			"{", "if", "while", "until", "for", "select", "case", "[[", nullptr,
		};
		for (int i = 0; kCompoundStarts[i] != nullptr; ++i) {
			if (checkReserved(kCompoundStarts[i])) return true;
		}

		return check(TokKind::DArithCmd) || check(TokKind::LParen);
	}

	NodePtr Parser::parseFunctionRest(std::string name, SourceLoc loc) {
		const std::size_t start = loc.offset;
		skipNewlines();

		auto body = atCompoundCommand() ? parseCommand() : nullptr;
		if (body == nullptr) {
			reportUnexpected();
			return nullptr;
		}

		auto function = arena_.make<FunctionDef>();
		function->loc = loc;
		function->name = std::move(name);
		function->body = body;
		stampSpan(*function, start);
		captureFunctionBodyText(*function);
		return function;
	}

	void Parser::captureFunctionBodyText(FunctionDef& function) const {
		if (function.body == nullptr) return;
		if (source_ == nullptr || source_->empty()) return;

		const std::size_t body_start = function.body->src_start;
		const std::size_t body_end = function.body->src_end;
		if (body_end <= body_start || body_end > source_->size()) return;

		function.body_text = source_->substr(body_start, body_end - body_start);
	}

	// The length of the `=` or `+=` right after the key's `]`, or 0.
	static std::size_t keyedOperatorLength(const std::string& text, std::size_t close) {
		if (text.compare(close + 1, 1, "=") == 0) return 1;
		if (text.compare(close + 1, 2, "+=") == 0) return 2;
		return 0;
	}

	static bool findKeyClose(const Word& word, std::size_t& out_seg, std::size_t& out_pos) {
		for (std::size_t k = 0; k < word.segments.size(); ++k) {
			const WordSegment& segment = word.segments[k];
			if (segment.kind != WordSegment::Kind::Literal) continue;

			const std::size_t close = segment.text.find(']', k == 0 ? 1 : 0);
			if (close == std::string::npos) continue;
			if (keyedOperatorLength(segment.text, close) == 0) return false;

			out_seg = k;
			out_pos = close;
			return true;
		}

		return false;
	}

	static void appendKeySegments(const Word& word, std::size_t close_seg, std::size_t close_pos,
	                              Word& out_key) {
		for (std::size_t k = 0; k <= close_seg; ++k) {
			const WordSegment& segment = word.segments[k];
			if (segment.kind != WordSegment::Kind::Literal) {
				out_key.segments.push_back(segment);
				continue;
			}

			const std::size_t from = (k == 0) ? 1 : 0;
			const std::size_t to = (k == close_seg) ? close_pos : segment.text.size();
			if (to > from) appendLiteralSegment(out_key, segment.text.substr(from, to - from));
		}
	}

	static bool tryParseKeyedArrayItem(const Word& word, Assignment::Keyed& item) {
		if (word.raw.empty() || word.raw[0] != '[') return false;
		if (word.segments.empty()) return false;
		if (word.segments[0].kind != WordSegment::Kind::Literal) return false;

		std::size_t close_seg = 0;
		std::size_t close_pos = 0;
		if (!findKeyClose(word, close_seg, close_pos)) return false;

		appendKeySegments(word, close_seg, close_pos, item.key);
		item.has_key = true;

		const std::string& close_text = word.segments[close_seg].text;
		const std::size_t op_length = keyedOperatorLength(close_text, close_pos);
		item.append = op_length == 2;
		appendLiteralSegment(item.value, close_text.substr(close_pos + 1 + op_length));
		for (std::size_t k = close_seg + 1; k < word.segments.size(); ++k) {
			item.value.segments.push_back(word.segments[k]);
		}

		item.value.raw = word.raw;
		return true;
	}

	void Parser::parseArrayLiteralItem(Assignment& a) {
		Word word = tokenToWord(advance());

		Assignment::Keyed keyed;
		if (tryParseKeyedArrayItem(word, keyed)) {
			a.keyed_items.push_back(std::move(keyed));
			return;
		}

		Assignment::Keyed unkeyed;
		unkeyed.value = std::move(word);
		a.keyed_items.push_back(std::move(unkeyed));
	}

	void Parser::parseArrayLiteralBody(Assignment& a) {
		a.is_array = true;
		skipNewlines();

		while (!atEnd() && peek().kind != TokKind::RParen) {
			if (peek().kind == TokKind::Newline) {
				advance();
				continue;
			}

			if (peek().kind != TokKind::Word) break;

			parseArrayLiteralItem(a);
		}

		if (!match(TokKind::RParen)) reportUnclosedArrayLiteral();
	}

	static bool isEmptyScalarAssignmentSlot(const Assignment& a) {
		return a.value.segments.empty() && !a.has_subscript;
	}

	static bool followsWithoutBlank(const Token& before, const Token& next) {
		return next.kind == TokKind::Word && next.loc.offset == before.loc.offset + before.text.size();
	}

	bool Parser::tryConsumeLeadingAssignment(SimpleCommand& cmd) {
		Assignment assignment;
		if (!tryExtractAssignment(peek(), assignment)) return false;

		checkSubstitutions(peek(), peek().segments);
		advance();
		const bool empty_slot = assignment.value.segments.empty();
		if (empty_slot && peek().kind == TokKind::LParen) {
			const std::size_t open = peek().loc.offset;
			advance();
			parseArrayLiteralBody(assignment);
			const bool glued = followsWithoutBlank(toks_[pos_ - 1], peek());
			if (glued) takeParenthesizedValue(assignment, open);
		}

		cmd.assignments.push_back(std::move(assignment));
		return true;
	}

	// `a=(4*3)/2`: with text right after the `)`, bash's word is no array
	// but a value that starts with the parentheses.
	void Parser::takeParenthesizedValue(Assignment& assignment, std::size_t open) {
		const Token& rest = advance();
		const std::size_t end = rest.loc.offset + rest.text.size();
		if (source_ == nullptr || end > source_->size()) return;

		WordSegment literal;
		literal.kind = WordSegment::Kind::Literal;
		literal.text = source_->substr(open, end - open);
		assignment.value.raw = literal.text;
		assignment.value.segments = { literal };
		assignment.is_array = false;
		assignment.keyed_items.clear();
	}

	bool Parser::parseLoneArrayAssignment(Assignment& out) {
		SimpleCommand cmd;
		if (!tryConsumeLeadingAssignment(cmd)) return false;
		if (!atEnd() || !errors_.empty() || !cmd.assignments[0].is_array) return false;

		out = std::move(cmd.assignments[0]);
		return true;
	}

	static bool isDeclarationCommandWord(const Word& word) {
		static const char* const kDeclarationBuiltins[] = {
			"local", "declare", "typeset", "export", "readonly",
		};

		if (word.segments.size() != 1) return false;
		if (word.segments[0].kind != WordSegment::Kind::Literal) return false;

		for (const char* name : kDeclarationBuiltins) {
			if (word.segments[0].text == name) return true;
		}

		return false;
	}

	// bash's parser lets the words after `eval` and `let` hold `name=(...)`
	// too, though only the declaration builtins expand them as assignments.
	static bool takesCompoundWords(const Word& word) {
		if (word.segments.size() != 1) return false;
		if (word.segments[0].kind != WordSegment::Kind::Literal) return false;

		const std::string& name = word.segments[0].text;
		return name == "eval" || name == "let";
	}

	std::string Parser::compoundTextFrom(std::size_t first_token) const {
		std::string text = toks_[first_token].text + "(";
		bool first_item = true;
		for (std::size_t k = first_token + 2; k + 1 < pos_; ++k) {
			if (toks_[k].kind != TokKind::Word) continue;

			if (!first_item) text.push_back(' ');
			text += toks_[k].text;
			first_item = false;
		}

		return text + ")";
	}

	bool Parser::tryConsumeDeclarationArg(SimpleCommand& cmd) {
		DeclarationArg arg;
		if (!tryExtractAssignment(peek(), arg.assignment)) return false;

		const std::size_t first_token = pos_;
		arg.word_index = cmd.words.size();
		cmd.words.push_back(tokenToWord(advance()));
		if (isEmptyScalarAssignmentSlot(arg.assignment) && peek().kind == TokKind::LParen) {
			advance();
			parseArrayLiteralBody(arg.assignment);
			arg.compound_text = compoundTextFrom(first_token);
		}

		cmd.declaration_args.push_back(std::move(arg));
		return true;
	}

	bool Parser::tryConsumeCompoundWord(SimpleCommand& cmd) {
		Assignment assignment;
		if (!tryExtractAssignment(peek(), assignment)) return false;
		if (!isEmptyScalarAssignmentSlot(assignment)) return false;
		if (pos_ + 1 >= toks_.size() || toks_[pos_ + 1].kind != TokKind::LParen) return false;
		if (!tryConsumeDeclarationArg(cmd)) return false;

		DeclarationArg& arg = cmd.declaration_args.back();
		arg.expands_items = true;
		if (followsWithoutBlank(toks_[pos_ - 1], peek())) arg.trailing = tokenToWord(advance());
		return true;
	}

	NodePtr Parser::parseSimpleCommand() {
		const std::size_t start = srcOffsetHere();
		auto cmd = arena_.make<SimpleCommand>();
		cmd->loc = peek().loc;
		bool seen_word = false;
		bool declaration = false;
		bool compound_words = false;

		while (!atEnd()) {
			if (atRedirOp() || peek().kind == TokKind::IoNumber) {
				Redirection redir;
				if (!tryParseRedirection(redir)) break;

				cmd->redirs.push_back(std::move(redir));
				continue;
			}

			if (peek().kind != TokKind::Word) break;
			if (!seen_word && tryConsumeLeadingAssignment(*cmd)) continue;
			if (declaration && tryConsumeDeclarationArg(*cmd)) continue;
			if (compound_words && tryConsumeCompoundWord(*cmd)) continue;

			cmd->words.push_back(tokenToWord(advance()));
			if (!seen_word) declaration = isDeclarationCommandWord(cmd->words.back());
			if (!seen_word) compound_words = takesCompoundWords(cmd->words.back());
			seen_word = true;
		}

		if (cmd->words.empty() && cmd->assignments.empty() && cmd->redirs.empty()) {
			return nullptr;
		}

		stampSpan(*cmd, start);
		return cmd;
	}

	static std::size_t scanAssignmentNameLength(const std::string& text) {
		if (text.empty()) return 0;

		const unsigned char first = static_cast<unsigned char>(text[0]);
		if (!(std::isalpha(first) || first == '_')) return 0;

		std::size_t length = 1;
		while (length < text.size()
		       && (std::isalnum(static_cast<unsigned char>(text[length])) || text[length] == '_'))
		{
			++length;
		}

		return length;
	}

	// The `]` that closes the subscript: `a[b[c]d]=e` nests.
	static bool findSubscriptCloseBracket(const Token& token, SubscriptSpan& span) {
		int depth = 1;
		for (std::size_t k = span.open_seg; k < token.segments.size(); ++k) {
			const auto& segment = token.segments[k];
			if (segment.kind != WordSegment::Kind::Literal) continue;

			const std::size_t from = (k == span.open_seg) ? span.open_pos : 0;
			for (std::size_t i = from; i < segment.text.size(); ++i) {
				if (segment.text[i] == '[') ++depth;
				else if (segment.text[i] == ']' && --depth == 0) {
					span.close_seg = k;
					span.close_pos = i;
					return true;
				}
			}
		}

		return false;
	}

	static std::size_t assignOpLengthAt(const std::string& text, std::size_t at) {
		if (at >= text.size()) return 0;
		if (text[at] == '=') return 1;
		if (text[at] == '+' && at + 1 < text.size() && text[at + 1] == '=') return 2;
		return 0;
	}

	static std::size_t subscriptAssignOpLen(const Token& token, const SubscriptSpan& span) {
		const std::string& close_text = token.segments[span.close_seg].text;
		if (span.close_pos + 1 < close_text.size()) {
			return assignOpLengthAt(close_text, span.close_pos + 1);
		}

		if (span.close_seg + 1 >= token.segments.size()) return 0;

		const auto& next = token.segments[span.close_seg + 1];
		if (next.kind != WordSegment::Kind::Literal) return 0;
		return assignOpLengthAt(next.text, 0);
	}

	static void buildSubscriptWord(const Token& token, const SubscriptSpan& span,
	                               Word& out_subscript) {
		for (std::size_t k = span.open_seg; k <= span.close_seg; ++k) {
			const auto& segment = token.segments[k];
			const bool literal = segment.kind == WordSegment::Kind::Literal;

			if (k == span.open_seg && literal) {
				const std::size_t length = (k == span.close_seg)
					? span.close_pos - span.open_pos
					: std::string::npos;
				appendLiteralSegment(out_subscript, segment.text.substr(span.open_pos, length));
				continue;
			}

			if (k == span.close_seg && literal) {
				appendLiteralSegment(out_subscript, segment.text.substr(0, span.close_pos));
				continue;
			}

			out_subscript.segments.push_back(segment);
		}
	}

	static void appendSegmentsFrom(const Token& token, std::size_t first, Word& out) {
		for (std::size_t k = first; k < token.segments.size(); ++k) {
			out.segments.push_back(token.segments[k]);
		}
	}

	static void buildValueWordAfterSubscript(const Token& token, const SubscriptSpan& span,
	                                         std::size_t op_len, Word& out_value) {
		const std::string& close_text = token.segments[span.close_seg].text;
		if (span.close_pos + 1 < close_text.size()) {
			appendLiteralSegment(out_value, close_text.substr(span.close_pos + 1 + op_len));
			appendSegmentsFrom(token, span.close_seg + 1, out_value);
			return;
		}

		const auto& next = token.segments[span.close_seg + 1];
		appendLiteralSegment(out_value, next.text.substr(op_len));
		appendSegmentsFrom(token, span.close_seg + 2, out_value);
	}

	static void buildSimpleAssignmentValue(const Token& token, std::size_t name_end,
	                                       Assignment& out) {
		const std::string& text = token.segments[0].text;
		if (name_end + 1 < text.size()) appendLiteralSegment(out.value, text.substr(name_end + 1));
		appendSegmentsFrom(token, 1, out.value);

		const std::size_t equals = token.text.find('=');
		out.value.raw = (equals == std::string::npos)
			? std::string()
			: token.text.substr(equals + 1);
	}

	static bool tryExtractSubscriptAssignment(const Token& token, std::size_t name_end,
	                                          Assignment& out) {
		SubscriptSpan span;
		span.open_seg = 0;
		span.open_pos = name_end + 1;
		if (!findSubscriptCloseBracket(token, span)) return false;

		const std::size_t op_len = subscriptAssignOpLen(token, span);
		if (op_len == 0) return false;

		out.has_subscript = true;
		out.append = (op_len == 2);
		out.subscript.loc = token.loc;
		buildSubscriptWord(token, span, out.subscript);
		buildValueWordAfterSubscript(token, span, op_len, out.value);

		const std::string marker = (op_len == 2) ? "]+=" : "]=";
		const std::size_t equals = token.text.find(marker);
		out.value.raw = (equals == std::string::npos)
			? std::string()
			: token.text.substr(equals + marker.size());
		if (equals != std::string::npos && equals > name_end) {
			out.subscript.raw = token.text.substr(name_end + 1, equals - name_end - 1);
		}

		return true;
	}

	bool Parser::tryExtractAssignment(const Token& t, Assignment& out) const {
		if (t.kind != TokKind::Word || t.segments.empty()) return false;

		const auto& first = t.segments[0];
		if (first.kind != WordSegment::Kind::Literal) return false;

		const std::string& text = first.text;
		const std::size_t name_end = scanAssignmentNameLength(text);
		if (name_end == 0) return false;

		out.name = text.substr(0, name_end);
		out.loc = t.loc;
		out.value.loc = t.loc;

		// `+=` is the longer operator, so the append form is tried first.
		if (name_end + 1 < text.size() && text[name_end] == '+' && text[name_end + 1] == '=') {
			out.append = true;
			// The value builder peels everything past its `=` position, so
			// pointing it one past the `+` yields the text after `+=`.
			buildSimpleAssignmentValue(t, name_end + 1, out);
			return true;
		}

		if (name_end < text.size() && text[name_end] == '=') {
			buildSimpleAssignmentValue(t, name_end, out);
			return true;
		}

		if (name_end >= text.size() || text[name_end] != '[') return false;
		return tryExtractSubscriptAssignment(t, name_end, out);
	}

	bool Parser::tryParseRedirection(Redirection& out) {
		const std::size_t saved = pos_;
		int fd = -1;
		std::string fd_variable;
		if (peek().kind == TokKind::IoNumber) {
			const std::string& text = peek().text;
			if (text.front() == '{') fd_variable = text.substr(1, text.size() - 2);
			else if (!parseInt(text, fd)) fd = -1;
			advance();
		}

		if (!atRedirOp()) {
			pos_ = saved;
			return false;
		}

		const TokKind kind = peek().kind;
		out.op = redirOpForToken(kind);
		out.fd = fd;
		out.fd_variable = std::move(fd_variable);
		advance();
		if (peek().kind != TokKind::Word) {
			reportUnexpectedAtLineEnd();
			return false;
		}

		const Token& target = peek();
		out.target = tokenToWord(target);
		if (kind == TokKind::DLess || kind == TokKind::DLessDash) {
			out.heredoc_body = target.heredoc_body;
			out.heredoc_quoted = target.heredoc_quoted;
			out.heredoc_eof_line = target.heredoc_eof_line;
			out.heredoc_start_line = target.heredoc_start_line;
		}

		advance();
		return true;
	}

}  // namespace wbsh
