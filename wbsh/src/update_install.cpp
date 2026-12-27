/**
 * @file update_install.cpp
 * @brief The installed copies of wbsh and wbshterm, and running an installer over one.
 */

#include "update_install.h"

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  define NOMINMAX
#  include <windows.h>
#  pragma comment(lib, "version.lib")
#endif /* _WIN32 */

#include <string>
#include <system_error>
#include <vector>

#include "pathconv.h"

namespace wbsh {

	namespace fs = std::filesystem;

#ifdef _WIN32

	namespace update_detail {

		struct ProductKey {
			const char*    name;
			const wchar_t* uninstall_key;
		};

		struct MovedFile {
			fs::path original;
			fs::path aside;
		};

	}  // namespace update_detail

	using update_detail::MovedFile;
	using update_detail::ProductKey;

	// The AppId of installer/wbsh.iss and installer/wbshterm.iss.
	static const ProductKey kProducts[] = {
		{ "wbsh", L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\"
			L"{F4B7E8C2-3A5D-4E1F-8B92-7D6C5A4E9F12}_is1" },
		{ "wbshterm", L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\"
			L"{6E1C9D4A-2F83-4B77-9A16-58C0E7D3B441}_is1" },
	};

	static const wchar_t* const kReplacedFiles[] = {
		L"wbsh.exe", L"bash.exe", L"sh.exe", L"wbshterm.exe", L"wbshsdk.dll", L"msvcp140.dll",
		L"vcruntime140.dll", L"vcruntime140_1.dll", L"conpty.dll", L"OpenConsole.exe",
	};

	static const wchar_t kSetupOptions[] =
		L" /VERYSILENT /SUPPRESSMSGBOXES /NORESTART /NOCLOSEAPPLICATIONS";

	static const int kMaxAsideNames = 100;

	static std::wstring userRegistryText(const wchar_t* key, const wchar_t* value) {
		DWORD bytes = 0;
		if (::RegGetValueW(HKEY_CURRENT_USER, key, value, RRF_RT_REG_SZ, nullptr, nullptr,
				&bytes) != ERROR_SUCCESS) {
			return {};
		}

		std::wstring text(bytes / sizeof(wchar_t), L'\0');
		if (::RegGetValueW(HKEY_CURRENT_USER, key, value, RRF_RT_REG_SZ, nullptr, text.data(),
				&bytes) != ERROR_SUCCESS) {
			return {};
		}

		text.resize(bytes / sizeof(wchar_t));
		while (!text.empty() && text.back() == L'\0') text.pop_back();
		return text;
	}

	std::vector<InstalledProduct> installedProducts() {
		std::vector<InstalledProduct> products;
		for (const ProductKey& key : kProducts) {
			const fs::path folder = userRegistryText(key.uninstall_key, L"InstallLocation");
			std::error_code ec;
			if (folder.empty() || !fs::is_directory(folder, ec)) continue;

			const std::wstring version = userRegistryText(key.uninstall_key, L"DisplayVersion");
			products.push_back({ key.name, folder, wideToUtf8(version) });
		}

		return products;
	}

	bool isInsideFolder(const fs::path& file, const fs::path& folder) {
		std::error_code ec;
		for (fs::path at = file.parent_path(); !at.empty(); at = at.parent_path()) {
			if (fs::equivalent(at, folder, ec)) return true;
			if (at == at.parent_path()) return false;
		}

		return false;
	}

	std::string programVersion(const fs::path& program) {
		const DWORD size = ::GetFileVersionInfoSizeW(program.c_str(), nullptr);
		if (size == 0) return {};

		std::vector<unsigned char> block(size);
		if (::GetFileVersionInfoW(program.c_str(), 0, size, block.data()) == 0) return {};

		VS_FIXEDFILEINFO* info = nullptr;
		UINT length = 0;
		if (::VerQueryValueW(block.data(), L"\\", reinterpret_cast<void**>(&info), &length) == 0) {
			return {};
		}

		return std::to_string(HIWORD(info->dwFileVersionMS)) + "."
			+ std::to_string(LOWORD(info->dwFileVersionMS)) + "."
			+ std::to_string(HIWORD(info->dwFileVersionLS));
	}

