#include "jq_parser.h"

#include <algorithm>
#include <cstring>
#include <utility>

#include "jq_lexer.h"
#include "jq_natives.h"
#include "jq_ops.h"

namespace wbsh::jq_detail {

	Node* Program::addNode(Op op) {
		nodes_.emplace_back();
		nodes_.back().op = op;
		return &nodes_.back();
	}

	Function* Program::addFunction(const std::string& name) {
		functions_.emplace_back();
		functions_.back().name = name;
		return &functions_.back();
	}

	Pattern* Program::addPattern(Pattern::Shape shape) {
		patterns_.emplace_back();
		patterns_.back().shape = shape;
		return &patterns_.back();
	}

	Binding* Program::addBinding() {
		bindings_.emplace_back();
		return &bindings_.back();
	}

	struct SpecialForm {
		const char* name;
		std::size_t arity;
		Special special;
	};

	static const SpecialForm kSpecialForms[] = {
		{ "empty", 0, Special::Empty },
		{ "path", 1, Special::Path },
		{ "getpath", 1, Special::GetPath },
		{ "range", 2, Special::Range },
		{ "select", 1, Special::Select },
		{ "halt", 0, Special::Halt },
		{ "halt_error", 1, Special::HaltError },
	};

	struct BinaryOperator {
		const char* text;
		int level;
		Op op;
		Binary binary;
	};

	// From loose to tight. A level is right associative, left associative or
	// does not chain at all; see parseBinary.
	static const int kPipeLevel = 0;
	static const int kCommaLevel = 1;
	static const int kAlternativeLevel = 2;
	static const int kAssignLevel = 3;
	static const int kCompareLevel = 6;
	static const int kAddLevel = 7;
	static const int kTightest = 8;

	static const BinaryOperator kBinaryOperators[] = {
		{ "|", kPipeLevel, Op::Pipe, Binary::Add },
		{ ",", kCommaLevel, Op::Comma, Binary::Add },
		{ "//", kAlternativeLevel, Op::Alternative, Binary::Add },
		{ "=", kAssignLevel, Op::Assign, Binary::Add },
		{ "|=", kAssignLevel, Op::Modify, Binary::Add },
		{ "//=", kAssignLevel, Op::UpdateAlternative, Binary::Add },
		{ "+=", kAssignLevel, Op::UpdateBinary, Binary::Add },
		{ "-=", kAssignLevel, Op::UpdateBinary, Binary::Subtract },
		{ "*=", kAssignLevel, Op::UpdateBinary, Binary::Multiply },
		{ "/=", kAssignLevel, Op::UpdateBinary, Binary::Divide },
		{ "%=", kAssignLevel, Op::UpdateBinary, Binary::Modulo },
		{ "or", 4, Op::Or, Binary::Add },
		{ "and", 5, Op::And, Binary::Add },
		{ "==", kCompareLevel, Op::Binary, Binary::Equal },
		{ "!=", kCompareLevel, Op::Binary, Binary::NotEqual },
		{ "<", kCompareLevel, Op::Binary, Binary::Less },
		{ "<=", kCompareLevel, Op::Binary, Binary::LessEqual },
		{ ">", kCompareLevel, Op::Binary, Binary::Greater },
		{ ">=", kCompareLevel, Op::Binary, Binary::GreaterEqual },
		{ "+", kAddLevel, Op::Binary, Binary::Add },
		{ "-", kAddLevel, Op::Binary, Binary::Subtract },
		{ "*", kTightest, Op::Binary, Binary::Multiply },
		{ "/", kTightest, Op::Binary, Binary::Divide },
		{ "%", kTightest, Op::Binary, Binary::Modulo },
	};

	static std::string tokenLabel(const Token& token) {
		switch (token.kind) {
			case TokenKind::End:
				return "end of file";
			case TokenKind::Invalid:
				return "INVALID_CHARACTER";
			case TokenKind::Name:
				return "IDENT";
			case TokenKind::Field:
				return "FIELD";
			case TokenKind::Variable:
				return "BINDING";
			case TokenKind::Format:
				return "FORMAT";
			case TokenKind::Number:
				return "LITERAL";
			case TokenKind::Quote:
				return "QQSTRING_START";
			case TokenKind::StringText:
				return "QQSTRING_TEXT";
			case TokenKind::OpenInterpolation:
				return "QQSTRING_INTERP_START";
			case TokenKind::CloseInterpolation:
				return "QQSTRING_INTERP_END";
			case TokenKind::EndQuote:
				return "QQSTRING_END";
			default:
				return token.text.size() == 1 ? "'" + token.text + "'" : token.text;
		}
	}

