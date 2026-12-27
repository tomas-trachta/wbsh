#pragma once

/**
 * @file close_request.h
 * @brief What a close takes with it, and the question asked before it does.
 */

#include "tabs.h"

#include <cstddef>
#include <string>
#include <vector>

namespace wbshterm {

	enum class CloseScope {
		Pane,
		Tab,
		OtherTabs,
		TabsAfter,
		Window,
	};

	/**
	 * @brief A close asked for, by a key, a click, the menu or a script.
	 *
	 * @p tab is the tab it was asked on and @p pane the pane, for a scope
	 * that needs one. Both are only ever compared against what is still
	 * open, never followed: either may end while the question is up.
	 */
	struct CloseRequest {
		CloseScope  scope = CloseScope::Window;
		const Tab*  tab   = nullptr;
		const Pane* pane  = nullptr;
	};

	/** Whether the tab at @p index goes, asked on the one at @p asked. */
	bool closesTab(CloseScope scope, std::size_t index, std::size_t asked);

	/** Where the tab with @p pane in it sits, or tabs.count() once it is gone. */
	std::size_t tabHolding(const Pane* pane, const TabList& tabs);

	/** A tab's only pane is the whole tab, and the only tab the whole window. */
	CloseRequest resolveClose(const CloseRequest& request, const TabList& tabs);

	/** The panes that go when @p request is carried out. */
	std::vector<const Pane*> panesClosedBy(const CloseRequest& request, const TabList& tabs);

	/**
	 * @brief The question to ask before ending @p commands, one per busy pane.
	 *
	 * A command whose text the shell never sent is an empty string, and is
	 * counted rather than named.
	 */
	std::wstring closeQuestion(CloseScope scope, const std::vector<std::string>& commands);

} /* namespace wbshterm */
