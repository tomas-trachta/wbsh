/**
 * @file keyboard_hook.cpp
 * @brief The hook thread: install, answer keys, take the hook out again.
 */

#include "keyboard_hook.h"

#include <future>

namespace wbshterm {

	KeyWatch::Verdict KeyWatch::judge(const KeyPress& press, bool down) {
		if (!down) {
			if (press.virtual_key == key_.virtual_key) held_ = false;
			return Verdict::Pass;
		}

		if (!sameKey(press, key_)) return Verdict::Pass;
		if (held_) return Verdict::Swallow;

		held_ = true;
		return Verdict::Fire;
	}

	namespace hook_detail {

		struct Job {
			KeyWatch watch;
			HWND     window;
			int      id;
		};

		// A hook procedure is given nothing of its own to work with; it
		// runs on the thread that installed it, so that is where its job is.
		static thread_local Job* current_job = nullptr;

		static bool keyHeld(int virtual_key) {
			return (::GetAsyncKeyState(virtual_key) & 0x8000) != 0;
		}

		static KeyWatch::Verdict judgeEvent(Job& job, const KBDLLHOOKSTRUCT& event, bool down) {
			KeyPress press;
			press.virtual_key = event.vkCode;
			if (press.virtual_key != job.watch.virtualKey()) return KeyWatch::Verdict::Pass;

			press.control = keyHeld(VK_CONTROL);
			press.alt     = keyHeld(VK_MENU);
			press.shift   = keyHeld(VK_SHIFT);
			return job.watch.judge(press, down);
		}

		static LRESULT CALLBACK hookProcedure(int code, WPARAM wparam, LPARAM lparam) {
			if (code != HC_ACTION || current_job == nullptr) {
				return ::CallNextHookEx(nullptr, code, wparam, lparam);
			}

			const auto& event = *reinterpret_cast<const KBDLLHOOKSTRUCT*>(lparam);
			const bool down = wparam == WM_KEYDOWN || wparam == WM_SYSKEYDOWN;
			const KeyWatch::Verdict verdict = judgeEvent(*current_job, event, down);
			if (verdict == KeyWatch::Verdict::Pass) {
				return ::CallNextHookEx(nullptr, code, wparam, lparam);
			}

			if (verdict == KeyWatch::Verdict::Fire) {
				::PostMessageW(current_job->window, WM_HOTKEY,
					static_cast<WPARAM>(current_job->id), 0);
			}

			return 1;
		}

		// A thread has no message queue until it asks for one, and a quit
		// posted before that would be lost.
		static void createMessageQueue() {
			MSG message{};
			::PeekMessageW(&message, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
		}

		static void answerUntilQuit() {
			MSG message{};
			while (::GetMessageW(&message, nullptr, 0, 0) > 0) ::DispatchMessageW(&message);
		}

		static void run(Job job, std::promise<bool> started) {
			current_job = &job;
			createMessageQueue();
			::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_HIGHEST);

			const HHOOK hook = ::SetWindowsHookExW(WH_KEYBOARD_LL, &hookProcedure,
				::GetModuleHandleW(nullptr), 0);
			started.set_value(hook != nullptr);
			if (hook == nullptr) return;

			answerUntilQuit();
			::UnhookWindowsHookEx(hook);
		}

	} /* namespace hook_detail */

	bool KeyboardHook::start(const KeyPress& key, HWND window, int id) {
		stop();
		key_ = key;

		std::promise<bool> started;
		std::future<bool> hooked = started.get_future();
		thread_ = std::thread(&hook_detail::run, hook_detail::Job{ KeyWatch(key), window, id },
			std::move(started));
		if (hooked.get()) return true;

		thread_.join();
		return false;
	}

	void KeyboardHook::stop() {
		if (!thread_.joinable()) return;

		::PostThreadMessageW(::GetThreadId(thread_.native_handle()), WM_QUIT, 0, 0);
		thread_.join();
	}

} /* namespace wbshterm */
