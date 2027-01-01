#pragma once

/**
 * @file config.h
 * @brief The settings file: fonts, colours, cursor, window.
 */

#include "theme.h"

#include <string>
#include <vector>

namespace wbshterm {

	enum class CursorStyle {
		Block,
		Bar,
		Underline,
	};

	/** How glyph edges are smoothed; Auto does what Windows is set to. */
	enum class TextAntialias {
		Auto,
		ClearType,
		Grayscale,
	};

	/** The name a config file and init.lua know @p mode by. */
	const char* antialiasName(TextAntialias mode);

	/** The mode called @p name, or @p fallback when none is. */
	TextAntialias antialiasFrom(const std::string& name, TextAntialias fallback);

	struct FontSettings {
		std::wstring family = L"Cascadia Mono";
		float        size   = 11.0f;
		float        line_height = 1.0f;
		TextAntialias antialias  = TextAntialias::Auto;

		/** Families tried for glyphs the main font lacks: emoji, CJK, icons. */
		std::vector<std::wstring> fallback = {
			L"Segoe UI Emoji", L"Microsoft YaHei UI", L"Segoe UI Symbol",
		};
	};

	/** remember opens a window with the size and place of the last one closed. */
	struct WindowSettings {
		int   padding = 10;
		float opacity = 1.0f;
		int   columns = 100;
		int   rows    = 30;
		bool  remember = true;
	};

	struct CursorSettings {
		CursorStyle style = CursorStyle::Block;
		bool        blink = true;
	};

	/** Ways to copy beyond the copy keys; each changes what an old habit does. */
	struct SelectionSettings {
		bool copy_on_select = false;
		bool ctrl_c_copies  = false;
	};

	struct LinkSettings {
		/// Whether a click opens a printed path on another computer. Merely
		/// looking such a file up signs in there with the Windows account.
		bool network_paths = false;
	};

	struct TitleBarSettings {
		bool custom   = true;
		int  height   = 38;
		bool on_right = true;
	};

	/** What the right Alt key means when the layout also uses it as AltGr. */
	enum class RightAltRole {
		AltGr,
		Meta,
	};

	/** new_window is a system-wide hotkey, full_screen this window's; empty turns one off. */
	struct KeyboardSettings {
		RightAltRole right_alt  = RightAltRole::AltGr;
		std::string  new_window = "ctrl+alt+t";
		std::string  full_screen = "f11";
	};

	/**
	 * @brief Tabs along the top; enabled false keeps the one-session window
	 *        and its keys for the shell.
	 *
	 * classic_keys adds the browser's Ctrl+T and Ctrl+1 to 9. Its Ctrl+W is
	 * left out: the shell deletes a word with it. confirm_close asks before
	 * a pane, tab or window goes in which a command is running. reuse_window
	 * opens a folder or profile asked for on the command line as a tab of a
	 * window that is already there.
	 */
	struct TabSettings {
		bool enabled       = true;
		bool classic_keys  = true;
		bool confirm_close = true;
		bool reuse_window  = false;
	};

	struct PaneSettings {
		std::string prefix       = "ctrl+b";
		int         divider      = 6;
		bool        focus_border = true;
		bool        status       = true;
	};

	/** The bar along the bottom: whether it is there, and what it reports. */
	struct StatusBarSettings {
		bool enabled    = true;
		bool cpu        = true;
		bool memory     = true;
		bool disk       = true;
		bool battery    = true;
		bool clock      = true;
		int  refresh_ms = 2000;
	};

	/**
	 * @brief What the terminal does with the shell's marks: a gutter mark
	 *        per command, the time it took once that passes a threshold,
	 *        the editor Ctrl+click opens a file:line in, and whether the
	 *        panes and their directories come back at the next start.
	 *
	 * @p editor is a command line with {file}, {line} and {column} in it;
	 * empty opens the file with its associated program instead.
	 */
	struct ShellSettings {
		bool        marks             = true;
		int         duration_after_ms = 1000;
		std::string editor;
		bool        restore_session   = false;
	};

	/**
	 * @brief What the terminal does about a pane the user is not looking at:
	 *        when its command ends, or its program rings or sends a notice.
	 *
	 * long_command is how many seconds a command has to run before its end
	 * is worth the taskbar and a notification; 0 is never.
	 */
	struct AttentionSettings {
		bool mark_tabs        = true;
		bool flash_taskbar    = true;
		bool taskbar_progress = true;
		bool notifications    = true;
		int  long_command     = 30;
	};

