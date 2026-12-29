/**
 * @file coreutils_encoding.cpp
 * @brief Encoding coreutils: base64, base32, uuencode, uudecode, xxd.
 */

#include "coreutils_internal.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "base64.h"
#include "blockwriter.h"
#include "commandio.h"
#include "executor.h"
#include "numparse.h"
#include "optscan.h"
#include "strscan.h"

namespace wbsh {

	static const std::size_t kEncodingBlock = 48 * 1024;
	static const std::size_t kBase64DefaultWrap = 76;
	static const int kXxdDefaultColumns = 16;
	static const int kXxdPlainLineHexDigits = 60;

	static std::vector<unsigned char> readAllBytes(FILE* stream) {
		std::vector<unsigned char> bytes;
		std::size_t used = 0;
		std::size_t got = 0;
		do {
			bytes.resize(used + kEncodingBlock);
			got = readBlock(bytes.data() + used, kEncodingBlock, stream);
			used += got;
		} while (got == kEncodingBlock);

		bytes.resize(used);
		return bytes;
	}

	static FILE* openEncodingInput(Executor& exec, const char* tool, const std::string& path) {
		FILE* stream = openInputOrStdin(exec, path.empty() ? "-" : path);
		if (stream == nullptr) perr(tool, path + ": " + std::strerror(errno));
		return stream;
	}

	static bool readInputBytes(Executor& exec, const char* tool, const std::string& path,
			std::vector<unsigned char>& bytes) {
		FILE* stream = openEncodingInput(exec, tool, path);
		if (stream == nullptr) return false;

		bytes = readAllBytes(stream);
		closeUnlessStdin(stream);
		return true;
	}

	struct Base64Options {
		bool decode = false;
		bool ignore_garbage = false;
		std::string file = "-";
		std::size_t wrap = kBase64DefaultWrap;
	};

	static const std::vector<OptDef> kBaseOptions = {
		{ 'd', 'd', "decode",         OptArg::None },
		{ 'd', 'D', nullptr,          OptArg::None },
		{ 'i', 'i', "ignore-garbage", OptArg::None },
		{ 'w', 'w', "wrap",           OptArg::Required },
	};

	static bool parseWrap(const char* tool, const std::string& text, std::size_t& wrap) {
		std::size_t used = 0;
		unsigned long long columns = 0;
		const bool number = !text.empty() && text[0] != '-' && parseULL(text, columns, &used)
			&& used == text.size();
		if (!number) {
			perr(tool, "invalid wrap size: '" + text + "'");
			return false;
		}

		wrap = static_cast<std::size_t>(columns);
		return true;
	}

	static bool parseBaseArgs(const char* tool, const std::vector<std::string>& args,
			Base64Options& options) {
		OptScanResult scan;
		if (!scanOptions(tool, args, kBaseOptions, scan)) return false;

		options.decode = scan.has('d');
		options.ignore_garbage = scan.has('i');
		for (const OptHit& hit : scan.hits) {
			if (hit.id == 'w' && !parseWrap(tool, hit.value, options.wrap)) return false;
		}

		if (scan.operands.size() > 1) {
			perr(tool, "extra operand '" + scan.operands[1] + "'");
			return false;
		}

		if (!scan.operands.empty()) options.file = scan.operands[0];
		return true;
	}

	// Breaks lines at @p wrap columns, 0 for none; @p column carries the
	// length of the unfinished line from one piece to the next.
	static void appendWrapped(std::string& out, const std::string& encoded, std::size_t wrap,
			std::size_t& column) {
		if (wrap == 0) {
			out += encoded;
			return;
		}

		for (std::size_t at = 0; at < encoded.size();) {
			const std::size_t take = (std::min)(wrap - column, encoded.size() - at);
			out.append(encoded, at, take);
			at += take;
			column += take;
			if (column < wrap) continue;

			out.push_back('\n');
			column = 0;
		}
	}

	static void writeWrapped(const std::string& encoded, std::size_t wrap) {
		std::string lines;
		std::size_t column = 0;
		appendWrapped(lines, encoded, wrap, column);
		if (column > 0) lines.push_back('\n');
		std::fwrite(lines.data(), 1, lines.size(), cmdOut());
	}

