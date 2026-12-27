/**
 * @file window_tab_look.cpp
 * @brief Renaming and colouring tabs, and reaching the ones that do not fit.
 */

#include "window.h"

#include "utf8.h"

#include <windowsx.h>

#include <algorithm>
#include <string>
#include <vector>

namespace wbshterm {

	namespace tab_look_detail {

		static std::wstring menuLabel(const std::string& name) {
			std::wstring label;
			for (const wchar_t letter : widenUtf8(name)) {
				if (letter == L'&') label.push_back(L'&');
				label.push_back(letter);
			}

			return label;
		}

		static const std::size_t kProfileCommands = 10000;

		static void appendProfiles(HMENU menu, const std::vector<Profile>& profiles) {
			for (std::size_t index = 0; index < profiles.size(); ++index) {
				::AppendMenuW(menu, MF_STRING, kProfileCommands + index,
					menuLabel(profiles[index].name).c_str());
			}

			if (!profiles.empty()) ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
		}

		// Tabs count from 1: 0 is a menu closed without a choice.
		static HMENU buildTabListMenu(const std::vector<std::string>& names,
				const TabList& tabs, const std::vector<Profile>& profiles) {
			HMENU menu = ::CreatePopupMenu();
			appendProfiles(menu, profiles);
			for (std::size_t index = 0; index < names.size(); ++index) {
				const UINT ticked = index == tabs.activeIndex() ? MF_CHECKED : MF_UNCHECKED;
				const std::string mark = tabMarkText(tabs.at(index).mark);
				const std::string label = mark.empty() ? names[index] : names[index] + "\t" + mark;
				::AppendMenuW(menu, MF_STRING | ticked, index + 1, menuLabel(label).c_str());
			}

			return menu;
		}

	} /* namespace tab_look_detail */

	// A second press on a tab's label renames it; on the close mark and the
	// new-tab button it is a press like the first.
	bool TerminalWindow::tabStripTakesDoubleClick(LPARAM lparam) {
		const D2D1_POINT_2F point = mouseDips(lparam);
		const TabHit hit = tab_strip_.hitAt(point.x, point.y);
		if (hit.part != TabPart::Tab) return false;

		beginTabRename(static_cast<std::size_t>(hit.index));
		return true;
	}

	void TerminalWindow::beginTabRename(std::size_t index) {
		if (index >= tabs_.count() || !tabStripShown()) return;

		prefix_pending_ = false;
		tab_rename_.begin(&tabs_.at(index), tabNames()[index]);
		tab_strip_.reveal(static_cast<int>(index));
		::InvalidateRect(window_, nullptr, FALSE);
	}

	// An empty name hands the tab back to what runs in it.
	void TerminalWindow::endTabRename(bool keep) {
		if (!tab_rename_.active()) return;

		const std::size_t index = renamedTab();
		const bool named = tab_rename_.changed();
		if (keep && named && index < tabs_.count()) {
			tabs_.at(index).look.name = tab_rename_.text();
		}

		tab_rename_.end();
		::InvalidateRect(window_, nullptr, FALSE);
	}

	std::size_t TerminalWindow::renamedTab() const {
		for (std::size_t index = 0; index < tabs_.count(); ++index) {
			if (&tabs_.at(index) == tab_rename_.tab()) return index;
		}

		return tabs_.count();
	}

	void TerminalWindow::followTabRename() {
		if (!tab_rename_.active()) return;
		if (renamedTab() == tabs_.count() || !tabStripShown()) endTabRename(false);
	}

	bool TerminalWindow::tabRenameTakesKey(const KeyPress& press) {
		switch (boxKeyFor(press)) {
		case BoxKey::System:  return false;
		case BoxKey::Text:    return false;
		case BoxKey::Confirm: endTabRename(true); break;
		case BoxKey::Dismiss: endTabRename(false); break;
		case BoxKey::Erase:   tab_rename_.backspace(); break;
		case BoxKey::Paste:   pasteFromClipboard(); break;
		default:              break;
		}

		::InvalidateRect(window_, nullptr, FALSE);
		return true;
	}

	void TerminalWindow::typeIntoTabName(const std::u32string& text) {
		tab_rename_.typeText(text);
		::InvalidateRect(window_, nullptr, FALSE);
	}

	void TerminalWindow::colorTab(std::size_t index, int color) {
		if (index >= tabs_.count() || color < 0) return;

		tabs_.at(index).look.color = color;
		::InvalidateRect(window_, nullptr, FALSE);
	}

	// The strip has the wheel to itself only while tabs are out of sight.
	bool TerminalWindow::tabStripTakesWheel(const D2D1_POINT_2F& point, int delta) {
		if (!tab_strip_.overflows() || !tab_strip_.holdsPoint(point.x, point.y)) return false;

		const int steps = tab_wheel_.linesFor(delta, 1);
		if (tab_strip_.scrollBy(-steps)) ::InvalidateRect(window_, nullptr, FALSE);
		return true;
	}

	// The chosen profile goes by its name and the tab by its address: the
	// settings and the tabs may both have changed while the menu was open.
	void TerminalWindow::showTabList() {
		const D2D1_RECT_F button = tab_strip_.listRect();
		POINT where = { static_cast<LONG>(button.left), static_cast<LONG>(button.bottom) };
		where.x = ::MulDiv(where.x, static_cast<int>(dpi_), USER_DEFAULT_SCREEN_DPI);
		where.y = ::MulDiv(where.y, static_cast<int>(dpi_), USER_DEFAULT_SCREEN_DPI);
		::ClientToScreen(window_, &where);

		HMENU menu = tab_look_detail::buildTabListMenu(tabNames(), tabs_,
			config_.profiles);
		const std::vector<Profile> profiles = config_.profiles;
		std::vector<const Tab*> listed;
		for (std::size_t index = 0; index < tabs_.count(); ++index) {
			listed.push_back(&tabs_.at(index));
		}

		const int command = ::TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, where.x, where.y,
			0, window_, nullptr);
		::DestroyMenu(menu);
		const auto chosen = static_cast<std::size_t>(std::max(command, 0));
		if (chosen >= tab_look_detail::kProfileCommands) {
			openProfile(profiles[chosen - tab_look_detail::kProfileCommands].name);
		} else if (chosen != 0) {
			activateTab(tabs_.indexOf(listed[chosen - 1]));
		}
	}

	void TerminalWindow::renameTab(const std::string& name) {
		if (tabs_.empty()) return;

		TabRename typed;
		typed.begin(&tabs_.active(), std::string());
		typed.typeText(pastedLine(name));
		tabs_.active().look.name = typed.text();
		::InvalidateRect(window_, nullptr, FALSE);
	}

	bool TerminalWindow::setTabColor(const std::string& name) {
		const int color = tabColorNamed(name);
		colorTab(tabs_.activeIndex(), color);
		return color >= 0;
	}

} /* namespace wbshterm */
