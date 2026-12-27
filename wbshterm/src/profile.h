#pragma once

/**
 * @file profile.h
 * @brief Profiles, and the request to open a tab that one wbshterm hands another.
 */

#include "config.h"

#include <string>
#include <vector>

namespace wbshterm {

	/** How to open a tab; empty is the window's shell, where a new window would start. */
	struct TabStart {
		std::wstring directory;   ///< goes before the profile's own
		std::string  profile;
	};

	/** By its exact name, else regardless of ASCII case; null when there is none. */
	const Profile* findProfile(const std::vector<Profile>& profiles, const std::string& name);

	/** A folder from the settings: a leading ~ and %NAME% replaced, backslashes throughout. */
	std::wstring expandedDirectory(const std::string& directory);

	/** A command from the settings, with %NAME% replaced. */
	std::wstring expandedCommand(const std::string& command);

	/**
	 * A folder from the command line, made absolute; false when it is not
	 * one. In "C:\" the closing quote is escaped and arrives as part of it.
	 */
	bool folderArgument(const std::wstring& argument, std::wstring& out_directory);

	/**
	 * @brief A tab to be opened by a window of another process.
	 *
	 * It names a profile and never carries a command, so that whoever sends
	 * one can only start what the user has put into the settings.
	 */
	struct OpenRequest {
		std::wstring config_path;
		TabStart     tab;
	};

	std::string openRequestText(const OpenRequest& request);
	bool parseOpenRequest(const std::string& text, OpenRequest& out_request);

	/** One argument as CommandLineToArgvW reads it back. */
	std::wstring quotedArgument(const std::wstring& argument);

	/** The command line for one more window: @p arguments without what was for this one. */
	std::wstring commandLineForNewWindow(const std::vector<std::wstring>& arguments);

} /* namespace wbshterm */
