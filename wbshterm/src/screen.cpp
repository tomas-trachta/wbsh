/**
 * @file screen.cpp
 * @brief Grid mutation: printing, cursor motion, erasing, scrolling, SGR.
 */

#include "screen.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

namespace wbshterm {

	static const std::size_t kMaxCommandBlocks = 500;
	static const std::size_t kSwapChunkRows = 1024;
	static const std::size_t kSpareLines = kSwapChunkRows;

	static const std::uint32_t kAnsiPalette[16] = {
		0x000000, 0xCD3131, 0x0DBC79, 0xE5E510, 0x2472C8, 0xBC3FBC, 0x11A8CD, 0xE5E5E5,
		0x666666, 0xF14C4C, 0x23D18B, 0xF5F543, 0x3B8EEA, 0xD670D6, 0x29B8DB, 0xFFFFFF,
	};

	std::uint32_t indexedColor(int index) {
		if (index < 0) return kDefaultColor;
		if (index < 16) return kPaletteColor | static_cast<std::uint32_t>(index);

		if (index < 232) {
			const int offset = index - 16;
			const int steps[6] = { 0, 95, 135, 175, 215, 255 };
			const std::uint32_t red   = static_cast<std::uint32_t>(steps[(offset / 36) % 6]);
			const std::uint32_t green = static_cast<std::uint32_t>(steps[(offset / 6) % 6]);
			const std::uint32_t blue  = static_cast<std::uint32_t>(steps[offset % 6]);
			return (red << 16) | (green << 8) | blue;
		}

		if (index < 256) {
			const std::uint32_t level = static_cast<std::uint32_t>(8 + (index - 232) * 10);
			return (level << 16) | (level << 8) | level;
		}

		return kDefaultColor;
	}

	namespace reflow {

		bool cellHasInk(const Cell& cell) {
			return cell.code != U' ' || cell.background != kDefaultColor
				|| (cell.attributes & (kAttrWide | kAttrWideTail)) != 0;
		}

		static bool rowFilledToTheEdge(const SourceRow& row) {
			if (row.width <= 0) return false;

			const Cell& last = row.cells[row.width - 1];
			return last.code != U' ' || (last.attributes & (kAttrWide | kAttrWideTail)) != 0;
		}

		static bool rowGoesOn(const SourceRow& row) {
			if (row.line_break == LineBreak::kWraps) return true;
			if (row.line_break == LineBreak::kEnds) return false;
			return rowFilledToTheEdge(row);
		}

		static int inkLength(const SourceRow& row) {
			int length = row.width;
			while (length > 0 && !cellHasInk(row.cells[length - 1])) --length;
			return length;
		}

		struct LogicalLine {
			std::vector<Cell>        cells;
			std::vector<std::size_t> row_starts;
			std::size_t              first_source = 0;
			LineBreak                ending = LineBreak::kEnds;
		};

		static bool isWideLead(const LogicalLine& line, std::size_t index) {
			if ((line.cells[index].attributes & kAttrWide) == 0) return false;
			if (index + 1 >= line.cells.size()) return false;
			return (line.cells[index + 1].attributes & kAttrWideTail) != 0;
		}

		/** Fills rows of a fixed width, keeping a wide character's two cells together. */
		class RowEmitter {
		public:
			RowEmitter(int columns, std::deque<HistoryLine>& out)
				: columns_(static_cast<std::size_t>(columns)), out_(out) {}

			Position put(const Cell& cell, bool wide_lead) {
				const bool pair_would_split =
					wide_lead && columns_ >= 2 && row_.size() == columns_ - 1;
				if (pair_would_split) row_.push_back(Cell());
				if (row_.size() == columns_) flush();

				const Position landed = position();
				row_.push_back(cell);
				return landed;
			}

			Position position() const {
				if (row_.size() == columns_) return { static_cast<int>(out_.size()) + 1, 0 };
				return { static_cast<int>(out_.size()), static_cast<int>(row_.size()) };
			}

			// A line cut short at the console's top row keeps its last row
			// unpadded, so the cells are exactly what precedes the rest.
			void finishLine(LineBreak ending) {
				if (ending == LineBreak::kEnds) row_.resize(columns_, Cell());
				out_.push_back({ std::move(row_), ending });
				row_.clear();
			}

		private:
			void flush() {
				row_.resize(columns_, Cell());
				out_.push_back({ std::move(row_), LineBreak::kWraps });
				row_.clear();
			}

			std::size_t              columns_;
			std::deque<HistoryLine>& out_;
			std::vector<Cell>        row_;
		};

		// A row keeps its trailing blanks only while it continues on the
		// next one; the cursor's row keeps at least the cells up to the
		// cursor, so it lands inside its own line after rewrapping. A line
		// that goes on into the console's top row is cut there, but stays
		// marked as going on: once that row has scrolled into history the
		// two halves meet again and the next reflow rejoins them.
		static std::size_t gatherLogicalLine(const std::vector<SourceRow>& sources,
				std::size_t first, std::size_t break_before, int cursor_source,
				int cursor_column, LogicalLine& line) {
			line.first_source = first;

			std::size_t index = first;
			for (;;) {
				const SourceRow& row = sources[index];
				const bool goes_on   = rowGoesOn(row) && index + 1 < sources.size();
				const bool continues = goes_on && index + 1 != break_before;

				int keep = goes_on ? row.width : inkLength(row);
				if (static_cast<int>(index) == cursor_source) {
					keep = std::max(keep, std::min(cursor_column + 1, row.width));
				}

				line.row_starts.push_back(line.cells.size());
				line.cells.insert(line.cells.end(), row.cells, row.cells + keep);

				++index;
				if (continues) continue;

				line.ending = goes_on ? row.line_break : LineBreak::kEnds;
				return index;
			}
		}

		static void emitLogicalLine(const LogicalLine& line, RowEmitter& emitter,
				int cursor_source, int cursor_column, Result& result) {
			std::vector<Position> landed(line.cells.size() + 1);
			for (std::size_t index = 0; index < line.cells.size(); ++index) {
				landed[index] = emitter.put(line.cells[index], isWideLead(line, index));
			}

			landed[line.cells.size()] = emitter.position();

			for (std::size_t row = 0; row < line.row_starts.size(); ++row) {
				result.row_map[line.first_source + row] = landed[line.row_starts[row]].row;
			}

			const std::size_t cursor_offset =
				static_cast<std::size_t>(cursor_source) - line.first_source;
			if (cursor_offset < line.row_starts.size()) {
				const std::size_t at = std::min(line.row_starts[cursor_offset]
					+ static_cast<std::size_t>(std::max(cursor_column, 0)), line.cells.size());
				result.cursor = landed[at];
			}

			emitter.finishLine(line.ending);
		}

		Result rewrap(const std::vector<SourceRow>& sources, int columns,
				std::size_t break_before, int cursor_source, int cursor_column) {
			Result result;
			result.row_map.assign(sources.size(), 0);

			RowEmitter emitter(columns, result.rows);
			std::size_t next = 0;
			while (next < sources.size()) {
				LogicalLine line;
				next = gatherLogicalLine(sources, next, break_before, cursor_source,
					cursor_column, line);
				emitLogicalLine(line, emitter, cursor_source, cursor_column, result);
			}

			return result;
		}

	} /* namespace reflow */

	Screen::Screen(int columns, int rows) {
		resize(columns, rows);
	}

	// The pseudoconsole keeps no history and, after a resize, repaints
	// its whole viewport: rewrapped content sits at the top when it fits
	// and hangs from the bottom when it does not, the overflow gone for
	// good. The grid here is laid out the same way, so the repaint lands
	// on rows that already hold the same text, and the rows the console
	// forgets are the ones that move into scrollback. Reflow can only
	// guess where a line was wrapped -- the console reports every wrap
	// as a plain line break -- so a row filled to its last cell is taken
	// to continue on the next.
	void Screen::resize(int columns, int rows) {
		closeCluster();
		linearize();

		const int new_columns = std::max(1, columns);
		const int new_rows    = std::max(1, rows);

		if (alt_screen_) {
			swapWithPrimary();
			reflowPrimary(new_columns, new_rows);
			swapWithPrimary();
			cells_.assign(
				static_cast<std::size_t>(new_columns) * static_cast<std::size_t>(new_rows), Cell());
			row_breaks_.assign(static_cast<std::size_t>(new_rows), LineBreak::kUnknown);
		} else {
			reflowPrimary(new_columns, new_rows);
		}

		resizeTabStops(new_columns);
		columns_ = new_columns;
		rows_    = new_rows;
		dirty_.assign(static_cast<std::size_t>(rows_), true);

		scroll_top_    = 0;
		scroll_bottom_ = rows_ - 1;
		wrap_pending_  = false;

		clampCursor(cursor_);
		clampSavedCursor(saved_cursor_);
	}

