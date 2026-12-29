/**
 * @file kitty_keys.cpp
 * @brief Key events as the kitty keyboard protocol spells them.
 */

#include "kitty_keys.h"

#include <algorithm>
#include <iterator>

#include "utf8.h"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif /* WIN32_LEAN_AND_MEAN */
#include <windows.h>

namespace wbshterm {

	static const std::size_t kMaxStackedFlags = 16;

	static const int kSuperBit    = 8;
	static const int kCapsLockBit = 64;
	static const int kNumLockBit  = 128;

	static const unsigned int kRightShiftScanCode = 0x36;

	struct KeyCode {
		unsigned int virtual_key;
		int          number;
		char         final_byte;
	};

	static const KeyCode kLegacyKeys[] = {
		{ VK_UP,     1, 'A' },  { VK_DOWN,   1, 'B' },  { VK_RIGHT,  1, 'C' },
		{ VK_LEFT,   1, 'D' },  { VK_CLEAR,  1, 'E' },  { VK_END,    1, 'F' },
		{ VK_HOME,   1, 'H' },  { VK_F1,     1, 'P' },  { VK_F2,     1, 'Q' },
		{ VK_F4,     1, 'S' },  { VK_INSERT, 2, '~' },  { VK_DELETE, 3, '~' },
		{ VK_PRIOR,  5, '~' },  { VK_NEXT,   6, '~' },  { VK_F3,    13, '~' },
		{ VK_F5,    15, '~' },  { VK_F6,    17, '~' },  { VK_F7,    18, '~' },
		{ VK_F8,    19, '~' },  { VK_F9,    20, '~' },  { VK_F10,   21, '~' },
		{ VK_F11,   23, '~' },  { VK_F12,   24, '~' },
	};

	// Without the extended bit these come from the keypad with Num Lock off.
	static const KeyCode kKeypadMotionKeys[] = {
		{ VK_LEFT,  57417, 'u' }, { VK_RIGHT,  57418, 'u' }, { VK_UP,     57419, 'u' },
		{ VK_DOWN,  57420, 'u' }, { VK_PRIOR,  57421, 'u' }, { VK_NEXT,   57422, 'u' },
		{ VK_HOME,  57423, 'u' }, { VK_END,    57424, 'u' }, { VK_INSERT, 57425, 'u' },
		{ VK_DELETE, 57426, 'u' },
	};

	static const KeyCode kUnicodeKeys[] = {
		{ VK_ESCAPE,   27,    'u' }, { VK_RETURN,   13,    'u' }, { VK_TAB,      9,     'u' },
		{ VK_BACK,     127,   'u' }, { VK_CAPITAL,  57358, 'u' }, { VK_SCROLL,   57359, 'u' },
		{ VK_NUMLOCK,  57360, 'u' }, { VK_SNAPSHOT, 57361, 'u' }, { VK_PAUSE,    57362, 'u' },
		{ VK_APPS,     57363, 'u' }, { VK_DECIMAL,  57409, 'u' }, { VK_DIVIDE,   57410, 'u' },
		{ VK_MULTIPLY, 57411, 'u' }, { VK_SUBTRACT, 57412, 'u' }, { VK_ADD,      57413, 'u' },
		{ VK_SEPARATOR, 57416, 'u' },
		{ VK_MEDIA_PLAY_PAUSE, 57430, 'u' }, { VK_MEDIA_STOP,       57432, 'u' },
		{ VK_MEDIA_NEXT_TRACK, 57435, 'u' }, { VK_MEDIA_PREV_TRACK, 57436, 'u' },
		{ VK_VOLUME_DOWN,      57438, 'u' }, { VK_VOLUME_UP,        57439, 'u' },
		{ VK_VOLUME_MUTE,      57440, 'u' },
		{ VK_LSHIFT,   57441, 'u' }, { VK_LCONTROL, 57442, 'u' }, { VK_LMENU,    57443, 'u' },
		{ VK_LWIN,     57444, 'u' }, { VK_RSHIFT,   57447, 'u' }, { VK_RCONTROL, 57448, 'u' },
		{ VK_RMENU,    57449, 'u' }, { VK_RWIN,     57450, 'u' },
	};

	static const KeyCode kKeypadEnter = { VK_RETURN, 57414, 'u' };

	static const int kF13Number     = 57376;
	static const int kKeypad0Number = 57399;

	void KittyFlagStack::push(unsigned int flags) {
		if (flags_.size() == kMaxStackedFlags) flags_.erase(flags_.begin());
		flags_.push_back(flags & kKittyEveryFlag);
	}

