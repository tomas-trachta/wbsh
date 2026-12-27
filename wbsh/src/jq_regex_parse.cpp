#include "jq_regex_node.h"

#include <algorithm>
#include <cstring>

#include "utf8.h"

namespace wbsh::jq_detail {

	static const std::size_t kMaxRepeat = 100000;

	std::vector<char32_t> decodeText(const std::string& text) {
		std::vector<char32_t> codes;
		codes.reserve(text.size());
		for (std::size_t at = 0; at < text.size();) {
			const Utf8Char next = decodeUtf8(text, at);
			codes.push_back(next.code);
			at += next.length;
		}

		return codes;
	}

	static bool isDigit(char32_t c) {
		return c >= U'0' && c <= U'9';
	}

	static bool isBlank(char32_t c) {
		return c == U' ' || (c >= U'\t' && c <= U'\r');
	}

	static int hexValue(char32_t c) {
		if (isDigit(c)) return static_cast<int>(c - U'0');
		if (c >= U'a' && c <= U'f') return static_cast<int>(c - U'a') + 10;
		if (c >= U'A' && c <= U'F') return static_cast<int>(c - U'A') + 10;
		return -1;
	}

	RegexParser::RegexParser(const std::string& pattern, const RegexFlags& flags,
	                         std::deque<RegexNode>& nodes)
		: pattern_(decodeText(pattern)), flags_(flags), nodes_(nodes), names_(1) {}

	char32_t RegexParser::peek(std::size_t ahead) const {
		return at_ + ahead < pattern_.size() ? pattern_[at_ + ahead] : U'\0';
	}

	bool RegexParser::accept(const char* text) {
		const std::size_t length = std::strlen(text);
		if (at_ + length > pattern_.size()) return false;
		for (std::size_t i = 0; i < length; ++i) {
			if (pattern_[at_ + i] != static_cast<char32_t>(text[i])) return false;
		}

		at_ += length;
		return true;
	}

	RegexNode* RegexParser::make(RegexOp op) {
		nodes_.emplace_back();
		nodes_.back().op = op;
		nodes_.back().ignore_case = flags_.ignore_case;
		nodes_.back().dot_matches_newline = flags_.dot_matches_newline;
		return &nodes_.back();
	}

	// The first message stays. Moving to the end stops every loop.
	RegexNode* RegexParser::fail(const std::string& message) {
		if (error_.empty()) error_ = message;

		at_ = pattern_.size();
		return make(RegexOp::Empty);
	}

	const RegexNode* RegexParser::parse() {
		const RegexNode* root = parseAlternatives();
		if (!atEnd()) fail("unmatched close parenthesis");

		for (const auto& reference : references_) {
			for (std::size_t i = 1; i < names_.size(); ++i) {
				if (names_[i] == reference.second) reference.first->groups.push_back(i);
			}

			if (reference.first->groups.empty()) fail("undefined name <" + reference.second + "> reference");
		}

		return error_.empty() ? root : nullptr;
	}

	void RegexParser::skipExtended() {
		while (flags_.extended && !atEnd()) {
			if (isBlank(peek())) {
				++at_;
				continue;
			}

			if (peek() != U'#') return;
			while (!atEnd() && peek() != U'\n') ++at_;
		}
	}

	const RegexNode* RegexParser::parseAlternatives() {
		const RegexNode* first = parseSequence();
		if (atEnd() || peek() != U'|') return first;

		RegexNode* node = make(RegexOp::Alternatives);
		node->kids.push_back(first);
		while (accept("|")) node->kids.push_back(parseSequence());

		return node;
	}

	const RegexNode* RegexParser::parseSequence() {
		RegexNode* sequence = make(RegexOp::Sequence);
		while (true) {
			skipExtended();
			if (atEnd() || peek() == U'|' || peek() == U')') return sequence;

			sequence->kids.push_back(parseRepeats(parseAtom()));
		}
	}

	bool RegexParser::readNumber(std::size_t& number) {
		const std::size_t start = at_;
		number = 0;
		while (isDigit(peek())) {
			number = (std::min)(number * 10 + (peek() - U'0'), kMaxRepeat + 1);
			++at_;
		}

		return at_ > start;
	}

