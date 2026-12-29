/**
 * @file coreutils_filter.cpp
 * @brief Line and byte filters: join, shuf, tsort, strings.
 */

#include "coreutils_internal.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <numeric>
#include <random>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "asciitext.h"
#include "blockwriter.h"
#include "commandio.h"
#include "executor.h"
#include "numparse.h"

namespace wbsh {

	namespace filter_detail {

		struct OutputField {
			int file = 0;
			std::size_t field = 0;
		};

		struct JoinOptions {
			char separator = '\0';
			std::size_t field1 = 1;
			std::size_t field2 = 1;
			bool unpaired[3] = { false, false, false };
			bool only_unpaired = false;
			bool ignore_case = false;
			std::string empty;
			std::vector<OutputField> format;
			std::vector<std::string> files;
		};

		/// Both point into the file's text; the other fields are found when
		/// the line is printed.
		struct JoinLine {
			std::string_view text;
			std::string_view key;
		};

		struct JoinFile {
			std::string text;
			std::vector<JoinLine> lines;
			std::size_t key_field = 1;
		};

		/// A line about to be printed, or the side that found no partner.
		struct JoinSide {
			bool present = false;
			std::size_t key_field = 1;
			std::vector<std::string_view> fields;
		};

		struct GroupRange {
			std::size_t begin = 0;
			std::size_t end = 0;
		};

		struct ShufOptions {
			bool echo_args = false;
			bool repeat = false;
			bool zero_terminated = false;
			bool have_range = false;
			long long low = 0;
			long long high = 0;
			unsigned long long count = ~0ULL;
			std::string output;
			std::vector<std::string> operands;
		};

		/// What shuf picks from: lines, or with -i the numbers from low on.
		struct ShufSource {
			std::string text;
			std::vector<std::string_view> lines;
			bool numbers = false;
			long long low = 0;
			std::uint64_t size = 0;
		};

		struct StringsOptions {
			std::size_t min_length = 4;
			char radix = '\0';
			bool show_name = false;
			std::vector<std::string> files;
		};

		struct TsortGraph {
			std::string text;
			std::vector<std::string_view> names;
			std::unordered_map<std::string_view, std::size_t> index;
			std::vector<std::pair<std::size_t, std::size_t>> pairs;
			/// The successors of node N are targets[starts[N]] up to
			/// targets[starts[N + 1]], in input order.
			std::vector<std::size_t> starts;
			std::vector<std::size_t> targets;
			std::vector<std::size_t> indegree;
		};

	}  // namespace filter_detail

	static const std::size_t kStringsBlock = 64 * 1024;

	using filter_detail::GroupRange;
	using filter_detail::JoinFile;
	using filter_detail::JoinLine;
	using filter_detail::JoinOptions;
	using filter_detail::JoinSide;
	using filter_detail::OutputField;
	using filter_detail::ShufOptions;
	using filter_detail::ShufSource;
	using filter_detail::StringsOptions;
	using filter_detail::TsortGraph;

	static bool isFieldBlank(char c) {
		return c == ' ' || c == '\t';
	}

	static void appendWords(std::string_view line, std::vector<std::string_view>& words) {
		std::size_t at = 0;
		while (at < line.size()) {
			while (at < line.size() && isFieldBlank(line[at])) ++at;
			const std::size_t start = at;
			while (at < line.size() && !isFieldBlank(line[at])) ++at;
			if (at > start) words.push_back(line.substr(start, at - start));
		}
	}

	static void splitJoinFields(std::string_view line, char separator,
	                            std::vector<std::string_view>& fields) {
		fields.clear();
		if (separator == '\0') {
			appendWords(line, fields);
			return;
		}

		std::size_t end = line.find(separator);
		for (; end != std::string_view::npos; end = line.find(separator)) {
			fields.push_back(line.substr(0, end));
			line.remove_prefix(end + 1);
		}

		fields.push_back(line);
	}

	/// Calls @p on_line with each line of @p text, the last one with or without its end.
	template <typename Fn>
	static void forEachTextLine(std::string_view text, char terminator, Fn on_line) {
		while (!text.empty()) {
			const std::size_t end = (std::min)(text.find(terminator), text.size());
			on_line(text.substr(0, end));
			text.remove_prefix((std::min)(end + 1, text.size()));
		}
	}

