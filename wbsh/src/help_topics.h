#pragma once

/**
 * @file help_topics.h
 * @brief What `help NAME` and `man NAME` say about the shell's builtins, and
 *        the topics `help` has for the keywords.
 */

#include <string>
#include <vector>

namespace wbsh {

	class Executor;

	/// The text about a shell builtin or keyword, in lines of at most 72
	/// columns; nullptr when there is none for @p name.
	const char* helpText(const std::string& name);

	struct KeywordTopic {
		const char* name;
		/// One form per line.
		const char* synopsis;
		const char* summary;
	};

	const KeywordTopic* keywordTopicsBegin();
	const KeywordTopic* keywordTopicsEnd();

	/// Prints helpText() indented, after an empty line; nothing without one.
	void printHelpText(const std::string& name);

	/// The `help` builtin.
	int helpBuiltin(Executor& exec, const std::vector<std::string>& args);

}  // namespace wbsh