	void Screen::swapWithPrimary() {
		std::swap(cells_, primary_cells_);
		std::swap(cursor_, primary_cursor_);
		std::swap(row_breaks_, primary_breaks_);
	}

	void Screen::clampCursor(CursorState& cursor) const {
		cursor.row    = std::min(std::max(cursor.row, 0), rows_ - 1);
		cursor.column = std::min(std::max(cursor.column, 0), columns_ - 1);
	}

	void Screen::clampSavedCursor(SavedCursor& saved) const {
		saved.row          = std::min(std::max(saved.row, 0), rows_ - 1);
		saved.column       = std::min(std::max(saved.column, 0), columns_ - 1);
		saved.wrap_pending = false;
	}

	void Screen::reflowPrimary(int new_columns, int new_rows) {
		const std::size_t new_size =
			static_cast<std::size_t>(new_columns) * static_cast<std::size_t>(new_rows);
		if (cells_.empty()) {
			cells_.assign(new_size, Cell());
			row_breaks_.assign(static_cast<std::size_t>(new_rows), LineBreak::kUnknown);
			cold_.setColumns(new_columns);
			return;
		}

		const std::vector<reflow::SourceRow> sources = reflowSources();
		const std::size_t hot_rows = scrollback_.size();
		const int cursor_source = static_cast<int>(hot_rows) + cursor_.row;
		reflow::Result result = reflow::rewrap(sources, new_columns, hot_rows, cursor_source,
			cursor_.column);

		const int total      = static_cast<int>(result.rows.size());
		const int grid_start = result.row_map[hot_rows];
		const int produced   = total - grid_start;
		const int grid_top   = produced >= new_rows ? total - new_rows : grid_start;

		remapBlocksForColdWidth(new_columns);
		remapBlocks(result.row_map, std::max(total, grid_top + new_rows));
		placeReflowedRows(result.rows, grid_top, new_columns, new_rows);

		cursor_.row    = result.cursor.row - grid_top;
		cursor_.column = result.cursor.column;
		trimScrollback();
	}

	int Screen::contentRowCount() const {
		int last = cursor_.row;
		for (int row = rows_ - 1; row > last; --row) {
			for (int column = 0; column < columns_; ++column) {
				if (reflow::cellHasInk(cell(row, column))) {
					last = row;
					break;
				}
			}
		}

		return last + 1;
	}

	std::vector<reflow::SourceRow> Screen::reflowSources() const {
		std::vector<reflow::SourceRow> sources;
		sources.reserve(scrollback_.size() + static_cast<std::size_t>(rows_));

		for (const HistoryLine& line : scrollback_) {
			sources.push_back({ line.cells.data(), static_cast<int>(line.cells.size()),
				line.line_break });
		}

		const int content = contentRowCount();
		for (int row = 0; row < content; ++row) {
			sources.push_back({ &cell(row, 0), columns_,
				breakAt(row) });
		}

		return sources;
	}

	// Rows on disk are not rewrapped here; the store counts them afresh
	// for the new width, and a block pointing into them follows its line.
	void Screen::remapBlocksForColdWidth(int new_columns) {
		const int old_cold = cold_.rows();
		std::vector<HistoryLocation> located;
		for (const CommandBlock& block : blocks_) {
			located.push_back(block.prompt_row < old_cold ? cold_.locate(block.prompt_row)
				: HistoryLocation{ -1, 0 });
			located.push_back(block.output_row >= 0 && block.output_row < old_cold
				? cold_.locate(block.output_row) : HistoryLocation{ -1, 0 });
			located.push_back(block.end_row >= 0 && block.end_row < old_cold
				? cold_.locate(block.end_row) : HistoryLocation{ -1, 0 });
		}

		cold_.setColumns(new_columns);

		const int shift = cold_.rows() - old_cold;
		const auto mapped = [&](int row, const HistoryLocation& where) {
			if (where.line >= 0) return cold_.rowOf(where);
			return row < 0 ? row : row + shift;
		};

		std::size_t at = 0;
		for (CommandBlock& block : blocks_) {
			block.prompt_row = mapped(block.prompt_row, located[at++]);
			block.output_row = mapped(block.output_row, located[at++]);
			block.end_row    = mapped(block.end_row, located[at++]);
		}
	}

	// Rows below the disk history sit at row_map's indices plus the disk
	// rows, already recounted for the new width by the time this runs.
	void Screen::remapBlocks(const std::vector<int>& row_map, int new_total) {
		const int cold = cold_.rows();
		const auto mapped = [&](int row) {
			if (row < cold) return row;

			const std::size_t index = static_cast<std::size_t>(row - cold);
			if (index < row_map.size()) return cold + row_map[index];

			const int past_content = static_cast<int>(index + 1 - row_map.size());
			return cold + std::min(row_map.back() + past_content, new_total - 1);
		};

		for (CommandBlock& block : blocks_) {
			block.prompt_row = mapped(block.prompt_row);
			if (block.output_row >= 0) block.output_row = mapped(block.output_row);
			if (block.end_row >= 0) block.end_row = mapped(block.end_row);
		}
	}

	void Screen::placeReflowedRows(std::deque<HistoryLine>& rows, int grid_top, int new_columns,
			int new_rows) {
		const std::size_t width = static_cast<std::size_t>(new_columns);
		cells_.assign(width * static_cast<std::size_t>(new_rows), Cell());
		row_breaks_.assign(static_cast<std::size_t>(new_rows), LineBreak::kUnknown);

		for (int row = 0; row < new_rows; ++row) {
			const std::size_t source = static_cast<std::size_t>(grid_top + row);
			if (source >= rows.size()) break;

			const std::vector<Cell>& line = rows[source].cells;
			const std::size_t count = std::min(line.size(), width);
			std::copy(line.begin(), line.begin() + static_cast<std::ptrdiff_t>(count),
				cells_.begin()
					+ static_cast<std::ptrdiff_t>(static_cast<std::size_t>(row) * width));
			row_breaks_[static_cast<std::size_t>(row)] = rows[source].line_break;
		}

		scrollback_.clear();
		for (int row = 0; row < grid_top; ++row) {
			scrollback_.push_back(std::move(rows[static_cast<std::size_t>(row)]));
		}
	}

	void Screen::clearAll() {
		cells_.assign(cells_.size(), Cell());
		row_breaks_.assign(static_cast<std::size_t>(rows_), LineBreak::kUnknown);
		ring_top_ = 0;
		markAllDirty();
	}

	void Screen::clearScrollback() {
		const int dropped = scrollbackRows();
		scrollback_.clear();
		cold_.clear();
		shiftBlocksUp(dropped);
	}

	// Memory holds the newest rows; past the limit the oldest go to disk a
	// chunk at a time, and only when the disk cannot take them are they
	// forgotten instead.
	void Screen::trimScrollback() {
		while (rowsToSwapOut() > 0) {
			const std::size_t before = scrollback_.size();
			swapOutOldestRows();
			if (scrollback_.size() == before) break;
		}

		while (cold_.bytesOnDisk() > disk_limit_) {
			const int dropped = cold_.dropOldestChunk();
			if (dropped == 0) break;
			shiftBlocksUp(dropped);
		}
	}

	std::size_t Screen::rowsToSwapOut() const {
		if (scrollback_.size() <= scrollback_limit_ + kSwapChunkRows) return 0;
		return kSwapChunkRows;
	}

	static bool lineGoesOn(LineBreak line_break, const Cell& last) {
		if (line_break == LineBreak::kWraps) return true;
		if (line_break == LineBreak::kEnds) return false;
		return last.code != U' ' || (last.attributes & (kAttrWide | kAttrWideTail)) != 0;
	}

	static bool rowGoesOnInHistory(const HistoryLine& line) {
		if (line.cells.empty()) return line.line_break == LineBreak::kWraps;
		return lineGoesOn(line.line_break, line.cells.back());
	}

