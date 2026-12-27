#pragma once

/**
 * @file interrupt.h
 * @brief The Ctrl+C flag, shared by the interactive loop and the utils.
 *
 * The console handler runs on its own thread and can do nothing but set
 * a flag; whoever is running on the shell's thread looks at it when it
 * gets round to it. The interactive loop consumes it between lines; a
 * built-in command asks commandInterrupted() in its loops, mostly through
 * the read helpers and stdoutFailed() of coreutils_internal.h.
 */

#include <atomic>
#include <cstdio>

namespace wbsh {

	/** Routes Ctrl+C into the flag instead of ending the process. Idempotent. */
	void installCtrlCHandler();

	namespace interrupt_detail {
		extern std::atomic<bool> g_pending;

		void silenceRunningCommand();
	}  // namespace interrupt_detail

	/** True once Ctrl+C was pressed and nobody has taken it yet. */
	inline bool ctrlCPending() {
		return interrupt_detail::g_pending.load();
	}

	/** Returns whether Ctrl+C was pending, and clears it. */
	bool takeCtrlC();

	/// Signalled while Ctrl+C is pending (a HANDLE), for waits to wake on.
	void* ctrlCEvent();

	/**
	 * @brief True once Ctrl+C was pressed: the built-in command running now
	 *        should give up.
	 *
	 * After the first true answer the command's stdout and stderr go
	 * nowhere until it has returned (see InterruptibleCommand). It can wind
	 * up through its usual end without printing half a result, but it must
	 * not go on to replace or remove a file.
	 */
	inline bool commandInterrupted() {
		if (!ctrlCPending()) return false;

		interrupt_detail::silenceRunningCommand();
		return true;
	}

	/** Around one built-in command: gives back the output that commandInterrupted() took. */
	class InterruptibleCommand {
	public:
		InterruptibleCommand();
		~InterruptibleCommand();

		InterruptibleCommand(const InterruptibleCommand&) = delete;
		InterruptibleCommand& operator=(const InterruptibleCommand&) = delete;

		void silence();

	private:
		InterruptibleCommand* outer_ = nullptr;
		int saved_out_ = -1;
		int saved_err_ = -1;
	};

	/**
	 * @brief Sleeps for @p milliseconds unless Ctrl+C comes first.
	 * @return false when Ctrl+C cut the sleep short (the press stays
	 *         pending, so the loop around the sleep stops too).
	 */
	bool sleepUnlessCtrlC(unsigned long milliseconds);

	/**
	 * @brief Test hook (`__ctrlc`): catches Ctrl+C as an interactive shell
	 *        does and presses it after @p milliseconds from another thread.
	 */
	void pressCtrlCAfter(unsigned long milliseconds);

	/**
	 * @brief Catches Ctrl+C for the life of the object, where the shell
	 *        is not already doing so.
	 *
	 * A script run with -c has no handler, so Ctrl+C ends it; a util's
	 * command wants to be asked instead, and gets that for exactly as
	 * long as it runs. Where the handler was already installed, this
	 * changes nothing.
	 */
	class ScopedCtrlCCapture {
	public:
		ScopedCtrlCCapture();
		~ScopedCtrlCCapture();

		ScopedCtrlCCapture(const ScopedCtrlCCapture&) = delete;
		ScopedCtrlCCapture& operator=(const ScopedCtrlCCapture&) = delete;

	private:
		bool installed_here_ = false;
	};

}  // namespace wbsh
