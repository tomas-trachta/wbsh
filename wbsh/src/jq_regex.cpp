#include "jq_regex.h"

#include <algorithm>
#include <cstdint>

#include "jq_borrowed.h"
#include "jq_regex_node.h"
#include "utf8.h"

namespace wbsh::jq_detail {

	static const std::uint64_t kStepLimit = 10000000;
	static const std::size_t kDepthLimit = 400000;

	struct ClassAlias {
		const char* name;
		const char* posix;
	};

	static const ClassAlias kClassAliases[] = {
		{ "l", "alpha" }, { "letter", "alpha" }, { "alphabetic", "alpha" }, { "lu", "upper" },
		{ "uppercase", "upper" }, { "uppercaseletter", "upper" }, { "ll", "lower" },
		{ "lowercase", "lower" }, { "lowercaseletter", "lower" }, { "n", "digit" },
		{ "nd", "digit" }, { "number", "digit" }, { "decimalnumber", "digit" }, { "p", "punct" },
		{ "punctuation", "punct" }, { "z", "blank" }, { "zs", "blank" }, { "whitespace", "space" },
		{ "cc", "cntrl" }, { "control", "cntrl" },
	};

	struct Script {
		const char* name;
		char32_t first;
		char32_t last;
	};

	static const Script kScripts[] = {
		{ "ascii", 0, 0x7F }, { "any", 0, 0x10FFFF }, { "newline", U'\n', U'\n' },
		{ "latin", U'A', U'Z' }, { "latin", U'a', U'z' }, { "latin", 0xC0, 0x24F },
		{ "latin", 0x1E00, 0x1EFF }, { "greek", 0x370, 0x3FF }, { "greek", 0x1F00, 0x1FFF },
		{ "cyrillic", 0x400, 0x52F }, { "hebrew", 0x591, 0x5F4 }, { "arabic", 0x600, 0x6FF },
		{ "thai", 0xE01, 0xE5B }, { "hangul", 0x1100, 0x11FF }, { "hangul", 0xAC00, 0xD7A3 },
		{ "hiragana", 0x3041, 0x309F }, { "katakana", 0x30A1, 0x30FF }, { "han", 0x2E80, 0x2FD5 },
		{ "han", 0x3005, 0x3007 }, { "han", 0x3400, 0x4DBF }, { "han", 0x4E00, 0x9FFF },
		{ "han", 0xF900, 0xFAFF }, { "han", 0x20000, 0x323AF },
	};

	static std::string posixName(const std::string& name) {
		for (const ClassAlias& alias : kClassAliases) {
			if (name == alias.name) return alias.posix;
		}

		return name;
	}

	bool isKnownRegexClass(const std::string& name) {
		if (name == "word" || isKnownCharClass(posixName(name))) return true;

		return std::any_of(std::begin(kScripts), std::end(kScripts),
			[&name](const Script& script) { return name == script.name; });
	}

	// Accents that follow their letter as characters of their own.
	static bool isCombiningMark(char32_t c) {
		static const char32_t kFirst = 0x300;
		static const char32_t kLast = 0x36F;
		return c >= kFirst && c <= kLast;
	}

	static bool isWordCharacter(char32_t c) {
		return c == U'_' || isInCharClass("alnum", c) || isCombiningMark(c);
	}

	bool isInRegexClass(const CharacterClass& wanted, char32_t code) {
		bool found = false;
		if (wanted.name == "word") {
			found = isWordCharacter(code);
		} else if (isKnownCharClass(posixName(wanted.name))) {
			found = isInCharClass(posixName(wanted.name), code);
		} else {
			found = std::any_of(std::begin(kScripts), std::end(kScripts), [&](const Script& script) {
				return wanted.name == script.name && code >= script.first && code <= script.last;
			});
		}

		return found != wanted.negated;
	}

	static bool isInRanges(const RegexNode& set, char32_t code) {
		return std::any_of(set.ranges.begin(), set.ranges.end(),
			[code](const auto& range) { return code >= range.first && code <= range.second; });
	}

	static bool isInSet(const RegexNode& set, char32_t code) {
		bool found = isInRanges(set, code)
			|| std::any_of(set.classes.begin(), set.classes.end(),
				[code](const CharacterClass& wanted) { return isInRegexClass(wanted, code); });
		if (!found && set.ignore_case) {
			found = isInRanges(set, lowerCode(code)) || isInRanges(set, upperCode(code));
		}

		return found != set.negated;
	}

	class RegexMatcher {
	public:
		using Rest = Borrowed<bool(std::size_t)>;

		RegexMatcher(const std::vector<char32_t>& text, std::size_t groups, const RegexFlags& flags)
			: text_(text), groups_(groups), flags_(flags) {}

