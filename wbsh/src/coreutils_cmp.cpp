/**
 * @file coreutils_cmp.cpp
 * @brief `cmp`: compare two files byte by byte.
 */

#include "coreutils_internal.h"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "commandio.h"
#include "executor.h"
#include "optscan.h"

namespace fs = std::filesystem;

namespace wbsh::cmp_detail {

	static const int kSame = 0;
	static const int kDifferent = 1;
	static const int kTrouble = 2;
	static const std::size_t kChunk = 64 * 1024;

	struct Side {
		std::string name;
		unsigned long long skip = 0;
		std::FILE* stream = nullptr;
	};

	struct Options {
		bool print_bytes = false;
		bool list_all = false;
		bool silent = false;
		unsigned long long limit = ULLONG_MAX;
		Side first;
		Side second;
	};

	static const std::vector<OptDef> kCmpOptions = {
		{ 'b', 'b', "print-bytes",    OptArg::None },
		{ 'i', 'i', "ignore-initial", OptArg::Required },
		{ 'l', 'l', "verbose",        OptArg::None },
		{ 'n', 'n', "bytes",          OptArg::Required },
		{ 's', 's', "quiet",          OptArg::None },
		{ 's', 0,   "silent",         OptArg::None },
	};

	static bool readCount(const char* option, const std::string& text, unsigned long long& count) {
		if (parseByteSize(text, count)) return true;

		perr("cmp", std::string("invalid ") + option + " value '" + text + "'");
		return false;
	}

	static bool readSkips(const std::string& text, Options& options) {
		static const char* const kOption = "--ignore-initial";
		const std::size_t colon = text.find(':');
		if (!readCount(kOption, text.substr(0, colon), options.first.skip)) return false;

		options.second.skip = options.first.skip;
		return colon == std::string::npos
			|| readCount(kOption, text.substr(colon + 1), options.second.skip);
	}

	static bool takeOperands(const std::vector<std::string>& operands, Options& options) {
		if (operands.empty() || operands.size() > 4) {
			perr("cmp", operands.empty() ? "missing operand after 'cmp'"
				: "extra operand '" + operands[4] + "'");
			return false;
		}

		static const char* const kOption = "--ignore-initial";
		options.first.name = operands[0];
		options.second.name = operands.size() > 1 ? operands[1] : "-";
		if (operands.size() > 2 && !readCount(kOption, operands[2], options.first.skip)) {
			return false;
		}

		return operands.size() < 4 || readCount(kOption, operands[3], options.second.skip);
	}

	static bool parseCmpArgs(const std::vector<std::string>& args, Options& options) {
		OptScanResult scan;
		if (!scanOptions("cmp", args, kCmpOptions, scan)) return false;

		options.print_bytes = scan.has('b');
		options.list_all = scan.has('l');
		options.silent = scan.has('s');
		for (const OptHit& hit : scan.hits) {
			if (hit.id == 'i' && !readSkips(hit.value, options)) return false;
			if (hit.id == 'n' && !readCount("--bytes", hit.value, options.limit)) return false;
		}

		if (options.silent && options.list_all) {
			perr("cmp", "options -l and -s are incompatible");
			return false;
		}

		return takeOperands(scan.operands, options);
	}

	static bool openSide(Executor& exec, Side& side, bool silent) {
		std::error_code ec;
		std::string problem;
		if (side.name == "-") {
			side.stream = cmdIn();
		} else if (fs::is_directory(toNative(exec, side.name), ec)) {
			problem = "Is a directory";
		} else {
			side.stream = fopenNative(exec, side.name, "rb");
			if (side.stream == nullptr) problem = std::strerror(errno);
		}

		if (side.stream == nullptr && !silent) perr("cmp", side.name + ": " + problem);
		return side.stream != nullptr;
	}

	static void closeSide(Side& side) {
		if (side.stream != nullptr && side.stream != cmdIn()) std::fclose(side.stream);
		side.stream = nullptr;
	}

	static std::size_t nextChunk(unsigned long long left) {
		return left < kChunk ? static_cast<std::size_t>(left) : kChunk;
	}

	static void skipInitial(const Side& side) {
		unsigned long long left = side.skip;
		if (left == 0) return;

		std::vector<char> chunk(kChunk);
		while (left > 0) {
			const std::size_t want = nextChunk(left);
			const std::size_t got = readBlock(chunk.data(), want, side.stream);
			if (got == 0) return;
			left -= got;
		}
	}

	static std::string visibleByte(unsigned char byte) {
		std::string text;
		if (byte >= 0x80) {
			text = "M-";
			byte = static_cast<unsigned char>(byte - 0x80);
		}

		if (byte < 0x20) return text + "^" + static_cast<char>(byte + 0x40);
		if (byte == 0x7F) return text + "^?";
		return text + static_cast<char>(byte);
	}

	struct Position {
		unsigned long long bytes = 0;
		unsigned long long lines = 0;
		bool line_open = false;
		bool differed = false;
		int offset_width = 1;
	};