	static void encodeBase64Stream(FILE* stream, std::size_t wrap) {
		static_assert(kEncodingBlock % 3 == 0, "only the last block may end inside a group");
		std::vector<unsigned char> block(kEncodingBlock);
		std::string encoded;
		std::string lines;
		std::size_t column = 0;
		std::size_t got = 0;
		do {
			got = readBlock(block.data(), block.size(), stream);
			encoded.clear();
			lines.clear();
			appendBase64(encoded, block.data(), got);
			appendWrapped(lines, encoded, wrap, column);
			std::fwrite(lines.data(), 1, lines.size(), cmdOut());
		} while (got == block.size() && !stdoutFailed());

		if (column > 0) std::fputc('\n', cmdOut());
	}

	static int encodeBase64File(Executor& exec, const Base64Options& options) {
		FILE* stream = openEncodingInput(exec, "base64", options.file);
		if (stream == nullptr) return 1;

		encodeBase64Stream(stream, options.wrap);
		closeUnlessStdin(stream);
		std::fflush(cmdOut());
		return stdoutFailed() ? stdoutFailureStatus() : 0;
	}

	static bool isBase64Character(char c) {
		const bool alphanumeric = std::isalnum(static_cast<unsigned char>(c)) != 0;
		return alphanumeric || c == '+' || c == '/' || c == '=';
	}

	static bool decodeBase64Input(const std::vector<unsigned char>& bytes, bool ignore_garbage,
			std::vector<unsigned char>& decoded) {
		std::string text(bytes.begin(), bytes.end());
		if (ignore_garbage) {
			const auto is_garbage = [](char c) { return !isBase64Character(c); };
			text.erase(std::remove_if(text.begin(), text.end(), is_garbage), text.end());
		}

		bool ok = false;
		decoded = base64Decode(text, ok);
		return ok;
	}

	// What comes before the invalid part is written, as GNU does.
	static int writeDecoded(const char* tool, const std::vector<unsigned char>& decoded, bool ok) {
		std::fwrite(decoded.data(), 1, decoded.size(), cmdOut());
		std::fflush(cmdOut());
		if (!ok) perr(tool, "invalid input");
		return ok ? 0 : 1;
	}

	static int builtin_base64(Executor& exec, const std::vector<std::string>& args) {
		Base64Options options;
		if (!parseBaseArgs("base64", args, options)) return 1;
		if (!options.decode) return encodeBase64File(exec, options);

		std::vector<unsigned char> bytes;
		if (!readInputBytes(exec, "base64", options.file, bytes)) return 1;

		std::vector<unsigned char> decoded;
		const bool ok = decodeBase64Input(bytes, options.ignore_garbage, decoded);
		return writeDecoded("base64", decoded, ok);
	}

	struct XxdOptions {
		bool plain = false;
		bool reverse = false;
		int cols = kXxdDefaultColumns;
		std::string path;
	};

	static bool parseXxdArgs(const std::vector<std::string>& args, XxdOptions& options) {
		for (std::size_t i = 0; i < args.size(); ++i) {
			const std::string& arg = args[i];
			if (arg == "-p" || arg == "--plain") {
				options.plain = true;
			} else if (arg == "-r" || arg == "--revert") {
				options.reverse = true;
			} else if (arg == "-c" && i + 1 < args.size()) {
				parseInt(args[++i], options.cols);
			} else if (!arg.empty() && arg[0] == '-' && arg != "-") {
				perr("xxd", "unknown option: " + arg);
				return false;
			} else if (options.path.empty()) {
				options.path = arg;
			}
		}

		return true;
	}

	static int hexDigitValue(char c) {
		if (c >= '0' && c <= '9') return c - '0';
		if (c >= 'a' && c <= 'f') return 10 + c - 'a';
		if (c >= 'A' && c <= 'F') return 10 + c - 'A';
		return -1;
	}

	static std::string xxdHexColumn(const std::string& line, bool plain) {
		if (plain) return line;

		StrScan in(line);
		in.skipPast(":");  /* offset column; tolerate lines without one */
		std::string hex;
		if (!in.readUpTo("  ", hex)) hex = in.rest();
		return hex;
	}