	class Parser {
	public:
		Parser(Program& program, const Source& source, const Names& globals, ModuleLoader* loader)
			: program_(program), source_(source), loader_(loader), names_(globals) {
			tokens_ = tokenize(source.text, lexer_error_);
			first_own_name_ = names_.size();
		}

		Compiled run() {
			if (!lexer_error_.empty()) report(lexer_error_, 0);

			parseModuleLine();
			while (isKeyword("import") || isKeyword("include")) parseImport();

			first_own_name_ = names_.size();
			while (isKeyword("def")) parseDefinition();

			if (!isEnd()) result_.main = parsePipe();
			if (!isEnd()) syntaxError("end of file");
			finish();
			return std::move(result_);
		}

	private:
		void finish() {
			for (std::size_t i = first_own_name_; i < names_.size(); ++i) {
				result_.definitions.push_back(names_[i]);
			}

			if (!syntax_failed_) {
				result_.errors.insert(result_.errors.end(), undefined_.begin(), undefined_.end());
			}
		}

		// ---- tokens ----

		const Token& current() const { return tokens_[at_]; }

		bool isEnd() const { return current().kind == TokenKind::End; }

		bool isKind(TokenKind kind) const { return current().kind == kind; }

		bool isOperator(const char* text) const {
			return isKind(TokenKind::Operator) && current().text == text;
		}

		bool isKeyword(const char* text) const {
			return isKind(TokenKind::Keyword) && current().text == text;
		}

		Token take() {
			const Token token = current();
			if (!isEnd()) ++at_;
			return token;
		}

		bool accept(const char* text) {
			if (!isOperator(text) && !isKeyword(text)) return false;

			++at_;
			return true;
		}

		void expect(const char* text) {
			if (!accept(text)) syntaxError(std::strlen(text) == 1 ? "'" + std::string(text) + "'" : text);
		}

		std::string expectKind(TokenKind kind) {
			if (isKind(kind)) return take().text;

			Token wanted;
			wanted.kind = kind;
			syntaxError(tokenLabel(wanted));
			return "";
		}

		// ---- errors ----

		std::string located(const std::string& message, std::size_t offset) const {
			const std::string& text = source_.text;
			const std::size_t at = (std::min)(offset, text.size());
			const std::size_t newline = at == 0 ? std::string::npos : text.rfind('\n', at - 1);
			const std::size_t start = newline == std::string::npos ? 0 : newline + 1;
			const std::size_t end = (std::min)(text.find('\n', start), text.size());
			return message + " at " + source_.name + ", line " + std::to_string(lineOf(offset)) + ":\n"
				+ text.substr(start, end - start);
		}

		std::size_t lineOf(std::size_t offset) const {
			const auto end = source_.text.begin()
				+ static_cast<std::ptrdiff_t>((std::min)(offset, source_.text.size()));
			return static_cast<std::size_t>(std::count(source_.text.begin(), end, '\n')) + 1;
		}

		void report(const std::string& message, std::size_t offset) {
			if (syntax_failed_) return;
			result_.errors.push_back("jq: error: " + located(message, offset));
		}

		// Ends the parse: every later token reads as the end of the source.
		Node* syntaxError(const std::string& expected = "", const char* hint = nullptr) {
			if (syntax_failed_) return program_.addNode(Op::Identity);

			std::string message = "syntax error, unexpected " + tokenLabel(current());
			if (!expected.empty()) message += ", expecting " + expected;
			report(message + " (Unix shell quoting issues?)", current().offset);
			if (hint != nullptr) report(hint, current().offset);

			syntax_failed_ = true;
			at_ = tokens_.size() - 1;
			return program_.addNode(Op::Identity);
		}

		// ---- modules ----

		Value parseMetadata() {
			const std::size_t offset = current().offset;
			const Node* node = parsePipe();
			if (node->op != Op::Constant) {
				report("Module metadata must be constant", offset);
				return Value();
			}

			if (!node->value.is(Kind::Object)) report("Module metadata must be an object", offset);
			return node->value;
		}

		void parseModuleLine() {
			if (!accept("module")) return;

			result_.metadata = parseMetadata();
			expect(";");
		}