	static bool readText(Executor& exec, const std::string& file, std::string& text) {
		std::FILE* stream = openInputOrStdin(exec, file);
		if (stream == nullptr) return false;

		appendStreamText(stream, text);
		closeUnlessStdin(stream);
		return !commandInterrupted();
	}

	static bool parseOutputFields(const std::string& spec, std::vector<OutputField>& format) {
		std::size_t start = 0;
		while (start < spec.size()) {
			std::size_t end = spec.find_first_of(", ", start);
			if (end == std::string::npos) end = spec.size();
			const std::string item = spec.substr(start, end - start);
			start = end + 1;
			if (item.empty()) continue;

			OutputField field;
			int number = 0;
			if (item == "0") {
				format.push_back(field);
				continue;
			}

			const bool file_ok = item.size() >= 3 && (item[0] == '1' || item[0] == '2');
			if (!file_ok || item[1] != '.') return false;
			if (!parseInt(item.substr(2), number) || number < 1) return false;
			field.file = item[0] - '0';
			field.field = static_cast<std::size_t>(number);
			format.push_back(field);
		}

		return true;
	}

	static bool parseFieldNumber(const std::string& text, std::size_t& field) {
		int number = 0;
		if (!parseInt(text, number) || number < 1) return false;
		field = static_cast<std::size_t>(number);
		return true;
	}

	static bool parseFileNumber(const std::string& text, int& file) {
		return parseInt(text, file) && (file == 1 || file == 2);
	}

	static bool applyJoinFieldOption(const std::vector<std::string>& args, std::size_t& i,
	                                 JoinOptions& options, bool& valid) {
		std::string value;
		if (takeOptionValue(args, i, "-1", value)) {
			valid = parseFieldNumber(value, options.field1);
			return true;
		}

		if (takeOptionValue(args, i, "-2", value)) {
			valid = parseFieldNumber(value, options.field2);
			return true;
		}

		if (!takeOptionValue(args, i, "-j", value)) return false;
		valid = parseFieldNumber(value, options.field1);
		options.field2 = options.field1;
		return true;
	}

	static bool applyJoinUnpairedOption(const std::vector<std::string>& args, std::size_t& i,
	                                    JoinOptions& options, bool& valid) {
		std::string value;
		const bool only = args[i].compare(0, 2, "-v") == 0;
		if (!takeOptionValue(args, i, "-a", value) && !takeOptionValue(args, i, "-v", value)) {
			return false;
		}

		int file = 0;
		valid = parseFileNumber(value, file);
		if (valid) options.unpaired[file] = true;
		if (only) options.only_unpaired = true;
		return true;
	}

	static bool applyJoinValue(const std::vector<std::string>& args, std::size_t& i,
	                           JoinOptions& options, bool& valid) {
		std::string value;
		if (takeOptionValue(args, i, "-t", value)) {
			options.separator = value.empty() ? '\0' : value[0];
			return true;
		}

		if (takeOptionValue(args, i, "-e", value)) {
			options.empty = value;
			return true;
		}

		if (takeOptionValue(args, i, "-o", value)) {
			valid = parseOutputFields(value, options.format);
			return true;
		}

		if (applyJoinFieldOption(args, i, options, valid)) return true;
		return applyJoinUnpairedOption(args, i, options, valid);
	}

	static bool parseJoinArgs(const std::vector<std::string>& args, JoinOptions& options) {
		for (std::size_t i = 0; i < args.size(); ++i) {
			const std::string& arg = args[i];
			if (arg == "-i" || arg == "--ignore-case") {
				options.ignore_case = true;
				continue;
			}

			if (arg == "--nocheck-order" || arg == "--check-order") continue;
			if (arg.size() < 2 || arg[0] != '-') {
				options.files.push_back(arg);
				continue;
			}

			bool valid = true;
			if (!applyJoinValue(args, i, options, valid) || !valid) {
				perr("join", "invalid option: " + arg);
				return false;
			}
		}

		if (options.files.size() == 2) return true;
		perr("join", "usage: join [-i] [-t C] [-1 F] [-2 F] [-a N] [-v N] [-e S] [-o LIST] "
			"FILE1 FILE2");
		return false;
	}

