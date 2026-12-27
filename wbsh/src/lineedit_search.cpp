/**
 * @file lineedit_search.cpp
 * @brief The list of matches Ctrl-R shows below the line, and the walk
 *        through the entries that start as the line does.
 *
 * The list belongs to the search in lineedit.cpp: the chosen entry stands
 * in the line behind the search prompt, and every key that ends a search
 * without the list ends it here too. Entries that hold the query come
 * first, newest first as in readline; behind them come the fuzzy matches,
 * best first.
 */

#include "lineedit.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "executor.h"
#include "fuzzymatch.h"
#include "keymap.h"
#include "textcells.h"

namespace wbsh {

	namespace search_detail {

		static const std::size_t kNone = static_cast<std::size_t>(-1);
		static const std::size_t kListRows = 10;
		static const std::size_t kAgeCells = 4;
		static const char* const kSelectedStyle = "\x1b[7m";
		static const char* const kFailedStyle = "\x1b[31m";
		static const char* const kDimStyle = "\x1b[2m";
		static const char* const kEndStyle = "\x1b[22;39m";
		static const char* const kPlainStyle = "\x1b[0m";

		static const long long kMinute = 60;
		static const long long kHour = 60 * kMinute;
		static const long long kDay = 24 * kHour;
		static const long long kYear = 365 * kDay;

		static std::string ageText(long long time) {
			if (time <= 0) return {};

			const long long age = static_cast<long long>(std::time(nullptr)) - time;
			if (age < kMinute) return "now";
			if (age < kHour) return std::to_string(age / kMinute) + "m";
			if (age < kDay) return std::to_string(age / kHour) + "h";
			if (age < kYear) return std::to_string(age / kDay) + "d";

			return std::to_string(age / kYear) + "y";
		}

		static std::string durationText(long long milliseconds) {
			const long long seconds = milliseconds / 1000;
			char text[32];
			if (seconds >= kHour) {
				std::snprintf(text, sizeof(text), "%lldh%02lldm", seconds / kHour,
					seconds % kHour / kMinute);
			} else if (seconds >= kMinute) {
				std::snprintf(text, sizeof(text), "%lldm%02llds", seconds / kMinute,
					seconds % kMinute);
			} else {
				std::snprintf(text, sizeof(text), "%lld.%llds", seconds,
					milliseconds % 1000 / 100);
			}

			return text;
		}

		static bool sameDirectory(const std::string& left, const std::string& right) {
			const auto same = [](unsigned char a, unsigned char b) {
				return std::tolower(a) == std::tolower(b);
			};

			return std::equal(left.begin(), left.end(), right.begin(), right.end(), same);
		}

		static std::string underHome(const std::string& directory, const std::string& home) {
			const bool inside = !home.empty() && directory.compare(0, home.size(), home) == 0
				&& (directory.size() == home.size() || directory[home.size()] == '/');
			return inside ? "~" + directory.substr(home.size()) : directory;
		}

		static std::string clipped(const std::string& text, std::size_t cells) {
			return textWithMatches(text, {}, cells);
		}

		static std::vector<std::size_t> run(std::size_t first, std::size_t count) {
			std::vector<std::size_t> positions;
			for (std::size_t i = 0; i < count; ++i) positions.push_back(first + i);

			return positions;
		}

		struct FuzzyEntry {
			std::size_t entry;
			int score;
			std::vector<std::size_t> positions;
		};

		// Letters scattered over a long line cost more than they earn; such
		// a line is no match.
		static void addFuzzyMatch(const std::string& query, const std::string& text,
		                          std::size_t entry, std::vector<FuzzyEntry>& found) {
			if (hasCapital(query)) return;

			FuzzyEntry match = { entry, 0, {} };
			const bool matched = fuzzyMatch(query, text, match.score, match.positions);
			if (matched && match.score > 0) found.push_back(std::move(match));
		}

	}  // namespace search_detail

	void LineEditor::openSearchList() {
		search_list_ = SearchList();
		search_list_.active = shellKeymap().isOn("history-list");
		if (search_list_.active) fillSearchCandidates();
	}

