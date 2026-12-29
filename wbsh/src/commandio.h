#pragma once

/**
 * @file commandio.h
 * @brief The standard streams of the command running on this thread.
 *
 * A built-in stage of a pipeline runs on a thread of the shell, so stdin,
 * stdout and stderr, which belong to the process, are not its own. Code a
 * command runs uses these instead; on the shell's own thread they are the
 * process's streams unless a CommandStreams is in force.
 */

#include <cstdio>

namespace wbsh {

	std::FILE* cmdIn();
	std::FILE* cmdOut();
	std::FILE* cmdErr();

	bool stdinIsTty();
	bool stdoutIsTty();
	bool stderrIsTty();

	/// Whether @p handle, a HANDLE, is a real console; NUL is not.
	bool isConsoleHandle(void* handle);

	/// Flushes the command's stdout and stderr.
	void flushCommandOutput();

	struct StandardStreams {
		std::FILE* in;
		std::FILE* out;
		std::FILE* err;
	};

	/// The three streams in force here, for a thread the command starts.
	StandardStreams commandStreams();

	/**
	 * @brief Gives this thread other streams for its lifetime.
	 *
	 * The streams stay the caller's to close.
	 */
	class CommandStreams {
	public:
		explicit CommandStreams(const StandardStreams& streams);
		~CommandStreams();

		CommandStreams(const CommandStreams&) = delete;
		CommandStreams& operator=(const CommandStreams&) = delete;

	private:
		StandardStreams outer_;
	};

}  // namespace wbsh
