#pragma once

/**
 * @file tab_name.h
 * @brief What a tab is called: a name given to it, what runs in it, or its folder.
 */

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace wbshterm {

	/** What a tab was given; no name and no colour leave it as it comes. */
	struct TabLook {
		std::string name;
		int         color = 0;   ///< the theme's ANSI colour 1 to 6, or 0 for none
		std::string profile;     ///< the profile it was opened with, or empty
	};

	/** What a tab's focused pane has said about itself. */
	struct TabFacts {
		std::string   given;
		std::string   directory;
		std::string   title;
		std::string   command;
		std::string   profile;
		bool          titled_by_command = false;
		std::uint64_t running_ms = 0;
	};

	/**
	 * @brief The name for the strip.
	 *
	 * A given name wins. A command that has run for a second shows the title
	 * it has set, else its own line with the folder after it; the ones over
	 * sooner would only make the strip flicker. Otherwise it is the folder,
	 * and for a shell that does not report one its title or its profile.
	 */
	std::string tabName(const TabFacts& facts);

	/** The names colours have in the menu, init.lua and session.txt, "none" first. */
	const std::vector<std::string>& tabColorNames();

	/** The number @p name stands for, or -1 for a name that is none of them. */
	int tabColorNamed(const std::string& name);

	/** The line being typed into a tab. */
	class TabRename {
	public:
		/** The first key replaces @p shown, as in a file being renamed. */
		void begin(const void* tab, const std::string& shown);
		void end() { tab_ = nullptr; }

		bool active() const { return tab_ != nullptr; }
		const void* tab() const { return tab_; }

		void typeText(const std::u32string& text);
		void backspace();

		std::string text() const;

		/** False until a key is pressed: Enter alone then names nothing. */
		bool changed() const { return !untouched_; }

		/** The text with a caret, or its end when there are more than @p letters. */
		std::wstring shown(std::size_t letters) const;

	private:
		const void*    tab_ = nullptr;
		std::u32string text_;
		bool           untouched_ = false;
	};

} /* namespace wbshterm */