	// Whole lines go to disk, so the chunk stretches to where the last
	// line ends. A stored line spans exactly the rows it did here: a line
	// shorter than its rows would leave everything below it renumbered,
	// so it is padded out to keep its row count.
	std::vector<std::vector<Cell>> Screen::joinRowsForStorage(std::size_t count,
			std::size_t& out_consumed) const {
		std::vector<std::vector<Cell>> lines;
		std::vector<Cell> line;
		int rows_in_line = 0;
		out_consumed = 0;

		for (std::size_t index = 0; index < scrollback_.size(); ++index) {
			const HistoryLine& row = scrollback_[index];
			const bool goes_on = rowGoesOnInHistory(row) && index + 1 < scrollback_.size();
			++rows_in_line;

			if (goes_on) {
				line.insert(line.end(), row.cells.begin(), row.cells.end());
				continue;
			}

			std::size_t ink = row.cells.size();
			while (ink > 0 && !reflow::cellHasInk(row.cells[ink - 1])) --ink;
			line.insert(line.end(), row.cells.begin(),
				row.cells.begin() + static_cast<std::ptrdiff_t>(ink));

			const std::size_t needed = lengthSpanningRows(rows_in_line, columns_);
			if (line.size() < needed) line.resize(needed, Cell());

			lines.push_back(std::move(line));
			line.clear();
			rows_in_line = 0;
			out_consumed = index + 1;
			if (out_consumed >= count) break;
		}

		return lines;
	}

	void Screen::swapOutOldestRows() {
		std::size_t consumed = 0;
		const std::vector<std::vector<Cell>> lines = joinRowsForStorage(rowsToSwapOut(), consumed);
		if (consumed == 0) return;

		if (!cold_.append(lines)) shiftBlocksUp(static_cast<int>(consumed));
		recycleLines(consumed);
		scrollback_.erase(scrollback_.begin(),
			scrollback_.begin() + static_cast<std::ptrdiff_t>(consumed));
	}

	void Screen::recycleLines(std::size_t count) {
		for (std::size_t index = 0; index < count && spare_lines_.size() < kSpareLines; ++index) {
			spare_lines_.push_back(std::move(scrollback_[index].cells));
		}
	}

	void Screen::setScrollbackLimit(int lines) {
		scrollback_limit_ = static_cast<std::size_t>(std::max(0, lines));
		trimScrollback();
	}

	void Screen::setHistoryDiskLimit(std::uint64_t bytes) {
		disk_limit_ = bytes;
		trimScrollback();
	}

	// Row 0 of the grid is ring_top_ rows into cells_: a full-screen
	// scroll moves where the grid starts instead of moving every cell.
	std::size_t Screen::physicalRow(int row) const {
		const std::size_t index = static_cast<std::size_t>(row) + ring_top_;
		const std::size_t rows = static_cast<std::size_t>(rows_);
		return index >= rows ? index - rows : index;
	}

	LineBreak& Screen::breakAt(int row) {
		return row_breaks_[physicalRow(row)];
	}

	LineBreak Screen::breakAt(int row) const {
		return row_breaks_[physicalRow(row)];
	}

	// Whatever handles cells_ as one block -- a resize, the alt screen --
	// first puts row 0 back at its start.
	void Screen::linearize() {
		if (ring_top_ == 0) return;

		const std::size_t columns = static_cast<std::size_t>(columns_);
		std::rotate(cells_.begin(),
			cells_.begin() + static_cast<std::ptrdiff_t>(ring_top_ * columns), cells_.end());
		std::rotate(row_breaks_.begin(),
			row_breaks_.begin() + static_cast<std::ptrdiff_t>(ring_top_), row_breaks_.end());
		ring_top_ = 0;
	}

	Cell& Screen::at(int row, int column) {
		const std::size_t index = physicalRow(row) * static_cast<std::size_t>(columns_)
			+ static_cast<std::size_t>(column);
		return cells_[index];
	}

	static bool sameCell(const Cell& left, const Cell& right) {
		return left.code == right.code && sameStyle(left, right);
	}

	// The console repaints the grid after a resize with the very text the
	// reflow laid out; a write that changes nothing keeps what the reflow
	// knew about the row's line break.
	void Screen::putCell(int row, int column, const Cell& value) {
		Cell& target = at(row, column);
		if (!sameCell(target, value)) breakAt(row) = LineBreak::kUnknown;

		target = value;
	}

	const Cell& Screen::cell(int row, int column) const {
		const std::size_t index = physicalRow(row) * static_cast<std::size_t>(columns_)
			+ static_cast<std::size_t>(column);
		return cells_[index];
	}

	const Cell& Screen::cellAt(int absolute_row, int column) const {
		const int history = scrollbackRows();
		if (absolute_row >= history) return cell(absolute_row - history, column);

		const int cold = cold_.rows();
		if (absolute_row < cold) return cold_.cellAt(absolute_row, column);

		static const Cell blank;
		const std::size_t hot_index = static_cast<std::size_t>(absolute_row - cold);
		const std::vector<Cell>& line = scrollback_[hot_index].cells;
		const std::size_t index = static_cast<std::size_t>(column);
		return index < line.size() ? line[index] : blank;
	}

	bool Screen::coldRowWraps(int row) const {
		if (row + 1 >= cold_.rows()) return false;
		return cold_.locate(row).line == cold_.locate(row + 1).line;
	}

	bool Screen::gridRowWraps(int row) const {
		return lineGoesOn(breakAt(row), cell(row, columns_ - 1));
	}

	bool Screen::rowWraps(int absolute_row) const {
		if (absolute_row < 0 || absolute_row >= totalRows()) return false;

		const int history = scrollbackRows();
		const int cold = cold_.rows();
		if (absolute_row >= history) return gridRowWraps(absolute_row - history);
		if (absolute_row < cold) return coldRowWraps(absolute_row);

		return rowGoesOnInHistory(scrollback_[static_cast<std::size_t>(absolute_row - cold)]);
	}

	bool Screen::rowDirty(int row) const {
		return row >= 0 && row < rows_ && dirty_[static_cast<std::size_t>(row)];
	}

	bool Screen::hasDirtyRows() const {
		return std::find(dirty_.begin(), dirty_.end(), true) != dirty_.end();
	}

	void Screen::clearDirty() {
		dirty_.assign(static_cast<std::size_t>(rows_), false);
	}

	void Screen::markDirty(int row) {
		if (row >= 0 && row < rows_) dirty_[static_cast<std::size_t>(row)] = true;
	}

	void Screen::markAllDirty() {
		dirty_.assign(static_cast<std::size_t>(rows_), true);
	}

	std::string Screen::toText() const {
		std::string text;
		for (int row = 0; row < rows_; ++row) {
			int last = -1;
			for (int column = 0; column < columns_; ++column) {
				if (cell(row, column).code != U' ') last = column;
			}

			for (int column = 0; column <= last; ++column) appendCellText(text, cell(row, column));

			text.push_back('\n');
		}

		return text;
	}

	// VT100 special graphics for 0x5F..0x7E, in xterm's choice of glyphs.
	static const char32_t kDecSpecialGraphics[] = {
		0x00A0, 0x25C6, 0x2592, 0x2409, 0x240C, 0x240D, 0x240A, 0x00B0,
		0x00B1, 0x2424, 0x240B, 0x2518, 0x2510, 0x250C, 0x2514, 0x253C,
		0x23BA, 0x23BB, 0x2500, 0x23BC, 0x23BD, 0x251C, 0x2524, 0x2534,
		0x252C, 0x2502, 0x2264, 0x2265, 0x03C0, 0x2260, 0x00A3, 0x00B7,
	};

	void Screen::vtPrint(char32_t code) {
		if (line_drawing_ && code >= 0x5F && code <= 0x7E) code = kDecSpecialGraphics[code - 0x5F];
		if (writeChar(code)) last_printed_ = code;
	}

	void Screen::wrapToNextRow() {
		breakAt(cursor_.row) = LineBreak::kWraps;
		carriageReturn();
		lineFeed();
		wrap_pending_ = false;
	}

	// Without autowrap a wide character that does not fit takes the last
	// two cells instead of moving on to the next row.
	void Screen::makeRoomForWide() {
		if (cursor_.column + 1 < columns_) return;

		if (!autowrap_) {
			cursor_.column = std::max(0, columns_ - 2);
			return;
		}

		clearRow(cursor_.row, cursor_.column, columns_ - 1);
		carriageReturn();
		lineFeed();
	}