		void parseImport() {
			Import import;
			const bool include = take().text == "include";
			const std::size_t offset = current().offset;
			const Node* path = isKind(TokenKind::Quote) || isKind(TokenKind::Format)
				? parseString() : syntaxError("QQSTRING_START");
			if (path->op == Op::Constant && path->value.is(Kind::String)) import.path = path->value.text();
			else report("Import path must be constant", offset);

			if (!include) {
				expect("as");
				import.is_data = isKind(TokenKind::Variable);
				import.alias = import.is_data ? take().text : expectKind(TokenKind::Name);
			}

			if (!isOperator(";")) import.metadata = parseMetadata();
			expect(";");
			loadImport(import);
		}

		void loadImport(const Import& import) {
			result_.imports.push_back(import);
			if (loader_ == nullptr || !result_.errors.empty()) return;

			const int errors = loader_->load(import, source_.origin, names_);
			for (int i = 0; i < errors; ++i) result_.errors.emplace_back();
		}

		// ---- names ----

		const Name* findName(Name::Kind kind, const std::string& name) const {
			for (auto at = names_.rbegin(); at != names_.rend(); ++at) {
				if (at->kind == kind && at->name == name) return &*at;
			}

			return nullptr;
		}

		const Name* findCallable(const std::string& name, std::size_t arity) const {
			for (auto at = names_.rbegin(); at != names_.rend(); ++at) {
				const bool callable = at->kind == Name::Kind::Function || at->kind == Name::Kind::Parameter;
				if (callable && at->arity == arity && at->name == name) return &*at;
			}

			return nullptr;
		}

		const Name* findVariable(const std::string& name) const {
			for (auto at = names_.rbegin(); at != names_.rend(); ++at) {
				const bool variable = at->kind == Name::Kind::Variable || at->kind == Name::Kind::Constant;
				if (variable && at->name == name) return &*at;
			}

			return nullptr;
		}

		// Names that stand for a scope of their own at run time.
		void enterScope(Name::Kind kind, const std::string& name) {
			++depth_;
			Name entry;
			entry.kind = kind;
			entry.name = name;
			entry.depth = depth_;
			names_.push_back(entry);
		}

		void leaveScopes(std::size_t names, std::size_t depth) {
			names_.resize(names);
			depth_ = depth;
		}

		std::size_t hopsTo(const Name& name) const {
			return depth_ - name.depth;
		}

		// ---- how many values a node gives ----

		static Outputs most(const std::vector<const Node*>& kids) {
			Outputs outputs = Outputs::AtMostOne;
			for (const Node* kid : kids) {
				if (kid != nullptr) outputs = (std::max)(outputs, kid->outputs);
			}

			return outputs;
		}

		Node* make(Op op, std::vector<const Node*> kids) {
			Node* node = program_.addNode(op);
			node->outputs = most(kids);
			node->kids = std::move(kids);
			return node;
		}

		Node* constant(Value value) {
			Node* node = program_.addNode(Op::Constant);
			node->value = std::move(value);
			return node;
		}

		// ---- definitions ----

		void parseParameters(std::vector<std::string>& parameters, std::vector<bool>& by_value) {
			do {
				by_value.push_back(isKind(TokenKind::Variable));
				parameters.push_back(by_value.back() ? take().text : expectKind(TokenKind::Name));
			} while (accept(";"));

			expect(")");
		}

		void parseDefinition() {
			expect("def");
			const std::string name = isKind(TokenKind::Keyword) ? "" : expectKind(TokenKind::Name);

			std::vector<bool> by_value;
			Function* function = program_.addFunction(name);
			if (accept("(")) parseParameters(function->parameters, by_value);
			expect(":");

			function->depth = depth_;
			Name entry;
			entry.name = name;
			entry.arity = function->parameters.size();
			entry.depth = depth_;
			entry.function = function;
			names_.push_back(entry);

			function->body = parseBody(*function, by_value);
			function->outputs = function->body->outputs;
			expect(";");
		}

		void enterParameters(const Function& function) {
			if (function.parameters.empty()) return;

			++depth_;
			for (std::size_t i = 0; i < function.parameters.size(); ++i) {
				Name entry;
				entry.kind = Name::Kind::Parameter;
				entry.name = function.parameters[i];
				entry.depth = depth_;
				entry.parameter = i;
				names_.push_back(entry);
			}
		}

