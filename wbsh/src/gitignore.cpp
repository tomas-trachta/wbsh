/**
 * @file gitignore.cpp
 * @brief The rules of one .gitignore file.
 */

#include "gitignore.h"

#include <cstddef>

#include "fnmatch.h"

namespace wbsh {

	namespace gitignore_detail {

		static const char* const kAnyDirectories = "**";

		static std::vector<std::string> splitPath(const std::string& path) {
			std::vector<std::string> segments;
			std::size_t start = 0;
			while (start <= path.size()) {
				std::size_t end = path.find('/', start);
				if (end == std::string::npos) end = path.size();
				if (end > start) segments.push_back(path.substr(start, end - start));
				start = end + 1;
			}

			return segments;
		}

		static std::string withoutTrailingBlanks(std::string line) {
			while (!line.empty() && line.back() == '\r') line.pop_back();
			while (!line.empty() && line.back() == ' ') {
				const bool escaped = line.size() > 1 && line[line.size() - 2] == '\\';
				if (escaped) break;

				line.pop_back();
			}

			return line;
		}

		static bool parseRule(const std::string& raw, IgnoreRule& rule) {
			std::string line = withoutTrailingBlanks(raw);
			if (line.empty() || line[0] == '#') return false;

			if (line[0] == '!') {
				rule.negated = true;
				line.erase(0, 1);
			}

			if (!line.empty() && line.back() == '/') {
				rule.directories_only = true;
				line.pop_back();
			}

			rule.anchored = line.find('/') != std::string::npos;
			rule.segments = splitPath(line);
			return !rule.segments.empty();
		}

		struct SegmentMatch {
			const std::vector<std::string>& pattern;
			const std::vector<std::string>& path;
		};

		static bool matchesFrom(const SegmentMatch& match, std::size_t p, std::size_t s);

		// `**` stands for any number of directories; at the end it needs one
		// name at least, so `dir/**` leaves `dir` itself alone.
		static bool matchesAnyDepth(const SegmentMatch& match, std::size_t p, std::size_t s) {
			if (p + 1 == match.pattern.size()) return s < match.path.size();

			for (std::size_t skip = s; skip <= match.path.size(); ++skip) {
				if (matchesFrom(match, p + 1, skip)) return true;
			}

			return false;
		}

		static bool matchesFrom(const SegmentMatch& match, std::size_t p, std::size_t s) {
			if (p == match.pattern.size()) return s == match.path.size();
			if (match.pattern[p] == kAnyDirectories) return matchesAnyDepth(match, p, s);
			if (s == match.path.size()) return false;
			return fnmatchFull(match.pattern[p], match.path[s]) && matchesFrom(match, p + 1, s + 1);
		}

		static bool ruleMatches(const IgnoreRule& rule, const std::vector<std::string>& path,
				bool is_directory) {
			if (rule.directories_only && !is_directory) return false;
			if (!rule.anchored) return fnmatchFull(rule.segments[0], path.back());
			return matchesFrom({ rule.segments, path }, 0, 0);
		}

	}  // namespace gitignore_detail

	std::vector<IgnoreRule> parseIgnoreRules(const std::vector<std::string>& lines) {
		std::vector<IgnoreRule> rules;
		for (const std::string& line : lines) {
			IgnoreRule rule;
			if (gitignore_detail::parseRule(line, rule)) rules.push_back(rule);
		}

		return rules;
	}

	IgnoreVerdict ignoreVerdict(const std::vector<IgnoreRule>& rules, const std::string& path,
			bool is_directory) {
		const std::vector<std::string> segments = gitignore_detail::splitPath(path);
		if (segments.empty()) return IgnoreVerdict::None;

		for (std::size_t i = rules.size(); i-- > 0;) {
			if (!gitignore_detail::ruleMatches(rules[i], segments, is_directory)) continue;
			return rules[i].negated ? IgnoreVerdict::Kept : IgnoreVerdict::Ignored;
		}

		return IgnoreVerdict::None;
	}

}  // namespace wbsh