	static void reportDifference(const Options& options, const Position& at, unsigned char a,
			unsigned char b) {
		std::fprintf(cmdOut(), "%s %s differ: byte %llu, line %llu", options.first.name.c_str(),
			options.second.name.c_str(), at.bytes + 1, at.lines + 1);
		if (options.print_bytes) {
			std::fprintf(cmdOut(), " is %3o %s %3o %s", a, visibleByte(a).c_str(), b,
				visibleByte(b).c_str());
		}

		std::fprintf(cmdOut(), "\n");
	}

	static void listDifference(const Options& options, const Position& at, unsigned char a,
			unsigned char b) {
		std::fprintf(cmdOut(), "%*llu %3o ", at.offset_width, at.bytes + 1, a);
		if (options.print_bytes) {
			std::fprintf(cmdOut(), "%-4s %3o %s\n", visibleByte(a).c_str(), b,
				visibleByte(b).c_str());
			return;
		}

		std::fprintf(cmdOut(), "%3o\n", b);
	}

	static std::string endLine(const Position& at) {
		if (at.line_open) return ", in line " + std::to_string(at.lines + 1);
		return ", line " + std::to_string(at.lines);
	}

	static void reportEnd(const Options& options, const Position& at, bool first_ended) {
		if (options.silent) return;

		const std::string& name = first_ended ? options.first.name : options.second.name;
		std::string where = " after byte " + std::to_string(at.bytes);
		if (at.bytes == 0)          where = " which is empty";
		else if (!options.list_all) where += endLine(at);
		std::fflush(cmdOut());
		perr("cmp", "EOF on " + name + where);
	}

	static void advance(Position& at, const unsigned char* data, std::size_t count) {
		if (count == 0) return;
		at.lines += static_cast<unsigned long long>(std::count(data, data + count, '\n'));
		at.line_open = data[count - 1] != '\n';
		at.bytes += count;
	}

	// True when the comparison is over: only the first difference counts.
	static bool compareChunk(const Options& options, Position& at, const unsigned char* a,
			const unsigned char* b, std::size_t count) {
		std::size_t done = 0;
		while (std::memcmp(a + done, b + done, count - done) != 0) {
			const unsigned char* const found = std::mismatch(a + done, a + count, b + done).first;
			const std::size_t index = static_cast<std::size_t>(found - a);
			at.differed = true;
			advance(at, a + done, index - done);
			if (!options.list_all) {
				if (!options.silent) reportDifference(options, at, a[index], b[index]);
				return true;
			}

			listDifference(options, at, a[index], b[index]);
			advance(at, a + index, 1);
			done = index + 1;
		}

		advance(at, a + done, count - done);
		return false;
	}

	// The byte numbers of -l are as wide as the largest one possible.
	static int offsetWidth(Executor& exec, const Options& options) {
		unsigned long long largest = options.limit;
		for (const Side* side : { &options.first, &options.second }) {
			std::error_code ec;
			const fs::path native = toNative(exec, side->name);
			if (side->name == "-" || !fs::is_regular_file(native, ec)) continue;

			const unsigned long long size = fs::file_size(native, ec);
			largest = (std::min)(largest, size > side->skip ? size - side->skip : 0);
		}

		const unsigned long long widest = LLONG_MAX;
		return static_cast<int>(std::to_string((std::min)(largest, widest)).size());
	}

	static int compareStreams(const Options& options, Position& at) {
		std::vector<unsigned char> first(kChunk);
		std::vector<unsigned char> second(kChunk);
		unsigned long long left = options.limit;
		while (left > 0) {
			if (stdoutFailed()) return stdoutFailureStatus();

			const std::size_t want = nextChunk(left);
			const std::size_t got_first = readBlock(first.data(), want, options.first.stream);
			const std::size_t got_second = readBlock(second.data(), want, options.second.stream);
			const std::size_t both = (std::min)(got_first, got_second);

			if (compareChunk(options, at, first.data(), second.data(), both)) return kDifferent;
			left -= both;
			if (got_first != got_second) {
				reportEnd(options, at, got_first < got_second);
				return kDifferent;
			}

			if (both < want) break;
		}

		return at.differed ? kDifferent : kSame;
	}

	static bool readError(const Options& options) {
		for (const Side* side : { &options.first, &options.second }) {
			if (std::ferror(side->stream) == 0) continue;
			if (!options.silent) perr("cmp", side->name + ": read error");
			return true;
		}

		return false;
	}

	static int builtin_cmp(Executor& exec, const std::vector<std::string>& args) {
		Options options;
		if (!parseCmpArgs(args, options)) return kTrouble;

		if (options.first.name == "-" && options.second.name == "-") return kSame;

		int status = kTrouble;
		if (openSide(exec, options.first, options.silent)
			&& openSide(exec, options.second, options.silent)) {
			skipInitial(options.first);
			skipInitial(options.second);

			Position at;
			if (options.list_all) at.offset_width = offsetWidth(exec, options);
			status = compareStreams(options, at);
			if (readError(options)) status = kTrouble;
		}

		closeSide(options.first);
		closeSide(options.second);
		std::fflush(cmdOut());
		return status;
	}

}  // namespace wbsh::cmp_detail

namespace wbsh {

	void registerCmpBuiltin(Executor& exec) {
		exec.registerBuiltin("cmp", cmp_detail::builtin_cmp);
	}

}  // namespace wbsh