	static bool readJoinFile(Executor& exec, const std::string& name, const JoinOptions& options,
	                         JoinFile& file) {
		if (!readText(exec, name, file.text)) {
			perr("join", name + ": " + std::strerror(errno));
			return false;
		}

		std::vector<std::string_view> fields;
		forEachTextLine(file.text, '\n', [&](std::string_view text) {
			splitJoinFields(text, options.separator, fields);
			const bool has_key = file.key_field <= fields.size();
			file.lines.push_back({ text, has_key ? fields[file.key_field - 1]
				: std::string_view() });
		});
		return true;
	}

	static std::string_view joinFieldOr(const JoinSide& side, std::size_t field,
	                                    std::string_view fill) {
		return side.present && field <= side.fields.size() ? side.fields[field - 1] : fill;
	}

	static void appendOtherFields(std::string& out, const JoinSide& side, char separator) {
		if (!side.present) return;

		for (std::size_t field = 1; field <= side.fields.size(); ++field) {
			if (field == side.key_field) continue;
			out.push_back(separator);
			out += side.fields[field - 1];
		}
	}

	/// Puts joined lines together and writes them.
	class JoinPrinter {
	public:
		JoinPrinter(const JoinOptions& options) : options_(options), writer_(cmdOut()) {
			left_.key_field = options.field1;
			right_.key_field = options.field2;
		}

		/// False once the output is gone or Ctrl+C was pressed.
		bool print(const JoinLine* left, const JoinLine* right) {
			loadSide(left_, left);
			loadSide(right_, right);
			if (options_.format.empty()) appendWholeLines();
			else                         appendChosenFields();

			writer_.text().push_back('\n');
			return writer_.drain() && !commandInterrupted();
		}

	private:
		void loadSide(JoinSide& side, const JoinLine* line) {
			side.present = line != nullptr;
			if (side.present) splitJoinFields(line->text, options_.separator, side.fields);
		}

		std::string_view keyOr(std::string_view fill) const {
			const JoinSide& keyed = left_.present ? left_ : right_;
			return joinFieldOr(keyed, keyed.key_field, fill);
		}

		void appendWholeLines() {
			writer_.text() += keyOr("");
			appendOtherFields(writer_.text(), left_, separator_);
			appendOtherFields(writer_.text(), right_, separator_);
		}

		void appendChosenFields() {
			bool first = true;
			for (const OutputField& field : options_.format) {
				const JoinSide& side = field.file == 1 ? left_ : right_;
				if (!first) writer_.text().push_back(separator_);
				first = false;
				writer_.text() += field.file == 0 ? keyOr(options_.empty)
					: joinFieldOr(side, field.field, options_.empty);
			}
		}

		const JoinOptions& options_;
		const char separator_ = options_.separator == '\0' ? ' ' : options_.separator;
		BlockWriter writer_;
		JoinSide left_;
		JoinSide right_;
	};

	static int compareJoinKeys(std::string_view a, std::string_view b, const JoinOptions& options) {
		if (!options.ignore_case) return a.compare(b);

		const std::size_t common = (std::min)(a.size(), b.size());
		for (std::size_t k = 0; k < common; ++k) {
			const int ca = std::tolower(static_cast<unsigned char>(a[k]));
			const int cb = std::tolower(static_cast<unsigned char>(b[k]));
			if (ca != cb) return ca - cb;
		}

		return a.size() == b.size() ? 0 : a.size() < b.size() ? -1 : 1;
	}

	static std::size_t groupEnd(const std::vector<JoinLine>& lines, std::size_t start,
	                            const JoinOptions& options) {
		std::size_t end = start + 1;
		while (end < lines.size()
			&& compareJoinKeys(lines[end].key, lines[start].key, options) == 0) ++end;
		return end;
	}

