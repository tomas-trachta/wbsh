/**
 * @file interrupt.cpp
 * @brief The Ctrl+C flag and the console handler that sets it.
 */

#include "interrupt.h"

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif /* WIN32_LEAN_AND_MEAN */
#  include <windows.h>
#  include <fcntl.h>
#  include <io.h>
#endif /* _WIN32 */

#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>

#include "commandio.h"
#include "fdinherit.h"

namespace wbsh {

	namespace interrupt_detail {

		std::atomic<bool> g_pending{ false };
		static bool       g_installed = false;

		// Threads of a command read its input too, but only the shell's own
		// may change where stdout goes: this is unset on every other.
		static thread_local InterruptibleCommand* t_running = nullptr;

#ifdef _WIN32
		// Signalled with the flag, so a sleep can wake on the press.
		static HANDLE pressedEvent() {
			static const HANDLE event = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
			return event;
		}

		static void notePress() {
			g_pending.store(true);
			::SetEvent(pressedEvent());
		}

		static BOOL WINAPI ctrlCHandler(DWORD ctrl) {
			if (ctrl == CTRL_C_EVENT || ctrl == CTRL_BREAK_EVENT) {
				notePress();
				return TRUE;
			}

			return FALSE;
		}

		static void removeCtrlCHandler() {
			::SetConsoleCtrlHandler(ctrlCHandler, FALSE);
			g_installed = false;
		}
#else
		static void removeCtrlCHandler() {
			g_installed = false;
		}
#endif /* _WIN32 */

	}  // namespace interrupt_detail

	// A parent that ignores Ctrl+C passes that on to its children, and an
	// ignored press never reaches any handler; a shell that means to catch
	// the key has to take that inheritance back first.
	void installCtrlCHandler() {
		if (interrupt_detail::g_installed) return;

#ifdef _WIN32
		::SetConsoleCtrlHandler(nullptr, FALSE);
		::SetConsoleCtrlHandler(interrupt_detail::ctrlCHandler, TRUE);
#endif /* _WIN32 */
		interrupt_detail::g_installed = true;
	}

	bool takeCtrlC() {
#ifdef _WIN32
		::ResetEvent(interrupt_detail::pressedEvent());
#endif /* _WIN32 */
		return interrupt_detail::g_pending.exchange(false);
	}

	void* ctrlCEvent() {
#ifdef _WIN32
		return interrupt_detail::pressedEvent();
#else
		return nullptr;
#endif /* _WIN32 */
	}

	void interrupt_detail::silenceRunningCommand() {
		if (t_running != nullptr) t_running->silence();
	}

#ifdef _WIN32
	namespace interrupt_detail {

		static int pointAtNul(int fd) {
			const int saved = _dup(fd);
			if (saved < 0) return -1;

			keepFdFromChildren(saved);
			const int nul = _open("NUL", _O_WRONLY | _O_BINARY);
			_dup2(nul, fd);
			_close(nul);
			return saved;
		}

		static void restoreFd(int saved, int fd) {
			if (saved < 0) return;

			_dup2(saved, fd);
			_close(saved);
		}

		static void flushOutput() {
			std::fflush(cmdOut());
			std::fflush(cmdErr());
		}

	}  // namespace interrupt_detail

	void InterruptibleCommand::silence() {
		if (saved_out_ >= 0 || saved_err_ >= 0) return;

		interrupt_detail::flushOutput();
		saved_out_ = interrupt_detail::pointAtNul(_fileno(cmdOut()));
		saved_err_ = interrupt_detail::pointAtNul(_fileno(cmdErr()));
	}

	InterruptibleCommand::~InterruptibleCommand() {
		interrupt_detail::t_running = outer_;
		if (saved_out_ < 0 && saved_err_ < 0) return;

		interrupt_detail::flushOutput();
		interrupt_detail::restoreFd(saved_out_, _fileno(cmdOut()));
		interrupt_detail::restoreFd(saved_err_, _fileno(cmdErr()));
	}
#else
	void InterruptibleCommand::silence() {}

	InterruptibleCommand::~InterruptibleCommand() {
		interrupt_detail::t_running = outer_;
	}
#endif /* _WIN32 */

	InterruptibleCommand::InterruptibleCommand() : outer_(interrupt_detail::t_running) {
		interrupt_detail::t_running = this;
	}

	bool sleepUnlessCtrlC(unsigned long milliseconds) {
#ifdef _WIN32
		if (!interrupt_detail::g_installed) {
			::Sleep(milliseconds);
			return true;
		}

		if (ctrlCPending()) return false;

		const DWORD woke = ::WaitForSingleObject(interrupt_detail::pressedEvent(), milliseconds);
		return woke != WAIT_OBJECT_0;
#else
		std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds));
		return true;
#endif /* _WIN32 */
	}

	void pressCtrlCAfter(unsigned long milliseconds) {
		installCtrlCHandler();
#ifdef _WIN32
		std::thread([milliseconds] {
			::Sleep(milliseconds);
			interrupt_detail::notePress();
		}).detach();
#else
		(void)milliseconds;
#endif /* _WIN32 */
	}

	ScopedCtrlCCapture::ScopedCtrlCCapture() {
		if (interrupt_detail::g_installed) return;

		installCtrlCHandler();
		installed_here_ = true;
	}

	// A press the command answered is over; one it ignored must not
	// linger to be mistaken for the next.
	ScopedCtrlCCapture::~ScopedCtrlCCapture() {
		if (!installed_here_) return;

		interrupt_detail::removeCtrlCHandler();
		takeCtrlC();
	}

}  // namespace wbsh