		// `def f($a): body` is `def f(a): a as $a | body`.
		const Node* parseBody(const Function& function, const std::vector<bool>& by_value) {
			const std::size_t names = names_.size();
			const std::size_t depth = depth_;
			enterParameters(function);

			std::vector<Node*> binds;
			for (std::size_t i = 0; i < by_value.size(); ++i) {
				if (!by_value[i]) continue;

				const Node* source = parameterCall(*findCallable(function.parameters[i], 0));
				binds.push_back(bindOne(source, function.parameters[i]));
			}

			const Node* body = parsePipe();
			for (auto bind = binds.rbegin(); bind != binds.rend(); ++bind) {
				(*bind)->kids.push_back(body);
				(*bind)->outputs = most((*bind)->kids);
				body = *bind;
			}

			leaveScopes(names, depth);
			return body;
		}

		Node* bindOne(const Node* source, const std::string& variable) {
			Binding* binding = program_.addBinding();
			binding->variables.push_back(variable);
			binding->alternatives.push_back(program_.addPattern(Pattern::Shape::Variable));
			binding->alternatives[0]->target.slot = 0;

			Node* node = program_.addNode(Op::Bind);
			node->binding = binding;
			node->kids.push_back(source);
			enterScope(Name::Kind::Variable, variable);
			return node;
		}

		// ---- expressions ----

		const Node* parsePipe() {
			if (!isKeyword("def")) return parseBinary(kPipeLevel);

			const std::size_t names = names_.size();
			parseDefinition();
			const Node* body = parsePipe();
			names_.resize(names);
			return body;
		}

		const BinaryOperator* binaryAt(int level) const {
			if (!isKind(TokenKind::Operator) && !isKind(TokenKind::Keyword)) return nullptr;

			for (const BinaryOperator& op : kBinaryOperators) {
				if (op.level == level && current().text == op.text) return &op;
			}

			return nullptr;
		}

		static bool isRightAssociative(int level) {
			return level == kPipeLevel || level == kAlternativeLevel;
		}

		static bool chains(int level) {
			return level != kAssignLevel && level != kCompareLevel;
		}

		// A form such as `. as $x | ...` or `def f: ...; ...` can stand on the
		// right of any operator and then takes everything that follows.
		const Node* parseOperand(int level) {
			if (isKeyword("def")) return parsePipe();
			return level > kTightest ? parsePostfix() : parseBinary(level);
		}

		const Node* parseBinary(int level) {
			const Node* left = parseOperand(level + 1);
			while (const BinaryOperator* op = binaryAt(level)) {
				++at_;
				const Node* right = parseOperand(isRightAssociative(level) ? level : level + 1);
				left = combine(*op, left, right);
				if (!chains(level) && binaryAt(level) != nullptr) return syntaxError();
			}

			return left;
		}

		const Node* combine(const BinaryOperator& op, const Node* left, const Node* right) {
			const bool constants = left->op == Op::Constant && right->op == Op::Constant;
			if (op.op == Op::Binary && constants) {
				const Value value = applyBinary(op.binary, left->value, right->value);
				if (!value.is(Kind::Error)) return constant(value);
			}

			Node* node = make(op.op, { left, right });
			node->binary = op.binary;
			if (op.op == Op::Comma || op.op == Op::Alternative) node->outputs = Outputs::Any;
			if (op.op == Op::Assign || op.op == Op::UpdateBinary || op.op == Op::UpdateAlternative) {
				node->outputs = right->outputs;
			}

			if (op.op == Op::Modify) node->outputs = Outputs::AtMostOne;
			return node;
		}

		const Node* parsePostfix() {
			const Node* node = accept("-") ? make(Op::Negate, { parseBinary(kTightest) }) : parseTerm();
			if (isKeyword("as")) return parseBind(node);

			while (accept("?")) node = make(Op::Try, { node, nullptr });
			return node;
		}

		const Node* parseTerm() {
			const Node* node = parsePrimary();
			while (!isEnd()) {
				const Node* longer = parseSuffix(node);
				if (longer == nullptr) break;
				node = longer;
			}

			return node;
		}

		const Node* indexed(const Node* object, const Node* key) {
			Node* node = make(Op::Index, { object, key });
			node->optional = accept("?");
			return node;
		}

		const Node* parseSuffix(const Node* node) {
			if (isKind(TokenKind::Field)) return indexed(node, constant(Value::string(take().text)));

			if (isOperator(".")) {
				const TokenKind next = tokens_[at_ + 1].kind;
				const bool bracket = next == TokenKind::Operator && tokens_[at_ + 1].text == "[";
				if (next != TokenKind::Quote && next != TokenKind::Format && !bracket) return nullptr;

				++at_;
				if (!bracket) return indexed(node, parseString());
			}

			return accept("[") ? parseBracket(node) : nullptr;
		}