	void KittyFlagStack::pop(std::size_t count) {
		flags_.resize(flags_.size() - std::min(count, flags_.size()));
	}

	void KittyFlagStack::change(unsigned int flags, int mode) {
		if (flags_.empty()) flags_.push_back(0);

		const unsigned int known = flags & kKittyEveryFlag;
		switch (mode) {
		case 1:  flags_.back() = known; break;
		case 2:  flags_.back() |= known; break;
		case 3:  flags_.back() &= ~known; break;
		default: break;
		}
	}

	template <std::size_t Count>
	static bool findKey(const KeyCode (&table)[Count], unsigned int virtual_key,
			KeyCode& out_code) {
		const auto found = std::find_if(std::begin(table), std::end(table),
			[virtual_key](const KeyCode& entry) { return entry.virtual_key == virtual_key; });
		if (found == std::end(table)) return false;

		out_code = *found;
		return true;
	}

	// A key message names Shift, Ctrl and Alt without their side.
	static unsigned int sidedKey(const KittyKey& key) {
		switch (key.press.virtual_key) {
		case VK_SHIFT:   return key.scan_code == kRightShiftScanCode ? VK_RSHIFT : VK_LSHIFT;
		case VK_CONTROL: return key.enhanced ? VK_RCONTROL : VK_LCONTROL;
		case VK_MENU:    return key.enhanced ? VK_RMENU : VK_LMENU;
		default:         return key.press.virtual_key;
		}
	}

	static bool numberedInARow(unsigned int virtual_key, KeyCode& out_code) {
		if (virtual_key >= VK_F13 && virtual_key <= VK_F24) {
			out_code = { virtual_key, kF13Number + static_cast<int>(virtual_key - VK_F13), 'u' };
			return true;
		}

		if (virtual_key >= VK_NUMPAD0 && virtual_key <= VK_NUMPAD9) {
			const int digit = static_cast<int>(virtual_key - VK_NUMPAD0);
			out_code = { virtual_key, kKeypad0Number + digit, 'u' };
			return true;
		}

		return false;
	}

	static bool functionalCode(const KittyKey& key, unsigned int flags, KeyCode& out_code) {
		const unsigned int virtual_key = sidedKey(key);
		const bool keypad_apart = (flags & (kKittyDisambiguate | kKittyAllKeys)) != 0;
		if (keypad_apart && virtual_key == VK_RETURN && key.enhanced) {
			out_code = kKeypadEnter;
			return true;
		}

		if (keypad_apart && !key.enhanced && findKey(kKeypadMotionKeys, virtual_key, out_code)) return true;
		if (numberedInARow(virtual_key, out_code)) return true;
		if (findKey(kLegacyKeys, virtual_key, out_code)) return true;
		return findKey(kUnicodeKeys, virtual_key, out_code);
	}

	static bool isControlCode(char32_t code) {
		return code < 0x20 || (code >= 0x7F && code < 0xA0);
	}

	static bool typesText(const KittyKey& key) {
		return !key.text.empty()
			&& std::none_of(key.text.begin(), key.text.end(), isControlCode);
	}

	static bool commandModifierHeld(const KittyKey& key) {
		return key.press.control || key.press.alt || key.super;
	}

	static bool keepsLegacyBytes(const KittyKey& key) {
		const unsigned int virtual_key = key.press.virtual_key;
		return virtual_key == VK_TAB || virtual_key == VK_BACK
			|| (virtual_key == VK_RETURN && !key.enhanced);
	}

	static bool reported(const KittyKey& key, unsigned int flags) {
		const bool all_keys = (flags & kKittyAllKeys) != 0;
		if (isModifierKey(key.press.virtual_key)) {
			if (!all_keys || key.action == KeyAction::Repeat) return false;
		}

		if (key.action != KeyAction::Release) return true;
		if ((flags & kKittyEventTypes) == 0) return false;
		return all_keys || !keepsLegacyBytes(key);
	}

	// Lock keys show only when every key is an escape code: Num Lock is on
	// all day, and programs that match a whole sequence would miss theirs.
	static int modifiersField(const KittyKey& key, unsigned int flags) {
		int field = modifierParameter(key.press);
		if (key.super) field += kSuperBit;
		if ((flags & kKittyAllKeys) == 0) return field;

		if (key.caps_lock) field += kCapsLockBit;
		if (key.num_lock)  field += kNumLockBit;
		return field;
	}

	static std::string modifiersAndEvent(const KittyKey& key, unsigned int flags) {
		const int modifiers = modifiersField(key, flags);
		const bool event = (flags & kKittyEventTypes) != 0 && key.action != KeyAction::Press;
		if (event) {
			return std::to_string(modifiers) + ":" + std::to_string(static_cast<int>(key.action));
		}

		return modifiers == 1 ? std::string() : std::to_string(modifiers);
	}

