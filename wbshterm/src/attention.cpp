/**
 * @file attention.cpp
 * @brief Reading the notice and progress sequences, and weighing what to do.
 */

#include "attention.h"

#include "base64.h"
#include "utf8.h"

#include <algorithm>
#include <cstdlib>

namespace wbshterm {

	namespace attention_detail {

		static const std::size_t kLongestText = 1000;

		static bool isDigit(char letter) {
			return letter >= '0' && letter <= '9';
		}

		static std::string shortLine(const std::string& text) {
			return oneLine(text.substr(0, kLongestText));
		}

		// "9;9;C:/work" is a command to the terminal, "9;3 tests failed" is
		// a message.
		static bool isNumberedCommand(const std::string& body) {
			std::size_t digits = 0;
			while (digits < body.size() && isDigit(body[digits])) ++digits;

			return digits > 0 && (digits == body.size() || body[digits] == ';');
		}

		static bool splitAt(const std::string& text, char mark, std::string& out_before,
				std::string& out_after) {
			const std::size_t at = text.find(mark);
			out_before = text.substr(0, at);
			out_after  = at == std::string::npos ? std::string() : text.substr(at + 1);
			return at != std::string::npos;
		}

		/** The value of a one-letter key in "i=1:d=0:p=title", or empty. */
		static std::string fieldOf(const std::string& metadata, char key) {
			std::string rest = metadata;
			while (!rest.empty()) {
				std::string field;
				std::string after;
				splitAt(rest, ':', field, after);
				if (field.size() >= 2 && field[0] == key && field[1] == '=') return field.substr(2);

				rest = after;
			}

			return std::string();
		}

		static void appendPart(std::string& text, const std::string& part) {
			if (text.size() < kLongestText) text += part;
		}

		static std::string timeText(std::uint64_t ms) {
			const std::uint64_t seconds = ms / 1000;
			if (seconds < 60) return std::to_string(seconds) + " s";

			const std::uint64_t minutes = seconds / 60;
			if (minutes < 60) {
				return std::to_string(minutes) + " min " + std::to_string(seconds % 60) + " s";
			}

			return std::to_string(minutes / 60) + " h " + std::to_string(minutes % 60) + " min";
		}

		static bool commandFailed(const EndedCommand& command) {
			return command.exit_status > 0;
		}

		static Notice noticeOf(const EndedCommand& command, const std::string& tab_name) {
			const std::string line = shortLine(command.line);

			Notice notice;
			notice.title = commandFailed(command)
				? "Failed with status " + std::to_string(command.exit_status)
				: "Finished";
			notice.title += " after " + timeText(command.ran_ms);
			notice.body = line.empty() ? tab_name : line;
			return notice;
		}

		static bool ranLong(const PaneNews& news, const AttentionSettings& settings) {
			if (!news.command_ended || settings.long_command <= 0) return false;

			const auto limit = static_cast<std::uint64_t>(settings.long_command) * 1000;
			return news.command.ran_ms >= limit;
		}

		static TabMark markFor(const PaneNews& news) {
			if (news.command_ended) {
				return commandFailed(news.command) ? TabMark::Failed : TabMark::Done;
			}

			return news.rang || news.has_notice ? TabMark::Called : TabMark::None;
		}

		static int urgency(ProgressState state) {
			switch (state) {
			case ProgressState::Error:  return 4;
			case ProgressState::Paused: return 3;
			case ProgressState::Normal: return 2;
			case ProgressState::Busy:   return 1;
			case ProgressState::None:
			default:                    return 0;
			}
		}

	} /* namespace attention_detail */

	bool operator==(const Progress& left, const Progress& right) {
		return left.state == right.state && left.percent == right.percent;
	}

	bool operator!=(const Progress& left, const Progress& right) {
		return !(left == right);
	}

	bool parsePlainNotice(const std::string& body, Notice& out_notice) {
		if (attention_detail::isNumberedCommand(body)) return false;

		out_notice.title.clear();
		out_notice.body = attention_detail::shortLine(body);
		return !out_notice.body.empty();
	}