	static void xxdRevertLine(const std::string& line, bool plain,
			std::vector<unsigned char>& out) {
		const std::string hex = xxdHexColumn(line, plain);

		unsigned current = 0;
		int half = 0;
		for (char c : hex) {
			const int digit = hexDigitValue(c);
			if (digit < 0) continue;

			current = (current << 4) | static_cast<unsigned>(digit);
			half++;
			if (half == 2) {
				out.push_back(static_cast<unsigned char>(current));
				current = 0;
				half = 0;
			}
		}
	}

	static int xxdEmitRevert(const std::vector<unsigned char>& bytes, bool plain) {
		std::vector<unsigned char> out;
		std::string line;
		for (unsigned char c : bytes) {
			if (c != '\n') {
				line.push_back(static_cast<char>(c));
				continue;
			}

			xxdRevertLine(line, plain, out);
			line.clear();
		}

		if (!line.empty()) xxdRevertLine(line, plain, out);
		std::fwrite(out.data(), 1, out.size(), cmdOut());
		return 0;
	}

	static int xxdEmitPlain(const std::vector<unsigned char>& bytes, int cols) {
		const int per_line = (cols > 0) ? cols * 2 : kXxdPlainLineHexDigits;
		int written = 0;
		BlockWriter writer(cmdOut());
		for (unsigned char c : bytes) {
			appendInBase(writer.text(), c, 16, 2);
			written += 2;
			if (written < per_line) continue;

			writer.text().push_back('\n');
			written = 0;
			if (!writer.drain()) return stdoutFailureStatus();
		}

		if (written != 0) writer.text().push_back('\n');
		return 0;
	}

	static void appendXxdRow(std::string& out, const std::vector<unsigned char>& bytes,
			std::size_t addr, std::size_t end, std::size_t cols) {
		appendInBase(out, addr, 16, 8);
		out.push_back(':');
		for (std::size_t i = addr; i < addr + cols; ++i) {
			if ((i - addr) % 2 == 0) out.push_back(' ');
			if (i < end) appendInBase(out, bytes[i], 16, 2);
			else         out += "  ";
		}

		out += "  ";
		for (std::size_t i = addr; i < end; ++i) {
			const unsigned char c = bytes[i];
			out.push_back((c >= 32 && c < 127) ? static_cast<char>(c) : '.');
		}

		out.push_back('\n');
	}

	static int xxdEmitDefault(const std::vector<unsigned char>& bytes, int cols) {
		const std::size_t row_width = static_cast<std::size_t>(cols);
		BlockWriter writer(cmdOut());
		std::size_t addr = 0;
		while (addr < bytes.size()) {
			const std::size_t end = (std::min)(bytes.size(), addr + row_width);
			appendXxdRow(writer.text(), bytes, addr, end, row_width);
			if (!writer.drain()) return stdoutFailureStatus();
			addr = end;
		}

		return 0;
	}

	static int builtin_xxd(Executor& exec, const std::vector<std::string>& args) {
		XxdOptions options;
		if (!parseXxdArgs(args, options)) return 1;

		std::vector<unsigned char> bytes;
		if (!readInputBytes(exec, "xxd", options.path, bytes)) return 1;

		if (options.reverse) return xxdEmitRevert(bytes, options.plain);
		if (options.plain)   return xxdEmitPlain(bytes, options.cols);
		return xxdEmitDefault(bytes, options.cols);
	}

	static const char* const kBase32Alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";
	static const std::size_t kUuLineBytes = 45;
	static const std::size_t kUuBase64Wrap = 60;

	static void encodeBase32Group(const unsigned char* bytes, std::size_t count, char* text) {
		unsigned long long group = 0;
		for (std::size_t k = 0; k < 5; ++k) group = (group << 8) | (k < count ? bytes[k] : 0);

		const std::size_t significant = (count * 8 + 4) / 5;
		for (std::size_t k = 0; k < 8; ++k) {
			const std::size_t index = static_cast<std::size_t>((group >> (35 - 5 * k)) & 0x1F);
			text[k] = k < significant ? kBase32Alphabet[index] : '=';
		}
	}

	static std::string base32Encode(const std::vector<unsigned char>& in) {
		std::string out((in.size() + 4) / 5 * 8, '\0');
		char* text = out.data();
		for (std::size_t i = 0; i < in.size(); i += 5, text += 8) {
			const std::size_t left = in.size() - i;
			if (left >= 5) encodeBase32Group(in.data() + i, 5, text);
			else           encodeBase32Group(in.data() + i, left, text);
		}

		return out;
	}

