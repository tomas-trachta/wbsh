#pragma once

/**
 * @file kitty_keys.h
 * @brief The kitty keyboard protocol: its flags, their stack, and the key encoding.
 *
 * https://sw.kovidgoyal.net/kitty/keyboard-protocol/
 */

#include <cstddef>
#include <string>
#include <vector>

#include "keymap.h"

namespace wbshterm {

	static const unsigned int kKittyDisambiguate  = 1;
	static const unsigned int kKittyEventTypes    = 2;
	static const unsigned int kKittyAlternateKeys = 4;
	static const unsigned int kKittyAllKeys       = 8;
	static const unsigned int kKittyText          = 16;
	static const unsigned int kKittyEveryFlag     = 31;

	/** The flags programs push and pop; the last one pushed is in effect. */
	class KittyFlagStack {
	public:
		unsigned int current() const { return flags_.empty() ? 0 : flags_.back(); }

		/** A full stack loses its oldest entry. */
		void push(unsigned int flags);

		void pop(std::size_t count);

		/** Mode 1 replaces the flags in effect, 2 adds to them and 3 takes away. */
		void change(unsigned int flags, int mode);

		void clear() { flags_.clear(); }

	private:
		std::vector<unsigned int> flags_;
	};

	enum class KeyAction {
		Press   = 1,
		Repeat  = 2,
		Release = 3,
	};

	/** One key event, with what the keyboard layout makes of the key. */
	struct KittyKey {
		KeyPress     press;
		unsigned int scan_code = 0;
		bool         enhanced  = false;
		KeyAction    action    = KeyAction::Press;
		bool         super     = false;
		bool         caps_lock = false;
		bool         num_lock  = false;

		char32_t       plain   = 0;   ///< the key's character with no modifier, 0 for none
		char32_t       shifted = 0;   ///< and with Shift
		std::u32string text;          ///< what the press typed, control characters included
	};

	/**
	 * @brief Encodes a key event under @p flags, or returns "" when it is not reported.
	 *
	 * Text that no flag turns into an escape code comes back as UTF-8, so
	 * the character messages behind the event must not be sent as well.
	 */
	std::string encodeKittyKey(const KittyKey& key, unsigned int flags, const KeyModes& modes);

} /* namespace wbshterm */
