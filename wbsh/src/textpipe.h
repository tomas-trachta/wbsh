#pragma once

/**
 * @file textpipe.h
 * @brief A descriptor that reads a given text, with no file behind it.
 */

#include <string>

namespace wbsh {

	/// A CRT descriptor reading @p text to its end; -1 with errno set on
	/// failure.
	int openTextPipe(std::string text);

}  // namespace wbsh
