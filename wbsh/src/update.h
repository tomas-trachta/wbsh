#pragma once

/**
 * @file update.h
 * @brief `wbsh update` and the opt-in notice about a newer release.
 */

#include <string>
#include <vector>

namespace wbsh {

	class Environment;

	/// `wbsh update [--check]`; returns the exit status.
	int runUpdate(const std::vector<std::string>& args);

	/// With WBSH_UPDATE_CHECK set: names a newer release that an earlier check
	/// found, and starts the next check, at most one a day, in the background.
	void announceUpdate(const Environment& env);

}  // namespace wbsh