		const Node* parseBracket(const Node* object) {
			if (accept("]")) {
				Node* node = make(Op::Iterate, { object });
				node->outputs = Outputs::Any;
				node->optional = accept("?");
				return node;
			}

			const Node* start = isOperator(":") ? constant(Value()) : parsePipe();
			if (!accept(":")) {
				expect("]");
				return indexed(object, start);
			}

			const Node* end = isOperator("]") ? constant(Value()) : parsePipe();
			expect("]");
			Node* node = make(Op::Slice, { object, end, start });
			node->optional = accept("?");
			return node;
		}

		const Node* parsePrimary() {
			switch (current().kind) {
				case TokenKind::Number:
					return parseNumberTerm();
				case TokenKind::Quote:
					return parseString();
				case TokenKind::Format:
					return parseFormat();
				case TokenKind::Field:
					return indexed(program_.addNode(Op::Identity), constant(Value::string(take().text)));
				case TokenKind::Variable:
					return parseVariable();
				case TokenKind::Name:
					return parseCall();
				case TokenKind::Keyword:
					return parseKeywordTerm();
				case TokenKind::Operator:
					return parseOperatorTerm();
				default:
					return syntaxError();
			}
		}

		const Node* parseNumberTerm() {
			Value value;
			parseNumber(take().text, value);
			return constant(value);
		}

		const Node* parseOperatorTerm() {
			if (accept("..")) {
				Node* node = program_.addNode(Op::RecurseAll);
				node->outputs = Outputs::Any;
				return node;
			}

			if (accept(".")) return parseDotTerm();
			if (accept("(")) {
				const Node* node = parsePipe();
				expect(")");
				return node;
			}

			if (accept("[")) return parseArray();
			if (accept("{")) return parseObject();
			return syntaxError();
		}

		const Node* parseDotTerm() {
			const Node* input = program_.addNode(Op::Identity);
			if (isKind(TokenKind::Quote)) return indexed(input, parseString());
			if (accept("[")) return parseBracket(input);
			if (isKind(TokenKind::Name) || isKind(TokenKind::Number)) {
				return syntaxError("",
					"try .[\"field\"] instead of .field for unusually named fields");
			}

			return input;
		}

		const Node* parseArray() {
			if (accept("]")) return constant(Value::array());

			const Node* content = parsePipe();
			expect("]");

			Items items;
			if (collectConstants(content, items)) return constant(Value::array(std::move(items)));
			Node* node = make(Op::Array, { content });
			node->outputs = Outputs::AtMostOne;
			return node;
		}

		static bool collectConstants(const Node* node, Items& items) {
			if (node->op == Op::Comma) {
				return collectConstants(node->kids[0], items) && collectConstants(node->kids[1], items);
			}

			if (node->op != Op::Constant) return false;
			items.push_back(node->value);
			return true;
		}

		const Node* parseString() {
			std::string format = "text";
			if (isKind(TokenKind::Format)) format = take().text;

			expectKind(TokenKind::Quote);
			std::vector<const Node*> parts;
			while (!isEnd() && !isKind(TokenKind::EndQuote)) {
				if (isKind(TokenKind::StringText)) {
					parts.push_back(constant(Value::string(take().text)));
					continue;
				}

				expectKind(TokenKind::OpenInterpolation);
				parts.push_back(make(Op::Format, { parsePipe() }));
				expectKind(TokenKind::CloseInterpolation);
			}

			if (isEnd()) return syntaxError("QQSTRING_TEXT or QQSTRING_INTERP_START or QQSTRING_END");
			++at_;
			return makeText(format, std::move(parts));
		}

		const Node* makeText(const std::string& format, std::vector<const Node*> parts) {
			if (parts.empty()) return constant(Value::string(""));
			if (parts.size() == 1 && parts[0]->op == Op::Constant) return parts[0];

			Node* node = make(Op::Text, std::move(parts));
			node->value = Value::string(format);
			return node;
		}

		const Node* parseFormat() {
			if (tokens_[at_ + 1].kind == TokenKind::Quote) return parseString();

			Node* node = make(Op::Format, { program_.addNode(Op::Identity) });
			node->value = Value::string(take().text);
			return node;
		}

