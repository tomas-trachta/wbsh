/**
 * @file hostfiles.cpp
 * @brief Finding the bundled pseudoconsole and the util folders.
 */

#include "hostfiles.h"

#include <cstddef>
#include <cstdlib>

namespace wbsh {

	static const DWORD kLongPathChars = 32768;

	std::wstring executableFolder() {
		std::vector<wchar_t> path(kLongPathChars);
		const DWORD length = ::GetModuleFileNameW(nullptr, path.data(), kLongPathChars);
		const std::wstring full(path.data(), length);
		const std::size_t slash = full.find_last_of(L"\\/");
		return slash == std::wstring::npos ? std::wstring() : full.substr(0, slash + 1);
	}

	template <typename Fn>
	static void findEntry(HMODULE library, const char* name, Fn& entry) {
		entry = reinterpret_cast<Fn>(reinterpret_cast<void*>(::GetProcAddress(library, name)));
	}

	// Windows 10 never updates the pseudoconsole built into it, and the one
	// it froze in 2019 turns a busy program into a slow trickle and repaints
	// on resize. A conpty.dll beside the executable is Microsoft's current
	// one, the build Windows Terminal ships, and it launches the
	// OpenConsole.exe next to it in place of the system conhost.
	static ConsoleApi loadBundledConsole() {
		ConsoleApi api;
		const std::wstring path = executableFolder() + L"conpty.dll";
		const HMODULE library = ::LoadLibraryExW(path.c_str(), nullptr,
			LOAD_WITH_ALTERED_SEARCH_PATH);
		if (library == nullptr) return api;

		findEntry(library, "ConptyCreatePseudoConsole", api.create);
		findEntry(library, "ConptyResizePseudoConsole", api.resize);
		findEntry(library, "ConptyClosePseudoConsole", api.close);
		if (api.create != nullptr && api.resize != nullptr && api.close != nullptr) return api;

		::FreeLibrary(library);
		return ConsoleApi();
	}

	static ConsoleApi chooseConsoleApi() {
		const ConsoleApi bundled = loadBundledConsole();
		if (bundled.create != nullptr) return bundled;

		return { &::CreatePseudoConsole, &::ResizePseudoConsole, &::ClosePseudoConsole };
	}

	const ConsoleApi& consoleApi() {
		static const ConsoleApi api = chooseConsoleApi();
		return api;
	}

	static std::wstring environmentValue(const wchar_t* name) {
		wchar_t* value = nullptr;
		std::size_t length = 0;
		if (_wdupenv_s(&value, &length, name) != 0 || value == nullptr) return std::wstring();

		const std::wstring copy(value);
		std::free(value);
		return copy;
	}

	// WBSH_PLUGINS is for the developer's own build output: a folder list
	// like PATH, scanned after the two folders an install owns.
	static void appendExtraFolders(std::vector<std::wstring>& folders) {
		const std::wstring extra = environmentValue(L"WBSH_PLUGINS");

		std::size_t start = 0;
		while (start <= extra.size()) {
			std::size_t stop = extra.find(L';', start);
			if (stop == std::wstring::npos) stop = extra.size();

			const std::wstring folder = extra.substr(start, stop - start);
			if (!folder.empty()) folders.push_back(folder);
			start = stop + 1;
		}
	}

	// A user's own utils live beside their config rather than inside
	// Program Files, so installing one needs no administrator.
	std::vector<std::wstring> utilFolders() {
		std::vector<std::wstring> folders{ executableFolder() + L"plugins" };

		const std::wstring roaming = environmentValue(L"APPDATA");
		if (!roaming.empty()) folders.push_back(roaming + L"\\wbsh\\plugins");

		appendExtraFolders(folders);
		return folders;
	}

} /* namespace wbsh */
