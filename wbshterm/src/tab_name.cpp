/**
 * @file tab_name.cpp
 * @brief Choosing a tab's name, and typing one.
 */

#include "tab_name.h"

#include "box_input.h"
#include "utf8.h"

#include <algorithm>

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

		static std::string oneLine(const std::string& text) {
			std::string line;
			for (const char letter : text) {
				const bool blank = static_cast<unsigned char>(letter) <= 0x20;
				if (!blank) line.push_back(letter);
				else if (!line.empty() && line.back() != ' ') line.push_back(' ');
			}

			if (!line.empty() && line.back() == ' ') line.pop_back();
			return line;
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

		const std::string title = tab_name_detail::oneLine(facts.title);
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
		return tab_name_detail::oneLine(utf8);
	}

	std::wstring TabRename::shown(std::size_t letters) const {
		const std::size_t from = text_.size() > letters ? text_.size() - letters : 0;

		std::string utf8;
		for (std::size_t at = from; at < text_.size(); ++at) appendUtf8(utf8, text_[at]);
		return (from != 0 ? L"\u2026" : L"") + widenUtf8(utf8) + L"\u2502";
	}

} /* namespace wbshterm */