	static void printUnpaired(JoinPrinter& printer, const JoinFile& file, GroupRange range,
	                          int number, const JoinOptions& options) {
		if (!options.unpaired[number]) return;

		for (std::size_t k = range.begin; k < range.end; ++k) {
			const JoinLine* line = &file.lines[k];
			const bool more = number == 1 ? printer.print(line, nullptr)
				: printer.print(nullptr, line);
			if (!more) return;
		}
	}

	static void printPairs(JoinPrinter& printer, const JoinFile& left, GroupRange left_group,
	                       const JoinFile& right, GroupRange right_group) {
		for (std::size_t a = left_group.begin; a < left_group.end; ++a) {
			for (std::size_t b = right_group.begin; b < right_group.end; ++b) {
				if (!printer.print(&left.lines[a], &right.lines[b])) return;
			}
		}
	}

	static void mergeJoin(const JoinFile& left, const JoinFile& right,
	                      const JoinOptions& options) {
		JoinPrinter printer(options);
		std::size_t i = 0;
		std::size_t j = 0;
		while (i < left.lines.size() && j < right.lines.size()) {
			const int order = compareJoinKeys(left.lines[i].key, right.lines[j].key, options);
			if (order < 0) {
				printUnpaired(printer, left, { i, i + 1 }, 1, options);
				++i;
				continue;
			}

			if (order > 0) {
				printUnpaired(printer, right, { j, j + 1 }, 2, options);
				++j;
				continue;
			}

			const GroupRange left_group = { i, groupEnd(left.lines, i, options) };
			const GroupRange right_group = { j, groupEnd(right.lines, j, options) };
			if (!options.only_unpaired) printPairs(printer, left, left_group, right, right_group);
			i = left_group.end;
			j = right_group.end;
		}

		printUnpaired(printer, left, { i, left.lines.size() }, 1, options);
		printUnpaired(printer, right, { j, right.lines.size() }, 2, options);
	}

	static int builtin_join(Executor& exec, const std::vector<std::string>& args) {
		JoinOptions options;
		if (!parseJoinArgs(args, options)) return 1;

		JoinFile left;
		JoinFile right;
		left.key_field = options.field1;
		right.key_field = options.field2;
		if (!readJoinFile(exec, options.files[0], options, left)) return 1;
		if (!readJoinFile(exec, options.files[1], options, right)) return 1;

		mergeJoin(left, right, options);
		std::fflush(cmdOut());
		return 0;
	}

	static bool parseShufRange(const std::string& text, ShufOptions& options) {
		const std::size_t dash = text.find('-', 1);
		if (dash == std::string::npos) return false;

		options.have_range = parseLL(text.substr(0, dash), options.low)
			&& parseLL(text.substr(dash + 1), options.high) && options.low <= options.high;
		return options.have_range;
	}

	static bool applyShufOption(const std::vector<std::string>& args, std::size_t& i,
	                            ShufOptions& options) {
		const std::string& arg = args[i];
		std::string value;
		if (takeOptionValue(args, i, "-n", value)) return parseULL(value, options.count);
		if (takeOptionValue(args, i, "-i", value)) return parseShufRange(value, options);
		if (takeOptionValue(args, i, "-o", value)) {
			options.output = value;
			return true;
		}

		const bool zero = arg == "-z" || arg == "--zero-terminated";
		if (arg == "-e" || arg == "--echo")        options.echo_args = true;
		else if (arg == "-r" || arg == "--repeat") options.repeat = true;
		else if (zero)                             options.zero_terminated = true;
		else return false;
		return true;
	}

	static bool parseShufArgs(const std::vector<std::string>& args, ShufOptions& options) {
		for (std::size_t i = 0; i < args.size(); ++i) {
			const std::string& arg = args[i];
			const bool option = arg.size() > 1 && arg[0] == '-' && !options.echo_args;
			if (option && applyShufOption(args, i, options)) continue;
			if (option && arg != "-") {
				perr("shuf", "invalid option: " + arg);
				return false;
			}

			options.operands.push_back(arg);
		}

		return true;
	}

