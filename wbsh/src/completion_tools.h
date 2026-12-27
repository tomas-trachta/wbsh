#pragma once

/**
 * @file completion_tools.h
 * @brief What Tab offers after the commands it knows by name: options of the
 *        carried commands, make targets, ssh hosts, signals, processes, and
 *        the completion scripts that other tools bring along.
 */

#include <string>
#include <vector>

namespace wbsh {

	class Environment;
	class Executor;

	/** The words typed so far, the command first, without the one being completed. */
	using TypedWords = std::vector<std::string>;

	/** The long options of a command wbsh carries; empty for one it does not. */
	std::vector<std::string> carriedCommandOptions(const std::string& command);

	/** The targets of the makefile that `make` with these words would read. */
	std::vector<std::string> makeTargets(Executor& exec, const TypedWords& words);

	/** Host names of ~/.ssh/config, its includes and ~/.ssh/known_hosts. */
	std::vector<std::string> sshHosts(Executor& exec);

	/** `-HUP`, `-INT`, ... as `kill` takes them. */
	std::vector<std::string> signalOptions();

	/** Process ids, each as `PID<TAB>program` the way completion scripts describe a match. */
	std::vector<std::string> describedProcessIds();
	std::vector<std::string> processNames();

	std::vector<std::string> yarnCommands();
	std::vector<std::string> scoopWords(Executor& exec, const TypedWords& words);

	/**
	 * @brief Defines the completion of @p command from the script the tool
	 *        itself prints (`gh completion -s bash`), or, for git, the one Git
	 *        for Windows installs.
	 *
	 * What a tool printed is kept in %LOCALAPPDATA%\wbsh\completions until its
	 * program file changes. WBSH_NO_COMPLETION_SCRIPTS turns this off.
	 * The spec is marked as loaded_by_tab.
	 */
	void loadToolCompletion(Executor& exec, const std::string& command);

}  // namespace wbsh
