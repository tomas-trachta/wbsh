/**
 * @file fuzzymatch.cpp
 * @brief Fuzzy matching with scores, smart-case search, and how a match is shown.
 */

#include "fuzzymatch.h"

#include <algorithm>
#include <cctype>
#include <string>
#include <vector>

#include "textcells.h"

namespace wbsh {

	static const char* const kMatchStyle = "\x1b[1;33m";
	static const char* const kEndMatchStyle = "\x1b[22;39m";

	static bool isWordBoundary(const std::string& text, std::size_t i) {
		if (i == 0) return true;
		const unsigned char prev = static_cast<unsigned char>(text[i - 1]);
		const unsigned char cur  = static_cast<unsigned char>(text[i]);
		if (prev == '/' || prev == '\\' || prev == '_'
		    || prev == '-' || prev == '.' || prev == ' ') return true;
		return std::islower(prev) != 0 && std::isupper(cur) != 0;
	}

	// Greedy subsequence match starting from a fixed anchor for the first
	// query char: walks `text` once from `start`, taking the first
	// occurrence of each remaining query char in order.
	static bool fuzzyMatchFrom(const std::string& query, const std::string& text,
	                          std::size_t start, int& score,
	                          std::vector<std::size_t>& positions) {
		positions.clear();
		std::size_t ti = start;
		int total = 0;
		bool prev_matched = false;
		std::size_t prev_pos = 0;

		for (char qc_raw : query) {
			const unsigned char qc = std::tolower(static_cast<unsigned char>(qc_raw));
			while (ti < text.size()
			       && std::tolower(static_cast<unsigned char>(text[ti])) != qc) ++ti;
			if (ti >= text.size()) return false;

			int char_score = 1;
			if (isWordBoundary(text, ti)) char_score += 8;
			if (prev_matched) {
				std::size_t gap = ti - prev_pos - 1;
				char_score += gap == 0 ? 5 : -static_cast<int>(gap);
			}

			total += char_score;

			positions.push_back(ti);
			prev_matched = true;
			prev_pos = ti;
			++ti;
		}

		score = total;
		return true;
	}

	// Anchoring on the very first occurrence of the first query char (as
	// fuzzyMatchFrom(...,  0, ...) would) picks a bad anchor whenever that
	// char also appears earlier outside the "real" match, e.g. query
	// "wbsh" against "software_projects/wbsh" would anchor on the 'w' in
	// "software" and then hunt for a scattered b/s/h far away, scoring
	// worse than an unrelated candidate whose letters happen to sit
	// closer together. So every occurrence of the first char is tried as
	// an anchor and the highest-scoring run wins — not a full DP (a real
	// fzf uses one), but it fixes the common "anchor trap" case cheaply.
	bool fuzzyMatch(const std::string& query, const std::string& text, int& score,
	                std::vector<std::size_t>& positions) {
		if (query.empty()) {
			score = 0;
			positions.clear();
			return true;
		}

		const unsigned char first = std::tolower(static_cast<unsigned char>(query[0]));
		bool found = false;

		for (std::size_t anchor = 0; anchor < text.size(); ++anchor) {
			if (std::tolower(static_cast<unsigned char>(text[anchor])) != first) continue;

			int cur_score;
			std::vector<std::size_t> cur_positions;
			if (!fuzzyMatchFrom(query, text, anchor, cur_score, cur_positions)) continue;
			if (found && cur_score <= score) continue;

			found = true;
			score = cur_score;
			positions = std::move(cur_positions);
		}

		return found;
	}

	bool hasCapital(const std::string& query) {
		return std::any_of(query.begin(), query.end(),
			[](char letter) { return letter >= 'A' && letter <= 'Z'; });
	}

	static char loweredAscii(char letter) {
		return letter >= 'A' && letter <= 'Z' ? static_cast<char>(letter - 'A' + 'a') : letter;
	}

	static bool occursAt(const std::string& text, std::size_t at, const std::string& query) {
		for (std::size_t i = 0; i < query.size(); ++i) {
			if (loweredAscii(text[at + i]) != query[i]) return false;
		}

		return true;
	}

	std::size_t findSmartCase(const std::string& text, const std::string& query, std::size_t from) {
		if (hasCapital(query)) return text.find(query, from);

		for (std::size_t at = from; at + query.size() <= text.size(); ++at) {
			if (occursAt(text, at, query)) return at;
		}

		return std::string::npos;
	}

	std::size_t rfindSmartCase(const std::string& text, const std::string& query,
	                           std::size_t from) {
		if (hasCapital(query)) return text.rfind(query, from);
		if (query.size() > text.size()) return std::string::npos;

		for (std::size_t at = (std::min)(from, text.size() - query.size()) + 1; at > 0; --at) {
			if (occursAt(text, at - 1, query)) return at - 1;
		}

		return std::string::npos;
	}

	std::string textWithMatches(const std::string& text, const std::vector<std::size_t>& positions,
	                            std::size_t cells) {
		std::string out;
		std::size_t used = 0;
		std::size_t next = 0;
		std::size_t at = 0;
		bool styled = false;
		while (at < text.size()) {
			const TextCluster cluster = clusterAt(text, at);
			const bool control = static_cast<unsigned char>(text[at]) < 0x20;
			const std::size_t width = control ? 1 : cluster.width;
			if (used + width > cells) break;

			bool hit = false;
			for (; next < positions.size() && positions[next] < cluster.end; ++next) hit = true;
			if (hit != styled) out += hit ? kMatchStyle : kEndMatchStyle;
			styled = hit;

			out += control ? std::string(" ") : text.substr(at, cluster.end - at);
			used += width;
			at = cluster.end;
		}

		if (styled) out += kEndMatchStyle;
		return out;
	}

}  // namespace wbsh
