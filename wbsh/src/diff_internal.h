#pragma once

/**
 * @file diff_internal.h
 * @brief The parts of `diff`: files split into lines, the comparison of two
 *        line sequences, and the output formats.
 */

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "dateparse.h"
#include "posixregex.h"

namespace wbsh::diff_detail {

	enum class OutputStyle { Normal, Unified, Context, SideBySide };

	/// The white space that `-Z`, `-b` and `-w` leave out of the comparison;
	/// each includes what the one before it ignores.
	enum class IgnoredSpace { None, Trailing, Amount, All };

	struct Options {
		OutputStyle style = OutputStyle::Normal;
		bool brief = false;
		bool report_identical = false;
		int context = 3;
		int width = 130;
		int tab_size = 8;
		bool left_column = false;
		bool suppress_common = false;
		bool expand_tabs = false;
		bool initial_tab = false;
		bool color = false;
		std::vector<std::string> labels;
		std::vector<PosixRegex> function_lines;

		IgnoredSpace ignored_space = IgnoredSpace::None;
		bool ignore_tab_expansion = false;
		bool ignore_case = false;
		bool ignore_blank_lines = false;
		bool strip_trailing_cr = false;
		bool text = false;
		bool minimal = false;
		std::vector<PosixRegex> ignored_lines;

		bool recursive = false;
		bool new_file = false;
		bool new_file_in_second = false;
		std::string starting_file;
		std::vector<std::string> excluded;
		/// The options as given, for the `diff -r a/x b/x` line above each pair.
		std::string switches;
	};

	/// A file in memory. The lines point into content and keep their newline,
	/// so a last line without one differs from the same line with it.
	struct LineFile {
		std::string name;
		DateValue modified;
		std::string content;
		std::vector<std::string_view> lines;
	};

	/// Lines [old_start, old_start + removed) of one file stand against
	/// [new_start, new_start + added) of the other. Counted from 0.
	struct Change {
		std::size_t old_start = 0;
		std::size_t removed = 0;
		std::size_t new_start = 0;
		std::size_t added = 0;
		bool ignorable = false;
	};

	void splitLines(LineFile& file);

	/// Each line as the number of its equivalence class under @p options:
	/// equal numbers mean lines that count as equal, in either file.
	void classifyLines(const LineFile& left, const LineFile& right, const Options& options,
	                   std::vector<int>& left_classes, std::vector<int>& right_classes);

	/// The changes that turn @p left into @p right. Memory is linear in the
	/// number of lines. Unless @p minimal, very different inputs get a short
	/// script rather than the shortest one, which keeps the time bounded.
	/// Empty when Ctrl+C is pressed meanwhile.
	std::vector<Change> findChanges(const std::vector<int>& left, const std::vector<int>& right,
	                                bool minimal);

	/// Sets Change::ignorable for `-B` and `-I`; true when any change counts.
	bool markIgnorable(const LineFile& left, const LineFile& right, const Options& options,
	                   std::vector<Change>& changes);

	struct Comparison {
		const LineFile& left;
		const LineFile& right;
		const std::vector<Change>& changes;
		const Options& options;
	};

	/// False when stdout failed, so that nothing more needs comparing.
	bool printComparison(const Comparison& comparison);

}  // namespace wbsh::diff_detail
