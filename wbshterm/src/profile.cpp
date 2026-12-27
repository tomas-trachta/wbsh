/**
 * @file profile.cpp
 * @brief Finding profiles, expanding folders, and the open request's text.
 */

#include "profile.h"

#include "utf8.h"

#include <windows.h>

#include <algorithm>
#include <sstream>

namespace wbshterm {

	namespace profile_detail {

		static const char* const kRequestHeader = "wbshterm-open 1";
		static const std::string kConfigWord    = "config ";
		static const std::string kDirectoryWord = "directory ";
		static const std::string kProfileWord   = "profile ";

		static char lowered(char letter) {
			return letter >= 'A' && letter <= 'Z' ? static_cast<char>(letter - 'A' + 'a') : letter;
		}

		static bool sameIgnoringCase(const std::string& left, const std::string& right) {
			return std::equal(left.begin(), left.end(), right.begin(), right.end(),
				[](char one, char other) { return lowered(one) == lowered(other); });
		}

		static std::wstring withVariables(const std::wstring& text) {
			const DWORD needed = ::ExpandEnvironmentStringsW(text.c_str(), nullptr, 0);
			if (needed == 0) return text;

			std::wstring expanded(needed, L'\0');
			const DWORD length = ::ExpandEnvironmentStringsW(text.c_str(), expanded.data(), needed);
			if (length == 0 || length > needed) return text;

			expanded.resize(length - 1);
			return expanded;
		}

		static bool startsWith(const std::string& line, const std::string& word) {
			return line.compare(0, word.size(), word) == 0;
		}

		static std::wstring fullPath(const std::wstring& path) {
			const DWORD needed = ::GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
			if (needed == 0) return std::wstring();

			std::wstring full(needed, L'\0');
			full.resize(::GetFullPathNameW(path.c_str(), needed, full.data(), nullptr));
			return full;
		}

		/** How many arguments an option takes with it, or 0 for one that is kept. */
		static std::size_t droppedWith(const std::wstring& argument) {
			if (argument == L"--tab" || argument == L"--drop-down") return 1;

			return argument == L"-d" || argument == L"--directory" || argument == L"--profile"
				? 2 : 0;
		}

		static bool takesValue(const std::wstring& argument) {
			return argument == L"--shell" || argument == L"--args" || argument == L"--config"
				|| argument == L"--record";
		}

	} /* namespace profile_detail */

	const Profile* findProfile(const std::vector<Profile>& profiles, const std::string& name) {
		for (const Profile& profile : profiles) {
			if (profile.name == name) return &profile;
		}

		for (const Profile& profile : profiles) {
			if (profile_detail::sameIgnoringCase(profile.name, name)) return &profile;
		}

		return nullptr;
	}

	std::wstring expandedDirectory(const std::string& directory) {
		std::wstring text = widenUtf8(directory);
		const bool home = !text.empty() && text[0] == L'~'
			&& (text.size() == 1 || text[1] == L'/' || text[1] == L'\\');
		if (home) text.replace(0, 1, L"%USERPROFILE%");

		text = profile_detail::withVariables(text);
		std::replace(text.begin(), text.end(), L'/', L'\\');
		return text;
	}

	std::wstring expandedCommand(const std::string& command) {
		return profile_detail::withVariables(widenUtf8(command));
	}

	bool folderArgument(const std::wstring& argument, std::wstring& out_directory) {
		std::wstring path = argument;
		if (!path.empty() && path.back() == L'"') path.back() = L'\\';
		if (path.empty()) return false;

		out_directory = profile_detail::fullPath(path);
		const DWORD attributes = ::GetFileAttributesW(out_directory.c_str());
		return attributes != INVALID_FILE_ATTRIBUTES
			&& (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
	}

	std::string openRequestText(const OpenRequest& request) {
		std::string text = std::string(profile_detail::kRequestHeader) + "\n";
		text += profile_detail::kConfigWord + narrowUtf16(request.config_path) + "\n";
		text += profile_detail::kDirectoryWord + narrowUtf16(request.tab.directory) + "\n";
		text += profile_detail::kProfileWord + request.tab.profile + "\n";
		return text;
	}

	bool parseOpenRequest(const std::string& text, OpenRequest& out_request) {
		std::istringstream lines(text);
		std::string line;
		if (!std::getline(lines, line) || line != profile_detail::kRequestHeader) return false;

		out_request = OpenRequest();
		while (std::getline(lines, line)) {
			if (profile_detail::startsWith(line, profile_detail::kConfigWord)) {
				out_request.config_path = widenUtf8(
					line.substr(profile_detail::kConfigWord.size()));
			} else if (profile_detail::startsWith(line, profile_detail::kDirectoryWord)) {
				out_request.tab.directory = widenUtf8(
					line.substr(profile_detail::kDirectoryWord.size()));
			} else if (profile_detail::startsWith(line, profile_detail::kProfileWord)) {
				out_request.tab.profile = line.substr(profile_detail::kProfileWord.size());
			} else {
				return false;
			}
		}

		return true;
	}

	// Backslashes count only before a quote, where each has to be doubled.
	std::wstring quotedArgument(const std::wstring& argument) {
		std::wstring quoted = L"\"";
		std::size_t slashes = 0;

		for (const wchar_t letter : argument) {
			if (letter == L'"') quoted.append(slashes + 1, L'\\');
			slashes = letter == L'\\' ? slashes + 1 : 0;
			quoted.push_back(letter);
		}

		quoted.append(slashes, L'\\');
		return quoted + L"\"";
	}

	std::wstring commandLineForNewWindow(const std::vector<std::wstring>& arguments) {
		std::wstring line;
		std::size_t index = 0;

		while (index < arguments.size()) {
			const std::size_t dropped = profile_detail::droppedWith(arguments[index]);
			if (dropped != 0) {
				index += dropped;
				continue;
			}

			const std::size_t kept = profile_detail::takesValue(arguments[index]) ? 2 : 1;
			for (std::size_t end = index + kept; index < end && index < arguments.size(); ++index) {
				if (!line.empty()) line.push_back(L' ');
				line += quotedArgument(arguments[index]);
			}
		}

		return line;
	}

} /* namespace wbshterm */
