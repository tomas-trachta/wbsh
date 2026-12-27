/**
 * @file diff_output.cpp
 * @brief The output formats of `diff`: normal, unified, context and side by side.
 */

#include "diff_internal.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "coreutils_internal.h"
#include "commandio.h"
#include "textcells.h"
#include "timefmt.h"

namespace wbsh::diff_detail {

	static const std::size_t kFlushSize = 65536;
	static const std::size_t kFunctionLineLimit = 40;
	static const char* const kMissingNewline = "\\ No newline at end of file\n";

	static const char* const kHeaderColor = "\x1b[1m";
	static const char* const kRangeColor = "\x1b[36m";
	static const char* const kRemovedColor = "\x1b[31m";
	static const char* const kAddedColor = "\x1b[32m";
	static const char* const kResetColor = "\x1b[0m";

	struct Writer {
		const Options& options;
		std::string text;
	};

	/// Changes near enough to share their context lines.
	struct Hunk {
		std::size_t first = 0;
		std::size_t last = 0;
		std::size_t old_begin = 0;
		std::size_t old_end = 0;
		std::size_t new_begin = 0;
		std::size_t new_end = 0;
	};

	static void flush(Writer& writer) {
		std::fwrite(writer.text.data(), 1, writer.text.size(), cmdOut());
		writer.text.clear();
	}

	static void writeColored(Writer& writer, const char* color, const std::string& text) {
		if (!writer.options.color) {
			writer.text += text + "\n";
			return;
		}

		writer.text += color + text + kResetColor + "\n";
	}

	static void appendExpanded(std::string& out, std::string_view text, int tab_size) {
		const std::size_t line_start = out.size();
		const std::size_t stop = static_cast<std::size_t>(tab_size);
		for (const char c : text) {
			if (c != '\t') {
				out.push_back(c);
				continue;
			}

			const std::string so_far = out.substr(line_start);
			out.append(stop - displayWidth(so_far, so_far.size()) % stop, ' ');
		}
	}

	static void writeLine(Writer& writer, std::string marker, std::string_view line,
			const char* color) {
		const bool complete = !line.empty() && line.back() == '\n';
		if (complete) line.remove_suffix(1);

		const bool colored = writer.options.color && color != nullptr;
		if (colored) writer.text += color;
		writer.text += marker;
		if (writer.options.expand_tabs) appendExpanded(writer.text, line, writer.options.tab_size);
		else writer.text += line;

		if (colored) writer.text += kResetColor;
		writer.text += '\n';
		if (!complete) writer.text += kMissingNewline;
		if (writer.text.size() >= kFlushSize) flush(writer);
	}

	static std::string number(std::size_t value) {
		return std::to_string(value);
	}

	// `5,7`, `5` for one line, and the line before for an empty range.
	static std::string plainRange(std::size_t begin, std::size_t end) {
		if (end <= begin + 1) return number(end);
		return number(begin + 1) + "," + number(end);
	}

	static std::string unifiedRange(std::size_t begin, std::size_t end) {
		if (end == begin) return number(begin) + ",0";
		if (end == begin + 1) return number(end);
		return number(begin + 1) + "," + number(end - begin);
	}

	static void writeNormalChange(Writer& writer, const Comparison& comparison,
			const Change& change) {
		const std::size_t old_end = change.old_start + change.removed;
		const std::size_t new_end = change.new_start + change.added;
		const char* const letter = change.removed == 0 ? "a" : change.added == 0 ? "d" : "c";
		writeColored(writer, kRangeColor, plainRange(change.old_start, old_end) + letter
			+ plainRange(change.new_start, new_end));

		const std::string gap = writer.options.initial_tab ? "\t" : " ";
		for (std::size_t i = change.old_start; i < old_end; ++i) {
			writeLine(writer, "<" + gap, comparison.left.lines[i], kRemovedColor);
		}

		if (change.removed > 0 && change.added > 0) writer.text += "---\n";
		for (std::size_t i = change.new_start; i < new_end; ++i) {
			writeLine(writer, ">" + gap, comparison.right.lines[i], kAddedColor);
		}
	}

	static void writeNormal(Writer& writer, const Comparison& comparison) {
		for (const Change& change : comparison.changes) {
			if (!change.ignorable) writeNormalChange(writer, comparison, change);
		}
	}

	// Names with spaces or special characters are quoted for patch to read back.
	static std::string headerName(const std::string& name) {
		if (name.find_first_of(" \t\n\r\v\f\a\b\"\\") == std::string::npos) return name;

		static const std::string kEscaped = "\t\n\r\v\f\a\b\"\\";
		static const std::string kLetters = "tnrvfab\"\\";
		std::string quoted = "\"";
		for (const char c : name) {
			const std::size_t at = kEscaped.find(c);
			if (at == std::string::npos) quoted.push_back(c);
			else quoted += { '\\', kLetters[at] };
		}

		return quoted + "\"";
	}