	// Each command once, where it was run last.
	void LineEditor::fillSearchCandidates() {
		const auto& history = exec_.history();
		const auto& runs = exec_.historyRuns();
		const std::string directory = env_.get("PWD");

		search_list_.candidates.clear();
		std::unordered_set<std::string_view> seen;
		for (std::size_t i = history.size(); i > 0; --i) {
			const std::size_t entry = i - 1;
			const bool elsewhere = search_list_.here
				&& !search_detail::sameDirectory(runs[entry].directory, directory);
			if (elsewhere || !seen.insert(history[entry]).second) continue;

			search_list_.candidates.push_back(entry);
		}
	}

	void LineEditor::matchSearchCandidates(const std::string& query) {
		const auto& history = exec_.history();
		std::vector<search_detail::FuzzyEntry> fuzzy;
		search_list_.matches.clear();
		for (const std::size_t entry : search_list_.candidates) {
			const std::size_t at = query.empty()
				? 0 : rfindSmartCase(history[entry], query, std::string::npos);
			if (at == std::string::npos) {
				search_detail::addFuzzyMatch(query, history[entry], entry, fuzzy);
				continue;
			}

			search_list_.matches.push_back({ entry, search_detail::run(at, query.size()) });
		}

		std::stable_sort(fuzzy.begin(), fuzzy.end(),
			[](const auto& left, const auto& right) { return left.score > right.score; });
		for (search_detail::FuzzyEntry& match : fuzzy) {
			search_list_.matches.push_back({ match.entry, std::move(match.positions) });
		}
	}

	// A query that matches nothing leaves the last match in the line, as
	// the search without a list does.
	void LineEditor::refilterSearchList(SearchState& search) {
		matchSearchCandidates(search.query);
		search_list_.selected = search_detail::kNone;
		search_list_.top = 0;

		if (search.query.empty()) {
			search.match = exec_.history().size();
		} else if (!search_list_.matches.empty()) {
			selectSearchMatch(search, 0);
		} else {
			ding();
		}

		revsearchRefresh(search);
	}

	void LineEditor::selectSearchMatch(SearchState& search, std::size_t index) {
		const SearchMatch& match = search_list_.matches[index];
		search_list_.selected = index;
		search.match = match.entry;
		search.offset = match.positions.empty()
			? exec_.history()[match.entry].size() : match.positions.front();
	}

	void LineEditor::stepSearchList(SearchState& search, bool older, std::size_t count) {
		const std::size_t total = search_list_.matches.size();
		const std::size_t selected = search_list_.selected;
		const bool none = selected == search_detail::kNone;
		const bool at_edge = older ? !none && selected + 1 >= total : none || selected == 0;
		if (total == 0 || at_edge) {
			ding();
			return;
		}

		std::size_t next = 0;
		if (older) next = (std::min)(none ? count - 1 : selected + count, total - 1);
		else       next = selected > count ? selected - count : 0;

		selectSearchMatch(search, next);
		revsearchRefresh(search);
	}

	void LineEditor::toggleSearchDirectory(SearchState& search) {
		search_list_.here = !search_list_.here;
		fillSearchCandidates();
		refilterSearchList(search);
	}

	std::vector<std::string> LineEditor::searchListLines(std::size_t budget) {
		const std::size_t total = search_list_.matches.size();
		const std::size_t room = budget > 1 ? budget - 1 : 1;
		const std::size_t rows = (std::min)({ total, room, search_detail::kListRows });
		const std::size_t selected = search_list_.selected;
		std::size_t& top = search_list_.top;
		search_list_.visible = rows;
		if (selected == search_detail::kNone || selected < top) {
			top = selected == search_detail::kNone ? 0 : selected;
		} else if (selected >= top + rows) {
			top = selected + 1 - rows;
		}

		const std::size_t width = screenColumns();
		std::vector<std::string> lines;
		for (std::size_t i = top; i < top + rows; ++i) lines.push_back(searchListRow(i, width));

		if (budget > rows) lines.push_back(searchListStatus(width));
		return lines;
	}