	// Writing over one half of a wide character leaves no half behind: the
	// other cell turns blank, as in xterm and the console.
	void Screen::splitWideAt(int row, int column) {
		if (column < 0 || column >= columns_) return;

		const std::uint16_t attributes = cell(row, column).attributes;
		if ((attributes & kAttrWideTail) != 0 && column > 0) putCell(row, column - 1, Cell());
		const bool head = (attributes & kAttrWide) != 0;
		if (head && column + 1 < columns_) putCell(row, column + 1, Cell());
	}

	Screen::GridPlace Screen::placeGlyph(char32_t code, int width) {
		if (wrap_pending_) wrapToNextRow();
		if (width == 2) makeRoomForWide();

		splitWideAt(cursor_.row, cursor_.column);
		if (width == 2) splitWideAt(cursor_.row, cursor_.column + 1);

		const GridPlace place = { cursor_.row, cursor_.column };
		Cell glyph = pen_;
		glyph.code = code;
		if (width == 2) glyph.attributes |= kAttrWide;
		putCell(cursor_.row, cursor_.column, glyph);
		markDirty(cursor_.row);

		if (width == 2 && cursor_.column + 1 < columns_) {
			Cell tail = pen_;
			tail.code = U' ';
			tail.attributes |= kAttrWideTail;
			putCell(cursor_.row, cursor_.column + 1, tail);
			++cursor_.column;
		}

		advanceCursor();
		return place;
	}

	void Screen::advanceCursor() {
		if (cursor_.column + 1 >= columns_) {
			wrap_pending_ = autowrap_;
			return;
		}

		++cursor_.column;
	}

	// The in-box conhost has no handling for the other C0 bytes: it stores
	// each as the OEM glyph for that code, which takes a cell and moves its
	// cursor, then passes the raw byte on. Taking the cell too keeps the
	// cursor where conhost believes it is, or the relative move it sends
	// next lands one column short.
	static char32_t consoleGlyphFor(unsigned char control) {
		static const char32_t kGlyphs[32] = {
			0,      0x263A, 0x263B, 0x2665, 0x2666, 0x2663, 0x2660, 0,
			0,      0,      0,      0,      0,      0,      0x266B, 0x263C,
			0x25BA, 0x25C4, 0x2195, 0x203C, 0x00B6, 0x00A7, 0x25AC, 0x21A8,
			0,      0x2193, 0,      0,      0x221F, 0x2194, 0x25B2, 0x25BC,
		};

		return control < 32 ? kGlyphs[control] : 0;
	}

	void Screen::vtExecute(unsigned char control) {
		closeCluster();

		switch (control) {
		case 0x07:
			if (attention_handler_ != nullptr) attention_handler_->rang();
			break;
		case 0x08: backspace(); break;
		case 0x09: tab(); break;
		case 0x0A:
		case 0x0B:
		case 0x0C: lineFeed(); break;
		case 0x0D: carriageReturn(); break;
		default:   printControlGlyph(control); break;
		}
	}

	void Screen::printControlGlyph(unsigned char control) {
		if (!control_glyphs_) return;

		const char32_t glyph = consoleGlyphFor(control);
		if (glyph != 0) writeChar(glyph);
	}

	void Screen::carriageReturn() {
		cursor_.column = 0;
		wrap_pending_ = false;
	}

	void Screen::lineFeed() {
		wrap_pending_ = false;
		if (cursor_.row == scroll_bottom_) {
			scrollUp(1);
			return;
		}

		if (cursor_.row + 1 < rows_) ++cursor_.row;
	}

	void Screen::backspace() {
		wrap_pending_ = false;
		if (cursor_.column > 0) --cursor_.column;
	}

	void Screen::clearRow(int row, int from_column, int to_column) {
		const int first = std::max(0, from_column);
		const int last  = std::min(columns_ - 1, to_column);

		Cell blank;
		blank.background = pen_.background;
		for (int column = first; column <= last; ++column) putCell(row, column, blank);

		markDirty(row);
	}

	// A line's cells come from the pool of lines history let go of, so a
	// steady stream of output stops allocating once history is full.
	void Screen::pushToScrollback(int row) {
		if (alt_screen_) return;
		if (scroll_top_ != 0 || scroll_bottom_ != rows_ - 1) return;

		HistoryLine line;
		if (!spare_lines_.empty()) {
			line.cells = std::move(spare_lines_.back());
			spare_lines_.pop_back();
		}

		line.cells.assign(rowStart(row), rowStart(row) + columns_);
		line.line_break = breakAt(row);
		scrollback_.push_back(std::move(line));

		trimScrollback();
	}

	std::vector<Cell>::iterator Screen::rowStart(int row) {
		return cells_.begin() + static_cast<std::ptrdiff_t>(physicalRow(row))
			* static_cast<std::ptrdiff_t>(columns_);
	}

	static int clampedLineCount(int count, int top, int bottom) {
		return std::min(std::max(1, count), bottom - top + 1);
	}

	void Screen::blankRows(int first, int last) {
		for (int row = first; row <= last; ++row) {
			clearRow(row, 0, columns_ - 1);
			breakAt(row) = LineBreak::kUnknown;
		}
	}

	void Screen::markRowsDirty(int first, int last) {
		for (int row = first; row <= last; ++row) markDirty(row);
	}

	void Screen::copyRow(int from, int to) {
		std::copy(rowStart(from), rowStart(from) + columns_, rowStart(to));
		breakAt(to) = breakAt(from);
	}

	bool Screen::wholeScreen(int top, int bottom) const {
		return top == 0 && bottom == rows_ - 1;
	}

	void Screen::rotateRing(int rows_down) {
		const int rows = rows_;
		ring_top_ = static_cast<std::size_t>(
			(static_cast<int>(ring_top_) + rows_down % rows + rows) % rows);
	}

	void Screen::shiftRowsUp(int top, int bottom, int count) {
		const int lines = clampedLineCount(count, top, bottom);
		if (wholeScreen(top, bottom)) {
			rotateRing(lines);
		} else {
			for (int row = top; row + lines <= bottom; ++row) copyRow(row + lines, row);
		}

		blankRows(bottom - lines + 1, bottom);
		markRowsDirty(top, bottom);
	}

	void Screen::shiftRowsDown(int top, int bottom, int count) {
		const int lines = clampedLineCount(count, top, bottom);
		if (wholeScreen(top, bottom)) {
			rotateRing(-lines);
		} else {
			for (int row = bottom; row - lines >= top; --row) copyRow(row - lines, row);
		}

		blankRows(top, top + lines - 1);
		markRowsDirty(top, bottom);
	}

	// LF and SU are the only scrolls whose top lines go to history; IL,
	// DL and SD move rows inside the screen.
	void Screen::scrollUp(int count) {
		const int lines = clampedLineCount(count, scroll_top_, scroll_bottom_);
		for (int line = 0; line < lines; ++line) pushToScrollback(scroll_top_ + line);

		shiftRowsUp(scroll_top_, scroll_bottom_, lines);
	}

	void Screen::scrollDown(int count) {
		shiftRowsDown(scroll_top_, scroll_bottom_, count);
	}

	bool Screen::cursorInScrollRegion() const {
		return cursor_.row >= scroll_top_ && cursor_.row <= scroll_bottom_;
	}

	void Screen::insertLines(int count) {
		if (!cursorInScrollRegion()) return;

		shiftRowsDown(cursor_.row, scroll_bottom_, count);
		carriageReturn();
	}

	void Screen::deleteLines(int count) {
		if (!cursorInScrollRegion()) return;

		shiftRowsUp(cursor_.row, scroll_bottom_, count);
		carriageReturn();
	}

	void Screen::moveCursor(int row, int column) {
		cursor_.row    = std::min(std::max(row, 0), rows_ - 1);
		cursor_.column = std::min(std::max(column, 0), columns_ - 1);
		wrap_pending_  = false;
	}

	void Screen::moveCursorBy(int rows, int columns) {
		moveCursor(cursor_.row + rows, cursor_.column + columns);
	}

	// Under DECOM a row is counted from the top margin and cannot leave
	// the scroll region.
	void Screen::moveCursorInOrigin(int row, int column) {
		if (!origin_mode_) {
			moveCursor(row, column);
			return;
		}

		moveCursor(std::min(scroll_top_ + std::max(row, 0), scroll_bottom_), column);
	}

