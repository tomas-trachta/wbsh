/**
 * @file box_input.cpp
 * @brief Keys and pasted text for the one-line boxes drawn over the grid.
 */

#include "box_input.h"

#include "utf8.h"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif /* WIN32_LEAN_AND_MEAN */
#include <windows.h>

namespace wbshterm {

	namespace box_detail {

		static const std::size_t kLongestLine = 1024;

		static bool belongsToWindows(const KeyPress& press) {
			if (isModifierKey(press.virtual_key)) return true;
			if (press.virtual_key == VK_PROCESSKEY || press.virtual_key == VK_PACKET) return true;

			return press.virtual_key == VK_F4 && press.alt && !press.control;
		}

		// Ctrl and Alt together are AltGr, which types the layout's own
		// characters; either one alone makes a shortcut.
		static bool typesText(const KeyPress& press) {
			return press.control == press.alt;
		}

		static bool isAltLetter(const KeyPress& press, unsigned int letter) {
			return press.alt && !press.control && press.virtual_key == letter;
		}

		static bool isControl(char32_t code) {
			return code < 0x20 || (code >= 0x7F && code <= 0x9F);
		}

	} /* namespace box_detail */

	BoxKey boxKeyFor(const KeyPress& press) {
		if (box_detail::belongsToWindows(press)) return BoxKey::System;
		if (isPasteKey(press)) return BoxKey::Paste;
		if (box_detail::isAltLetter(press, 'C')) return BoxKey::ToggleCase;
		if (box_detail::isAltLetter(press, 'R')) return BoxKey::ToggleRegex;

		switch (press.virtual_key) {
		case VK_RETURN: return BoxKey::Confirm;
		case VK_ESCAPE: return BoxKey::Dismiss;
		case VK_BACK:   return BoxKey::Erase;
		case VK_UP:     return BoxKey::Up;
		case VK_DOWN:   return BoxKey::Down;
		case VK_PRIOR:  return BoxKey::PageUp;
		case VK_NEXT:   return BoxKey::PageDown;
		default:        break;
		}

		return box_detail::typesText(press) ? BoxKey::Text : BoxKey::Nothing;
	}

	std::u32string pastedLine(const std::string& utf8) {
		std::u32string line;
		SurrogateJoiner surrogates;

		for (const wchar_t unit : widenUtf8(utf8)) {
			char32_t code = 0;
			if (!surrogates.take(unit, code)) continue;

			const bool line_ends = code == U'\r' || code == U'\n';
			if (line_ends && !line.empty()) break;
			if (box_detail::isControl(code)) continue;

			line.push_back(code);
			if (line.size() == box_detail::kLongestLine) break;
		}

		return line;
	}

} /* namespace wbshterm */