		const Node* locationObject(std::size_t offset) {
			Value location = Value::object();
			location.mutableFields().set("file", Value::string(source_.name));
			location.mutableFields().set("line", Value::number(static_cast<double>(lineOf(offset))));
			return constant(location);
		}

		const Node* parseVariable() {
			const Token token = take();
			return variable(token);
		}

		const Node* variable(const Token& token) {
			if (token.text == "__loc__") return locationObject(token.offset);
			if (token.text == "ENV") return nativeCall(*findNative("env", 0), {});

			const Name* name = findVariable(token.text);
			if (name == nullptr) return undefined("$" + token.text, token.offset);
			if (name->kind == Name::Kind::Constant) return constant(name->constant);

			Node* node = program_.addNode(Op::Variable);
			node->hops = hopsTo(*name);
			return node;
		}

		Node* undefined(const std::string& what, std::size_t offset) {
			undefined_.push_back("jq: error: " + located(what + " is not defined", offset));
			return program_.addNode(Op::Identity);
		}

		// ---- calls ----

		const Node* parseCall() {
			const Token name = take();
			if (name.text == "true" || name.text == "false") {
				return constant(Value::boolean(name.text == "true"));
			}

			if (name.text == "null") return constant(Value());

			std::vector<const Node*> args;
			if (accept("(")) {
				do args.push_back(parsePipe());
				while (accept(";"));
				expect(")");
			}

			return call(name, std::move(args));
		}

		const Node* call(const Token& token, std::vector<const Node*> args) {
			const Name* name = findCallable(token.text, args.size());
			if (name != nullptr) {
				if (name->kind == Name::Kind::Parameter) return parameterCall(*name);
				return functionCall(*name, std::move(args));
			}

			for (const SpecialForm& form : kSpecialForms) {
				if (form.arity == args.size() && token.text == form.name) {
					return specialCall(form.special, std::move(args));
				}
			}

			const NativeFunction* native = findNative(token.text, args.size());
			if (native != nullptr) return nativeCall(*native, std::move(args));
			return undefined(token.text + "/" + std::to_string(args.size()), token.offset);
		}

		const Node* parameterCall(const Name& name) {
			Node* node = program_.addNode(Op::CallParameter);
			node->outputs = Outputs::AtMostOneIfParameters;
			node->hops = hopsTo(name);
			node->parameter = name.parameter;
			return node;
		}

		const Node* functionCall(const Name& name, std::vector<const Node*> args) {
			const Function& function = *name.function;
			Node* node = make(Op::CallFunction, std::move(args));
			node->function = &function;
			node->hops = name.depth == 0 ? kToRoot : hopsTo(name);

			const Outputs own = function.outputs;
			if (own != Outputs::AtMostOneIfParameters) node->outputs = own;
			else if (name.depth > 0) node->outputs = (std::max)(own, node->outputs);
			return node;
		}

		const Node* nativeCall(const NativeFunction& native, std::vector<const Node*> args) {
			Node* node = make(Op::CallNative, std::move(args));
			node->native = &native;
			return node;
		}

		const Node* specialCall(Special special, std::vector<const Node*> args) {
			Node* node = make(Op::CallSpecial, std::move(args));
			node->special = special;
			if (special == Special::Range) node->outputs = Outputs::Any;
			return node;
		}

		// ---- keywords ----

		const Node* parseKeywordTerm() {
			const std::string word = current().text;
			if (word == "if") return parseIf();
			if (word == "try") return parseTry();
			if (word == "reduce") return parseReduce();
			if (word == "foreach") return parseForeach();
			if (word == "label") return parseLabel();
			if (word == "break") return parseBreak();
			if (word == "def") return parsePipe();
			return syntaxError();
		}

		const Node* parseIf() {
			++at_;
			const Node* condition = parsePipe();
			expect("then");
			const Node* body = parsePipe();

			const Node* otherwise = nullptr;
			if (isKeyword("elif")) return make(Op::If, { condition, body, parseIf() });
			if (accept("else")) otherwise = parsePipe();
			if (!accept("end")) {
				return syntaxError("elif or else or end", "Possibly unterminated 'if' statement");
			}

			return make(Op::If, { condition, body, otherwise });
		}

		const Node* parseTry() {
			++at_;
			const Node* body = parseTryOperand();
			const Node* handler = accept("catch") ? parseTryOperand() : nullptr;
			return make(Op::Try, { body, handler });
		}