	// `{2}`, `{2,}`, `{2,3}`; any other brace stands for itself.
	bool RegexParser::readBounds(std::size_t& least, std::size_t& most) {
		const std::size_t start = at_;
		++at_;
		bool valid = readNumber(least);
		most = least;
		if (valid && accept(",") && !readNumber(most)) most = RegexNode::kUnlimited;

		valid = valid && accept("}");
		if (!valid) at_ = start;
		return valid;
	}

	const RegexNode* RegexParser::parseRepeats(const RegexNode* atom) {
		while (true) {
			skipExtended();
			std::size_t least = 0;
			std::size_t most = RegexNode::kUnlimited;
			if (atEnd()) return atom;
			if (accept("?")) most = 1;
			else if (accept("+")) least = 1;
			else if (!accept("*") && (peek() != U'{' || !readBounds(least, most))) return atom;

			if (most < least) return fail("upper is smaller than lower in repeat range");
			const bool too_big = least > kMaxRepeat || (most > kMaxRepeat && most != RegexNode::kUnlimited);
			if (too_big) return fail("too big number for repeat range");

			RegexNode* repeat = make(RegexOp::Repeat);
			repeat->kids.push_back(atom);
			repeat->least = least;
			repeat->most = most;
			repeat->greedy = !accept("?");
			atom = repeat;
			if (repeat->greedy && accept("+")) {
				RegexNode* atomic = make(RegexOp::Atomic);
				atomic->kids.push_back(repeat);
				atom = atomic;
			}
		}
	}

	const RegexNode* RegexParser::character(char32_t code) {
		RegexNode* node = make(RegexOp::Character);
		node->code = flags_.ignore_case ? lowerCode(code) : code;
		return node;
	}

	const RegexNode* RegexParser::parseAtom() {
		const char32_t c = pattern_[at_++];
		switch (c) {
			case U'(':
				return parseGroup();
			case U'[':
				return parseSet();
			case U'.':
				return make(RegexOp::Any);
			case U'^':
				return make(line_anchors_ ? RegexOp::LineStart : RegexOp::TextStart);
			case U'$':
				return make(line_anchors_ ? RegexOp::LineEnd : RegexOp::TextEndOrNewline);
			case U'\\':
				return parseEscape();
			case U'*':
			case U'+':
			case U'?':
				return fail("target of repeat operator is not specified");
			default:
				return character(c);
		}
	}

	// ---- groups ----

	const RegexNode* RegexParser::finishGroup(RegexNode* group) {
		group->kids.push_back(parseAlternatives());
		if (!accept(")")) return fail("end pattern with unmatched parenthesis");
		return group;
	}

	const RegexNode* RegexParser::parseGroup() {
		if (accept("?")) return parseSpecialGroup();

		RegexNode* group = make(RegexOp::Group);
		group->groups.push_back(names_.size());
		names_.emplace_back();
		return finishGroup(group);
	}

	const RegexNode* RegexParser::parseSpecialGroup() {
		if (atEnd()) return fail("end pattern in group");
		if (accept("#")) {
			while (!atEnd() && peek() != U')') ++at_;
			return accept(")") ? make(RegexOp::Empty) : fail("end pattern in group");
		}

		if (accept(":")) return finishGroup(make(RegexOp::Sequence));
		if (accept(">")) return finishGroup(make(RegexOp::Atomic));

		const bool behind = peek() == U'<' && (peek(1) == U'=' || peek(1) == U'!');
		if (behind) ++at_;
		if (behind || peek() == U'=' || peek() == U'!') {
			RegexNode* look = make(behind ? RegexOp::LookBehind : RegexOp::LookAhead);
			look->negated = pattern_[at_++] == U'!';
			return finishGroup(look);
		}

		if (accept("<")) return parseNamedGroup(U'>');
		if (accept("'")) return parseNamedGroup(U'\'');
		return parseOptions();
	}

	static bool isNameCharacter(char32_t c) {
		return c == U'_' || isInCharClass("alnum", c);
	}