	static bool openShufSource(Executor& exec, const ShufOptions& options, ShufSource& source) {
		if (options.have_range) {
			source.numbers = true;
			source.low = options.low;
			source.size = static_cast<std::uint64_t>(options.high)
				- static_cast<std::uint64_t>(options.low) + 1;
			return true;
		}

		if (options.echo_args) {
			source.lines.assign(options.operands.begin(), options.operands.end());
			source.size = source.lines.size();
			return true;
		}

		const std::string file = options.operands.empty() ? "-" : options.operands[0];
		if (!readText(exec, file, source.text)) {
			perr("shuf", file + ": " + std::strerror(errno));
			return false;
		}

		forEachTextLine(source.text, options.zero_terminated ? '\0' : '\n',
			[&](std::string_view line) { source.lines.push_back(line); });
		source.size = source.lines.size();
		return true;
	}

	static bool writeShufItem(BlockWriter& writer, const ShufSource& source, std::uint64_t index,
	                          char terminator) {
		if (source.numbers) appendDecimal(writer.text(), source.low + static_cast<long long>(index));
		else                writer.text() += source.lines[static_cast<std::size_t>(index)];

		writer.text().push_back(terminator);
		return writer.drain() && !commandInterrupted();
	}

	static std::uint64_t pickUpTo(std::uint64_t highest, std::mt19937_64& generator) {
		return std::uniform_int_distribution<std::uint64_t>(0, highest)(generator);
	}

	// Fisher-Yates over all the places, stopped after @p count.
	template <typename Fn>
	static void drawFromAll(std::uint64_t size, std::uint64_t count, std::mt19937_64& generator,
	                        Fn on_index) {
		std::vector<std::uint64_t> places(static_cast<std::size_t>(size));
		std::iota(places.begin(), places.end(), std::uint64_t{ 0 });
		for (std::uint64_t k = 0; k < count; ++k) {
			const std::uint64_t other = k + pickUpTo(size - k - 1, generator);
			std::swap(places[static_cast<std::size_t>(k)], places[static_cast<std::size_t>(other)]);
			if (!on_index(places[static_cast<std::size_t>(k)])) return;
		}
	}

	// The same, remembering only the places that changed: a few numbers out
	// of a billion need no list of them all.
	template <typename Fn>
	static void drawFew(std::uint64_t size, std::uint64_t count, std::mt19937_64& generator,
	                    Fn on_index) {
		std::unordered_map<std::uint64_t, std::uint64_t> moved;
		for (std::uint64_t k = 0; k < count; ++k) {
			const std::uint64_t other = k + pickUpTo(size - k - 1, generator);
			const std::uint64_t here = moved.emplace(k, k).first->second;
			const std::uint64_t picked = moved.emplace(other, other).first->second;
			moved[other] = here;
			moved.erase(k);
			if (!on_index(picked)) return;
		}
	}

	static void emitShuffled(std::FILE* out, const ShufSource& source, const ShufOptions& options) {
		constexpr std::uint64_t kFewOf = 16;
		if (source.size == 0) return;

		std::random_device seed;
		std::mt19937_64 generator((static_cast<unsigned long long>(seed()) << 32) ^ seed());
		BlockWriter writer(out);
		const auto write = [&](std::uint64_t index) {
			return writeShufItem(writer, source, index, options.zero_terminated ? '\0' : '\n');
		};
		if (options.repeat) {
			for (unsigned long long k = 0; k < options.count; ++k) {
				if (!write(pickUpTo(source.size - 1, generator))) return;
			}

			return;
		}

		const std::uint64_t count = (std::min)(source.size, std::uint64_t{ options.count });
		if (count < source.size / kFewOf) drawFew(source.size, count, generator, write);
		else                              drawFromAll(source.size, count, generator, write);
	}

	static int builtin_shuf(Executor& exec, const std::vector<std::string>& args) {
		ShufOptions options;
		if (!parseShufArgs(args, options)) return 1;

		ShufSource source;
		if (!openShufSource(exec, options, source)) return 1;

		std::FILE* out = options.output.empty() ? cmdOut() : fopenNative(exec, options.output,
			"wb");
		if (out == nullptr) {
			perr("shuf", options.output + ": " + std::strerror(errno));
			return 1;
		}

		emitShuffled(out, source, options);
		if (out != cmdOut()) std::fclose(out);
		std::fflush(cmdOut());
		return 0;
	}