	void Screen::saveCursor() {
		saved_cursor_.row          = cursor_.row;
		saved_cursor_.column       = cursor_.column;
		saved_cursor_.pen          = pen_;
		saved_cursor_.wrap_pending = wrap_pending_;
		saved_cursor_.origin_mode  = origin_mode_;
	}

	void Screen::restoreCursor() {
		moveCursor(saved_cursor_.row, saved_cursor_.column);
		pen_          = saved_cursor_.pen;
		origin_mode_  = saved_cursor_.origin_mode;
		wrap_pending_ = saved_cursor_.wrap_pending;
	}

	void Screen::setOriginMode(bool enable) {
		origin_mode_ = enable;
		moveCursorInOrigin(0, 0);
	}

	void Screen::resetModes() {
		pen_                = Cell();
		saved_cursor_       = SavedCursor();
		wrap_pending_       = false;
		origin_mode_        = false;
		scroll_top_         = 0;
		scroll_bottom_      = rows_ - 1;
		application_cursor_ = false;
		cursor_.visible     = true;
		line_drawing_       = false;
	}

	// DECSTR: the modes go back to their power-on values; the text and
	// the cursor's place stay.
	void Screen::softReset() {
		resetModes();
		autowrap_ = true;
	}

	void Screen::dropAltScreen() {
		if (!alt_screen_) return;

		alt_screen_ = false;
		kitty_alt_.clear();
		primary_cells_.clear();
		primary_breaks_.clear();
	}

	// RIS: everything a crashed program could have left switched on goes,
	// so `reset` brings the terminal back. Scrollback is the user's, not
	// the program's, and stays. Focus events and win32-input-mode stay
	// too: the pseudoconsole asks for them once, at its start, and passes
	// a program's RIS on without asking again.
	void Screen::hardReset() {
		dropAltScreen();
		resetModes();
		resetVtExtras();
		forgetKittyFlags();
		bracketed_paste_     = false;
		synchronized_output_ = false;
		mouse_               = MouseModes();
		title_.clear();

		clearAll();
		moveCursor(0, 0);
	}

	// DECALN: the screen fills with E, the margins go, the cursor goes home.
	void Screen::alignmentPattern() {
		scroll_top_    = 0;
		scroll_bottom_ = rows_ - 1;
		origin_mode_   = false;

		Cell letter;
		letter.code = U'E';
		for (int row = 0; row < rows_; ++row) {
			for (int column = 0; column < columns_; ++column) putCell(row, column, letter);
			markDirty(row);
		}

		moveCursor(0, 0);
	}

	void Screen::vtEsc(const VtSequence& sequence) {
		closeCluster();

		if (sequence.intermediates == "(") {
			line_drawing_ = sequence.final_byte == '0';
			return;
		}

		if (sequence.intermediates == "#" && sequence.final_byte == '8') {
			alignmentPattern();
			return;
		}

		if (!sequence.intermediates.empty()) return;

		switch (sequence.final_byte) {
		case '7': saveCursor(); break;
		case '8': restoreCursor(); break;
		case 'D': lineFeed(); break;
		case 'E': carriageReturn(); lineFeed(); break;
		case 'H': tab_stops_[static_cast<std::size_t>(cursor_.column)] = true; break;
		case 'M':
			if (cursor_.row == scroll_top_) scrollDown(1);
			else moveCursorBy(-1, 0);
			break;
		case 'c': hardReset(); break;
		default: break;
		}
	}

	static std::string percentDecode(const std::string& text);

	int Screen::currentAbsoluteRow() const {
		return scrollbackRows() + cursor_.row;
	}

	// Dropping scrollback, a line at a time when it is full or all of it
	// on a clear, moves every absolute row up; the blocks move with them.
	void Screen::shiftBlocksUp(int lines) {
		forgotten_rows_ += static_cast<std::uint64_t>(std::max(0, lines));

		for (CommandBlock& block : blocks_) {
			block.prompt_row -= lines;
			if (block.output_row >= 0) block.output_row -= lines;
			if (block.end_row >= 0) block.end_row -= lines;
		}

		while (!blocks_.empty() && blocks_.front().prompt_row < 0) {
			blocks_.erase(blocks_.begin());
		}
	}

	// A command whose prompt was erased has nothing left on screen to mark.
	// The prompt still being typed at stays, moved to the cursor, where a
	// shell clearing the screen under it (Ctrl+L) draws it again.
	void Screen::forgetErasedBlocks(int first_row, int last_row) {
		if (alt_screen_ || blocks_.empty() || first_row > last_row) return;

		const int first = scrollbackRows() + first_row;
		const int last  = scrollbackRows() + last_row;
		const auto erased = [first, last](const CommandBlock& block) {
			return block.prompt_row >= first && block.prompt_row <= last;
		};

		const bool prompt_erased = atPrompt() && erased(blocks_.back());
		const CommandBlock prompt = blocks_.back();
		blocks_.erase(std::remove_if(blocks_.begin(), blocks_.end(), erased), blocks_.end());

		if (prompt_erased) keepPromptAtCursor(prompt);
	}

	void Screen::keepPromptAtCursor(CommandBlock block) {
		block.prompt_row     = currentAbsoluteRow();
		block.command_offset = 0;
		block.command_column = -1;
		blocks_.push_back(block);
	}

	bool Screen::promptAlreadyMarked() const {
		return !blocks_.empty() && blocks_.back().prompt_row == currentAbsoluteRow()
			&& blocks_.back().output_row < 0;
	}

	static std::uint64_t steadyMs() {
		const auto since = std::chrono::steady_clock::now().time_since_epoch();
		return static_cast<std::uint64_t>(
			std::chrono::duration_cast<std::chrono::milliseconds>(since).count());
	}

	// OSC 633 and OSC 133 marks: A starts a prompt, B ends it, C starts the
	// command's output, D reports how it ended, and 633's E carries the
	// command line. A shell may send both kinds, so a second A on the same
	// prompt is the same prompt.
	// A prompt or a finished command means the program that opened a
	// synchronized frame is gone, whether or not it closed the frame. A
	// finished one takes its kitty keyboard flags along: a crashed program's
	// would leave the shell unable to read Ctrl+C. The prompt itself does not
	// clear them, since fish asks for its own there.
	void Screen::noteShellMark(const std::string& body) {
		if (body.empty()) return;
		if (body[0] == 'A' || body[0] == 'D') {
			const std::uint64_t ran_ms = runningForMs();
			const bool ended = command_running_ && body[0] == 'D';

			synchronized_output_ = false;
			command_running_     = false;
			endProgress();
			if (body[0] == 'D') forgetKittyFlags();
			if (ended) reportCommandEnd(body, ran_ms);
		}

		switch (body[0]) {
		case 'A':
			notePromptStart();
			return;
		case 'B':
			noteCommandStart();
			return;
		case 'C':
			noteOutputStart();
			return;
		case 'D':
			noteCommandEnd(body);
			return;
		case 'E':
			noteCommandLine(body);
			return;
		default:
			return;
		}
	}

	void Screen::notePromptStart() {
		if (promptAlreadyMarked()) return;

		CommandBlock block;
		block.prompt_row = currentAbsoluteRow();
		blocks_.push_back(block);
		while (blocks_.size() > kMaxCommandBlocks) blocks_.erase(blocks_.begin());
	}

	void Screen::noteCommandStart() {
		if (blocks_.empty() || blocks_.back().output_row >= 0) return;

		CommandBlock& block = blocks_.back();
		block.command_offset = std::max(0, currentAbsoluteRow() - block.prompt_row);
		block.command_column = cursor_.column;
	}

	void Screen::noteOutputStart() {
		if (!command_running_) {
			running_command_   = atPrompt() ? blocks_.back().command : "";
			running_since_ms_  = steadyMs();
			titled_by_command_ = false;
		}

		command_running_ = true;
		if (blocks_.empty()) return;

		blocks_.back().output_row = currentAbsoluteRow();
		blocks_.back().started_ms = steadyMs();
	}

	std::uint64_t Screen::runningForMs() const {
		return command_running_ ? steadyMs() - running_since_ms_ : 0;
	}

	// The command an erase forgot still reports how it ended; that is no
	// reason to rewrite the one before it.
	void Screen::noteCommandEnd(const std::string& body) {
		if (blocks_.empty() || blocks_.back().finished) return;

		CommandBlock& block = blocks_.back();
		block.end_row = currentAbsoluteRow();
		block.ended_ms = steadyMs();
		block.finished = true;

		const std::size_t separator = body.find(';');
		if (separator == std::string::npos) return;

		block.exit_status = std::atoi(body.substr(separator + 1).c_str());
	}