	const RegexNode* RegexParser::parseNamedGroup(char32_t close) {
		std::string name;
		if (peek() == close) return fail("group name is empty");
		if (isDigit(peek())) return fail("invalid group name <>");

		while (!atEnd() && isNameCharacter(peek())) appendUtf8(name, pattern_[at_++]);
		if (atEnd() || pattern_[at_++] != close) return fail("invalid group name <" + name + ">");

		RegexNode* group = make(RegexOp::Group);
		group->groups.push_back(names_.size());
		names_.push_back(name);
		return finishGroup(group);
	}

	// `(?i-x)` holds up to the end of the group it is in, `(?i:...)` inside.
	// `a(?i)b|c` reads as `a(?i:b|c)`.
	const RegexNode* RegexParser::parseOptions() {
		RegexFlags flags = flags_;
		bool anchors = line_anchors_;
		bool on = true;
		for (; !atEnd() && peek() != U')' && peek() != U':'; ++at_) {
			switch (peek()) {
				case U'-':
					on = false;
					break;
				case U'i':
					flags.ignore_case = on;
					break;
				case U'x':
					flags.extended = on;
					break;
				case U's':
					flags.dot_matches_newline = on;
					break;
				case U'm':
					anchors = on;
					break;
				default:
					return fail("undefined group option");
			}
		}

		if (atEnd()) return fail("end pattern in group");

		const RegexFlags outer = flags_;
		const bool outer_anchors = line_anchors_;
		flags_ = flags;
		line_anchors_ = anchors;
		const RegexNode* group = pattern_[at_++] == U')' ? parseAlternatives()
			: finishGroup(make(RegexOp::Sequence));

		flags_ = outer;
		line_anchors_ = outer_anchors;
		return group;
	}

	// ---- escapes ----

	bool RegexParser::readClassEscape(char32_t letter, CharacterClass& found) {
		static const char* const kNames[][2] = { { "w", "word" }, { "d", "digit" }, { "s", "space" } };
		for (const auto& name : kNames) {
			const char32_t lower = static_cast<char32_t>(name[0][0]);
			if (letter != lower && letter != lower - 32) continue;

			found = { name[1], letter != lower };
			return true;
		}

		return (letter == U'p' || letter == U'P') && peek() == U'{' && readProperty(letter, found);
	}

	bool RegexParser::readProperty(char32_t letter, CharacterClass& found) {
		++at_;
		found.negated = letter == U'P';
		if (accept("^")) found.negated = !found.negated;

		std::string written;
		while (!atEnd() && peek() != U'}') appendUtf8(written, pattern_[at_++]);
		++at_;

		found.name.clear();
		for (char c : written) {
			if (c == ' ' || c == '-' || c == '_') continue;
			found.name += static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
		}

		if (!isKnownRegexClass(found.name)) fail("invalid character property name {" + written + "}");
		return true;
	}

	const RegexNode* RegexParser::classNode(const std::string& name, bool negated) {
		RegexNode* node = make(RegexOp::Set);
		node->classes.push_back({ name, negated });
		return node;
	}

	const RegexNode* RegexParser::parseEscape() {
		if (atEnd()) return fail("end pattern at escape");

		const char32_t c = peek();
		if (c >= U'1' && c <= U'9') return parseBackreference();

		CharacterClass found;
		++at_;
		if (readClassEscape(c, found)) return classNode(found.name, found.negated);

		switch (c) {
			case U'A':
				return make(RegexOp::TextStart);
			case U'z':
				return make(RegexOp::TextEnd);
			case U'Z':
				return make(RegexOp::TextEndOrNewline);
			case U'b':
				return make(RegexOp::WordEdge);
			case U'B':
				return make(RegexOp::NotWordEdge);
			case U'K':
				return make(RegexOp::Keep);
			case U'R':
				return make(RegexOp::NewlineSequence);
			case U'N':
				return classNode("newline", true);
			case U'k':
				return peek() == U'<' || peek() == U'\'' ? parseNamedReference() : character(c);
			case U'Q':
				return parseQuoted();
			default:
				--at_;
				return character(readCharacterEscape());
		}
	}