	// The last cell of a row is never written, as in the completion menu.
	std::string LineEditor::searchListRow(std::size_t index, std::size_t width) const {
		const SearchMatch& match = search_list_.matches[index];
		const bool failed = exec_.historyStatus()[match.entry] != 0;
		const std::string age = search_detail::ageText(exec_.historyTimes()[match.entry]);
		const std::size_t padding = search_detail::kAgeCells - (std::min)(age.size(),
			search_detail::kAgeCells);
		const std::size_t lead = search_detail::kAgeCells + 3;
		const std::size_t cells = width > lead + 1 ? width - lead - 1 : 1;

		std::string row = index == search_list_.selected
			? std::string(search_detail::kSelectedStyle) + ">" : " ";
		row += std::string(padding, ' ');
		row += failed ? search_detail::kFailedStyle : search_detail::kDimStyle;
		row += age + search_detail::kEndStyle + "  ";
		row += textWithMatches(exec_.history()[match.entry], match.positions, cells);
		return row + search_detail::kPlainStyle;
	}

	std::string LineEditor::searchListStatus(std::size_t width) const {
		const std::size_t selected = search_list_.selected;
		const std::size_t position = selected == search_detail::kNone ? 0 : selected + 1;
		std::string text = std::to_string(position) + "/"
			+ std::to_string(search_list_.matches.size());
		if (selected != search_detail::kNone) {
			text += describeHistoryRun(search_list_.matches[selected].entry);
		}

		text += search_list_.here
			? "  (this directory only, Ctrl-D: all)" : "  (Ctrl-D: this directory only)";
		const std::size_t cells = width > 1 ? width - 1 : 1;
		return search_detail::kDimStyle + search_detail::clipped(text, cells)
			+ search_detail::kPlainStyle;
	}

	std::string LineEditor::describeHistoryRun(std::size_t entry) const {
		const HistoryRun& run = exec_.historyRuns()[entry];
		const int status = exec_.historyStatus()[entry];
		std::string text;
		if (!run.directory.empty()) {
			text += "  " + search_detail::underHome(run.directory, env_.get("HOME"));
		}

		if (run.milliseconds >= 0) text += "  " + search_detail::durationText(run.milliseconds);
		if (status != 0) text += "  exit " + std::to_string(status);

		return text;
	}

#ifdef _WIN32

	bool LineEditor::searchListKey(WORD vk, bool ctrl, SearchState& search) {
		const std::size_t page = (std::max)(search_list_.visible, std::size_t{ 1 });
		if (ctrl && vk == 'D') {
			toggleSearchDirectory(search);
			return true;
		}

		const bool older = vk == VK_DOWN || vk == VK_NEXT || (ctrl && vk == 'N');
		const bool newer = vk == VK_UP || vk == VK_PRIOR || (ctrl && vk == 'P');
		if (!older && !newer) return false;

		const bool by_page = vk == VK_NEXT || vk == VK_PRIOR;
		stepSearchList(search, older, by_page ? page : 1);
		return true;
	}

#endif /* _WIN32 */

	// An entry shown as it is in the history goes on with the walk that
	// found it; a line the user typed or changed starts a new one.
	std::string LineEditor::matchingHistoryPrefix() {
		const auto& history = exec_.history();
		const bool walking = history_pos_ > 0 && history_pos_ <= history.size()
			&& buffer_ == history[history.size() - history_pos_];
		if (!walking) history_walk_prefix_ = buffer_.substr(0, cursor_);

		return history_walk_prefix_;
	}

	void LineEditor::previousMatchingHistory() {
		const std::string prefix = matchingHistoryPrefix();
		if (prefix.empty()) {
			previousHistory();
			return;
		}

		const auto& history = exec_.history();
		for (std::size_t back = history_pos_ + 1; back <= history.size(); ++back) {
			const std::string& entry = history[history.size() - back];
			if (entry.compare(0, prefix.size(), prefix) != 0 || entry == buffer_) continue;

			showHistoryEntry(back);
			return;
		}

		ding();
	}

	// Past the newest match the line comes back as it was typed.
	void LineEditor::nextMatchingHistory() {
		const std::string prefix = matchingHistoryPrefix();
		if (prefix.empty() || history_pos_ == 0) {
			nextHistory();
			return;
		}

		const auto& history = exec_.history();
		std::size_t back = history_pos_ - 1;
		while (back > 0) {
			const std::string& entry = history[history.size() - back];
			if (entry.compare(0, prefix.size(), prefix) == 0 && entry != buffer_) break;

			--back;
		}

		showHistoryEntry(back);
	}

}  // namespace wbsh
