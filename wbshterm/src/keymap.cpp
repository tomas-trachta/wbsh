/**
 * @file keymap.cpp
 * @brief The xterm encodings, grouped by the shape of the sequence.
 */

#include "keymap.h"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif /* WIN32_LEAN_AND_MEAN */
#include <windows.h>

namespace wbshterm {

	static const char kEsc = '\x1b';

	struct CursorKey {
		unsigned int virtual_key;
		char         final_byte;
	};

	struct NumberedKey {
		unsigned int virtual_key;
		int          number;
	};

	static const CursorKey kCursorKeys[] = {
		{ VK_UP,    'A' },
		{ VK_DOWN,  'B' },
		{ VK_RIGHT, 'C' },
		{ VK_LEFT,  'D' },
		{ VK_HOME,  'H' },
		{ VK_END,   'F' },
	};

	static const NumberedKey kNumberedKeys[] = {
		{ VK_INSERT, 2 },
		{ VK_DELETE, 3 },
		{ VK_PRIOR,  5 },
		{ VK_NEXT,   6 },
		{ VK_F5,     15 },
		{ VK_F6,     17 },
		{ VK_F7,     18 },
		{ VK_F8,     19 },
		{ VK_F9,     20 },
		{ VK_F10,    21 },
		{ VK_F11,    23 },
		{ VK_F12,    24 },
	};

	static const CursorKey kFunctionKeys[] = {
		{ VK_F1, 'P' },
		{ VK_F2, 'Q' },
		{ VK_F3, 'R' },
		{ VK_F4, 'S' },
	};

	int modifierParameter(const KeyPress& key) {
		int parameter = 1;
		if (key.shift)   parameter += 1;
		if (key.alt)     parameter += 2;
		if (key.control) parameter += 4;
		return parameter;
	}

	bool isModifierKey(unsigned int virtual_key) {
		switch (virtual_key) {
		case VK_SHIFT:
		case VK_LSHIFT:
		case VK_RSHIFT:
		case VK_CONTROL:
		case VK_LCONTROL:
		case VK_RCONTROL:
		case VK_MENU:
		case VK_LMENU:
		case VK_RMENU:
		case VK_LWIN:
		case VK_RWIN:
		case VK_CAPITAL:
		case VK_NUMLOCK:
		case VK_SCROLL:
			return true;
		default:
			return false;
		}
	}

	bool sameKey(const KeyPress& press, const KeyPress& binding) {
		return press.virtual_key == binding.virtual_key
			&& press.control == binding.control
			&& press.alt == binding.alt
			&& press.shift == binding.shift;
	}

	bool isPasteKey(const KeyPress& press) {
		if (press.virtual_key == 'V' && press.control && !press.alt) return true;
		return press.virtual_key == VK_INSERT && press.shift && !press.control;
	}

	unsigned int win32ControlState(const Win32KeyState& state) {
		unsigned int flags = 0;
		if (state.right_alt) flags |= RIGHT_ALT_PRESSED;
		if (state.left_alt) flags |= LEFT_ALT_PRESSED;
		if (state.right_control) flags |= RIGHT_CTRL_PRESSED;
		if (state.left_control) flags |= LEFT_CTRL_PRESSED;
		if (state.shift) flags |= SHIFT_PRESSED;
		if (state.num_lock) flags |= NUMLOCK_ON;
		if (state.scroll_lock) flags |= SCROLLLOCK_ON;
		if (state.caps_lock) flags |= CAPSLOCK_ON;
		if (state.enhanced) flags |= ENHANCED_KEY;
		return flags;
	}

	static bool hasModifier(const KeyPress& key) {
		return modifierParameter(key) != 1;
	}

	static std::string csi(const std::string& body) {
		std::string bytes(1, kEsc);
		bytes += '[';
		bytes += body;
		return bytes;
	}

	std::string encodeWin32Key(const Win32KeyEvent& event) {
		std::string body = std::to_string(event.virtual_key);
		body += ";" + std::to_string(event.scan_code);
		body += ";" + std::to_string(event.unicode);
		body += event.down ? ";1;" : ";0;";
		body += std::to_string(event.control_state);
		body += ";" + std::to_string(event.repeat == 0 ? 1u : event.repeat);
		body += "_";
		return csi(body);
	}

	static std::string ss3(char final_byte) {
		std::string bytes(1, kEsc);
		bytes += 'O';
		bytes += final_byte;
		return bytes;
	}