	const RegexNode* RegexParser::parseBackreference() {
		std::size_t number = 0;
		readNumber(number);
		std::size_t groups = 0;
		for (std::size_t i = 0; i < pattern_.size(); ++i) {
			if (pattern_[i] == U'\\') ++i;
			else if (pattern_[i] == U'(' && (i + 1 >= pattern_.size() || pattern_[i + 1] != U'?'
				|| (i + 2 < pattern_.size() && pattern_[i + 2] == U'<'))) ++groups;
		}

		if (number > groups) return fail("invalid backref number/name");

		RegexNode* node = make(RegexOp::Backreference);
		node->groups.push_back(number);
		return node;
	}

	const RegexNode* RegexParser::parseNamedReference() {
		const char32_t close = pattern_[at_++] == U'<' ? U'>' : U'\'';
		std::size_t number = 0;
		RegexNode* node = make(RegexOp::Backreference);
		if (readNumber(number)) {
			node->groups.push_back(number);
			if (number == 0 || number >= names_.size()) return fail("invalid backref number/name");
		} else {
			std::string name;
			while (!atEnd() && isNameCharacter(peek())) appendUtf8(name, pattern_[at_++]);
			references_.emplace_back(node, name);
		}

		if (atEnd() || pattern_[at_++] != close) return fail("invalid backref number/name");
		return node;
	}

	const RegexNode* RegexParser::parseQuoted() {
		RegexNode* sequence = make(RegexOp::Sequence);
		while (!atEnd() && !accept("\\E")) sequence->kids.push_back(character(pattern_[at_++]));

		return sequence;
	}

	// With at_ on the letter behind the backslash.
	char32_t RegexParser::readCharacterEscape() {
		static const char kEscapes[] = "t\tn\nr\rf\fv\va\ae\x1b";
		const char32_t c = pattern_[at_++];
		for (const char* pair = kEscapes; *pair != '\0'; pair += 2) {
			if (c == static_cast<char32_t>(pair[0])) return static_cast<char32_t>(pair[1]);
		}

		char32_t code = 0;
		if (c == U'x') {
			const bool braces = accept("{");
			for (int digits = 0; hexValue(peek()) >= 0 && digits < (braces ? 8 : 2); ++digits) {
				code = code * 16 + static_cast<char32_t>(hexValue(pattern_[at_++]));
			}

			if (braces && !accept("}")) fail("invalid code point value");
			return code;
		}

		if (c != U'0') return c;
		for (int digits = 0; peek() >= U'0' && peek() <= U'7' && digits < 2; ++digits) {
			code = code * 8 + (pattern_[at_++] - U'0');
		}

		return code;
	}

	// ---- bracket expressions ----

	bool RegexParser::readPosixClass(RegexNode& set) {
		const std::size_t start = at_;
		if (!accept("[:")) return false;

		CharacterClass found;
		found.negated = accept("^");
		while (peek() >= U'a' && peek() <= U'z') found.name += static_cast<char>(pattern_[at_++]);
		if (!accept(":]") || !isKnownRegexClass(found.name)) {
			at_ = start;
			return false;
		}

		set.classes.push_back(found);
		return true;
	}

	// One character or range. False at the end of the pattern.
	bool RegexParser::readSetItem(RegexNode& set) {
		if (readPosixClass(set)) return true;

		char32_t first = pattern_[at_++];
		if (first == U'\\') {
			CharacterClass found;
			if (atEnd()) return false;

			const char32_t letter = pattern_[at_++];
			if (readClassEscape(letter, found)) {
				set.classes.push_back(found);
				return true;
			}

			--at_;
			first = letter == U'b' ? U'\b' : readCharacterEscape();
			if (letter == U'b') ++at_;
		}

		char32_t last = first;
		const bool range = peek() == U'-' && at_ + 1 < pattern_.size() && peek(1) != U']';
		if (range) {
			++at_;
			last = pattern_[at_++];
			if (last == U'\\' && !atEnd()) last = readCharacterEscape();
			if (last < first) fail("empty range in char class");
		}

		set.ranges.emplace_back(first, last);
		return true;
	}

	const RegexNode* RegexParser::parseSet() {
		RegexNode* set = make(RegexOp::Set);
		set->negated = accept("^");
		bool first = true;
		while (!atEnd()) {
			if (peek() == U']' && !first) {
				++at_;
				return set;
			}

			first = false;
			if (!readSetItem(*set)) break;
		}

		return fail("premature end of char-class");
	}

}  // namespace wbsh::jq_detail