	/** Which monitor the drop-down comes down on. */
	enum class DropDownMonitor {
		Cursor,
		Focus,
		Primary,
	};

	const char* dropDownMonitorName(DropDownMonitor monitor);
	DropDownMonitor dropDownMonitorFrom(const std::string& name, DropDownMonitor fallback);

	/**
	 * @brief `wbshterm --drop-down`: its system-wide key, empty for none, and
	 *        how much of the monitor's height it takes, in percent.
	 */
	struct DropDownSettings {
		std::string     key;
		int             height  = 50;
		DropDownMonitor monitor = DropDownMonitor::Cursor;
		bool            hide_on_focus_loss = false;
	};

	/** Another way to open a tab; whatever is empty is as in any other tab. */
	struct Profile {
		std::string name;
		std::string command;
		std::string directory;
		std::string theme;
		std::string title;
	};

	struct Config {
		FontSettings   font;
		WindowSettings window;
		CursorSettings cursor;
		PaneSettings   panes;
		TabSettings    tabs;
		KeyboardSettings keyboard;
		TitleBarSettings titlebar;
		StatusBarSettings statusbar;
		ShellSettings  shell;
		SelectionSettings selection;
		LinkSettings links;
		AttentionSettings attention;
		DropDownSettings dropdown;
		std::vector<Profile> profiles;
		Palette        palette;
		std::string    theme_name      = "catppuccin-mocha";
		int            scrollback_lines = 10000;
		int            scrollback_disk_mb = 1024;
		bool           startup_fetch    = true;
	};

	/** Sets one palette colour by its config key; false if the key is not one. */
	bool applyPaletteKey(const std::string& key, const std::string& value, Palette& palette);

	/** A theme file's text: the twenty colours, with the name in a comment. */
	std::string paletteToText(const std::string& name, const Palette& palette);

	/**
	 * @brief Creates the themes folder and fills in whatever is missing.
	 *
	 * Every built-in theme is written out as a file, so the folder shows
	 * what a theme looks like and any of them can be edited or copied. A
	 * file already there is left alone: these are the user's now.
	 */
	bool ensureThemesDirectory(const std::wstring& directory);

	/** The themes folder beside a config file, where a user's own palettes live. */
	std::wstring themesDirectory(const std::wstring& config_path);

	/**
	 * @brief Every theme that can be chosen: the built-ins plus @p directory.
	 *
	 * A file named nord.conf shadows the built-in of that name, so a shipped
	 * palette can be adjusted without losing its place in the menu.
	 */
	std::vector<std::string> availableThemeNames(const std::wstring& directory);

	/** Resolves a theme name against the folder first, then the built-ins. */
	bool findTheme(const std::wstring& directory, const std::string& name, Palette& out_palette);

	/** %APPDATA%\\wbshterm\\wbshterm.conf, or empty when APPDATA is unset. */
	std::wstring defaultConfigPath();

	/**
	 * @brief Reads @p path over the defaults already in @p config.
	 *
	 * Unknown keys and unreadable values are skipped rather than fatal:
	 * a typo in one line must not cost the user their terminal. Returns
	 * false only when the file cannot be read at all.
	 */
	bool loadConfig(const std::wstring& path, Config& config, std::string& out_error);

	/** Writes the documented default file, creating directories as needed. */
	bool writeDefaultConfig(const std::wstring& path);

	/**
	 * @brief Sets one key in the file, leaving every other line alone.
	 *
	 * Menu choices have to survive a restart, and the file is the user's:
	 * comments, ordering and unrelated settings all stay as written. A
	 * missing section or key is appended rather than reported.
	 */
	bool updateConfigValue(const std::wstring& path, const std::string& section,
		const std::string& key, const std::string& value);

	/** Last write time, for noticing edits without re-reading the file. */
	unsigned long long configStamp(const std::wstring& path);

	/**
	 * @brief One stamp covering the config and the theme file it names.
	 *
	 * A theme is its own file now, so watching only the config would leave
	 * an edit to a palette sitting there until something else changed.
	 */
	unsigned long long settingsStamp(const std::wstring& config_path,
		const std::string& theme_name);

} /* namespace wbshterm */