	static std::string encodeCursorKey(const KeyPress& key, const KeyModes& modes,
			char final_byte) {
		if (hasModifier(key)) {
			return csi("1;" + std::to_string(modifierParameter(key)) + final_byte);
		}

		if (modes.application_cursor) return ss3(final_byte);
		return csi(std::string(1, final_byte));
	}

	static std::string encodeNumberedKey(const KeyPress& key, int number) {
		const std::string prefix = std::to_string(number);
		if (hasModifier(key)) {
			return csi(prefix + ";" + std::to_string(modifierParameter(key)) + "~");
		}

		return csi(prefix + "~");
	}

	static std::string encodeFunctionKey(const KeyPress& key, char final_byte) {
		if (hasModifier(key)) {
			return csi("1;" + std::to_string(modifierParameter(key)) + final_byte);
		}

		return ss3(final_byte);
	}

	// Keys Windows would otherwise turn into a character, but which a
	// terminal spells differently once a modifier is held.
	// ConPTY follows the xterm convention, where DEL is Backspace and BS is
	// Ctrl+Backspace. Windows hands us BS for a plain press, so sending the
	// character message through unchanged arrives as Ctrl+Backspace and the
	// shell deletes a word, or nothing at all.
	static std::string encodeBackspace(const KeyPress& key) {
		const char erase = key.control ? '\x08' : '\x7f';
		if (!key.alt) return std::string(1, erase);

		std::string bytes(1, kEsc);
		bytes += erase;
		return bytes;
	}

	static std::string encodeModifiedTextKey(const KeyPress& key) {
		if (key.virtual_key == VK_SPACE && key.control && !key.alt) return std::string(1, '\0');
		if (key.virtual_key == VK_BACK) return encodeBackspace(key);

		if (key.virtual_key == VK_TAB && key.shift && !key.control && !key.alt) {
			return csi("Z");
		}

		return std::string();
	}

	std::string encodeKeyPress(const KeyPress& key, const KeyModes& modes) {
		for (const CursorKey& entry : kCursorKeys) {
			if (entry.virtual_key == key.virtual_key) {
				return encodeCursorKey(key, modes, entry.final_byte);
			}
		}

		for (const NumberedKey& entry : kNumberedKeys) {
			if (entry.virtual_key == key.virtual_key) return encodeNumberedKey(key, entry.number);
		}

		for (const CursorKey& entry : kFunctionKeys) {
			if (entry.virtual_key == key.virtual_key) {
				return encodeFunctionKey(key, entry.final_byte);
			}
		}

		return encodeModifiedTextKey(key);
	}

	// Pasted text is text, not keys: an ESC in it could end bracketed paste
	// (ESC[201~) and send the rest as typed commands, and other controls act
	// as editing keys. Tab and line breaks stay; C1 controls go too, which
	// arrive as the UTF-8 pairs C2 80 .. C2 9F.
	static bool isPastedControl(const std::string& text, std::size_t i) {
		const auto byte = static_cast<unsigned char>(text[i]);
		if (byte == '\t' || byte == '\n' || byte == '\r') return false;
		if (byte < 0x20 || byte == 0x7F) return true;
		if (byte != 0xC2 || i + 1 >= text.size()) return false;

		const auto next = static_cast<unsigned char>(text[i + 1]);
		return next >= 0x80 && next <= 0x9F;
	}

	std::string encodePaste(const std::string& text, const KeyModes& modes) {
		std::string body;
		for (std::size_t i = 0; i < text.size(); ++i) {
			if (text[i] == '\r' && i + 1 < text.size() && text[i + 1] == '\n') continue;
			if (isPastedControl(text, i)) {
				if (static_cast<unsigned char>(text[i]) == 0xC2) ++i;
				continue;
			}

			body.push_back(text[i] == '\n' ? '\r' : text[i]);
		}

		if (!modes.bracketed_paste) return body;

		std::string bytes = csi("200~");
		bytes += body;
		bytes += csi("201~");
		return bytes;
	}

	static std::string quotedIfSpaced(const std::string& path) {
		if (path.find(' ') == std::string::npos) return path;
		return "\"" + path + "\"";
	}

	std::string joinDroppedPaths(const std::vector<std::string>& paths) {
		std::string joined;
		for (const std::string& path : paths) {
			if (!joined.empty()) joined += ' ';
			joined += quotedIfSpaced(path);
		}

		return joined;
	}

	struct NamedKey {
		const char*  name;
		unsigned int virtual_key;
	};

