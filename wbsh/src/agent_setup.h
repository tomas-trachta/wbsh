#pragma once

/**
 * @file agent_setup.h
 * @brief `wbsh setup claude-code`: makes wbsh the shell of Claude Code's Bash tool.
 */

#include <string>
#include <vector>

namespace wbsh {

	/// `wbsh setup claude-code [--undo | --refresh]`; returns the exit status.
	int runSetup(const std::vector<std::string>& args);

}  // namespace wbsh
