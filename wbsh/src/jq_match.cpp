/**
 * @file jq_match.cpp
 * @brief The function behind jq's `match`, `test`, `capture`, `scan` and `sub`.
 */

#include "jq_natives.h"

#include <memory>
#include <utility>

#include "jq_ops.h"
#include "jq_regex.h"
#include "utf8.h"

namespace wbsh::jq_detail {

	struct MatchMode {
		RegexFlags flags;
		bool global = false;
	};

	static bool setModifier(char letter, MatchMode& mode) {
		switch (letter) {
			case 'g':
				mode.global = true;
				return true;
			case 'i':
				mode.flags.ignore_case = true;
				return true;
			case 'x':
				mode.flags.extended = true;
				return true;
			case 'm':
			case 'p':
				mode.flags.dot_matches_newline = true;
				return true;
			case 's':
				return true;
			case 'l':
				mode.flags.longest = true;
				return true;
			case 'n':
				mode.flags.not_empty = true;
				return true;
			default:
				return false;
		}
	}

	/// An error value, or null.
	static Value parseModifiers(const Value& modifiers, MatchMode& mode) {
		if (modifiers.is(Kind::Null)) return Value();
		if (!modifiers.is(Kind::String)) return typeError(modifiers, "is not a string");

		for (const char letter : modifiers.text()) {
			if (!setModifier(letter, mode)) {
				return Value::error(modifiers.text() + " is not a valid modifier string");
			}
		}

		return Value();
	}

	struct CompiledRegex {
		std::string pattern;
		std::string modifiers;
		PerlRegex regex;
	};

	// A filter usually runs the same expression on every input, so the last
	// one is kept. Each jq has a thread of its own.
	static PerlRegex& compiledRegex(const std::string& pattern, const Value& modifiers,
	                                const RegexFlags& flags) {
		thread_local std::unique_ptr<CompiledRegex> last;
		const std::string letters = modifiers.is(Kind::String) ? modifiers.text() : "";
		if (last != nullptr && last->pattern == pattern && last->modifiers == letters) {
			return last->regex;
		}

		last = std::make_unique<CompiledRegex>();
		last->pattern = pattern;
		last->modifiers = letters;
		last->regex.compile(pattern, flags);
		return last->regex;
	}

	using Characters = std::vector<char32_t>;

	static Value textOf(const Characters& text, const RegexGroup& group) {
		std::string out;
		for (std::size_t i = group.start; i < group.end; ++i) appendUtf8(out, text[i]);
		return Value::string(std::move(out));
	}

	static Value position(std::size_t value) {
		return Value::number(static_cast<double>(value));
	}

	static Value groupName(const std::string& name) {
		return name.empty() ? Value() : Value::string(name);
	}

	static Value matchedCapture(const Characters& text, const RegexGroup& group,
	                            const std::string& name) {
		Value capture = Value::object();
		Fields& fields = capture.mutableFields();
		fields.set("offset", position(group.start));
		fields.set("length", position(group.end - group.start));
		fields.set("string", textOf(text, group));
		fields.set("name", groupName(name));
		return capture;
	}

	static Value emptyCapture(Value offset, Value string, const std::string& name) {
		Value capture = Value::object();
		Fields& fields = capture.mutableFields();
		fields.set("offset", std::move(offset));
		fields.set("string", std::move(string));
		fields.set("length", Value::number(0));
		fields.set("name", groupName(name));
		return capture;
	}

	// In an empty match every group counts as empty at the same place.
	static Value captureOf(const Characters& text, const RegexGroup& match, const RegexGroup& group,
	                       const std::string& name) {
		const Value nothing = Value::string("");
		if (match.start == match.end) return emptyCapture(position(match.start), nothing, name);
		if (group.start == RegexGroup::kUnset) return emptyCapture(Value::number(-1), Value(), name);
		if (group.start == group.end) return emptyCapture(position(group.start), nothing, name);
		return matchedCapture(text, group, name);
	}

	static Value describeMatch(const Characters& text, const std::vector<RegexGroup>& groups,
	                           const std::vector<std::string>& names) {
		Items captures;
		for (std::size_t i = 1; i < groups.size(); ++i) {
			captures.push_back(captureOf(text, groups[0], groups[i], names[i]));
		}

		Value match = Value::object();
		Fields& fields = match.mutableFields();
		fields.set("offset", position(groups[0].start));
		fields.set("length", position(groups[0].end - groups[0].start));
		fields.set("string", textOf(text, groups[0]));
		fields.set("captures", Value::array(std::move(captures)));
		return match;
	}

	static Value regexFailure(const PerlRegex& regex) {
		return Value::error("Regex failure: " + regex.error());
	}

	static Value findMatches(PerlRegex& regex, const Characters& text, bool global) {
		Items matches;
		std::vector<RegexGroup> groups;
		std::size_t from = 0;
		while (from <= text.size() && regex.search(text, from, groups)) {
			matches.push_back(describeMatch(text, groups, regex.groupNames()));
			from = groups[0].end + (groups[0].start == groups[0].end ? 1 : 0);
			if (!global) break;
		}

		if (!regex.error().empty()) return regexFailure(regex);
		return Value::array(std::move(matches));
	}

	Value matchRegex(Host&, Value* args) {
		if (!args[0].is(Kind::String)) {
			return typeError(args[0], "cannot be matched, as it is not a string");
		}

		if (!args[1].is(Kind::String)) return typeError(args[1], "is not a string");

		MatchMode mode;
		Value problem = parseModifiers(args[2], mode);
		if (problem.is(Kind::Error)) return problem;

		PerlRegex& regex = compiledRegex(args[1].text(), args[2], mode.flags);
		if (!regex.isValid()) return regexFailure(regex);

		const Characters text = decodeText(args[0].text());
		if (!args[3].truthy()) return findMatches(regex, text, mode.global);

		std::vector<RegexGroup> groups;
		const bool found = regex.search(text, 0, groups);
		return regex.error().empty() ? Value::boolean(found) : regexFailure(regex);
	}

}  // namespace wbsh::jq_detail
