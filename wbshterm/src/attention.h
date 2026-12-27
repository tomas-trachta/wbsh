#pragma once

/**
 * @file attention.h
 * @brief What a program wants the user to know, and what the window does about it.
 */

#include "config.h"

#include <cstdint>
#include <string>
#include <vector>

namespace wbshterm {

	/** A message for the user; one line each, the title may be empty. */
	struct Notice {
		std::string title;
		std::string body;
	};

	struct EndedCommand {
		std::string   line;               ///< empty when the shell did not send it
		int           exit_status = -1;   ///< -1 when the shell did not say
		std::uint64_t ran_ms      = 0;
	};

	/** The states of OSC 9;4, by their numbers there. */
	enum class ProgressState {
		None   = 0,
		Normal = 1,
		Error  = 2,
		Busy   = 3,
		Paused = 4,
	};

	struct Progress {
		ProgressState state   = ProgressState::None;
		int           percent = 0;
	};

	bool operator==(const Progress& left, const Progress& right);
	bool operator!=(const Progress& left, const Progress& right);

	/** Where the screen sends what asks for attention. */
	class AttentionHandler {
	public:
		virtual ~AttentionHandler() = default;

		virtual void rang() = 0;
		virtual void noticed(const Notice& notice) = 0;
		virtual void progressed(const Progress& progress) = 0;
		virtual void commandEnded(const EndedCommand& command) = 0;
	};

	/**
	 * OSC 9;text. False for the numbered commands other terminals gave the
	 * same code to, 9;4 among them.
	 */
	bool parsePlainNotice(const std::string& body, Notice& out_notice);

	/** OSC 777;notify;title;text. */
	bool parseNotifyNotice(const std::string& body, Notice& out_notice);

	/** OSC 9;4;state;percent. An error or a pause without a percentage keeps the last. */
	bool parseProgress(const std::string& body, Progress& progress);

	/** OSC 99, whose title and text may come in several pieces. */
	class NoticeParts {
	public:
		/** True once the notice is whole. */
		bool add(const std::string& body, Notice& out_notice);

	private:
		void begin(const std::string& id);

		std::string id_;
		std::string title_;
		std::string body_;
	};

	/** What one pane has said since it was last asked. */
	struct PaneNews {
		bool         rang          = false;
		bool         has_notice    = false;
		bool         command_ended = false;
		Notice       notice;
		EndedCommand command;
	};

	/** The mark on a tab in the background, until it is shown. */
	enum class TabMark {
		None,
		Done,
		Failed,
		Called,   ///< it rang the bell or sent a notice
	};

	/** The mark in a word, for the list of tabs; empty for none. */
	std::string tabMarkText(TabMark mark);

	/** Whether the user is looking: at this window, and at the pane's tab. */
	struct Onlooker {
		bool window_focused = false;
		bool tab_shown      = false;
	};

	struct Reaction {
		TabMark mark   = TabMark::None;
		bool    flash  = false;
		bool    notify = false;
		Notice  notice;
	};

	/** Nothing at all for a pane the user is looking at. */
	Reaction reactionTo(const PaneNews& news, const Onlooker& onlooker,
		const AttentionSettings& settings, const std::string& tab_name);

	/** The one bar the taskbar button has room for: trouble first, then the least done. */
	Progress combinedProgress(const std::vector<Progress>& all);

} /* namespace wbshterm */
