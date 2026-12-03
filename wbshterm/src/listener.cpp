/**
 * @file listener.cpp
 * @brief A hidden window that holds the new-window key and opens windows.
 */

#include "listener.h"

#include "config.h"
#include "keymap.h"

#include <windows.h>
#include <userenv.h>

#pragma comment(lib, "userenv.lib")

namespace wbshterm {

	static const wchar_t  kClassName[]     = L"wbshtermListener";
	static const wchar_t  kMutexName[]     = L"Local\\wbshtermListener";
	static const int      kHotkeyNewWindow = 1;
	static const UINT_PTR kTimerConfig     = 1;
	static const UINT     kConfigPollMs    = 1000;

	class Listener {
	public:
		explicit Listener(const ListenerRequest& request);
		~Listener();

		bool create();
		int runMessageLoop();

	private:
		static LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wparam,
			LPARAM lparam);
		LRESULT handleMessage(UINT message, WPARAM wparam, LPARAM lparam);

		bool registerClass() const;
		void followConfig();
		void readBindingIfChanged();
		std::string configuredBinding() const;
		void arm();
		void disarm();
		void openWindow() const;

		std::wstring       config_path_;
		std::wstring       executable_;
		std::wstring       window_command_line_;
		HWND               window_       = nullptr;
		unsigned long long config_stamp_ = 0;
		bool               config_read_  = false;
		std::string        binding_;
		bool               armed_        = false;
	};

	static std::wstring executablePath() {
		wchar_t path[MAX_PATH] = {};
		const DWORD length = ::GetModuleFileNameW(nullptr, path, MAX_PATH);
		return std::wstring(path, length);
	}

	static std::wstring environmentVariable(const wchar_t* name) {
		const DWORD needed = ::GetEnvironmentVariableW(name, nullptr, 0);
		if (needed == 0) return std::wstring();

		std::wstring value(needed, L'\0');
		const DWORD length = ::GetEnvironmentVariableW(name, value.data(), needed);
		value.resize(length < needed ? length : 0);
		return value;
	}

	// Explorer picks up a change to the user's environment and a listener
	// started at sign-in does not, so each window is given the environment
	// as it is now rather than as it was then.
	static void* currentUserEnvironment() {
		HANDLE token = nullptr;
		if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE, &token)) {
			return nullptr;
		}

		void* environment = nullptr;
		if (!::CreateEnvironmentBlock(&environment, token, FALSE)) environment = nullptr;

		::CloseHandle(token);
		return environment;
	}

	Listener::Listener(const ListenerRequest& request)
		: config_path_(request.config_path),
		  executable_(executablePath()),
		  window_command_line_(L"\"" + executable_ + L"\"" + request.window_arguments) {
	}

	Listener::~Listener() {
		disarm();
	}

	bool Listener::create() {
		if (executable_.empty() || !registerClass()) return false;

		window_ = ::CreateWindowExW(WS_EX_TOOLWINDOW, kClassName, L"wbshterm", WS_POPUP,
			0, 0, 0, 0, nullptr, nullptr, ::GetModuleHandleW(nullptr), this);
		if (window_ == nullptr) return false;

		followConfig();
		::SetTimer(window_, kTimerConfig, kConfigPollMs, nullptr);
		return true;
	}

	// A hidden top-level window rather than a message-only one: the
	// installer finds it by class to close it, and the session's end
	// reaches it.
	bool Listener::registerClass() const {
		WNDCLASSEXW description{};
		description.cbSize        = sizeof(description);
		description.lpfnWndProc   = &Listener::windowProc;
		description.hInstance     = ::GetModuleHandleW(nullptr);
		description.lpszClassName = kClassName;

		return ::RegisterClassExW(&description) != 0
			|| ::GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
	}

	int Listener::runMessageLoop() {
		MSG message{};
		while (::GetMessageW(&message, nullptr, 0, 0) > 0) {
			::DispatchMessageW(&message);
		}

		return static_cast<int>(message.wParam);
	}

	LRESULT CALLBACK Listener::windowProc(HWND window, UINT message, WPARAM wparam,
			LPARAM lparam) {
		if (message == WM_NCCREATE) {
			auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
			::SetWindowLongPtrW(window, GWLP_USERDATA,
				reinterpret_cast<LONG_PTR>(create->lpCreateParams));
			static_cast<Listener*>(create->lpCreateParams)->window_ = window;
		}

		auto* self = reinterpret_cast<Listener*>(::GetWindowLongPtrW(window, GWLP_USERDATA));
		if (self == nullptr) return ::DefWindowProcW(window, message, wparam, lparam);

		return self->handleMessage(message, wparam, lparam);
	}

	LRESULT Listener::handleMessage(UINT message, WPARAM wparam, LPARAM lparam) {
		switch (message) {
		case WM_HOTKEY:
			openWindow();
			return 0;
		case WM_TIMER:
			followConfig();
			return 0;
		case WM_ENDSESSION:
			if (wparam != FALSE) ::DestroyWindow(window_);
			return 0;
		case WM_DESTROY:
			::KillTimer(window_, kTimerConfig);
			disarm();
			::PostQuitMessage(0);
			return 0;
		default:
			break;
		}

		return ::DefWindowProcW(window_, message, wparam, lparam);
	}

	// Asking again on every tick while the key is not held covers whatever
	// held it first: an older install's shortcut lets go only once
	// Explorer notices the shortcut has changed.
	void Listener::followConfig() {
		readBindingIfChanged();
		if (!armed_) arm();
	}

	void Listener::readBindingIfChanged() {
		const unsigned long long stamp = configStamp(config_path_);
		if (config_read_ && stamp == config_stamp_) return;

		config_read_  = true;
		config_stamp_ = stamp;

		const std::string binding = configuredBinding();
		if (binding == binding_) return;

		disarm();
		binding_ = binding;
	}

	std::string Listener::configuredBinding() const {
		Config config;
		std::string error;
		if (!config_path_.empty()) loadConfig(config_path_, config, error);

		return config.keyboard.new_window;
	}

	void Listener::arm() {
		KeyPress key;
		if (!parseKeyBinding(binding_, key)) return;

		armed_ = ::RegisterHotKey(window_, kHotkeyNewWindow, hotkeyModifiers(key),
			key.virtual_key) != 0;
	}

	void Listener::disarm() {
		if (armed_) ::UnregisterHotKey(window_, kHotkeyNewWindow);
		armed_ = false;
	}

	// Started where the Start Menu shortcut starts it, in the profile
	// folder. The key press made this process the one allowed to take the
	// foreground, and that is handed on so the new window comes up in front.
	void Listener::openWindow() const {
		std::wstring command_line = window_command_line_;
		const std::wstring directory = environmentVariable(L"USERPROFILE");
		void* environment = currentUserEnvironment();
		const DWORD flags = environment != nullptr ? CREATE_UNICODE_ENVIRONMENT : 0;

		STARTUPINFOW startup{};
		startup.cb = sizeof(startup);
		PROCESS_INFORMATION process{};

		::AllowSetForegroundWindow(ASFW_ANY);
		const BOOL started = ::CreateProcessW(executable_.c_str(), command_line.data(), nullptr,
			nullptr, FALSE, flags, environment, directory.empty() ? nullptr : directory.c_str(),
			&startup, &process);

		if (environment != nullptr) ::DestroyEnvironmentBlock(environment);
		if (started == 0) return;

		::CloseHandle(process.hThread);
		::CloseHandle(process.hProcess);
	}

	static HANDLE claimSession() {
		HANDLE mutex = ::CreateMutexW(nullptr, FALSE, kMutexName);
		if (mutex == nullptr || ::GetLastError() != ERROR_ALREADY_EXISTS) return mutex;

		::CloseHandle(mutex);
		return nullptr;
	}

	int runListener(const ListenerRequest& request) {
		const HANDLE claim = claimSession();
		if (claim == nullptr) return 0;

		Listener listener(request);
		const int result = listener.create() ? listener.runMessageLoop() : 1;

		::CloseHandle(claim);
		return result;
	}

} /* namespace wbshterm */