	static std::size_t tsortNode(TsortGraph& graph, std::string_view name) {
		const auto [found, added] = graph.index.emplace(name, graph.names.size());
		if (added) graph.names.push_back(name);
		return found->second;
	}

	// Counts the successors of each node, then puts them in place.
	static void linkTsortNodes(TsortGraph& graph) {
		graph.starts.assign(graph.names.size() + 1, 0);
		graph.indegree.assign(graph.names.size(), 0);
		graph.targets.resize(graph.pairs.size());
		for (const auto& [from, to] : graph.pairs) {
			++graph.starts[from + 1];
			++graph.indegree[to];
		}

		std::partial_sum(graph.starts.begin(), graph.starts.end(), graph.starts.begin());
		std::vector<std::size_t> next = graph.starts;
		for (const auto& [from, to] : graph.pairs) graph.targets[next[from]++] = to;
	}

	static bool readTsortGraph(Executor& exec, const std::string& file, TsortGraph& graph) {
		if (!readText(exec, file, graph.text)) {
			perr("tsort", file + ": " + std::strerror(errno));
			return false;
		}

		std::vector<std::string_view> tokens;
		forEachTextLine(graph.text, '\n',
			[&](std::string_view line) { appendWords(line, tokens); });
		if (tokens.size() % 2 != 0) {
			perr("tsort", file + ": input contains an odd number of tokens");
			return false;
		}

		for (std::size_t k = 0; k < tokens.size(); k += 2) {
			const std::size_t from = tsortNode(graph, tokens[k]);
			const std::size_t to = tsortNode(graph, tokens[k + 1]);
			if (from != to) graph.pairs.emplace_back(from, to);
		}

		linkTsortNodes(graph);
		return true;
	}

	static void reportTsortLoop(const TsortGraph& graph, const std::vector<bool>& done,
	                            std::size_t start, const std::string& file) {
		std::fprintf(cmdErr(), "tsort: %s: input contains a loop:\n", file.c_str());
		std::vector<bool> seen(graph.names.size(), false);
		for (std::size_t node = start; !seen[node];) {
			seen[node] = true;
			std::fprintf(cmdErr(), "tsort: %s\n", std::string(graph.names[node]).c_str());
			std::size_t next = node;
			for (std::size_t k = graph.starts[node]; k < graph.starts[node + 1]; ++k) {
				if (done[graph.targets[k]]) continue;
				next = graph.targets[k];
				break;
			}

			if (next == node) break;
			node = next;
		}
	}

	static void releaseNode(TsortGraph& graph, std::size_t node, std::vector<std::size_t>& ready) {
		for (std::size_t k = graph.starts[node]; k < graph.starts[node + 1]; ++k) {
			if (--graph.indegree[graph.targets[k]] == 0) ready.push_back(graph.targets[k]);
		}
	}

	// @c ready keeps the nodes already printed in front of those waiting, and
	// @c first_left only moves on, so each node is looked at once.
	static bool printTopologicalOrder(TsortGraph& graph, const std::string& file) {
		std::vector<std::size_t> ready;
		for (std::size_t k = 0; k < graph.names.size(); ++k) {
			if (graph.indegree[k] == 0) ready.push_back(k);
		}

		BlockWriter writer(cmdOut());
		std::vector<bool> done(graph.names.size(), false);
		std::size_t first_left = 0;
		bool acyclic = true;
		for (std::size_t emitted = 0; emitted < graph.names.size(); ++emitted) {
			if (emitted == ready.size()) {
				while (done[first_left]) ++first_left;
				writer.flush();
				reportTsortLoop(graph, done, first_left, file);
				acyclic = false;
				graph.indegree[first_left] = 0;
				ready.push_back(first_left);
			}

			const std::size_t node = ready[emitted];
			done[node] = true;
			writer.text().append(graph.names[node]).push_back('\n');
			if (!writer.drain() || commandInterrupted()) break;

			releaseNode(graph, node, ready);
		}

		return acyclic;
	}

