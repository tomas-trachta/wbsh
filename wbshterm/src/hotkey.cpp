/**
 * @file hotkey.cpp
 * @brief Registering a system-wide key and letting it go.
 */

#include "hotkey.h"

#include "keymap.h"

namespace wbshterm {

	void Hotkey::follow(HWND window, const std::string& binding) {
		if (window_ != nullptr && binding == binding_) return;

		release();
		KeyPress key;
		if (!parseKeyBinding(binding, key)) return;
		if (::RegisterHotKey(window, id_, hotkeyModifiers(key), key.virtual_key) == 0) return;

		window_  = window;
		binding_ = binding;
	}

	void Hotkey::release() {
		if (window_ != nullptr) ::UnregisterHotKey(window_, id_);
		window_ = nullptr;
	}

} /* namespace wbshterm */