	// CSI number ; modifiers:event ; text final, where trailing empty
	// fields are left out and a lone 1 before a letter is too.
	static std::string sequence(const std::string& number, const std::string& modifiers,
			const std::string& text, char final_byte) {
		std::string bytes = "\x1b[";
		const bool bare = modifiers.empty() && text.empty();
		const bool letter = final_byte != 'u' && final_byte != '~';
		if (!bare || !letter) bytes += number;
		if (!bare) bytes += ";" + modifiers;
		if (!text.empty()) bytes += ";" + text;

		bytes += final_byte;
		return bytes;
	}

	// The key's place on a US keyboard, which is where a program bound to
	// Ctrl+C looks when the active layout types another alphabet.
	static char32_t usLayoutCharacter(unsigned int scan_code) {
		static const char kRows[] =
			"\0\0" "1234567890-=" "\0\0" "qwertyuiop[]" "\0\0" "asdfghjkl;'`" "\0" "\\zxcvbnm,./";
		if (scan_code >= std::size(kRows)) return 0;
		return static_cast<char32_t>(kRows[scan_code]);
	}

	static std::string decimal(char32_t code) {
		return std::to_string(static_cast<unsigned long>(code));
	}

	static std::string characterNumber(const KittyKey& key, unsigned int flags) {
		std::string number = decimal(key.plain);
		if ((flags & kKittyAlternateKeys) == 0) return number;

		const char32_t shifted = key.press.shift && key.shifted != key.plain ? key.shifted : 0;
		const char32_t placed = usLayoutCharacter(key.scan_code);
		const bool elsewhere = placed != 0 && placed != key.plain;

		if (shifted != 0) number += ":" + decimal(shifted);
		if (elsewhere) {
			number += shifted != 0 ? ":" : "::";
			number += decimal(placed);
		}

		return number;
	}

	static std::string textField(const KittyKey& key, unsigned int flags) {
		const unsigned int needed = kKittyAllKeys | kKittyText;
		if ((flags & needed) != needed || !typesText(key)) return std::string();
		if (key.action == KeyAction::Release || commandModifierHeld(key)) return std::string();

		std::string field;
		for (const char32_t code : key.text) {
			if (!field.empty()) field += ":";
			field += decimal(code);
		}

		return field;
	}

	static std::string typedBytes(const KittyKey& key) {
		std::string bytes;
		if (key.press.alt && !key.text.empty()) bytes += '\x1b';
		for (const char32_t code : key.text) appendUtf8(bytes, code);
		return bytes;
	}

	static std::string legacyBytes(const KittyKey& key, const KeyModes& modes) {
		if (key.action == KeyAction::Release) return std::string();

		const std::string bytes = encodeKeyPress(key.press, modes);
		return bytes.empty() ? typedBytes(key) : bytes;
	}

	static bool functionalKeyIsLegacy(const KittyKey& key, const KeyCode& code,
			unsigned int flags) {
		if ((flags & kKittyAllKeys) != 0 || key.action == KeyAction::Release) return false;
		if (typesText(key)) return !commandModifierHeld(key) || (flags & kKittyDisambiguate) == 0;
		if (code.final_byte != 'u') return (flags & (kKittyDisambiguate | kKittyEventTypes)) == 0;
		if ((flags & kKittyDisambiguate) == 0) return true;

		return keepsLegacyBytes(key) && !commandModifierHeld(key) && !key.press.shift;
	}

	static bool characterKeyIsLegacy(const KittyKey& key, unsigned int flags) {
		if (key.plain == 0) return true;
		if ((flags & kKittyAllKeys) != 0 || key.action == KeyAction::Release) return false;
		return (flags & kKittyDisambiguate) == 0 || !commandModifierHeld(key);
	}

	std::string encodeKittyKey(const KittyKey& key, unsigned int flags, const KeyModes& modes) {
		if (!reported(key, flags)) return std::string();

		KeyCode code{};
		const std::string modifiers = modifiersAndEvent(key, flags);
		if (functionalCode(key, flags, code)) {
			if (functionalKeyIsLegacy(key, code, flags)) return legacyBytes(key, modes);
			return sequence(std::to_string(code.number), modifiers, textField(key, flags),
				code.final_byte);
		}

		if (characterKeyIsLegacy(key, flags)) return legacyBytes(key, modes);
		return sequence(characterNumber(key, flags), modifiers, textField(key, flags), 'u');
	}

} /* namespace wbshterm */