	static std::string headerText(const LineFile& file, const Options& options, std::size_t side) {
		if (side < options.labels.size()) return options.labels[side];
		return headerName(file.name) + "\t" + formatFullIsoTime(file.modified);
	}

	static void writeHeader(Writer& writer, const Comparison& comparison, const char* old_mark,
			const char* new_mark) {
		const Options& options = comparison.options;
		writeColored(writer, kHeaderColor, old_mark + headerText(comparison.left, options, 0));
		writeColored(writer, kHeaderColor, new_mark + headerText(comparison.right, options, 1));
	}

	// Unchanged lines that may lie between two changes of one hunk. An
	// ignorable change joins a hunk only where its lines are in reach anyway.
	static std::size_t joiningDistance(const Change& next, const Options& options) {
		const std::size_t context = static_cast<std::size_t>(options.context);
		return next.ignorable ? context : 2 * context + 1;
	}

	static Hunk hunkFrom(const Comparison& comparison, std::size_t first) {
		const std::vector<Change>& changes = comparison.changes;
		Hunk hunk;
		hunk.first = first;
		hunk.last = first;
		while (hunk.last + 1 < changes.size()) {
			const Change& change = changes[hunk.last];
			const Change& next = changes[hunk.last + 1];
			const std::size_t between = next.old_start - change.old_start - change.removed;
			if (between >= joiningDistance(next, comparison.options)) break;

			++hunk.last;
		}

		const std::size_t context = static_cast<std::size_t>(comparison.options.context);
		const Change& start = changes[hunk.first];
		const Change& end = changes[hunk.last];
		const std::size_t old_end = end.old_start + end.removed;
		const std::size_t new_end = end.new_start + end.added;
		hunk.old_begin = start.old_start - std::min(start.old_start, context);
		hunk.new_begin = start.new_start - std::min(start.new_start, context);
		hunk.old_end = old_end + std::min(comparison.left.lines.size() - old_end, context);
		hunk.new_end = new_end + std::min(comparison.right.lines.size() - new_end, context);
		return hunk;
	}

	static bool hunkCounts(const Comparison& comparison, const Hunk& hunk) {
		for (std::size_t i = hunk.first; i <= hunk.last; ++i) {
			if (!comparison.changes[i].ignorable) return true;
		}

		return false;
	}

	static std::string trimmedFunctionLine(std::string text) {
		text = text.substr(0, text.find_last_not_of(" \t\r\n") + 1);
		const std::size_t start = text.find_first_not_of(" \t");
		if (start != std::string::npos) text.erase(0, start);

		text = text.substr(0, kFunctionLineLimit);
		return text.substr(0, text.find_last_not_of(" \t") + 1);
	}

	// ` name`: the nearest line above the hunk that -p or -F looks for.
	static std::string functionLine(const Comparison& comparison, std::size_t above) {
		for (std::size_t i = above; i > 0; --i) {
			const std::string line(comparison.left.lines[i - 1]);
			for (const PosixRegex& regex : comparison.options.function_lines) {
				if (regex.test(line.substr(0, line.find('\n')))) {
					return " " + trimmedFunctionLine(line);
				}
			}
		}

		return {};
	}

	static std::string functionLineOf(const Comparison& comparison, const Hunk& hunk) {
		if (comparison.options.function_lines.empty()) return {};
		return functionLine(comparison, hunk.old_begin);
	}

	static void writeUnifiedHunk(Writer& writer, const Comparison& comparison, const Hunk& hunk) {
		writeColored(writer, kRangeColor, "@@ -" + unifiedRange(hunk.old_begin, hunk.old_end) + " +"
			+ unifiedRange(hunk.new_begin, hunk.new_end) + " @@");
		const std::string function = functionLineOf(comparison, hunk);
		if (!function.empty()) writer.text.insert(writer.text.size() - 1, function);

		const std::string gap = writer.options.initial_tab ? "\t" : "";
		const std::string same = writer.options.initial_tab ? "\t" : " ";
		const LineFile& left = comparison.left;
		const LineFile& right = comparison.right;
		std::size_t at = hunk.old_begin;
		for (std::size_t k = hunk.first; k <= hunk.last; ++k) {
			const Change& change = comparison.changes[k];
			for (; at < change.old_start; ++at) writeLine(writer, same, left.lines[at], nullptr);
			for (std::size_t i = 0; i < change.removed; ++i) {
				writeLine(writer, "-" + gap, left.lines[at++], kRemovedColor);
			}

			for (std::size_t i = 0; i < change.added; ++i) {
				writeLine(writer, "+" + gap, right.lines[change.new_start + i], kAddedColor);
			}
		}

		for (; at < hunk.old_end; ++at) writeLine(writer, same, left.lines[at], nullptr);
	}

