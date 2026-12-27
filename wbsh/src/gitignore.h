#pragma once

/**
 * @file gitignore.h
 * @brief The rules of one .gitignore file.
 */

#include <string>
#include <vector>

namespace wbsh {

	struct IgnoreRule {
		std::vector<std::string> segments;
		bool negated = false;
		bool directories_only = false;
		bool anchored = false;
	};

	enum class IgnoreVerdict { None, Ignored, Kept };

	/// Blank lines and comments are left out; a trailing CR is dropped.
	std::vector<IgnoreRule> parseIgnoreRules(const std::vector<std::string>& lines);

	/// What the last matching rule says about @p path, which is relative to the
	/// directory of the .gitignore and uses `/`. A file below an ignored
	/// directory is not looked up there: the caller does not descend into it.
	IgnoreVerdict ignoreVerdict(const std::vector<IgnoreRule>& rules, const std::string& path,
	                            bool is_directory);

}  // namespace wbsh