	// Windows lets the file of a running program be renamed, not replaced.
	static bool moveAside(const fs::path& original, std::vector<MovedFile>& moved) {
		for (int attempt = 0; attempt < kMaxAsideNames; ++attempt) {
			fs::path aside = original;
			aside += attempt == 0 ? L".old" : L".old" + std::to_wstring(attempt);

			std::error_code ec;
			fs::remove(aside, ec);
			if (fs::exists(aside, ec)) continue;

			fs::rename(original, aside, ec);
			if (ec) return false;

			moved.push_back({ original, aside });
			return true;
		}

		return false;
	}

	static bool moveProductAside(const fs::path& folder, std::vector<MovedFile>& moved) {
		for (const fs::path& place : { folder, folder / L"bin" }) {
			for (const wchar_t* name : kReplacedFiles) {
				std::error_code ec;
				const fs::path file = place / name;
				if (fs::exists(file, ec) && !moveAside(file, moved)) return false;
			}
		}

		return true;
	}

	static void moveBack(const std::vector<MovedFile>& moved) {
		for (const MovedFile& file : moved) {
			std::error_code ec;
			fs::rename(file.aside, file.original, ec);
		}
	}

	static void moveBackMissing(const std::vector<MovedFile>& moved) {
		for (const MovedFile& file : moved) {
			std::error_code ec;
			if (!fs::exists(file.original, ec)) fs::rename(file.aside, file.original, ec);
		}
	}

	// A copy that is still running stays until the next update.
	static void removeAside(const std::vector<MovedFile>& moved) {
		for (const MovedFile& file : moved) {
			std::error_code ec;
			fs::remove(file.aside, ec);
		}
	}

	static bool runSetup(const fs::path& setup, DWORD& exit_code) {
		std::wstring command = L"\"" + setup.wstring() + L"\"" + kSetupOptions;
		STARTUPINFOW startup = {};
		startup.cb = sizeof(startup);
		PROCESS_INFORMATION process = {};
		if (::CreateProcessW(setup.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr,
				nullptr, &startup, &process) == 0) {
			return false;
		}

		::WaitForSingleObject(process.hProcess, INFINITE);
		const bool known = ::GetExitCodeProcess(process.hProcess, &exit_code) != 0;
		::CloseHandle(process.hThread);
		::CloseHandle(process.hProcess);
		return known;
	}

	static bool replaceProduct(const InstalledProduct& product, const fs::path& setup,
			std::string& out_error) {
		std::vector<MovedFile> moved;
		if (!moveProductAside(product.folder, moved)) {
			moveBack(moved);
			out_error = "cannot replace the files in " + pathToUtf8(product.folder);
			return false;
		}

		DWORD exit_code = 1;
		const bool ran = runSetup(setup, exit_code);
		if (!ran || exit_code != 0) {
			moveBack(moved);
			out_error = ran ? "the installer failed with status " + std::to_string(exit_code)
				: std::string("cannot start the installer");
			return false;
		}

		moveBackMissing(moved);
		removeAside(moved);
		return true;
	}

	bool installOver(const InstalledProduct& product, const fs::path& setup,
			std::string& out_error) {
		// Ctrl-C between the two renames would leave no wbsh.exe behind.
		::SetConsoleCtrlHandler(nullptr, TRUE);
		const bool replaced = replaceProduct(product, setup, out_error);
		::SetConsoleCtrlHandler(nullptr, FALSE);
		return replaced;
	}

#else

	std::vector<InstalledProduct> installedProducts() {
		return {};
	}

	bool isInsideFolder(const fs::path&, const fs::path&) {
		return false;
	}

	std::string programVersion(const fs::path&) {
		return {};
	}

	bool installOver(const InstalledProduct&, const fs::path&, std::string& out_error) {
		out_error = "not supported here";
		return false;
	}

#endif /* _WIN32 */

}  // namespace wbsh
