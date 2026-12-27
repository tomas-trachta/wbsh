/**
 * @file close_request.cpp
 * @brief Which panes a close ends, and how the question about them reads.
 */

#include "close_request.h"

#include "utf8.h"

namespace wbshterm {

	namespace close_detail {

		static const std::size_t kMostNamed      = 5;
		static const std::size_t kLongestCommand = 60;

		static std::wstring scopeName(CloseScope scope) {
			switch (scope) {
			case CloseScope::Pane:      return L"this pane";
			case CloseScope::Tab:       return L"this tab";
			case CloseScope::OtherTabs:
			case CloseScope::TabsAfter: return L"these tabs";
			case CloseScope::Window:
			default:                    return L"this window";
			}
		}

		// A command may span lines and be as long as anyone cares to type;
		// the box shows the start of it on one line.
		static std::wstring shownCommand(const std::string& command) {
			std::wstring text = widenUtf8(command);
			for (wchar_t& letter : text) {
				if (letter < L' ') letter = L' ';
			}

			if (text.size() <= kLongestCommand) return text;

			text.resize(kLongestCommand);
			const bool split_pair = text.back() >= 0xD800 && text.back() < 0xDC00;
			if (split_pair) text.pop_back();
			return text + L"\u2026";
		}

		static std::wstring commandList(const std::vector<std::string>& commands) {
			std::wstring list;
			std::size_t named = 0;

			for (const std::string& command : commands) {
				if (command.empty() || named == kMostNamed) continue;

				list += L"    " + shownCommand(command) + L"\n";
				++named;
			}

			if (named != 0 && named < commands.size()) {
				list += L"    and " + std::to_wstring(commands.size() - named) + L" more\n";
			}

			return list;
		}

	} /* namespace close_detail */

	bool closesTab(CloseScope scope, std::size_t index, std::size_t asked) {
		switch (scope) {
		case CloseScope::Tab:       return index == asked;
		case CloseScope::OtherTabs: return index != asked;
		case CloseScope::TabsAfter: return index > asked;
		case CloseScope::Window:    return true;
		case CloseScope::Pane:
		default:                    return false;
		}
	}

	std::size_t tabHolding(const Pane* pane, const TabList& tabs) {
		for (std::size_t index = 0; index < tabs.count(); ++index) {
			for (const PaneNode* leaf : tabs.at(index).panes.leaves()) {
				if (leaf->pane() == pane) return index;
			}
		}

		return tabs.count();
	}

	CloseRequest resolveClose(const CloseRequest& request, const TabList& tabs) {
		CloseRequest resolved = request;

		if (resolved.scope == CloseScope::Pane) {
			const std::size_t index = tabHolding(resolved.pane, tabs);
			if (index == tabs.count() || tabs.at(index).panes.leaves().size() > 1) return resolved;

			resolved.scope = CloseScope::Tab;
			resolved.tab   = &tabs.at(index);
		}

		const bool only_tab = tabs.count() == 1 && tabs.indexOf(resolved.tab) == 0;
		if (resolved.scope == CloseScope::Tab && only_tab) resolved.scope = CloseScope::Window;
		return resolved;
	}

	std::vector<const Pane*> panesClosedBy(const CloseRequest& request, const TabList& tabs) {
		std::vector<const Pane*> panes;
		if (request.scope == CloseScope::Pane) {
			if (tabHolding(request.pane, tabs) != tabs.count()) panes.push_back(request.pane);
			return panes;
		}

		const std::size_t asked = tabs.indexOf(request.tab);
		if (request.scope != CloseScope::Window && asked == tabs.count()) return panes;

		for (std::size_t index = 0; index < tabs.count(); ++index) {
			if (!closesTab(request.scope, index, asked)) continue;

			for (const PaneNode* leaf : tabs.at(index).panes.leaves()) {
				panes.push_back(leaf->pane());
			}
		}

		return panes;
	}

	std::wstring closeQuestion(CloseScope scope, const std::vector<std::string>& commands) {
		const std::wstring place = close_detail::scopeName(scope);
		const std::wstring running = commands.size() == 1
			? L"A command is"
			: std::to_wstring(commands.size()) + L" commands are";

		std::wstring list = close_detail::commandList(commands);
		if (!list.empty()) list = L"\n" + list;

		return running + L" still running in " + place + L".\n" + list + L"\nClose "
			+ place + L" and end " + (commands.size() == 1 ? L"it?" : L"them?");
	}

} /* namespace wbshterm */