		bool matchAt(const RegexNode* root, std::size_t start) {
			steps_ = 0;
			start_ = start;
			best_end_ = RegexGroup::kUnset;
			std::fill(groups_.begin(), groups_.end(), RegexGroup());
			const bool found = match(root, start, [&](std::size_t end) { return accept(end); });
			if (!flags_.longest || best_end_ == RegexGroup::kUnset) return found;

			groups_ = best_;
			return true;
		}

		bool gaveUp() const { return steps_ > kStepLimit; }
		const std::vector<RegexGroup>& groups() const { return groups_; }

	private:
		bool accept(std::size_t end) {
			if (flags_.not_empty && end == start_) return false;

			groups_[0] = { start_, end };
			if (!flags_.longest) return true;
			if (best_end_ == RegexGroup::kUnset || end > best_end_) {
				best_end_ = end;
				best_ = groups_;
			}

			return false;
		}

		bool match(const RegexNode* node, std::size_t at, Rest rest) {
			if (++steps_ > kStepLimit || depth_ > kDepthLimit) {
				steps_ = kStepLimit + 1;
				return false;
			}

			++depth_;
			const bool found = matchNode(*node, at, rest);
			--depth_;
			return found;
		}

		bool matchNode(const RegexNode& node, std::size_t at, Rest rest) {
			switch (node.op) {
				case RegexOp::Character:
				case RegexOp::Any:
				case RegexOp::Set:
					return at < text_.size() && matchesOne(node, text_[at]) && rest(at + 1);
				case RegexOp::Sequence:
					return matchSequence(node, 0, at, rest);
				case RegexOp::Alternatives:
					return std::any_of(node.kids.begin(), node.kids.end(),
						[&](const RegexNode* kid) { return match(kid, at, rest); });
				case RegexOp::Repeat:
					return isOneCharacter(*node.kids[0]) ? repeatCharacter(node, at, rest)
						: repeatGroup(node, at, 0, rest);
				case RegexOp::Group:
					return matchGroup(node, at, rest);
				case RegexOp::Backreference:
					return matchReference(node, at, rest);
				case RegexOp::LookAhead:
				case RegexOp::LookBehind:
				case RegexOp::Atomic:
					return matchApart(node, at, rest);
				case RegexOp::Keep:
					return matchKeep(at, rest);
				case RegexOp::NewlineSequence:
					return matchNewline(at, rest);
				default:
					return holdsAt(node.op, at) && rest(at);
			}
		}

		static bool isOneCharacter(const RegexNode& node) {
			return node.op == RegexOp::Character || node.op == RegexOp::Any || node.op == RegexOp::Set;
		}

		static bool matchesOne(const RegexNode& node, char32_t code) {
			if (node.op == RegexOp::Any) return node.dot_matches_newline || code != U'\n';
			if (node.op == RegexOp::Set) return isInSet(node, code);
			return code == node.code || (node.ignore_case && lowerCode(code) == node.code);
		}

		bool isWordAt(std::size_t at) const {
			return at < text_.size() && isWordCharacter(text_[at]);
		}

		bool holdsAt(RegexOp op, std::size_t at) const {
			const std::size_t size = text_.size();
			const bool edge = isWordAt(at) != (at > 0 && isWordAt(at - 1));
			switch (op) {
				case RegexOp::TextStart:
					return at == 0;
				case RegexOp::TextEnd:
					return at == size;
				case RegexOp::TextEndOrNewline:
					return at == size || (at + 1 == size && text_[at] == U'\n');
				case RegexOp::LineStart:
					return at == 0 || (text_[at - 1] == U'\n' && at < size);
				case RegexOp::LineEnd:
					return at == size || text_[at] == U'\n';
				case RegexOp::WordEdge:
					return edge;
				case RegexOp::NotWordEdge:
					return !edge;
				default:
					return true;
			}
		}

		bool matchSequence(const RegexNode& node, std::size_t part, std::size_t at, Rest rest) {
			while (part < node.kids.size() && isOneCharacter(*node.kids[part])) {
				if (at >= text_.size() || !matchesOne(*node.kids[part], text_[at])) return false;
				++part;
				++at;
			}

			if (part == node.kids.size()) return rest(at);
			return match(node.kids[part], at,
				[&](std::size_t next) { return matchSequence(node, part + 1, next, rest); });
		}

		bool repeatCharacter(const RegexNode& node, std::size_t at, Rest rest) {
			const RegexNode& kid = *node.kids[0];
			const std::size_t room = (std::min)(node.most, text_.size() - at);
			std::size_t count = 0;
			const std::size_t wanted = node.greedy ? room : node.least;
			while (count < wanted && count < room && matchesOne(kid, text_[at + count])) ++count;
			if (count < node.least) return false;

			if (node.greedy) {
				for (;; --count) {
					if (rest(at + count)) return true;
					if (count == node.least || ++steps_ > kStepLimit) return false;
				}
			}

			for (;; ++count) {
				if (rest(at + count)) return true;
				if (count >= room || ++steps_ > kStepLimit) return false;
				if (!matchesOne(kid, text_[at + count])) return false;
			}
		}