		// `try -1` negates one term; the operators after it are outside.
		const Node* parseTryOperand() {
			if (accept("-")) return make(Op::Negate, { parseTryOperand() });
			return parseTerm();
		}

		const Node* parseReduce() {
			++at_;
			const Node* source = parseTerm();
			expect("as");
			const std::size_t names = names_.size();
			const std::size_t depth = depth_;
			Binding* binding = parseBinding();

			expect("(");
			const Node* init = parsePipe();
			expect(";");
			enterVariables(*binding);
			const Node* update = parsePipe();
			expect(")");
			leaveScopes(names, depth);

			Node* node = make(Op::Reduce, { source, init, update });
			node->outputs = init->outputs;
			node->binding = binding;
			return node;
		}

		const Node* parseForeach() {
			++at_;
			const Node* source = parseTerm();
			expect("as");
			const std::size_t names = names_.size();
			const std::size_t depth = depth_;
			Binding* binding = parseBinding();

			expect("(");
			const Node* init = parsePipe();
			expect(";");
			enterVariables(*binding);
			const Node* update = parsePipe();
			const Node* extract = accept(";") ? parsePipe() : program_.addNode(Op::Identity);
			expect(")");
			leaveScopes(names, depth);

			Node* node = make(Op::Foreach, { source, init, update, extract });
			node->outputs = Outputs::Any;
			node->binding = binding;
			return node;
		}

		const Node* parseLabel() {
			++at_;
			const std::string name = expectKind(TokenKind::Variable);
			expect("|");

			const std::size_t names = names_.size();
			const std::size_t depth = depth_;
			enterScope(Name::Kind::Label, name);
			const Node* body = parsePipe();
			leaveScopes(names, depth);
			return make(Op::Label, { body });
		}

		const Node* parseBreak() {
			++at_;
			if (!isKind(TokenKind::Variable)) {
				return syntaxError("BINDING", "break requires a label to break to");
			}

			const Token token = take();
			const Name* label = findName(Name::Kind::Label, token.text);
			if (label == nullptr) return undefined("$*label-" + token.text, token.offset);

			Node* node = program_.addNode(Op::Break);
			node->hops = hopsTo(*label);
			return node;
		}

		// ---- objects ----

		const Node* parseObject() {
			std::vector<const Node*> kids;
			while (!isEnd() && !isOperator("}")) {
				parseObjectEntry(kids);
				if (!accept(",")) break;
			}

			expect("}");
			Value constant_object;
			if (foldObject(kids, constant_object)) return constant(constant_object);
			return make(Op::Object, std::move(kids));
		}

		static bool foldObject(const std::vector<const Node*>& kids, Value& object) {
			object = Value::object();
			for (std::size_t i = 0; i < kids.size(); i += 2) {
				const bool constants = kids[i]->op == Op::Constant && kids[i + 1] != nullptr
					&& kids[i + 1]->op == Op::Constant;
				if (!constants || !kids[i]->value.is(Kind::String)) return false;
				object.mutableFields().set(kids[i]->value.text(), kids[i + 1]->value);
			}

			return true;
		}

		// A missing value stands for the input's field of the same name.
		void parseObjectEntry(std::vector<const Node*>& kids) {
			if (isKind(TokenKind::Variable)) {
				parseVariableEntry(kids);
				return;
			}

			if (accept("(")) {
				kids.push_back(parseKeyExpression());
				expect(":");
				kids.push_back(parseObjectValue());
				return;
			}

			kids.push_back(parsePlainKey());
			kids.push_back(accept(":") ? parseObjectValue() : nullptr);
		}

		void parseVariableEntry(std::vector<const Node*>& kids) {
			const Token token = take();
			if (accept(":")) {
				kids.push_back(variable(token));
				kids.push_back(parseObjectValue());
				return;
			}

			kids.push_back(constant(Value::string(token.text)));
			kids.push_back(variable(token));
		}

		const Node* parsePlainKey() {
			if (isKind(TokenKind::Name) || isKind(TokenKind::Keyword)) {
				return constant(Value::string(take().text));
			}

			if (isKind(TokenKind::Quote) || isKind(TokenKind::Format)) return parseString();
			return syntaxError("", "May need parentheses around object key expression");
		}

		const Node* parseKeyExpression() {
			const std::size_t offset = current().offset;
			const Node* key = parsePipe();
			expect(")");
			if (key->op == Op::Constant && !key->value.is(Kind::String)) {
				report(std::string("Cannot use ") + kindName(key->value.kind()) + " ("
					+ dumpShort(key->value) + ") as object key", offset);
			}

			return key;
		}