	static int hexDigitValue(char letter) {
		if (letter >= '0' && letter <= '9') return letter - '0';
		if (letter >= 'a' && letter <= 'f') return letter - 'a' + 10;
		if (letter >= 'A' && letter <= 'F') return letter - 'A' + 10;

		return -1;
	}

	// VS Code's escaping: \\ is a backslash and \xHH any byte, so the
	// text holds no `;` and the first one left ends it (a nonce follows).
	static std::string decodedCommandLine(const std::string& text) {
		std::string out;
		for (std::size_t i = 0; i < text.size(); ++i) {
			if (text[i] == ';') break;

			const bool escaped = text[i] == '\\' && i + 1 < text.size();
			if (escaped && text[i + 1] == '\\') {
				out.push_back('\\');
				++i;
				continue;
			}

			const bool hex = escaped && text[i + 1] == 'x' && i + 3 < text.size()
				&& hexDigitValue(text[i + 2]) >= 0 && hexDigitValue(text[i + 3]) >= 0;
			if (hex) {
				out.push_back(static_cast<char>(hexDigitValue(text[i + 2]) * 16
					+ hexDigitValue(text[i + 3])));
				i += 3;
				continue;
			}

			out.push_back(text[i]);
		}

		return out;
	}

	void Screen::noteCommandLine(const std::string& body) {
		if (blocks_.empty() || body.size() < 2 || body[1] != ';') return;

		blocks_.back().command = decodedCommandLine(body.substr(2));
	}

	const CommandBlock* Screen::blockAt(int absolute_row) const {
		const CommandBlock* found = nullptr;
		for (const CommandBlock& block : blocks_) {
			if (block.prompt_row > absolute_row) break;

			found = &block;
		}

		return found;
	}

	bool Screen::atPrompt() const {
		return !blocks_.empty() && blocks_.back().output_row < 0 && !alt_screen_;
	}

	static std::string percentDecode(const std::string& text) {
		std::string out;
		for (std::size_t i = 0; i < text.size(); ++i) {
			if (text[i] != '%' || i + 2 >= text.size()) {
				out.push_back(text[i]);
				continue;
			}

			const std::string digits = text.substr(i + 1, 2);
			out.push_back(static_cast<char>(std::strtol(digits.c_str(), nullptr, 16)));
			i += 2;
		}

		return out;
	}

	// OSC 7 carries a file:// URL; the host part is of no use locally.
	void Screen::noteWorkingDirectory(const std::string& body) {
		static const std::string kPrefix = "file://";
		if (body.rfind(kPrefix, 0) != 0) {
			working_directory_ = percentDecode(body);
			return;
		}

		const std::size_t slash = body.find('/', kPrefix.size());
		if (slash == std::string::npos) return;

		working_directory_ = percentDecode(body.substr(slash + 1));
	}

	// OSC 1337;pick;... is this terminal's own: the shell hands over a list
	// and takes back what was chosen, instead of drawing a picker itself.
	void Screen::noteTerminalRequest(const std::string& body) {
		if (body.rfind("pick;", 0) == 0) notePickRequest(body);
		if (body.rfind("tmux;", 0) == 0) noteTmuxRequest(body);
		if (body == "clear;scrollback") clearScrollback();
	}

	void Screen::noteTmuxRequest(const std::string& body) {
		if (tmux_handler_ == nullptr) return;

		if (body == "tmux;attach") tmux_handler_->tmuxAttach();
	}

	void Screen::notePickRequest(const std::string& body) {
		if (pick_handler_ == nullptr) return;
		if (body.rfind("pick;", 0) != 0) return;

		const std::string rest = body.substr(5);
		const std::size_t separator = rest.find(';');
		const std::string verb = rest.substr(0, separator);
		const std::string value = separator == std::string::npos
			? std::string()
			: percentDecode(rest.substr(separator + 1));

		if (verb == "begin")  pick_handler_->pickBegin(value);
		if (verb == "item")   pick_handler_->pickItem(value);
		if (verb == "list")   notePickList(value);
		if (verb == "end")    pick_handler_->pickEnd();
		if (verb == "cancel") pick_handler_->pickCancel();
	}

	// ConPTY forwards only a few kilobytes of OSC output before it starts
	// dropping the rest, which loses the tail of a long list and the "end"
	// that opens the overlay with it. Past a handful of entries the shell
	// therefore writes the list to a file and sends only its path.
	void Screen::notePickList(const std::string& path) {
		std::ifstream file(std::filesystem::u8path(path), std::ios::binary);
		if (!file) return;

		std::string line;
		while (std::getline(file, line)) {
			if (!line.empty() && line.back() == '\r') line.pop_back();
			pick_handler_->pickItem(line);
		}
	}

	void Screen::noteTitle(const std::string& title) {
		title_             = title;
		titled_by_command_ = command_running_;
	}

	void Screen::vtOsc(const std::string& text) {
		closeCluster();

		const std::size_t separator = text.find(';');
		if (separator == std::string::npos) return;

		const std::string code = text.substr(0, separator);
		const std::string body = text.substr(separator + 1);

		if (code == "0" || code == "2") noteTitle(body);
		if (code == "4")    answerPaletteQuery(body);
		if (code == "7")    noteWorkingDirectory(body);
		if (code == "8")    noteHyperlink(body);
		if (code == "9")    noteNoticeOrProgress(body);
		if (code == "10")   answerColorQuery(10, body);
		if (code == "11")   answerColorQuery(11, body);
		if (code == "12")   answerColorQuery(12, body);
		if (code == "52")   noteClipboardWrite(body);
		if (code == "99" || code == "777") noteNotice(code, body);
		if (code == "133" || code == "633") noteShellMark(body);
		if (code == "1337") noteTerminalRequest(body);
	}

	// vim and friends print a probe glyph, ask where the cursor ended up,
	// and only tidy up once answered; an unanswered query leaves that probe
	// on screen.
	void Screen::answerDeviceAttributes(bool secondary) {
		if (responder_ == nullptr) return;
		responder_->vtRespond(secondary ? "\x1b[>0;10;1c" : "\x1b[?1;2c");
	}

	void Screen::answerStatusReport(const VtSequence& sequence) {
		if (responder_ == nullptr) return;

		if (sequence.param(0, 0) == 5) {
			responder_->vtRespond("\x1b[0n");
			return;
		}

		if (sequence.param(0, 0) != 6) return;

		std::string reply = "\x1b[";
		reply += std::to_string(cursor_.row - (origin_mode_ ? scroll_top_ : 0) + 1);
		reply += ";";
		reply += std::to_string(cursor_.column + 1);
		reply += "R";
		responder_->vtRespond(reply);
	}

	void Screen::forgetKittyFlags() {
		kitty_main_.clear();
		kitty_alt_.clear();
	}

	void Screen::applyKittyKeyboard(const VtSequence& sequence) {
		if (!kitty_offered_ || !sequence.intermediates.empty()) return;

		switch (sequence.private_byte) {
		case '?':
			if (responder_ != nullptr) {
				responder_->vtRespond("\x1b[?" + std::to_string(kittyFlags()) + "u");
			}
			break;
		case '>':
			kittyStack().push(static_cast<unsigned int>(sequence.param(0, 0)));
			break;
		case '<':
			kittyStack().pop(static_cast<std::size_t>(std::max(1, sequence.param(0, 1))));
			break;
		case '=':
			kittyStack().change(static_cast<unsigned int>(sequence.param(0, 0)),
				sequence.param(1, 1));
			break;
		default:
			break;
		}
	}

	void Screen::applyPrivateCsi(const VtSequence& sequence) {
		if (sequence.final_byte == 'u') {
			applyKittyKeyboard(sequence);
			return;
		}

		if (sequence.private_byte != '?') {
			if (sequence.final_byte == 'c') answerDeviceAttributes(true);
			return;
		}

		if (sequence.final_byte == 'h') applyPrivateMode(sequence, true);
		if (sequence.final_byte == 'l') applyPrivateMode(sequence, false);
		if (sequence.final_byte == 'p' && sequence.intermediates == "$") {
			answerModeReport(sequence);
		}
	}

