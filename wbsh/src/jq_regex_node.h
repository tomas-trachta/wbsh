#pragma once

/**
 * @file jq_regex_node.h
 * @brief The parsed form that jq_regex_parse.cpp hands to jq_regex.cpp.
 */

#include <cstddef>
#include <deque>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include "jq_regex.h"

namespace wbsh::jq_detail {

	enum class RegexOp {
		Empty, Character, Any, Set, Sequence, Alternatives, Repeat, Group, Backreference,
		TextStart, TextEnd, TextEndOrNewline, LineStart, LineEnd, WordEdge, NotWordEdge,
		LookAhead, LookBehind, Atomic, Keep, NewlineSequence,
	};

	struct CharacterClass {
		std::string name;
		bool negated = false;
	};

	struct RegexNode {
		static constexpr std::size_t kUnlimited = (std::numeric_limits<std::size_t>::max)();

		RegexOp op = RegexOp::Empty;
		std::vector<const RegexNode*> kids;
		bool ignore_case = false;
		bool negated = false;                                    ///< Set, LookAhead, LookBehind
		bool dot_matches_newline = false;
		char32_t code = 0;
		std::vector<std::pair<char32_t, char32_t>> ranges;       ///< Set
		std::vector<CharacterClass> classes;
		std::size_t least = 0;                                   ///< Repeat
		std::size_t most = 0;
		bool greedy = true;
		std::vector<std::size_t> groups;                         ///< Group: one; Backreference
	};

	class RegexParser {
	public:
		RegexParser(const std::string& pattern, const RegexFlags& flags, std::deque<RegexNode>& nodes);

		/// nullptr with error() set when the pattern is not valid.
		const RegexNode* parse();

		const std::string& error() const { return error_; }
		std::vector<std::string>& names() { return names_; }

	private:
		bool atEnd() const { return at_ >= pattern_.size(); }
		char32_t peek(std::size_t ahead = 0) const;
		bool accept(const char* text);
		RegexNode* make(RegexOp op);
		RegexNode* fail(const std::string& message);
		void skipExtended();

		const RegexNode* parseAlternatives();
		const RegexNode* parseSequence();
		const RegexNode* parseRepeats(const RegexNode* atom);
		bool readBounds(std::size_t& least, std::size_t& most);
		bool readNumber(std::size_t& number);
		const RegexNode* parseAtom();
		const RegexNode* character(char32_t code);

		const RegexNode* parseGroup();
		const RegexNode* parseSpecialGroup();
		const RegexNode* parseNamedGroup(char32_t close);
		const RegexNode* finishGroup(RegexNode* group);
		const RegexNode* parseOptions();

		const RegexNode* parseEscape();
		const RegexNode* parseBackreference();
		const RegexNode* parseNamedReference();
		const RegexNode* classNode(const std::string& name, bool negated);
		bool readClassEscape(char32_t letter, CharacterClass& found);
		bool readProperty(char32_t letter, CharacterClass& found);
		char32_t readCharacterEscape();
		const RegexNode* parseQuoted();

		const RegexNode* parseSet();
		bool readPosixClass(RegexNode& set);
		bool readSetItem(RegexNode& set);

		std::vector<char32_t> pattern_;
		RegexFlags flags_;
		bool line_anchors_ = false;
		std::deque<RegexNode>& nodes_;
		std::size_t at_ = 0;
		std::string error_;
		std::vector<std::string> names_;
		std::vector<std::pair<RegexNode*, std::string>> references_;
	};

	bool isInRegexClass(const CharacterClass& wanted, char32_t code);
	bool isKnownRegexClass(const std::string& name);

}  // namespace wbsh::jq_detail
