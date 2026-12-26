#pragma once

/**
 * @file keyboard_hook.h
 * @brief One key watched in every program, from a thread that does nothing else.
 */

#include "keymap.h"

#include <windows.h>

#include <thread>

namespace wbshterm {

	/**
	 * @brief Picks one binding out of every key pressed on the machine.
	 *
	 * The binding is kept from everything else, and a held key counts
	 * once, not once per repeat.
	 */
	class KeyWatch {
	public:
		enum class Verdict {
			Pass,
			Swallow,
			Fire,
		};

		explicit KeyWatch(const KeyPress& key) : key_(key) {}

		unsigned int virtualKey() const { return key_.virtual_key; }

		/** @p press is the key and the modifiers held as it moved. */
		Verdict judge(const KeyPress& press, bool down);

	private:
		KeyPress key_;
		bool     held_ = false;
	};

	/**
	 * @brief A low-level keyboard hook on its own thread.
	 *
	 * Windows calls such a hook on the thread that installed it and holds
	 * every key in every program back until it answers, so that thread
	 * must never be busy. It is handed its key when it starts and shares
	 * nothing after that: another key means another thread.
	 */
	class KeyboardHook {
	public:
		KeyboardHook() = default;
		~KeyboardHook() { stop(); }

		KeyboardHook(const KeyboardHook&)            = delete;
		KeyboardHook& operator=(const KeyboardHook&) = delete;

		/** Posts WM_HOTKEY with @p id to @p window per press; false if Windows refused the hook. */
		bool start(const KeyPress& key, HWND window, int id);

		/** Returns once the hook is gone and nothing more will be posted. */
		void stop();

		bool watches(const KeyPress& key) const { return thread_.joinable() && sameKey(key, key_); }

	private:
		KeyPress    key_;
		std::thread thread_;
	};

} /* namespace wbshterm */
