/**
 * @file promptadvice.cpp
 * @brief The nearest command name, corrected directories, and lost backslashes.
 */

#include "promptadvice.h"

#include <algorithm>
#include <cctype>
#include <climits>
#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

#include "pathconv.h"

namespace wbsh {

	namespace fs = std::filesystem;

	namespace advice_detail {

		// A swap is the likeliest slip, so it wins over any other single one.
		static const int kSwapCost = 9;
		static const int kSlipCost = 10;
		static const std::size_t kLongWord = 6;

		static std::string folded(std::string text) {
			for (char& letter : text) {
				letter = static_cast<char>(std::tolower(static_cast<unsigned char>(letter)));
			}

			return text;
		}

		static int costLimit(std::size_t length) {
			if (length < 2) return 0;
			if (length == 2) return kSwapCost;

			return length < kLongWord ? kSlipCost : 2 * kSlipCost;
		}

		// The cheapest way from one word to the other, row by row; a letter
		// takes part in one swap at most.
		static int slipCost(const std::string& typed, const std::string& name) {
			const std::size_t columns = name.size() + 1;
			std::vector<int> before(columns);
			std::vector<int> above(columns);
			std::vector<int> row(columns);
			for (std::size_t j = 0; j < columns; ++j) above[j] = static_cast<int>(j) * kSlipCost;

			for (std::size_t i = 1; i <= typed.size(); ++i) {
				row[0] = static_cast<int>(i) * kSlipCost;
				for (std::size_t j = 1; j < columns; ++j) {
					const bool same = typed[i - 1] == name[j - 1];
					row[j] = above[j - 1] + (same ? 0 : kSlipCost);
					row[j] = (std::min)({ row[j], above[j] + kSlipCost, row[j - 1] + kSlipCost });

					const bool swapped = i > 1 && j > 1 && typed[i - 1] == name[j - 2]
						&& typed[i - 2] == name[j - 1];
					if (swapped) row[j] = (std::min)(row[j], before[j - 2] + kSwapCost);
				}

				before.swap(above);
				above.swap(row);
			}

			return above.back();
		}

		static std::string nearestWithin(const std::string& typed,
		                                 const std::vector<std::string>& names, int limit) {
			const std::string wanted = folded(typed);
			const std::size_t most_letters = static_cast<std::size_t>(limit / kSwapCost);
			std::string nearest;
			int best = INT_MAX;
			for (const std::string& name : names) {
				const std::size_t longer = (std::max)(name.size(), wanted.size());
				const std::size_t shorter = (std::min)(name.size(), wanted.size());
				if (shorter == 0 || longer - shorter > most_letters) continue;

				const std::string candidate = folded(name);
				const int first_letter = candidate[0] == wanted[0] ? 0 : 1;
				const int cost = slipCost(wanted, candidate);
				if (cost > limit || cost * 2 + first_letter >= best) continue;

				best = cost * 2 + first_letter;
				nearest = name;
			}

			return nearest;
		}

		static std::vector<std::string> entryNames(const fs::path& directory) {
			std::vector<std::string> names;
			std::error_code ec;
			fs::directory_iterator entry(directory, ec);
			const fs::directory_iterator end;
			while (!ec && entry != end) {
				names.push_back(pathToUtf8(entry->path().filename()));
				entry.increment(ec);
			}

			return names;
		}

		static bool exists(const PathConv& paths, const std::string& path) {
			std::error_code ec;
			return fs::exists(utf8ToPath(paths.toWin32(path)), ec);
		}

		static std::string correctedPart(const PathConv& paths, const std::string& directory,
		                                 const std::string& part) {
			const std::string where = directory.empty() ? "." : directory;
			return nearestWithin(part, entryNames(utf8ToPath(paths.toWin32(where))), kSlipCost);
		}

	}  // namespace advice_detail

	std::string nearestName(const std::string& typed, const std::vector<std::string>& names) {
		const int limit = advice_detail::costLimit(typed.size());
		if (limit == 0 || typed.find_first_of("/\\") != std::string::npos) return {};

		return advice_detail::nearestWithin(typed, names, limit);
	}

	std::string correctedPath(const PathConv& paths, const std::string& path) {
		std::string corrected;
		std::size_t at = 0;
		while (at < path.size()) {
			const std::size_t end = (std::min)(path.find_first_of("/\\", at), path.size());
			std::string part = path.substr(at, end - at);
			if (!part.empty() && !advice_detail::exists(paths, corrected + part)) {
				part = advice_detail::correctedPart(paths, corrected, part);
				if (part.empty()) return {};
			}

			corrected += part;
			if (end < path.size()) corrected.push_back(path[end]);
			at = end + 1;
		}

		return corrected;
	}

	std::string backslashAdvice(const std::string& raw) {
		const bool drive = raw.size() > 3 && std::isalpha(static_cast<unsigned char>(raw[0])) != 0
			&& raw[1] == ':' && raw[2] == '\\' && raw[3] != '\\';
		if (!drive || raw.find_first_of("'\"$`*?[") != std::string::npos) return {};

		std::string windows;
		for (std::size_t i = 0; i < raw.size(); ++i) {
			const bool escapes_blank = raw[i] == '\\' && i + 1 < raw.size() && raw[i + 1] == ' ';
			if (!escapes_blank) windows.push_back(raw[i]);
		}

		std::string slashes = windows;
		std::replace(slashes.begin(), slashes.end(), '\\', '/');
		const std::string quote = slashes.find(' ') == std::string::npos ? "" : "'";
		return "'" + windows + "' or " + quote + slashes + quote;
	}

}  // namespace wbsh