	/// One file's half of a context hunk.
	struct ContextHalf {
		const LineFile& file;
		std::size_t begin;
		std::size_t end;
		std::size_t Change::* start;
		std::size_t Change::* count;
		const char* one_sided;
		const char* color;
	};

	static bool hasLines(const Comparison& comparison, const Hunk& hunk, const ContextHalf& half) {
		for (std::size_t k = hunk.first; k <= hunk.last; ++k) {
			if (comparison.changes[k].*half.count > 0) return true;
		}

		return false;
	}

	static void writeContextLines(Writer& writer, const Comparison& comparison, const Hunk& hunk,
			const ContextHalf& half) {
		if (!hasLines(comparison, hunk, half)) return;

		const std::string gap = writer.options.initial_tab ? "\t" : " ";
		const std::vector<std::string_view>& lines = half.file.lines;
		std::size_t at = half.begin;
		for (std::size_t k = hunk.first; k <= hunk.last; ++k) {
			const Change& change = comparison.changes[k];
			const bool both_sided = change.removed > 0 && change.added > 0;
			const std::string marker = (both_sided ? "!" : half.one_sided) + gap;
			const std::size_t start = change.*half.start;
			const std::size_t end = start + change.*half.count;
			for (; at < start; ++at) writeLine(writer, " " + gap, lines[at], half.color);
			for (; at < end; ++at) writeLine(writer, marker, lines[at], half.color);
		}

		for (; at < half.end; ++at) writeLine(writer, " " + gap, lines[at], half.color);
	}

	static void writeContextHunk(Writer& writer, const Comparison& comparison, const Hunk& hunk) {
		writer.text += "***************" + functionLineOf(comparison, hunk) + "\n";

		writeColored(writer, kRangeColor,
			"*** " + plainRange(hunk.old_begin, hunk.old_end) + " ****");
		writeContextLines(writer, comparison, hunk, { comparison.left, hunk.old_begin, hunk.old_end,
			&Change::old_start, &Change::removed, "-", kRemovedColor });

		writeColored(writer, kRangeColor,
			"--- " + plainRange(hunk.new_begin, hunk.new_end) + " ----");
		writeContextLines(writer, comparison, hunk, { comparison.right, hunk.new_begin,
			hunk.new_end, &Change::new_start, &Change::added, "+", kAddedColor });
	}

	static void writeHunks(Writer& writer, const Comparison& comparison) {
		const bool unified = comparison.options.style == OutputStyle::Unified;
		if (unified) writeHeader(writer, comparison, "--- ", "+++ ");
		else writeHeader(writer, comparison, "*** ", "--- ");

		std::size_t first = 0;
		while (first < comparison.changes.size()) {
			const Hunk hunk = hunkFrom(comparison, first);
			first = hunk.last + 1;
			if (!hunkCounts(comparison, hunk)) continue;

			if (unified) writeUnifiedHunk(writer, comparison, hunk);
			else writeContextHunk(writer, comparison, hunk);
		}
	}

	/// The two columns of side-by-side output, laid out as GNU diff does.
	struct Columns {
		std::size_t half_width = 0;
		std::size_t second = 0;
	};

	static Columns columnsFor(const Options& options) {
		static const int kGutter = 3;
		const int tab = options.expand_tabs ? 1 : options.tab_size;
		const int offset = (options.width + tab + kGutter) / (2 * tab) * tab;
		const int half = std::max(0, std::min(offset - kGutter, options.width - offset));

		Columns columns;
		columns.half_width = static_cast<std::size_t>(half);
		columns.second = static_cast<std::size_t>(half > 0 ? offset : options.width);
		return columns;
	}

	static std::size_t moveToColumn(Writer& writer, std::size_t from, std::size_t to) {
		const std::size_t stop = static_cast<std::size_t>(writer.options.tab_size);
		if (!writer.options.expand_tabs) {
			for (std::size_t next = from + stop - from % stop; next <= to; next += stop) {
				writer.text += '\t';
				from = next;
			}
		}

		if (from < to) writer.text.append(to - from, ' ');
		return to;
	}

	/// How far a line reaches in its column, and how far its text would.
	struct HalfLine {
		std::size_t written = 0;
		std::size_t wanted = 0;
	};

	static void writeHalfTab(Writer& writer, std::size_t limit, HalfLine& half) {
		const std::size_t stop = static_cast<std::size_t>(writer.options.tab_size);
		const std::size_t next = half.wanted + stop - half.wanted % stop;
		const bool all_written = half.wanted == half.written;
		half.wanted = next;
		if (!all_written) return;

		if (writer.options.expand_tabs) {
			half.written = moveToColumn(writer, half.written, std::min(next, limit));
		} else if (next < limit) {
			writer.text += '\t';
			half.written = next;
		}
	}

