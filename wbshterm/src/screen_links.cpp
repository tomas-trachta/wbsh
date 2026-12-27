/**
 * @file screen_links.cpp
 * @brief Finding the link under a cell, across soft wraps, without the
 *        punctuation around it.
 */

#include "screen_links.h"

#include "utf8.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstring>

namespace wbshterm {

	namespace url_detail {

		static const char* const kSchemes[]    = { "http://", "https://", "ftp://" };
		static const char* const kNeverInUrl   = "\"<>\\^`{|}";
		static const char* const kTrailingJunk = ".,;:!?'\"*([";
		static const char* const kBetweenUrls  = ",;([";

		// A line may be megabytes long, and this many rows either way hold
		// any URL a browser would take.
		static const int kRowsEitherWay = 64;

		static bool isAsciiAlnum(const std::string& cell) {
			return cell.size() == 1 && std::isalnum(static_cast<unsigned char>(cell[0])) != 0;
		}

		static bool isOneOf(const std::string& cell, const char* characters) {
			return cell.size() == 1 && std::strchr(characters, cell[0]) != nullptr;
		}

		// Letters such as those of a Czech path belong to a URL printed
		// unescaped; quotes, dashes and box drawing around it do not.
		static bool isLetterBeyondAscii(const std::string& cell) {
			if (cell.size() < 2) return false;

			const std::wstring units = widenUtf8(cell);
			WORD type = 0;
			if (units.empty()) return false;
			if (!::GetStringTypeW(CT_CTYPE1, units.c_str(), 1, &type)) return false;

			return (type & (C1_ALPHA | C1_DIGIT)) != 0;
		}

		// Chinese and Japanese set no space around a URL, so a wide letter,
		// whose second cell is empty, is the sentence going on.
		static bool isUrlCell(const std::vector<std::string>& cells, std::size_t at) {
			const std::string& cell = cells[at];
			if (cell.size() == 1) {
				return cell[0] > ' ' && cell[0] < 0x7F && !isOneOf(cell, kNeverInUrl);
			}

			const bool wide = at + 1 < cells.size() && cells[at + 1].empty();
			return !wide && isLetterBeyondAscii(cell);
		}

		static bool spells(const std::vector<std::string>& cells, std::size_t at,
				const char* text) {
			for (std::size_t index = 0; text[index] != '\0'; ++index) {
				if (at + index >= cells.size() || cells[at + index].size() != 1) return false;

				const auto letter = static_cast<unsigned char>(cells[at + index][0]);
				if (std::tolower(letter) != text[index]) return false;
			}

			return true;
		}

		static std::size_t schemeLengthAt(const std::vector<std::string>& cells, std::size_t at) {
			for (const char* scheme : kSchemes) {
				if (spells(cells, at, scheme)) return std::strlen(scheme);
			}

			return 0;
		}

		static bool urlStartsAt(const std::vector<std::string>& cells, std::size_t at) {
			const std::size_t host = at + schemeLengthAt(cells, at);
			if (host == at || host >= cells.size()) return false;
			if (at > 0 && isAsciiAlnum(cells[at - 1])) return false;

			return isAsciiAlnum(cells[host]) || isOneOf(cells[host], "[")
				|| isLetterBeyondAscii(cells[host]);
		}

		// A URL inside another's path or query is part of it; one after a
		// comma or a bracket is the next in a list.
		static bool nextUrlStartsAt(const std::vector<std::string>& cells, std::size_t at) {
			return isOneOf(cells[at - 1], kBetweenUrls) && urlStartsAt(cells, at);
		}

		static bool closesNothing(const std::vector<std::string>& cells, const UrlSpan& span,
				const char* open, const char* close) {
			if (cells[span.last] != close) return false;

			const auto begin = cells.begin() + static_cast<std::ptrdiff_t>(span.first);
			const auto end   = cells.begin() + static_cast<std::ptrdiff_t>(span.last) + 1;
			return std::count(begin, end, close) > std::count(begin, end, open);
		}

		static void trimEnd(const std::vector<std::string>& cells, UrlSpan& span) {
			while (span.last > span.first
				&& (isOneOf(cells[span.last], kTrailingJunk)
					|| closesNothing(cells, span, "(", ")")
					|| closesNothing(cells, span, "[", "]"))) {
				--span.last;
			}
		}

		static std::size_t runStart(const std::vector<std::string>& cells, std::size_t at) {
			while (at > 0 && isUrlCell(cells, at - 1)) --at;
			return at;
		}

		static std::size_t urlEnd(const std::vector<std::string>& cells, std::size_t first) {
			std::size_t last = first;
			while (last + 1 < cells.size() && isUrlCell(cells, last + 1)
				&& !nextUrlStartsAt(cells, last + 1)) {
				++last;
			}

			return last;
		}