	static int builtin_tsort(Executor& exec, const std::vector<std::string>& args) {
		const std::string file = args.empty() ? "-" : args[0];
		TsortGraph graph;
		if (!readTsortGraph(exec, file, graph)) return 1;

		const bool acyclic = printTopologicalOrder(graph, file);
		std::fflush(cmdOut());
		return acyclic ? 0 : 1;
	}

	static bool applyStringsOption(const std::vector<std::string>& args, std::size_t& i,
	                               StringsOptions& options) {
		const std::string& arg = args[i];
		unsigned long long length = 0;
		if (arg == "-n" && i + 1 < args.size()) {
			if (!parseULL(args[++i], length) || length == 0) return false;
			options.min_length = static_cast<std::size_t>(length);
			return true;
		}

		if (arg.size() > 1 && std::isdigit(static_cast<unsigned char>(arg[1])) != 0) {
			if (!parseULL(arg.substr(1), length) || length == 0) return false;
			options.min_length = static_cast<std::size_t>(length);
			return true;
		}

		if (arg == "-t" && i + 1 < args.size()) {
			options.radix = args[++i].empty() ? 'd' : args[i][0];
			return std::strchr("dox", options.radix) != nullptr;
		}

		if (arg == "-o") options.radix = 'o';
		else if (arg == "-f") options.show_name = true;
		else return arg == "-a" || arg == "--all";
		return true;
	}

	static void appendStringRun(std::string& out, const std::string& run,
	                            unsigned long long offset, const StringsOptions& options,
	                            const std::string& name) {
		if (options.show_name) out.append(name).append(": ");

		char place[32] = "";
		if (options.radix == 'o') std::snprintf(place, sizeof(place), "%7llo ", offset);
		if (options.radix == 'd') std::snprintf(place, sizeof(place), "%7llu ", offset);
		if (options.radix == 'x') std::snprintf(place, sizeof(place), "%7llx ", offset);
		out.append(place).append(run).push_back('\n');
	}

	static bool isStringByte(int byte) {
		return (byte >= 32 && byte < 127) || byte == '\t';
	}

	static void scanStrings(std::FILE* stream, const StringsOptions& options,
	                        const std::string& name) {
		std::vector<char> block(kStringsBlock);
		std::string run;
		unsigned long long offset = 0;
		BlockWriter writer(cmdOut());
		const auto end_run = [&](unsigned long long end) {
			if (run.size() >= options.min_length) {
				appendStringRun(writer.text(), run, end - run.size(), options, name);
			}

			run.clear();
		};
		while (writer.flush()) {
			const std::size_t got = readAvailable(stream, block.data(), block.size());
			if (got == 0) break;

			for (std::size_t k = 0; k < got; ++k) {
				if (isStringByte(static_cast<unsigned char>(block[k]))) run.push_back(block[k]);
				else if (!run.empty())                                  end_run(offset + k);
			}

			offset += got;
		}

		end_run(offset);
	}

	static int builtin_strings(Executor& exec, const std::vector<std::string>& args) {
		StringsOptions options;
		for (std::size_t i = 0; i < args.size(); ++i) {
			if (args[i].size() < 2 || args[i][0] != '-') {
				options.files.push_back(args[i]);
				continue;
			}

			if (applyStringsOption(args, i, options)) continue;
			perr("strings", "invalid option: " + args[i]);
			return 1;
		}

		if (options.files.empty()) options.files.push_back("-");
		int status = 0;
		for (const std::string& file : options.files) {
			std::FILE* stream = file == "-" ? cmdIn() : fopenNative(exec, file, "rb");
			if (stream == nullptr) {
				perr("strings", file + ": " + std::strerror(errno));
				status = 1;
				continue;
			}

			scanStrings(stream, options, file == "-" ? "{standard input}" : file);
			if (stream != cmdIn()) std::fclose(stream);
		}

		std::fflush(cmdOut());
		return status;
	}

	void registerFilterBuiltins(Executor& exec) {
		exec.registerBuiltin("join",    builtin_join);
		exec.registerBuiltin("shuf",    builtin_shuf);
		exec.registerBuiltin("tsort",   builtin_tsort);
		exec.registerBuiltin("strings", builtin_strings);
	}

}  // namespace wbsh
