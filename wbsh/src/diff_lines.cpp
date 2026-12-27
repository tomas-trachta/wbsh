/**
 * @file diff_lines.cpp
 * @brief Lines for `diff`: splitting files, deciding which lines count as
 *        equal, and which changes `-B` and `-I` leave out.
 */

#include "diff_internal.h"

#include <cctype>
#include <cstddef>
#include <deque>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace wbsh::diff_detail {

	static bool isSpace(char c) {
		return std::isspace(static_cast<unsigned char>(c)) != 0;
	}

	void splitLines(LineFile& file) {
		const std::string_view content = file.content;
		std::size_t start = 0;
		while (start < content.size()) {
			const std::size_t newline = content.find('\n', start);
			const bool complete = newline != std::string_view::npos;
			const std::size_t end = complete ? newline + 1 : content.size();
			file.lines.push_back(content.substr(start, end - start));
			start = end;
		}
	}

	static void lowerCase(std::string& text) {
		for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	}

	static std::string withoutSpace(std::string_view line) {
		std::string out;
		for (const char c : line) {
			if (!isSpace(c)) out.push_back(c);
		}

		return out;
	}

	static std::string withSingleSpaces(std::string_view line) {
		std::string out;
		for (const char c : line) {
			if (!isSpace(c)) out.push_back(c);
			else if (out.empty() || out.back() != ' ') out.push_back(' ');
		}

		return out;
	}

	static void dropTrailingSpace(std::string& text) {
		while (!text.empty() && isSpace(text.back())) text.pop_back();
	}

	static std::string withExpandedTabs(std::string_view line, int tab_size) {
		std::string out;
		const std::size_t stop = static_cast<std::size_t>(tab_size);
		for (const char c : line) {
			if (c != '\t') out.push_back(c);
			else out.append(stop - out.size() % stop, ' ');
		}

		return out;
	}

	static bool comparesRawLines(const Options& options) {
		return options.ignored_space == IgnoredSpace::None && !options.ignore_tab_expansion
			&& !options.ignore_case;
	}

	// Lines that count as equal give the same text.
	static std::string comparableText(std::string_view line, const Options& options) {
		std::string text(line);
		if (options.ignored_space == IgnoredSpace::All) text = withoutSpace(line);
		else if (options.ignored_space == IgnoredSpace::Amount) text = withSingleSpaces(line);
		else if (options.ignore_tab_expansion) text = withExpandedTabs(line, options.tab_size);

		if (options.ignored_space != IgnoredSpace::None) dropTrailingSpace(text);
		if (options.ignore_case) lowerCase(text);
		return text;
	}

	struct Classes {
		std::unordered_map<std::string_view, int> numbers;
		std::deque<std::string> texts;
	};

	static int classOf(std::string_view line, const Options& options, Classes& classes) {
		const int next = static_cast<int>(classes.numbers.size());
		if (comparesRawLines(options)) return classes.numbers.emplace(line, next).first->second;

		classes.texts.push_back(comparableText(line, options));
		const auto added = classes.numbers.emplace(classes.texts.back(), next);
		if (!added.second) classes.texts.pop_back();
		return added.first->second;
	}

	void classifyLines(const LineFile& left, const LineFile& right, const Options& options,
	                   std::vector<int>& left_classes, std::vector<int>& right_classes) {
		Classes classes;
		classes.numbers.reserve(left.lines.size() + right.lines.size() / 4);
		left_classes.reserve(left.lines.size());
		right_classes.reserve(right.lines.size());

		for (const std::string_view line : left.lines) {
			left_classes.push_back(classOf(line, options, classes));
		}

		for (const std::string_view line : right.lines) {
			right_classes.push_back(classOf(line, options, classes));
		}
	}

	static std::string_view withoutNewline(std::string_view line) {
		if (!line.empty() && line.back() == '\n') line.remove_suffix(1);
		return line;
	}

	static bool isBlankLine(std::string_view line, const Options& options) {
		if (options.ignored_space == IgnoredSpace::None) return line.empty();

		for (const char c : line) {
			if (!isSpace(c)) return false;
		}

		return true;
	}

	static bool isIgnoredLine(std::string_view line, const Options& options) {
		const std::string_view text = withoutNewline(line);
		if (options.ignore_blank_lines && isBlankLine(text, options)) return true;
		if (options.ignored_lines.empty()) return false;

		const std::string subject(text);
		for (const PosixRegex& regex : options.ignored_lines) {
			if (regex.test(subject)) return true;
		}

		return false;
	}

	static bool areIgnoredLines(const LineFile& file, std::size_t start, std::size_t count,
			const Options& options) {
		for (std::size_t i = start; i < start + count; ++i) {
			if (!isIgnoredLine(file.lines[i], options)) return false;
		}

		return true;
	}

	bool markIgnorable(const LineFile& left, const LineFile& right, const Options& options,
	                   std::vector<Change>& changes) {
		if (!options.ignore_blank_lines && options.ignored_lines.empty()) return !changes.empty();

		bool any_counts = false;
		for (Change& change : changes) {
			change.ignorable = areIgnoredLines(left, change.old_start, change.removed, options)
				&& areIgnoredLines(right, change.new_start, change.added, options);
			if (!change.ignorable) any_counts = true;
		}

		return any_counts;
	}

}  // namespace wbsh::diff_detail
