/**
 * @file tab_name.cpp
 * @brief Choosing a tab's name, and typing one.
 */

#include "tab_name.h"

#include "box_input.h"
#include "utf8.h"

#include <algorithm>
#include <cstring>

namespace wbshterm {

	namespace tab_name_detail {

		static const std::uint64_t kNamedAfterMs = 1000;
		static const std::size_t   kLongestName  = 100;

		static bool isSlash(char letter) {
			return letter == '/' || letter == '\\';
		}

		static std::string folderOf(std::string directory) {
			while (directory.size() > 1 && isSlash(directory.back())) directory.pop_back();

			const std::size_t cut = directory.find_last_of("/\\");
			const std::string name = cut == std::string::npos
				? directory
				: directory.substr(cut + 1);
			return name.empty() ? directory : name;
		}

		// The console starts every program with its path for a title.
		static bool isProgramPath(const std::string& title) {
			static const std::string kEnding = ".exe";
			if (title.size() < kEnding.size()) return false;

			return ::_stricmp(title.c_str() + title.size() - kEnding.size(), kEnding.c_str()) == 0;
		}

		static std::string runningName(const TabFacts& facts, const std::string& folder) {
			const std::string title = oneLine(facts.title);
			if (facts.titled_by_command && !title.empty()) return title;

			const std::string command = oneLine(facts.command);
			if (command.empty() || folder.empty()) return command;

			return command + " \xC2\xB7 " + folder;
		}

	} /* namespace tab_name_detail */

	std::string tabName(const TabFacts& facts) {
		if (!facts.given.empty()) return facts.given;

		const std::string folder = tab_name_detail::folderOf(facts.directory);
		if (facts.running_ms >= tab_name_detail::kNamedAfterMs) {
			const std::string running = tab_name_detail::runningName(facts, folder);
			if (!running.empty()) return running;
		}

		if (!folder.empty()) return folder;

		const std::string title = oneLine(facts.title);
		if (!title.empty() && !tab_name_detail::isProgramPath(title)) return title;
		if (!facts.profile.empty()) return facts.profile;

		return title.empty() ? "wbsh" : title;
	}

	const std::vector<std::string>& tabColorNames() {
		static const std::vector<std::string> kNames = {
			"none", "red", "green", "yellow", "blue", "magenta", "cyan",
		};
		return kNames;
	}

	int tabColorNamed(const std::string& name) {
		const std::vector<std::string>& names = tabColorNames();
		const auto at = std::find(names.begin(), names.end(), name);
		return at == names.end() ? -1 : static_cast<int>(at - names.begin());
	}

	void TabRename::begin(const void* tab, const std::string& shown) {
		tab_       = tab;
		text_      = pastedLine(shown);
		untouched_ = true;
	}

	void TabRename::typeText(const std::u32string& text) {
		if (text.empty()) return;
		if (untouched_) text_.clear();

		untouched_ = false;
		for (const char32_t code : text) {
			const bool control = code < 0x20 || code == 0x7F;
			if (!control && text_.size() < tab_name_detail::kLongestName) text_.push_back(code);
		}
	}

	void TabRename::backspace() {
		if (untouched_) text_.clear();
		if (!text_.empty()) text_.pop_back();

		untouched_ = false;
	}

	std::string TabRename::text() const {
		std::string utf8;
		for (const char32_t code : text_) appendUtf8(utf8, code);
		return oneLine(utf8);
	}

	std::wstring TabRename::shown(std::size_t letters) const {
		const std::size_t from = text_.size() > letters ? text_.size() - letters : 0;

		std::string utf8;
		for (std::size_t at = from; at < text_.size(); ++at) appendUtf8(utf8, text_[at]);
		return (from != 0 ? L"\u2026" : L"") + widenUtf8(utf8) + L"\u2502";
	}

} /* namespace wbshterm */