	bool parseNotifyNotice(const std::string& body, Notice& out_notice) {
		std::string verb;
		std::string rest;
		attention_detail::splitAt(body, ';', verb, rest);
		if (verb != "notify") return false;

		std::string title;
		std::string text;
		attention_detail::splitAt(rest, ';', title, text);
		out_notice.title = attention_detail::shortLine(title);
		out_notice.body  = attention_detail::shortLine(text);
		return !out_notice.title.empty() || !out_notice.body.empty();
	}

	bool parseProgress(const std::string& body, Progress& progress) {
		if (body.size() < 3 || body.compare(0, 2, "4;") != 0) return false;

		std::string state_text;
		std::string percent_text;
		attention_detail::splitAt(body.substr(2), ';', state_text, percent_text);
		if (state_text.size() != 1 || state_text[0] < '0' || state_text[0] > '4') return false;

		progress.state = static_cast<ProgressState>(state_text[0] - '0');
		const bool timeless = progress.state == ProgressState::None
			|| progress.state == ProgressState::Busy;
		if (timeless) progress.percent = 0;
		else if (!percent_text.empty()) {
			progress.percent = std::min(std::max(std::atoi(percent_text.c_str()), 0), 100);
		}

		return true;
	}

	void NoticeParts::begin(const std::string& id) {
		id_ = id;
		title_.clear();
		body_.clear();
	}

	bool NoticeParts::add(const std::string& body, Notice& out_notice) {
		std::string metadata;
		std::string payload;
		if (!attention_detail::splitAt(body, ';', metadata, payload)) return false;

		const std::string part = attention_detail::fieldOf(metadata, 'p');
		if (!part.empty() && part != "title" && part != "body") return false;

		const std::string id = attention_detail::fieldOf(metadata, 'i');
		if (id != id_) begin(id);

		const bool encoded = attention_detail::fieldOf(metadata, 'e') == "1";
		attention_detail::appendPart(part == "body" ? body_ : title_,
			encoded ? decodeBase64(payload) : payload);
		if (attention_detail::fieldOf(metadata, 'd') == "0") return false;

		out_notice.title = attention_detail::shortLine(title_);
		out_notice.body  = attention_detail::shortLine(body_);
		begin(std::string());
		return !out_notice.title.empty() || !out_notice.body.empty();
	}

	std::string tabMarkText(TabMark mark) {
		switch (mark) {
		case TabMark::Done:   return "finished";
		case TabMark::Failed: return "failed";
		case TabMark::Called: return "wants attention";
		case TabMark::None:
		default:              return std::string();
		}
	}

	Reaction reactionTo(const PaneNews& news, const Onlooker& onlooker,
			const AttentionSettings& settings, const std::string& tab_name) {
		Reaction reaction;
		if (onlooker.window_focused && onlooker.tab_shown) return reaction;

		const bool long_command = attention_detail::ranLong(news, settings);
		const bool called = news.rang || news.has_notice;
		if (!onlooker.tab_shown && settings.mark_tabs) {
			reaction.mark = attention_detail::markFor(news);
		}

		reaction.flash = settings.flash_taskbar && !onlooker.window_focused
			&& (called || long_command);
		reaction.notify = settings.notifications && (news.has_notice || long_command);
		if (!reaction.notify) return reaction;

		reaction.notice = news.has_notice
			? news.notice
			: attention_detail::noticeOf(news.command, tab_name);
		if (reaction.notice.title.empty()) reaction.notice.title = tab_name;
		return reaction;
	}

	Progress combinedProgress(const std::vector<Progress>& all) {
		Progress shown;
		for (const Progress& one : all) {
			const int more = attention_detail::urgency(one.state)
				- attention_detail::urgency(shown.state);
			if (more > 0 || (more == 0 && one.percent < shown.percent)) shown = one;
		}

		return shown;
	}

} /* namespace wbshterm */
