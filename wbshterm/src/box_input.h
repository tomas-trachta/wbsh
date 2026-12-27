#pragma once

/**
 * @file box_input.h
 * @brief What keys and the clipboard mean to an open search box or picker.
 */

#include "keymap.h"

#include <string>

namespace wbshterm {

	enum class BoxKey {
		Text,        ///< the character it makes, if any, is typed into the box
		Confirm,
		Dismiss,
		Erase,
		Up,
		Down,
		PageUp,
		PageDown,
		Paste,
		ToggleCase,
		ToggleRegex,
		Nothing,     ///< means nothing here, and is still kept from the shell
		System,      ///< Windows' own: a modifier, an input method, Alt+F4
	};

	BoxKey boxKeyFor(const KeyPress& press);

	/**
	 * @brief The part of pasted @p utf8 a one-line box takes.
	 *
	 * The first line that has text in it, without control characters and
	 * cut to a length a line of a terminal could have.
	 */
	std::u32string pastedLine(const std::string& utf8);

} /* namespace wbshterm */