	static const NamedKey kNamedKeys[] = {
		{ "enter",     VK_RETURN }, { "backspace", VK_BACK },   { "delete",   VK_DELETE },
		{ "insert",    VK_INSERT }, { "home",      VK_HOME },   { "end",      VK_END },
		{ "pageup",    VK_PRIOR },  { "pagedown",  VK_NEXT },   { "up",       VK_UP },
		{ "down",      VK_DOWN },   { "left",      VK_LEFT },   { "right",    VK_RIGHT },
		{ "f1",  VK_F1 },  { "f2",  VK_F2 },  { "f3",  VK_F3 },  { "f4",  VK_F4 },
		{ "f5",  VK_F5 },  { "f6",  VK_F6 },  { "f7",  VK_F7 },  { "f8",  VK_F8 },
		{ "f9",  VK_F9 },  { "f10", VK_F10 }, { "f11", VK_F11 }, { "f12", VK_F12 },
	};

	static bool namedBindingKey(const std::string& name, unsigned int& out_key) {
		for (const NamedKey& key : kNamedKeys) {
			if (name == key.name) {
				out_key = key.virtual_key;
				return true;
			}
		}

		return false;
	}

	static bool virtualKeyNamed(const std::string& name, unsigned int& out_key) {
		if (name.size() == 1) {
			const char letter = name[0];
			if (letter >= 'a' && letter <= 'z') {
				out_key = static_cast<unsigned int>(letter - 'a' + 'A');
				return true;
			}

			if ((letter >= 'A' && letter <= 'Z') || (letter >= '0' && letter <= '9')) {
				out_key = static_cast<unsigned int>(letter);
				return true;
			}

			return false;
		}

		if (name == "space")  { out_key = VK_SPACE;  return true; }
		if (name == "tab")    { out_key = VK_TAB;    return true; }
		if (name == "escape") { out_key = VK_ESCAPE; return true; }

		return namedBindingKey(name, out_key);
	}

	static std::string nextBindingPart(const std::string& text, std::size_t& at) {
		const std::size_t plus = text.find('+', at);
		const std::size_t end = plus == std::string::npos ? text.size() : plus;

		std::string part;
		for (std::size_t i = at; i < end; ++i) {
			const char letter = text[i];
			if (letter == ' ' || letter == '\t') continue;

			part.push_back(letter >= 'A' && letter <= 'Z'
				? static_cast<char>(letter - 'A' + 'a')
				: letter);
		}

		at = end == text.size() ? end : end + 1;
		return part;
	}

	bool parseKeyBinding(const std::string& text, KeyPress& out_key) {
		KeyPress parsed;
		bool named = false;

		std::size_t at = 0;
		while (at < text.size()) {
			const std::string part = nextBindingPart(text, at);
			if (part == "ctrl" || part == "control") { parsed.control = true; continue; }
			if (part == "alt")   { parsed.alt = true; continue; }
			if (part == "shift") { parsed.shift = true; continue; }

			if (named || !virtualKeyNamed(part, parsed.virtual_key)) return false;
			named = true;
		}

		if (!named) return false;

		out_key = parsed;
		return true;
	}

	unsigned int hotkeyModifiers(const KeyPress& key) {
		unsigned int modifiers = MOD_NOREPEAT;
		if (key.control) modifiers |= MOD_CONTROL;
		if (key.alt)     modifiers |= MOD_ALT;
		if (key.shift)   modifiers |= MOD_SHIFT;
		return modifiers;
	}

	static bool isDigitFromOne(unsigned int virtual_key) {
		return virtual_key >= '1' && virtual_key <= '9';
	}

	static TabKey classicTabKey(const KeyPress& press, std::size_t& out_index) {
		if (press.virtual_key == 'T') return TabKey::NewTab;
		if (press.virtual_key == '9') return TabKey::LastTab;
		if (!isDigitFromOne(press.virtual_key)) return TabKey::None;

		out_index = static_cast<std::size_t>(press.virtual_key - '1');
		return TabKey::TabNumber;
	}

	TabKey tabKeyFor(const KeyPress& press, bool classic_keys, std::size_t& out_index) {
		if (!press.control || press.alt) return TabKey::None;

		if (press.virtual_key == VK_TAB) {
			return press.shift ? TabKey::PreviousTab : TabKey::NextTab;
		}

		if (!press.shift) return classic_keys ? classicTabKey(press, out_index) : TabKey::None;

		switch (press.virtual_key) {
		case 'T':      return TabKey::NewTab;
		case 'D':      return TabKey::DuplicateTab;
		case 'W':      return TabKey::ClosePane;
		case VK_PRIOR: return TabKey::MoveLeft;
		case VK_NEXT:  return TabKey::MoveRight;
		default:       return TabKey::None;
		}
	}

} /* namespace wbshterm */
