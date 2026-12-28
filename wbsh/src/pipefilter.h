#pragma once

/**
 * @file pipefilter.h
 * @brief Which carried commands can be a pipeline stage inside the shell.
 *
 * A filter reads its input to the end, writes its output and touches nothing
 * else of the shell, so it can run on a thread beside the shell's own code
 * instead of in another shell process.
 */

#include <string>
#include <vector>

namespace wbsh {

	enum class FilterUse {
		/// Needs a process: `tail -f`, `grep -r`, an awk program that runs commands.
		Process,
		/// Opens files by name, so nothing that may `cd` or take a descriptor
		/// number can run beside it.
		OpensFiles,
		/// Only its standard streams.
		StreamsOnly,
	};

	bool isPipelineFilter(const std::string& name);

	/// How `name args...` would use this process; Process for other commands.
	FilterUse filterUse(const std::string& name, const std::vector<std::string>& args);

}  // namespace wbsh