	// Writes what fits into the column and returns how far it got; the
	// line's own tabs count from the start of the column.
	static std::size_t writeHalfLine(Writer& writer, std::string_view line, std::size_t limit) {
		const std::string text(line.substr(0, line.find('\n')));
		HalfLine half;
		std::size_t at = 0;
		while (at < text.size()) {
			if (text[at] == '\t') {
				writeHalfTab(writer, limit, half);
				++at;
				continue;
			}

			const TextCluster cluster = clusterAt(text, at);
			half.wanted += cluster.width;
			if (half.wanted <= limit) {
				writer.text.append(text, at, cluster.end - at);
				half.written = half.wanted;
			}

			at = cluster.end;
		}

		return half.written;
	}

	static bool isComplete(const std::string_view* line) {
		return line != nullptr && !line->empty() && line->back() == '\n';
	}

	static void writeRow(Writer& writer, const Columns& columns, const std::string_view* left,
			char separator, const std::string_view* right) {
		std::size_t column = left == nullptr ? 0 : writeHalfLine(writer, *left, columns.half_width);
		if (separator != ' ') {
			const std::size_t gutter = (columns.half_width + columns.second - 1) / 2;
			column = moveToColumn(writer, column, gutter) + 1;
			const bool same_ending = isComplete(left) == isComplete(right);
			if (separator == '|' && !same_ending) separator = isComplete(left) ? '/' : '\\';
			writer.text += separator;
		}

		if (right != nullptr && *right != "\n") {
			moveToColumn(writer, column, columns.second);
			writeHalfLine(writer, *right, columns.half_width);
		}

		if (isComplete(left) || isComplete(right)) writer.text += '\n';
		if (writer.text.size() >= kFlushSize) flush(writer);
	}

	/// Half-open ranges of lines that stand next to each other.
	struct Block {
		std::size_t left;
		std::size_t left_end;
		std::size_t right;
		std::size_t right_end;
	};

	// Uneven only around changes that -B or -I ignores.
	static void writeCommonRows(Writer& writer, const Columns& columns,
			const Comparison& comparison, Block block) {
		if (writer.options.suppress_common) return;

		const std::vector<std::string_view>& left = comparison.left.lines;
		const std::vector<std::string_view>& right = comparison.right.lines;
		const bool both_columns = !writer.options.left_column;
		while (both_columns && block.left < block.left_end && block.right < block.right_end) {
			writeRow(writer, columns, &left[block.left++], ' ', &right[block.right++]);
		}

		while (both_columns && block.right < block.right_end) {
			writeRow(writer, columns, nullptr, ')', &right[block.right++]);
		}

		while (block.left < block.left_end) {
			writeRow(writer, columns, &left[block.left++], '(', nullptr);
		}
	}

	static void writeChangedRows(Writer& writer, const Columns& columns,
			const Comparison& comparison, Block block) {
		while (block.left < block.left_end || block.right < block.right_end) {
			const std::string_view* const left = block.left < block.left_end
				? &comparison.left.lines[block.left++] : nullptr;
			const std::string_view* const right = block.right < block.right_end
				? &comparison.right.lines[block.right++] : nullptr;
			const char separator = left == nullptr ? '>' : right == nullptr ? '<' : '|';
			writeRow(writer, columns, left, separator, right);
		}
	}

	static void writeSideBySide(Writer& writer, const Comparison& comparison) {
		const Columns columns = columnsFor(comparison.options);
		std::size_t left = 0;
		std::size_t right = 0;
		for (const Change& change : comparison.changes) {
			if (change.ignorable) continue;

			const std::size_t old_end = change.old_start + change.removed;
			const std::size_t new_end = change.new_start + change.added;
			writeCommonRows(writer, columns, comparison,
				{ left, change.old_start, right, change.new_start });
			writeChangedRows(writer, columns, comparison,
				{ change.old_start, old_end, change.new_start, new_end });
			left = old_end;
			right = new_end;
		}

		writeCommonRows(writer, columns, comparison, { left, comparison.left.lines.size(), right,
			comparison.right.lines.size() });
	}

	bool printComparison(const Comparison& comparison) {
		Writer writer{ comparison.options, {} };
		switch (comparison.options.style) {
			case OutputStyle::Unified:
			case OutputStyle::Context:
				writeHunks(writer, comparison);
				break;
			case OutputStyle::SideBySide:
				writeSideBySide(writer, comparison);
				break;
			case OutputStyle::Normal:
			default:
				writeNormal(writer, comparison);
				break;
		}

		flush(writer);
		return !stdoutFailed();
	}

}  // namespace wbsh::diff_detail