		// A round that matched nothing ends the repetition.
		bool repeatGroup(const RegexNode& node, std::size_t at, std::size_t count, Rest rest) {
			const auto again = [&] {
				return count < node.most && match(node.kids[0], at, [&](std::size_t next) {
					if (next == at && count >= node.least) return false;
					return repeatGroup(node, next, count + 1, rest);
				});
			};

			if (count < node.least) return again();
			return node.greedy ? again() || rest(at) : rest(at) || again();
		}

		bool matchGroup(const RegexNode& node, std::size_t at, Rest rest) {
			const std::size_t index = node.groups[0];
			const RegexGroup before = groups_[index];
			const bool found = match(node.kids[0], at, [&](std::size_t end) {
				const RegexGroup inner = groups_[index];
				groups_[index] = { at, end };
				if (rest(end)) return true;

				groups_[index] = inner;
				return false;
			});

			if (!found) groups_[index] = before;
			return found;
		}

		bool matchReference(const RegexNode& node, std::size_t at, Rest rest) {
			for (auto index = node.groups.rbegin(); index != node.groups.rend(); ++index) {
				const RegexGroup group = groups_[*index];
				if (group.start == RegexGroup::kUnset) continue;

				const std::size_t length = group.end - group.start;
				return isRepeated(node, group.start, at, length) && rest(at + length);
			}

			return false;
		}

		bool isRepeated(const RegexNode& node, std::size_t from, std::size_t at,
		                std::size_t length) const {
			if (at + length > text_.size()) return false;

			for (std::size_t i = 0; i < length; ++i) {
				const char32_t a = text_[from + i];
				const char32_t b = text_[at + i];
				if (a != b && (!node.ignore_case || lowerCode(a) != lowerCode(b))) return false;
			}

			return true;
		}

		// What is matched on its own first: no way back into it afterwards.
		bool matchApart(const RegexNode& node, std::size_t at, Rest rest) {
			const std::vector<RegexGroup> before = groups_;
			std::size_t end = at;
			const bool found = node.op == RegexOp::LookBehind ? endsAt(*node.kids[0], at)
				: match(node.kids[0], at, [&](std::size_t next) {
					end = next;
					return true;
				});

			if (gaveUp()) return false;
			if (node.negated) groups_ = before;
			if (found != node.negated && rest(node.op == RegexOp::Atomic ? end : at)) return true;

			groups_ = before;
			return false;
		}

		bool endsAt(const RegexNode& node, std::size_t at) {
			for (std::size_t start = at + 1; start-- > 0;) {
				if (match(&node, start, [&](std::size_t end) { return end == at; })) return true;
				if (gaveUp()) return false;
			}

			return false;
		}

		bool matchKeep(std::size_t at, Rest rest) {
			const std::size_t before = start_;
			start_ = at;
			if (rest(at)) return true;

			start_ = before;
			return false;
		}

		bool matchNewline(std::size_t at, Rest rest) {
			if (at >= text_.size()) return false;
			if (text_[at] == U'\r' && at + 1 < text_.size() && text_[at + 1] == U'\n') return rest(at + 2);

			const char32_t c = text_[at];
			const bool newline = (c >= U'\n' && c <= U'\r') || c == 0x85 || c == 0x2028 || c == 0x2029;
			return newline && rest(at + 1);
		}

		const std::vector<char32_t>& text_;
		std::vector<RegexGroup> groups_;
		std::vector<RegexGroup> best_;
		RegexFlags flags_;
		std::size_t start_ = 0;
		std::size_t best_end_ = RegexGroup::kUnset;
		std::uint64_t steps_ = 0;
		std::size_t depth_ = 0;
	};

	PerlRegex::PerlRegex() = default;
	PerlRegex::~PerlRegex() = default;

	bool PerlRegex::compile(const std::string& pattern, const RegexFlags& flags) {
		nodes_ = std::make_unique<std::deque<RegexNode>>();
		RegexParser parser(pattern, flags, *nodes_);
		root_ = parser.parse();
		names_ = parser.names();
		error_ = parser.error();
		flags_ = flags;
		return root_ != nullptr;
	}

	bool PerlRegex::search(const std::vector<char32_t>& text, std::size_t from,
	                       std::vector<RegexGroup>& groups) {
		error_.clear();
		RegexMatcher matcher(text, names_.size(), flags_);
		for (std::size_t start = from; start <= text.size(); ++start) {
			if (matcher.matchAt(root_, start)) {
				groups = matcher.groups();
				return true;
			}

			if (matcher.gaveUp()) {
				error_ = "retry-limit-in-match over";
				return false;
			}
		}

		return false;
	}

}  // namespace wbsh::jq_detail
