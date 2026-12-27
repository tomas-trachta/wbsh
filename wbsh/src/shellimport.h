#pragma once

/**
 * @file shellimport.h
 * @brief `wbsh-import`: aliases, exported variables and history of a bash
 *        or PowerShell used before.
 */

#include <string>

namespace wbsh {

	class Executor;

	/**
	 * One line for the first interactive start of a user without a
	 * ~/.wbshrc and a history file: what wbsh-import would bring over.
	 * Empty when there is nothing, or the start is not the first.
	 */
	std::string importHint(Executor& exec);

}  // namespace wbsh