	void Screen::vtCsi(const VtSequence& sequence) {
		closeCluster();

		if (sequence.private_byte != 0) {
			applyPrivateCsi(sequence);
			return;
		}

		if (!sequence.intermediates.empty()) {
			applyIntermediateCsi(sequence);
			return;
		}

		if (applyCursorMotion(sequence)) return;

		applyEditingCsi(sequence);
	}

	bool Screen::applyCursorMotion(const VtSequence& sequence) {
		const int count = sequence.param(0, 1);

		switch (sequence.final_byte) {
		case 'A': moveCursorBy(-count, 0); return true;
		case 'B':
		case 'e': moveCursorBy(count, 0); return true;
		case 'C':
		case 'a': moveCursorBy(0, count); return true;
		case 'D': moveCursorBy(0, -count); return true;
		case 'E': moveCursor(cursor_.row + count, 0); return true;
		case 'F': moveCursor(cursor_.row - count, 0); return true;
		case 'G':
		case '`': moveCursor(cursor_.row, count - 1); return true;
		case 'H':
		case 'f': moveCursorInOrigin(count - 1, sequence.param(1, 1) - 1); return true;
		case 'd': moveCursorInOrigin(count - 1, cursor_.column); return true;
		case 'I': forwardTab(count); return true;
		case 'Z': backwardTab(count); return true;
		case 's': saveCursor(); return true;
		case 'u': restoreCursor(); return true;
		default:  return false;
		}
	}

	void Screen::applyEditingCsi(const VtSequence& sequence) {
		switch (sequence.final_byte) {
		case 'J': applyEraseInDisplay(sequence); break;
		case 'K': applyEraseInLine(sequence); break;
		case 'S': scrollUp(sequence.param(0, 1)); break;
		case 'T': scrollDown(sequence.param(0, 1)); break;
		case '@':
		case 'P':
		case 'X': applyInsertDelete(sequence); break;
		case 'L': insertLines(sequence.param(0, 1)); break;
		case 'M': deleteLines(sequence.param(0, 1)); break;
		case 'b': repeatLastCharacter(sequence.param(0, 1)); break;
		case 'c': answerDeviceAttributes(false); break;
		case 'g': clearTabStops(sequence.param(0, 0)); break;
		case 'm': applySgr(sequence); break;
		case 'n': answerStatusReport(sequence); break;
		case 'r': applyScrollRegion(sequence); break;
		default:  break;
		}
	}

	// A sequence with intermediates is a different command from the same
	// final byte without them; one not known here is dropped, not run as
	// its plain namesake.
	void Screen::applyIntermediateCsi(const VtSequence& sequence) {
		if (sequence.intermediates == "!" && sequence.final_byte == 'p') softReset();
		if (sequence.intermediates == " " && sequence.final_byte == 'q') {
			setCursorShape(sequence.param(0, 0));
		}
	}

	void Screen::applyScrollRegion(const VtSequence& sequence) {
		const int top    = sequence.param(0, 1) - 1;
		const int bottom = sequence.param(1, rows_) - 1;
		if (top < 0 || bottom >= rows_ || top >= bottom) return;

		scroll_top_    = top;
		scroll_bottom_ = bottom;
		moveCursorInOrigin(0, 0);
	}

	void Screen::applyEraseInDisplay(const VtSequence& sequence) {
		switch (sequence.param(0, 0)) {
		case 0:
			clearRow(cursor_.row, cursor_.column, columns_ - 1);
			for (int row = cursor_.row + 1; row < rows_; ++row) clearRow(row, 0, columns_ - 1);
			forgetErasedBlocks(cursor_.column == 0 ? cursor_.row : cursor_.row + 1, rows_ - 1);
			break;
		case 1:
			clearRow(cursor_.row, 0, cursor_.column);
			for (int row = 0; row < cursor_.row; ++row) clearRow(row, 0, columns_ - 1);
			break;
		case 2:
			for (int row = 0; row < rows_; ++row) clearRow(row, 0, columns_ - 1);
			forgetErasedBlocks(0, rows_ - 1);
			break;
		case 3:
			clearScrollback();
			break;
		default:
			break;
		}
	}

	void Screen::applyEraseInLine(const VtSequence& sequence) {
		switch (sequence.param(0, 0)) {
		case 0:  clearRow(cursor_.row, cursor_.column, columns_ - 1); break;
		case 1:  clearRow(cursor_.row, 0, cursor_.column); break;
		case 2:  clearRow(cursor_.row, 0, columns_ - 1); break;
		default: break;
		}
	}

	void Screen::applyInsertDelete(const VtSequence& sequence) {
		const int count = std::min(std::max(1, sequence.param(0, 1)), columns_);

		switch (sequence.final_byte) {
		case '@':
			for (int column = columns_ - 1; column >= cursor_.column + count; --column) {
				at(cursor_.row, column) = cell(cursor_.row, column - count);
			}

			clearRow(cursor_.row, cursor_.column, cursor_.column + count - 1);
			breakAt(cursor_.row) = LineBreak::kUnknown;
			break;
		case 'P':
			for (int column = cursor_.column; column < columns_; ++column) {
				at(cursor_.row, column) = column + count < columns_
					? cell(cursor_.row, column + count)
					: Cell();
			}

			breakAt(cursor_.row) = LineBreak::kUnknown;
			markDirty(cursor_.row);
			break;
		case 'X':
			clearRow(cursor_.row, cursor_.column, cursor_.column + count - 1);
			break;
		default:
			break;
		}
	}

	// The alt screen is a second grid with no history: vim and less draw
	// there so the scrollback still holds what the shell printed before.
	void Screen::enterAltScreen() {
		if (alt_screen_) return;

		linearize();
		primary_cells_  = cells_;
		primary_cursor_ = cursor_;
		primary_wrap_pending_ = wrap_pending_;
		primary_breaks_ = row_breaks_;
		alt_screen_     = true;
		wrap_pending_   = false;

		cells_.assign(cells_.size(), Cell());
		row_breaks_.assign(row_breaks_.size(), LineBreak::kUnknown);
		moveCursor(0, 0);
		markAllDirty();
	}

	void Screen::leaveAltScreen() {
		if (!alt_screen_) return;

		alt_screen_ = false;
		kitty_alt_.clear();
		if (primary_cells_.size() == cells_.size()) {
			cells_      = primary_cells_;
			row_breaks_ = primary_breaks_;
			ring_top_   = 0;
		}

		// As DECRC: a line the main screen filled still wraps on the next
		// character, and one the alt screen filled does not leak over.
		cursor_ = primary_cursor_;
		wrap_pending_ = primary_wrap_pending_;
		synchronized_output_ = false;
		markAllDirty();
	}

	static MouseTracking trackingOfMode(int mode) {
		switch (mode) {
		case 9:
			return MouseTracking::kX10;
		case 1000:
			return MouseTracking::kClicks;
		case 1002:
			return MouseTracking::kDrags;
		case 1003:
			return MouseTracking::kMotion;
		default:
			return MouseTracking::kOff;
		}
	}

	static MouseEncoding encodingOfMode(int mode) {
		return mode == 1006 ? MouseEncoding::kSgr : MouseEncoding::kUtf8;
	}

	// The tracking modes are one setting, as in xterm: setting one
	// replaces another, and resetting any of them turns tracking off.
	// The encodings fall back to X10 bytes only when the one in use goes.
	bool Screen::applyMouseMode(int mode, bool enable) {
		const MouseTracking tracking = trackingOfMode(mode);
		if (tracking != MouseTracking::kOff) {
			mouse_.tracking = enable ? tracking : MouseTracking::kOff;
			return true;
		}

		if (mode == 1005 || mode == 1006) {
			const MouseEncoding encoding = encodingOfMode(mode);
			if (enable) mouse_.encoding = encoding;
			else if (mouse_.encoding == encoding) mouse_.encoding = MouseEncoding::kDefault;
			return true;
		}

		if (mode != 1007) return false;
		mouse_.alternate_scroll = enable;
		return true;
	}

	void Screen::applyPrivateMode(const VtSequence& sequence, bool enable) {
		for (std::size_t i = 0; i < sequence.params.size(); ++i) {
			if (applyMouseMode(sequence.param(i, 0), enable)) continue;

			switch (sequence.param(i, 0)) {
			case 1:    application_cursor_ = enable; break;
			case 6:    setOriginMode(enable); break;
			case 7:    autowrap_ = enable; break;
			case 25:   cursor_.visible = enable; break;
			case 47:
			case 1047:
			case 1049:
				if (enable) enterAltScreen();
				else leaveAltScreen();
				break;
			case 1004: focus_events_ = enable; break;
			case 2004: bracketed_paste_ = enable; break;
			case 2026: synchronized_output_ = enable; break;
			case 9001: win32_input_ = enable; break;
			default:   break;
			}
		}
	}