		const Node* parseObjectValue() {
			const Node* value = parseTryOperand();
			if (!accept("|")) return value;
			return make(Op::Pipe, { value, parseObjectValue() });
		}

		// ---- patterns ----

		const Node* parseBind(const Node* source) {
			expect("as");
			const std::size_t names = names_.size();
			const std::size_t depth = depth_;
			Binding* binding = parseBinding();

			expect("|");
			enterVariables(*binding);
			const Node* body = parsePipe();
			leaveScopes(names, depth);

			Node* node = make(Op::Bind, { source, body });
			if (!binding->isSimple()) node->outputs = Outputs::Any;
			node->binding = binding;
			return node;
		}

		Binding* parseBinding() {
			Binding* binding = program_.addBinding();
			do {
				Pattern* pattern = parsePattern();
				std::vector<std::string> seen;
				assignSlots(*pattern, binding->variables, seen);
				binding->alternatives.push_back(pattern);
			} while (accept("?//"));

			return binding;
		}

		void enterVariables(const Binding& binding) {
			for (const std::string& name : binding.variables) enterScope(Name::Kind::Variable, name);
		}

		Pattern* parsePattern() {
			if (isKind(TokenKind::Variable)) {
				Pattern* pattern = program_.addPattern(Pattern::Shape::Variable);
				pattern->target.name = take().text;
				return pattern;
			}

			if (accept("[")) return parseArrayPattern();
			if (accept("{")) return parseObjectPattern();
			syntaxError("BINDING or '[' or '{'");
			return program_.addPattern(Pattern::Shape::Variable);
		}

		Pattern* parseArrayPattern() {
			Pattern* pattern = program_.addPattern(Pattern::Shape::Array);
			do {
				PatternPart part;
				part.pattern = parsePattern();
				pattern->parts.push_back(part);
			} while (accept(","));

			expect("]");
			return pattern;
		}

		Pattern* parseObjectPattern() {
			Pattern* pattern = program_.addPattern(Pattern::Shape::Object);
			do pattern->parts.push_back(parsePatternEntry());
			while (accept(","));

			expect("}");
			return pattern;
		}

		PatternPart parsePatternEntry() {
			PatternPart part;
			if (isKind(TokenKind::Variable)) {
				part.target.name = take().text;
				part.key = constant(Value::string(part.target.name));
				if (accept(":")) part.pattern = parsePattern();
				return part;
			}

			part.key = accept("(") ? parseKeyExpression() : parsePlainKey();
			expect(":");
			part.pattern = parsePattern();
			return part;
		}

		static void assignSlot(Target& target, std::vector<std::string>& variables,
		                       std::vector<std::string>& seen) {
			if (target.name.empty()) return;
			if (std::find(seen.begin(), seen.end(), target.name) != seen.end()) return;

			seen.push_back(target.name);
			const auto known = std::find(variables.begin(), variables.end(), target.name);
			target.slot = static_cast<std::size_t>(known - variables.begin());
			if (known == variables.end()) variables.push_back(target.name);
		}

		// Of a name used twice, an array pattern keeps the last and an object
		// pattern the first, as in jq.
		static void assignSlots(Pattern& pattern, std::vector<std::string>& variables,
		                        std::vector<std::string>& seen) {
			assignSlot(pattern.target, variables, seen);
			if (pattern.shape == Pattern::Shape::Array) {
				for (auto part = pattern.parts.rbegin(); part != pattern.parts.rend(); ++part) {
					assignSlots(*part->pattern, variables, seen);
				}

				return;
			}

			for (PatternPart& part : pattern.parts) {
				assignSlot(part.target, variables, seen);
				if (part.pattern != nullptr) assignSlots(*part.pattern, variables, seen);
			}
		}

		Program& program_;
		const Source& source_;
		ModuleLoader* loader_;
		Names names_;
		std::size_t first_own_name_ = 0;
		std::size_t depth_ = 0;
		std::string lexer_error_;
		std::vector<Token> tokens_;
		std::size_t at_ = 0;
		bool syntax_failed_ = false;
		std::vector<std::string> undefined_;
		Compiled result_;
	};

	Compiled compile(Program& program, const Source& source, const Names& globals,
	                 ModuleLoader* loader) {
		return Parser(program, source, globals, loader).run();
	}

}  // namespace wbsh::jq_detail