	static std::array<signed char, 256> buildBase32Values() {
		std::array<signed char, 256> values{};
		values.fill(-1);
		for (int k = 0; k < 32; ++k) {
			const int upper = kBase32Alphabet[k];
			values[upper] = static_cast<signed char>(k);
			values[std::tolower(upper)] = static_cast<signed char>(k);
		}

		return values;
	}

	static int base32Value(char c) {
		static const std::array<signed char, 256> values = buildBase32Values();
		return values[static_cast<unsigned char>(c)];
	}

	static bool base32Decode(const std::string& in, bool ignore_garbage,
	                         std::vector<unsigned char>& out) {
		unsigned long long buffer = 0;
		int bits = 0;
		for (const char c : in) {
			if (c == '=' || std::isspace(static_cast<unsigned char>(c)) != 0) continue;

			const int value = base32Value(c);
			if (value < 0 && ignore_garbage) continue;
			if (value < 0) return false;

			buffer = (buffer << 5) | static_cast<unsigned>(value);
			bits += 5;
			if (bits < 8) continue;

			bits -= 8;
			out.push_back(static_cast<unsigned char>((buffer >> bits) & 0xFF));
		}

		return true;
	}

	static int builtin_base32(Executor& exec, const std::vector<std::string>& args) {
		Base64Options options;
		if (!parseBaseArgs("base32", args, options)) return 1;

		std::vector<unsigned char> bytes;
		if (!readInputBytes(exec, "base32", options.file, bytes)) return 1;

		if (options.decode) {
			std::vector<unsigned char> decoded;
			const std::string text(bytes.begin(), bytes.end());
			const bool ok = base32Decode(text, options.ignore_garbage, decoded);
			return writeDecoded("base32", decoded, ok);
		}

		writeWrapped(base32Encode(bytes), options.wrap);
		std::fflush(cmdOut());
		return 0;
	}

	static char uuChar(unsigned value) {
		return value == 0 ? '`' : static_cast<char>(' ' + value);
	}

	static void appendUuLine(std::string& line, const std::vector<unsigned char>& bytes,
	                         std::size_t at, std::size_t take) {
		line.push_back(uuChar(static_cast<unsigned>(take)));
		for (std::size_t k = 0; k < take; k += 3) {
			const unsigned b0 = bytes[at + k];
			const unsigned b1 = k + 1 < take ? bytes[at + k + 1] : 0;
			const unsigned b2 = k + 2 < take ? bytes[at + k + 2] : 0;
			line.push_back(uuChar(b0 >> 2));
			line.push_back(uuChar(((b0 << 4) | (b1 >> 4)) & 0x3F));
			line.push_back(uuChar(((b1 << 2) | (b2 >> 6)) & 0x3F));
			line.push_back(uuChar(b2 & 0x3F));
		}

		line.push_back('\n');
	}

	static void uuEncodeBytes(const std::vector<unsigned char>& bytes) {
		BlockWriter writer(cmdOut());
		for (std::size_t at = 0; at < bytes.size() && writer.drain(); at += kUuLineBytes) {
			appendUuLine(writer.text(), bytes, at, (std::min)(kUuLineBytes, bytes.size() - at));
		}
	}

	static const std::vector<OptDef> kUuencodeOptions = {
		{ 'm', 'm', "base64", OptArg::None },
	};

	static int builtin_uuencode(Executor& exec, const std::vector<std::string>& args) {
		OptScanResult scan;
		if (!scanOptions("uuencode", args, kUuencodeOptions, scan)) return 1;

		const bool base64 = scan.has('m');
		const std::vector<std::string>& operands = scan.operands;
		if (operands.empty() || operands.size() > 2) {
			perr("uuencode", "usage: uuencode [-m] [INFILE] STORED_NAME");
			return 1;
		}

		std::vector<unsigned char> bytes;
		const std::string input = operands.size() == 2 ? operands[0] : "-";
		if (!readInputBytes(exec, "uuencode", input, bytes)) return 1;

		const std::string& name = operands.back();
		std::fprintf(cmdOut(), "begin%s 644 %s\n", base64 ? "-base64" : "", name.c_str());
		if (base64) {
			writeWrapped(base64Encode(bytes), kUuBase64Wrap);
			std::fprintf(cmdOut(), "====\n");
			std::fflush(cmdOut());
			return 0;
		}

		uuEncodeBytes(bytes);
		std::fprintf(cmdOut(), "`\nend\n");
		std::fflush(cmdOut());
		return 0;
	}