		static std::string textOf(const std::vector<std::string>& cells, const UrlSpan& span) {
			std::string text;
			for (std::size_t at = span.first; at <= span.last; ++at) text += cells[at];
			return text;
		}

		static std::vector<std::string> cellsOfRows(const Screen& screen, int first, int last) {
			std::vector<std::string> cells;
			cells.reserve(static_cast<std::size_t>(last - first + 1)
				* static_cast<std::size_t>(screen.columns()));

			for (int row = first; row <= last; ++row) {
				for (int column = 0; column < screen.columns(); ++column) {
					std::string text;
					screen.appendCellText(text, screen.cellAt(row, column));
					cells.push_back(text);
				}
			}

			return cells;
		}

		static int firstRowOfLine(const Screen& screen, int row) {
			int first = row;
			while (row - first < kRowsEitherWay && screen.rowWraps(first - 1)) --first;
			return first;
		}

		static int lastRowOfLine(const Screen& screen, int row) {
			int last = row;
			while (last - row < kRowsEitherWay && last + 1 < screen.totalRows()
				&& screen.rowWraps(last)) {
				++last;
			}

			return last;
		}

		static GridPoint pointAt(const Screen& screen, int first_row, std::size_t index) {
			const int offset = static_cast<int>(index);
			return { first_row + offset / screen.columns(), offset % screen.columns() };
		}

		static bool onScreen(const Screen& screen, GridPoint point) {
			return point.row >= 0 && point.row < screen.totalRows()
				&& point.column >= 0 && point.column < screen.columns();
		}

		static bool step(const Screen& screen, GridPoint& point, int by) {
			GridPoint next = { point.row, point.column + by };
			if (next.column < 0) next = { point.row - 1, screen.columns() - 1 };
			if (next.column >= screen.columns()) next = { point.row + 1, 0 };
			if (!onScreen(screen, next)) return false;

			point = next;
			return true;
		}

		static GridPoint linkEdge(const Screen& screen, GridPoint from, int by) {
			const std::uint16_t link = screen.cellAt(from.row, from.column).link;

			GridPoint edge = from;
			GridPoint next = from;
			while (step(screen, next, by) && std::abs(next.row - from.row) <= kRowsEitherWay
				&& screen.cellAt(next.row, next.column).link == link) {
				edge = next;
			}

			return edge;
		}

		static bool findHyperlink(const Screen& screen, GridPoint point, ScreenLink& out_link) {
			const std::string* target = screen.linkAt(point.row, point.column);
			if (target == nullptr || !linkIsSafeToOpen(*target)) return false;

			out_link.url   = *target;
			out_link.first = linkEdge(screen, point, -1);
			out_link.last  = linkEdge(screen, point, 1);
			return true;
		}

	} /* namespace url_detail */

	bool findUrl(const std::vector<std::string>& cells, std::size_t at, UrlSpan& out_span) {
		if (at >= cells.size() || !url_detail::isUrlCell(cells, at)) return false;

		std::size_t start = url_detail::runStart(cells, at);
		while (start <= at) {
			if (!url_detail::urlStartsAt(cells, start)) {
				++start;
				continue;
			}

			UrlSpan span;
			span.first = start;
			span.last  = url_detail::urlEnd(cells, start);
			start      = span.last + 1;
			url_detail::trimEnd(cells, span);
			if (at < span.first || at > span.last) continue;

			span.url = url_detail::textOf(cells, span);
			out_span = span;
			return linkIsSafeToOpen(span.url);
		}

		return false;
	}

	bool findUrlOnScreen(const Screen& screen, GridPoint point, ScreenLink& out_link) {
		if (!url_detail::onScreen(screen, point)) return false;
		if (url_detail::findHyperlink(screen, point, out_link)) return true;

		const int first = url_detail::firstRowOfLine(screen, point.row);
		const int last  = url_detail::lastRowOfLine(screen, point.row);
		const std::size_t at = static_cast<std::size_t>(point.row - first)
			* static_cast<std::size_t>(screen.columns()) + static_cast<std::size_t>(point.column);
		UrlSpan span;
		if (!findUrl(url_detail::cellsOfRows(screen, first, last), at, span)) return false;

		out_link.url   = span.url;
		out_link.first = url_detail::pointAt(screen, first, span.first);
		out_link.last  = url_detail::pointAt(screen, first, span.last);
		return true;
	}

	bool findPathOnScreen(const Screen& screen, GridPoint point, ScreenLink& out_link) {
		if (!url_detail::onScreen(screen, point)) return false;

		FileLink file;
		const auto cells = url_detail::cellsOfRows(screen, point.row, point.row);
		if (!findFileLink(cells, point.column, file)) return false;

		out_link.url.clear();
		out_link.file  = file;
		out_link.first = { point.row, file.first_cell };
		out_link.last  = { point.row, file.last_cell };
		return true;
	}

	bool modifiersFollowLinks(bool control, bool alt) {
		return control && !alt;
	}

} /* namespace wbshterm */