	// DECRPM's answers: 1 set, 2 reset, 0 for a mode this grid does not
	// know. Asking is how a program finds out that synchronized output
	// will be honoured before it relies on it.
	int Screen::mouseModeState(int mode) const {
		const MouseTracking tracking = trackingOfMode(mode);
		if (tracking != MouseTracking::kOff) return mouse_.tracking == tracking ? 1 : 2;
		if (mode == 1005 || mode == 1006) return mouse_.encoding == encodingOfMode(mode) ? 1 : 2;
		if (mode == 1007) return mouse_.alternate_scroll ? 1 : 2;
		return 0;
	}

	int Screen::privateModeState(int mode) const {
		const int mouse = mouseModeState(mode);
		if (mouse != 0) return mouse;

		switch (mode) {
		case 1:    return application_cursor_ ? 1 : 2;
		case 6:    return origin_mode_ ? 1 : 2;
		case 7:    return autowrap_ ? 1 : 2;
		case 25:   return cursor_.visible ? 1 : 2;
		case 47:
		case 1047:
		case 1049: return alt_screen_ ? 1 : 2;
		case 1004: return focus_events_ ? 1 : 2;
		case 2004: return bracketed_paste_ ? 1 : 2;
		case 2026: return synchronized_output_ ? 1 : 2;
		case 9001: return win32_input_ ? 1 : 2;
		default:   return 0;
		}
	}

	void Screen::answerModeReport(const VtSequence& sequence) {
		if (responder_ == nullptr) return;

		const int mode = sequence.param(0, 0);
		std::string reply = "\x1b[?";
		reply += std::to_string(mode);
		reply += ";";
		reply += std::to_string(privateModeState(mode));
		reply += "$y";
		responder_->vtRespond(reply);
	}

	static std::uint32_t rgbColor(int red, int green, int blue) {
		return (static_cast<std::uint32_t>(red & 0xFF) << 16)
			| (static_cast<std::uint32_t>(green & 0xFF) << 8)
			| static_cast<std::uint32_t>(blue & 0xFF);
	}

	// 38:2:r:g:b and 38:2:cs:r:g:b both appear in the wild: the colour
	// space id the standard puts first is often left out.
	static bool colonColor(const VtSequence& sequence, std::size_t index, std::size_t end,
			std::uint32_t& out_color) {
		const int kind = sequence.param(index + 1, 0);
		if (kind == 5 && end > index + 2) {
			out_color = indexedColor(sequence.param(index + 2, 0));
			return true;
		}

		if (kind != 2 || end < index + 5) return false;

		const std::size_t red = end >= index + 6 ? index + 3 : index + 2;
		out_color = rgbColor(sequence.param(red, 0), sequence.param(red + 1, 0),
			sequence.param(red + 2, 0));
		return true;
	}

	// The semicolon form has no grouping, so the kind says how many of
	// the following parameters belong to the colour.
	static std::size_t semicolonColor(const VtSequence& sequence, std::size_t index,
			std::uint32_t& out_color) {
		const int kind = sequence.param(index + 1, 0);
		if (kind == 5) {
			out_color = indexedColor(sequence.param(index + 2, 0));
			return index + 3;
		}

		if (kind == 2) {
			out_color = rgbColor(sequence.param(index + 2, 0), sequence.param(index + 3, 0),
				sequence.param(index + 4, 0));
			return index + 5;
		}

		return index + 1;
	}

	std::uint32_t* Screen::penColorFor(int code) {
		switch (code) {
		case 38: return &pen_.foreground;
		case 48: return &pen_.background;
		case 58: return &pen_.underline;
		default: return nullptr;
		}
	}

	std::size_t Screen::applyColorSgr(const VtSequence& sequence, std::size_t index) {
		std::uint32_t* target = penColorFor(sequence.param(index, 0));
		const std::size_t end = sequence.groupEnd(index);
		if (end > index + 1) {
			colonColor(sequence, index, end, *target);
			return end;
		}

		return semicolonColor(sequence, index, *target);
	}

	void Screen::setUnderlineShape(std::uint16_t shape) {
		pen_.attributes &= static_cast<std::uint16_t>(~(kAttrUnderline | kAttrUnderlineShapes));
		if (shape == kAttrNone) return;

		pen_.attributes |= static_cast<std::uint16_t>(kAttrUnderline | shape);
	}

	// 4:0 is no underline, 4:1 the plain one, then double, curly, dotted
	// and dashed; an unknown shape is drawn plain.
	void Screen::applyUnderlineStyle(int style) {
		switch (style) {
		case 0:  setUnderlineShape(kAttrNone); break;
		case 2:  setUnderlineShape(kAttrUnderlineDouble); break;
		case 3:  setUnderlineShape(kAttrUnderlineCurly); break;
		case 4:  setUnderlineShape(kAttrUnderlineDotted); break;
		case 5:  setUnderlineShape(kAttrUnderlineDashed); break;
		default: setUnderlineShape(kAttrUnderline); break;
		}
	}

	std::size_t Screen::applySgrGroup(const VtSequence& sequence, std::size_t index) {
		const int code = sequence.param(index, 0);
		if (penColorFor(code) != nullptr) return applyColorSgr(sequence, index);

		const std::size_t end = sequence.groupEnd(index);
		if (code == 4 && end > index + 1) {
			applyUnderlineStyle(sequence.param(index + 1, 0));
			return end;
		}

		applySimpleSgr(code);
		return end;
	}

	void Screen::applySgr(const VtSequence& sequence) {
		if (sequence.params.empty()) {
			pen_ = Cell();
			return;
		}

		std::size_t index = 0;
		while (index < sequence.params.size()) index = applySgrGroup(sequence, index);
	}

	static void clearAttributes(Cell& pen, std::uint16_t attributes) {
		pen.attributes &= static_cast<std::uint16_t>(~attributes);
	}

	void Screen::applySimpleSgr(int code) {
		if (code >= 30 && code <= 37) {
			pen_.foreground = indexedColor(code - 30);
			return;
		}

		if (code >= 40 && code <= 47) {
			pen_.background = indexedColor(code - 40);
			return;
		}

		if (code >= 90 && code <= 97) {
			pen_.foreground = indexedColor(code - 90 + 8);
			return;
		}

		if (code >= 100 && code <= 107) {
			pen_.background = indexedColor(code - 100 + 8);
			return;
		}

		applyAttributeSgr(code);
	}

	void Screen::startBlinking() {
		pen_.attributes |= kAttrBlink;
		has_blinked_ = true;
	}

	void Screen::applyAttributeSgr(int code) {
		switch (code) {
		case 0:  pen_ = Cell(); break;
		case 1:  pen_.attributes |= kAttrBold; break;
		case 2:  pen_.attributes |= kAttrDim; break;
		case 3:  pen_.attributes |= kAttrItalic; break;
		case 4:  setUnderlineShape(kAttrUnderline); break;
		case 5:
		case 6:  startBlinking(); break;
		case 7:  pen_.attributes |= kAttrReverse; break;
		case 8:  pen_.attributes |= kAttrInvisible; break;
		case 9:  pen_.attributes |= kAttrStrike; break;
		case 21: setUnderlineShape(kAttrUnderlineDouble); break;
		case 22: clearAttributes(pen_, kAttrBold | kAttrDim); break;
		case 23: clearAttributes(pen_, kAttrItalic); break;
		case 24: setUnderlineShape(kAttrNone); break;
		case 25: clearAttributes(pen_, kAttrBlink); break;
		case 27: clearAttributes(pen_, kAttrReverse); break;
		case 28: clearAttributes(pen_, kAttrInvisible); break;
		case 29: clearAttributes(pen_, kAttrStrike); break;
		case 39: pen_.foreground = kDefaultColor; break;
		case 49: pen_.background = kDefaultColor; break;
		case 53: pen_.attributes |= kAttrOverline; break;
		case 55: clearAttributes(pen_, kAttrOverline); break;
		case 59: pen_.underline = kDefaultColor; break;
		default: break;
		}
	}

} /* namespace wbshterm */