	static unsigned uuValue(char c) {
		return static_cast<unsigned>(c - ' ') & 0x3F;
	}

	static void uuDecodeLine(const std::string& line, std::vector<unsigned char>& out) {
		if (line.empty()) return;

		const std::size_t length = uuValue(line[0]);
		std::size_t produced = 0;
		for (std::size_t k = 1; k < line.size() && produced < length; k += 4) {
			unsigned quad[4] = { 0, 0, 0, 0 };
			for (std::size_t q = 0; q < 4; ++q) {
				if (k + q < line.size()) quad[q] = uuValue(line[k + q]);
			}

			const unsigned char decoded[3] = {
				static_cast<unsigned char>((quad[0] << 2) | (quad[1] >> 4)),
				static_cast<unsigned char>((quad[1] << 4) | (quad[2] >> 2)),
				static_cast<unsigned char>((quad[2] << 6) | quad[3]),
			};
			for (std::size_t b = 0; b < 3 && produced < length; ++b, ++produced) {
				out.push_back(decoded[b]);
			}
		}
	}

	static bool parseUuHeader(const std::string& line, bool& base64, std::string& name) {
		const bool traditional = line.compare(0, 6, "begin ") == 0;
		base64 = line.compare(0, 13, "begin-base64 ") == 0;
		if (!traditional && !base64) return false;

		const std::size_t mode_start = line.find(' ');
		const std::size_t name_start = line.find(' ', mode_start + 1);
		if (name_start == std::string::npos) return false;

		name = line.substr(name_start + 1);
		return !name.empty();
	}

	static bool decodeUuBody(const std::vector<std::string>& lines, std::size_t first, bool base64,
	                         std::vector<unsigned char>& out) {
		std::string encoded;
		for (std::size_t i = first; i < lines.size(); ++i) {
			const std::string& line = lines[i];
			if (base64 && line == "====") break;
			if (!base64 && line == "end") break;
			if (base64) encoded += line;
			else        uuDecodeLine(line, out);
		}

		if (!base64) return true;

		bool ok = false;
		out = base64Decode(encoded, ok);
		return ok;
	}

	static bool writeDecodedFile(Executor& exec, const std::string& target,
	                             const std::vector<unsigned char>& data) {
		if (target == "-" || target == "/dev/stdout") {
			std::fwrite(data.data(), 1, data.size(), cmdOut());
			std::fflush(cmdOut());
			return true;
		}

		std::FILE* out = fopenNative(exec, target, "wb");
		if (out == nullptr) {
			perr("uudecode", target + ": " + std::strerror(errno));
			return false;
		}

		std::fwrite(data.data(), 1, data.size(), out);
		std::fclose(out);
		return true;
	}

	static int builtin_uudecode(Executor& exec, const std::vector<std::string>& args) {
		std::string output;
		std::string input = "-";
		for (std::size_t i = 0; i < args.size(); ++i) {
			if (args[i] == "-o" && i + 1 < args.size()) output = args[++i];
			else                                        input = args[i];
		}

		std::vector<std::string> lines;
		if (!readAllLines(exec, input, lines)) {
			perr("uudecode", input + ": " + std::strerror(errno));
			return 1;
		}

		for (std::size_t i = 0; i < lines.size(); ++i) {
			bool base64 = false;
			std::string name;
			if (!parseUuHeader(lines[i], base64, name)) continue;

			std::vector<unsigned char> data;
			if (!decodeUuBody(lines, i + 1, base64, data)) {
				perr("uudecode", "invalid input");
				return 1;
			}

			return writeDecodedFile(exec, output.empty() ? name : output, data) ? 0 : 1;
		}

		perr("uudecode", "no 'begin' line");
		return 1;
	}

	void registerEncodingBuiltins(Executor& exec) {
		exec.registerBuiltin("xxd",      builtin_xxd);
		exec.registerBuiltin("base64",   builtin_base64);
		exec.registerBuiltin("base32",   builtin_base32);
		exec.registerBuiltin("uuencode", builtin_uuencode);
		exec.registerBuiltin("uudecode", builtin_uudecode);
	}

}  // namespace wbsh
