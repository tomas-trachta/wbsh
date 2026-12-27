#pragma once

/**
 * @file executor_internal.h
 * @brief What the executor's source files share and nothing else needs.
 */

#include <string>
#include <utility>
#include <vector>

#include "ast.h"
#include "executor.h"

namespace wbsh::executor_detail {

	using NameValueList = std::vector<std::pair<std::string, std::string>>;

	/// Expanding the words or values acts on nothing: no `$(...)`, `${x:=v}`, `$((i++))`.
	bool wordsExpandHere(const std::vector<Word>& words);
	bool assignmentsExpandHere(const std::vector<Assignment>& assignments);

	/// False, with the error reported, when a word fails to expand.
	bool expandStageWords(Expander& expander, const std::vector<Word>& words,
	                      std::vector<std::string>& argv);
	NameValueList expandPrefixAssignments(Expander& expander,
	                                      const std::vector<Assignment>& assignments);

	int callBuiltinWithAssigns(Executor& exec, const std::string& name,
	                           const std::vector<std::string>& args,
	                           const NameValueList& assigns);

#ifdef _WIN32
	/// Makes @p target the file @p fd is open on and closes @p fd.
	void moveFdTo(int fd, int target);

	/// The file a standard descriptor is open on, as a HANDLE.
	void* standardHandle(int fd);
#endif  // _WIN32

}  // namespace wbsh::executor_detail
