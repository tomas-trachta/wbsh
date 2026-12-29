/**
 * @file coreutils_dump.cpp
 * @brief Byte dumps: od (POSIX / GNU types) and hexdump / hd (the BSD
 *        canned formats, and `-e` / `-f` format strings).
 *
 * Input is streamed row by row across every named file, so `-N` on an
 * endless source such as /dev/urandom stops when it should.
 */

#include "coreutils_internal.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "blockwriter.h"
#include "commandio.h"
#include "executor.h"
#include "hexdump_format.h"
#include "optscan.h"

namespace wbsh {

	namespace dump_detail {

		enum class OdKind {
			Named,
			Char,
			Signed,
			Unsigned,
			Octal,
			Hex,
			Float,
		};

		struct OdType {
			OdKind kind = OdKind::Octal;
			std::size_t size = 2;
			bool show_text = false;
			int width = 6;
		};

		struct DumpOptions {
			char radix = 'o';
			unsigned long long skip = 0;
			unsigned long long limit = ~0ULL;
			bool all_rows = false;
			std::size_t row_bytes = 16;
			std::vector<OdType> types;
			std::vector<char> hex_formats;
			std::vector<std::string> format_strings;
			bool custom_format = false;
			std::vector<std::string> files;
		};

		struct DumpInput {
			Executor* exec = nullptr;
			std::vector<std::string> files;
			std::size_t next_file = 0;
			std::FILE* current = nullptr;
			/// A read may have to wait for a writer.
			bool stalls = true;
			unsigned long long remaining = ~0ULL;
			bool failed = false;
			/// Written out before an error is reported.
			BlockWriter* output = nullptr;
		};

		struct FormatRun {
			std::vector<unsigned char> block;
			std::vector<unsigned char> previous;
			unsigned long long address = 0;
			bool have_previous = false;
			bool squeezing = false;
		};

	}  // namespace dump_detail

	using dump_detail::DumpInput;
	using dump_detail::DumpOptions;
	using dump_detail::FormatRun;
	using dump_detail::OdKind;
	using dump_detail::OdType;

	static const char* const kNamedChars[] = {
		"nul", "soh", "stx", "etx", "eot", "enq", "ack", "bel",
		"bs",  "ht",  "nl",  "vt",  "ff",  "cr",  "so",  "si",
		"dle", "dc1", "dc2", "dc3", "dc4", "nak", "syn", "etb",
		"can", "em",  "sub", "esc", "fs",  "gs",  "rs",  "us",
	};

	static void closeCurrent(DumpInput& input) {
		if (input.current != nullptr && input.current != cmdIn()) std::fclose(input.current);
		input.current = nullptr;
		input.stalls = true;
	}

	static bool openNextFile(DumpInput& input, const char* cmd) {
		while (input.next_file < input.files.size()) {
			const std::string& name = input.files[input.next_file++];
			input.current = name == "-" ? cmdIn() : fopenNative(*input.exec, name, "rb");
			if (input.current != nullptr) {
				input.stalls = !isDiskStream(input.current);
				return true;
			}

			const std::string reason = std::strerror(errno);
			if (input.output != nullptr) input.output->flush();
			perr(cmd, name + ": " + reason);
			input.failed = true;
		}

		return false;
	}

	static std::size_t readInput(DumpInput& input, unsigned char* buffer, std::size_t wanted,
	                             const char* cmd) {
		if (wanted > input.remaining) wanted = static_cast<std::size_t>(input.remaining);
		std::size_t total = 0;
		while (total < wanted) {
			if (input.current == nullptr && !openNextFile(input, cmd)) break;

			const std::size_t got = readBlock(buffer + total, wanted - total, input.current);
			total += got;
			if (got == 0) closeCurrent(input);
		}

		input.remaining -= total;
		return total;
	}

	static void skipInput(DumpInput& input, unsigned long long count, const char* cmd) {
		std::vector<unsigned char> chunk(64 * 1024);
		const unsigned long long saved_limit = input.remaining;
		input.remaining = ~0ULL;
		while (count > 0) {
			const std::size_t want = count < chunk.size() ? static_cast<std::size_t>(count)
				: chunk.size();
			const std::size_t got = readInput(input, chunk.data(), want, cmd);
			if (got == 0) break;
			count -= got;
		}

		input.remaining = saved_limit;
	}

	static int odNaturalWidth(OdKind kind, std::size_t size) {
		static const int kOctal[]    = { 3, 6, 11, 22 };
		static const int kUnsigned[] = { 3, 5, 10, 20 };
		static const int kSigned[]   = { 4, 6, 11, 20 };
		const std::size_t index = size == 1 ? 0 : size == 2 ? 1 : size == 4 ? 2 : 3;
		switch (kind) {
		case OdKind::Named:
		case OdKind::Char:     return 3;
		case OdKind::Octal:    return kOctal[index];
		case OdKind::Unsigned: return kUnsigned[index];
		case OdKind::Signed:   return kSigned[index];
		case OdKind::Hex:      return static_cast<int>(size * 2);
		case OdKind::Float:    return size == 4 ? 14 : 23;
		default:               return 3;
		}
	}

	static bool parseOdSize(const std::string& spec, std::size_t& at, OdKind kind,
	                        std::size_t& size) {
		const bool is_float = kind == OdKind::Float;
		size = is_float ? 8 : 4;
		if (at >= spec.size()) return true;

		const char letter = spec[at];
		if (letter >= '0' && letter <= '9') size = 0;
		while (at < spec.size() && spec[at] >= '0' && spec[at] <= '9') {
			size = size * 10 + static_cast<std::size_t>(spec[at++] - '0');
		}

		const char* integer_letter = is_float ? nullptr : std::strchr("CSIL", letter);
		const char* float_letter = is_float ? std::strchr("FDL", letter) : nullptr;
		if (integer_letter != nullptr && letter != '\0') {
			static const std::size_t kIntegerSizes[] = { 1, 2, 4, 8 };
			size = kIntegerSizes[integer_letter - "CSIL"];
			++at;
		}

		if (float_letter != nullptr && letter != '\0') {
			size = letter == 'F' ? 4 : 8;
			++at;
		}

		if (is_float) return size == 4 || size == 8;
		return size == 1 || size == 2 || size == 4 || size == 8;
	}

	static bool odKindForLetter(char letter, OdKind& kind) {
		switch (letter) {
		case 'a': kind = OdKind::Named;    return true;
		case 'c': kind = OdKind::Char;     return true;
		case 'd': kind = OdKind::Signed;   return true;
		case 'u': kind = OdKind::Unsigned; return true;
		case 'o': kind = OdKind::Octal;    return true;
		case 'x': kind = OdKind::Hex;      return true;
		case 'f': kind = OdKind::Float;    return true;
		default:  return false;
		}
	}

	static bool parseOdTypeSpec(const std::string& spec, std::vector<OdType>& types) {
		std::size_t at = 0;
		while (at < spec.size()) {
			OdType type;
			if (!odKindForLetter(spec[at++], type.kind)) return false;

			const bool textual = type.kind == OdKind::Named || type.kind == OdKind::Char;
			type.size = 1;
			if (!textual && !parseOdSize(spec, at, type.kind, type.size)) return false;
			if (at < spec.size() && spec[at] == 'z') {
				type.show_text = true;
				++at;
			}

			type.width = odNaturalWidth(type.kind, type.size);
			types.push_back(type);
		}

		return !spec.empty();
	}

	static bool traditionalOdType(char flag, std::string& spec) {
		switch (flag) {
		case 'a': spec = "a";  return true;
		case 'b': spec = "o1"; return true;
		case 'c': spec = "c";  return true;
		case 'd': spec = "u2"; return true;
		case 'D': spec = "u4"; return true;
		case 'f': spec = "f4"; return true;
		case 'F': spec = "f8"; return true;
		case 'i': spec = "d2"; return true;
		case 's': spec = "d2"; return true;
		case 'I': spec = "d8"; return true;
		case 'l': spec = "d4"; return true;
		case 'L': spec = "d8"; return true;
		case 'o': spec = "o2"; return true;
		case 'O': spec = "o4"; return true;
		case 'x': spec = "x2"; return true;
		case 'h': spec = "x2"; return true;
		case 'X': spec = "x4"; return true;
		default:  return false;
		}
	}

	static bool takeDumpValue(const std::vector<std::string>& args, std::size_t& i, char flag,
	                          std::string& value) {
		const std::string& arg = args[i];
		if (arg.size() < 2 || arg[0] != '-' || arg[1] != flag) return false;
		if (arg.size() > 2) {
			value = arg.substr(2);
			return true;
		}

		if (i + 1 >= args.size()) return false;
		value = args[++i];
		return true;
	}

	static bool applyOdValueOption(const std::vector<std::string>& args, std::size_t& i,
	                               DumpOptions& options, bool& valid) {
		std::string value;
		if (takeDumpValue(args, i, 'A', value)) {
			options.radix = value.empty() ? 'o' : value[0];
			valid = std::strchr("doxn", options.radix) != nullptr;
			return true;
		}

		if (takeDumpValue(args, i, 't', value)) {
			valid = parseOdTypeSpec(value, options.types);
			return true;
		}

		if (takeDumpValue(args, i, 'j', value)) {
			valid = parseByteSize(value, options.skip);
			return true;
		}

		if (!takeDumpValue(args, i, 'N', value)) return false;
		valid = parseByteSize(value, options.limit);
		return true;
	}

	static bool applyOdWidth(const std::string& arg, DumpOptions& options) {
		if (arg == "-w") {
			options.row_bytes = 32;
			return true;
		}

		unsigned long long width = 0;
		if (!parseByteSize(arg.substr(2), width) || width == 0) return false;
		options.row_bytes = static_cast<std::size_t>(width);
		return true;
	}

	static bool applyOdFlags(const std::string& arg, DumpOptions& options) {
		if (arg.compare(0, 2, "-w") == 0) return applyOdWidth(arg, options);
		for (std::size_t k = 1; k < arg.size(); ++k) {
			std::string spec;
			if (arg[k] == 'v') {
				options.all_rows = true;
				continue;
			}

			if (!traditionalOdType(arg[k], spec)) return false;
			parseOdTypeSpec(spec, options.types);
		}

		return true;
	}

	static bool parseOdArgs(const std::vector<std::string>& args, DumpOptions& options) {
		for (std::size_t i = 0; i < args.size(); ++i) {
			const std::string& arg = args[i];
			if (arg.size() < 2 || arg[0] != '-') {
				options.files.push_back(arg);
				continue;
			}

			bool valid = true;
			if (applyOdValueOption(args, i, options, valid)) {
				if (valid) continue;
				perr("od", "invalid argument '" + arg + "'");
				return false;
			}

			if (arg == "--") continue;
			if (applyOdFlags(arg, options)) continue;
			perr("od", "unknown option: " + arg);
			return false;
		}

		if (options.types.empty()) parseOdTypeSpec("o2", options.types);
		if (options.files.empty()) options.files.push_back("-");
		return true;
	}

	static std::string odAddress(unsigned long long offset, char radix) {
		std::string text;
		switch (radix) {
		case 'd': appendInBase(text, offset, 10, 7); break;
		case 'x': appendInBase(text, offset, 16, 6); break;
		case 'n': break;
		default:  appendInBase(text, offset, 8, 7);  break;
		}

		return text;
	}

	static long long signExtend(unsigned long long value, std::size_t size) {
		if (size >= 8) return static_cast<long long>(value);
		const unsigned long long sign = 1ULL << (size * 8 - 1);
		if ((value & sign) == 0) return static_cast<long long>(value);
		return static_cast<long long>(value | ~((sign << 1) - 1));
	}

	static std::string odCharCell(unsigned char byte) {
		switch (byte) {
		case '\0': return "\\0";
		case '\a': return "\\a";
		case '\b': return "\\b";
		case '\t': return "\\t";
		case '\n': return "\\n";
		case '\v': return "\\v";
		case '\f': return "\\f";
		case '\r': return "\\r";
		default:   break;
		}

		char text[8];
		if (byte >= 32 && byte < 127) std::snprintf(text, sizeof(text), "%c", byte);
		else                          std::snprintf(text, sizeof(text), "%03o", byte);
		return text;
	}

	static std::string odNamedCell(unsigned char byte) {
		const unsigned char low = byte & 0x7F;
		if (low < 32)   return kNamedChars[low];
		if (low == 32)  return "sp";
		if (low == 127) return "del";
		return std::string(1, static_cast<char>(low));
	}

	typedef std::array<std::string, 256> ByteCells;

	static ByteCells buildByteCells(std::string (*cell)(unsigned char)) {
		ByteCells cells;
		for (int byte = 0; byte < 256; ++byte) cells[byte] = cell(static_cast<unsigned char>(byte));
		return cells;
	}

	static const std::string& cachedCharCell(unsigned char byte) {
		static const ByteCells cells = buildByteCells(odCharCell);
		return cells[byte];
	}

	static const std::string& cachedNamedCell(unsigned char byte) {
		static const ByteCells cells = buildByteCells(odNamedCell);
		return cells[byte];
	}

	static std::string odFloatCell(const OdType& type, const unsigned char* bytes) {
		char text[64];
		std::snprintf(text, sizeof(text), type.size == 4 ? "%.7e" : "%.16e",
			loadFloat(bytes, type.size));
		return text;
	}

	static std::string odSignedCell(const OdType& type, const unsigned char* bytes) {
		std::string text;
		appendDecimal(text, signExtend(loadLittleEndian(bytes, type.size), type.size));
		return text;
	}

	static void appendOdCell(std::string& out, const OdType& type, const unsigned char* bytes,
	                         std::size_t width) {
		const std::size_t natural = static_cast<std::size_t>(type.width);
		switch (type.kind) {
		case OdKind::Char:
			appendPadded(out, cachedCharCell(bytes[0]), width);
			break;
		case OdKind::Named:
			appendPadded(out, cachedNamedCell(bytes[0]), width);
			break;
		case OdKind::Octal:
		case OdKind::Hex:
			if (width > natural) out.append(width - natural, ' ');
			appendInBase(out, loadLittleEndian(bytes, type.size),
				type.kind == OdKind::Hex ? 16 : 8, natural);
			break;
		case OdKind::Unsigned:
			appendInBase(out, loadLittleEndian(bytes, type.size), 10, width, ' ');
			break;
		case OdKind::Signed:
			appendPadded(out, odSignedCell(type, bytes), width);
			break;
		case OdKind::Float:
			appendPadded(out, odFloatCell(type, bytes), width);
			break;
		default:
			break;
		}
	}

	static int odFieldWidth(const OdType& type, const std::vector<OdType>& types) {
		if (types.size() == 1) return type.width;

		std::size_t per_byte = 1;
		for (const OdType& other : types) {
			const std::size_t needed = (static_cast<std::size_t>(other.width) + other.size)
				/ other.size;
			per_byte = (std::max)(per_byte, needed);
		}

		return static_cast<int>(type.size * per_byte - 1);
	}

	static std::string odTextColumn(const unsigned char* row, std::size_t got) {
		std::string text = "  >";
		for (std::size_t k = 0; k < got; ++k) {
			text.push_back(row[k] >= 32 && row[k] < 127 ? static_cast<char>(row[k]) : '.');
		}

		return text + "<";
	}

	static void appendOdTypeLine(std::string& line, const OdType& type, const DumpOptions& options,
	                             const std::vector<unsigned char>& row, std::size_t got) {
		const std::size_t width = static_cast<std::size_t>(odFieldWidth(type, options.types));
		for (std::size_t at = 0; at < got; at += type.size) {
			line.push_back(' ');
			appendOdCell(line, type, row.data() + at, width);
		}

		if (type.show_text) {
			const std::size_t full = options.row_bytes / type.size;
			const std::size_t shown = (got + type.size - 1) / type.size;
			line.append((full - shown) * (width + 1), ' ');
			line += odTextColumn(row.data(), got);
		}

		line.push_back('\n');
	}

	static void appendOdRow(std::string& out, const DumpOptions& options, unsigned long long offset,
	                        const std::vector<unsigned char>& row, std::size_t got) {
		const std::string address = odAddress(offset, options.radix);
		for (std::size_t k = 0; k < options.types.size(); ++k) {
			if (k == 0) out += address;
			else        out.append(address.size(), ' ');
			appendOdTypeLine(out, options.types[k], options, row, got);
		}
	}

	static std::size_t largestTypeSize(const std::vector<OdType>& types) {
		std::size_t largest = 1;
		for (const OdType& type : types) largest = (std::max)(largest, type.size);
		return largest;
	}

	static int builtin_od(Executor& exec, const std::vector<std::string>& args) {
		DumpOptions options;
		if (!parseOdArgs(args, options)) return 1;

		DumpInput input;
		input.exec = &exec;
		input.files = options.files;
		skipInput(input, options.skip, "od");
		input.remaining = options.limit;

		const std::size_t element = largestTypeSize(options.types);
		std::vector<unsigned char> row(options.row_bytes + element, 0);
		std::vector<unsigned char> previous;
		unsigned long long offset = options.skip;
		bool squeezing = false;
		BlockWriter writer(cmdOut());
		input.output = &writer;
		for (;;) {
			if (input.stalls) writer.flush();
			std::fill(row.begin(), row.end(), 0);
			const std::size_t got = readInput(input, row.data(), options.row_bytes, "od");
			if (got == 0 || stdoutFailed()) break;

			const auto end = row.begin() + static_cast<std::ptrdiff_t>(got);
			const bool full_row = got == options.row_bytes;
			const bool repeat = !options.all_rows && full_row
				&& std::equal(row.begin(), end, previous.begin(), previous.end());
			if (repeat && !squeezing) writer.text() += "*\n";
			squeezing = repeat;
			if (!repeat) appendOdRow(writer.text(), options, offset, row, got);

			previous.assign(row.begin(), end);
			offset += got;
			writer.drain();
		}

		closeCurrent(input);
		if (options.radix != 'n') writer.text() += odAddress(offset, options.radix) + "\n";
		writer.flush();
		std::fflush(cmdOut());
		return input.failed ? 1 : 0;
	}

	static void appendCanonicalLine(std::string& line, const unsigned char* row, std::size_t got,
	                                unsigned long long offset) {
		appendInBase(line, offset, 16, 8);
		line.push_back(' ');
		for (std::size_t k = 0; k < 16; ++k) {
			if (k == 8) line.push_back(' ');
			line.push_back(' ');
			if (k < got) appendInBase(line, row[k], 16, 2);
			else         line += "  ";
		}

		line += "  |";
		for (std::size_t k = 0; k < got; ++k) {
			line.push_back(row[k] >= 32 && row[k] < 127 ? static_cast<char>(row[k]) : '.');
		}

		line.push_back('|');
	}

	static void appendWordCell(std::string& line, char format, unsigned word) {
		switch (format) {
		case 'd':
			line += "  ";
			appendInBase(line, word, 10, 5);
			break;
		case 'o':
			line.push_back(' ');
			appendInBase(line, word, 8, 6);
			break;
		case 'x':
			line += "   ";
			appendInBase(line, word, 16, 4);
			break;
		default:
			appendInBase(line, word, 16, 4);
			break;
		}

		line.push_back(' ');
	}

	static void appendByteCell(std::string& line, char format, unsigned char byte) {
		if (format == 'c') appendPadded(line, cachedCharCell(byte), 3);
		else               appendInBase(line, byte, 8, 3);
		line.push_back(' ');
	}

	// As util-linux does, a short last line is padded out to the width of a
	// full one, which ends without the blank behind its last cell.
	static void appendHexdumpLine(std::string& line, char format, const unsigned char* row,
	                              std::size_t got, unsigned long long offset) {
		if (format == 'C') {
			appendCanonicalLine(line, row, got, offset);
			return;
		}

		appendInBase(line, offset, 16, 7);
		line.push_back(' ');
		const std::size_t start = line.size();
		const bool bytewise = format == 'b' || format == 'c';
		const std::size_t cell_bytes = bytewise ? 1 : 2;
		std::size_t cell_width = 0;
		for (std::size_t at = 0; at < got; at += cell_bytes) {
			const unsigned high = at + 1 < got ? row[at + 1] : 0;
			if (bytewise) appendByteCell(line, format, row[at]);
			else          appendWordCell(line, format, row[at] | (high << 8));
			if (at == 0) cell_width = line.size() - start;
		}

		line.resize(start + 16 / cell_bytes * cell_width - 1, ' ');
	}

	static const std::vector<OptDef> kHexdumpOptionDefs = {
		{ 'b', 'b', "one-byte-octal",    OptArg::None },
		{ 'c', 'c', "one-byte-char",     OptArg::None },
		{ 'C', 'C', "canonical",         OptArg::None },
		{ 'd', 'd', "two-bytes-decimal", OptArg::None },
		{ 'o', 'o', "two-bytes-octal",   OptArg::None },
		{ 'x', 'x', "two-bytes-hex",     OptArg::None },
		{ 'e', 'e', "format",            OptArg::Required },
		{ 'f', 'f', "format-file",       OptArg::Required },
		{ 'n', 'n', "length",            OptArg::Required },
		{ 's', 's', "skip",              OptArg::Required },
		{ 'v', 'v', "no-squeezing",      OptArg::None },
	};

	static std::vector<std::string> cannedFormatStrings(char flag) {
		static const char kEnd[] = "\"%07.7_Ax\n\"";
		switch (flag) {
		case 'b': return { kEnd, "\"%07.7_ax \" 16/1 \"%03o \" \"\\n\"" };
		case 'c': return { kEnd, "\"%07.7_ax \" 16/1 \"%3_c \" \"\\n\"" };
		case 'd': return { kEnd, "\"%07.7_ax \" 8/2 \"  %05u \" \"\\n\"" };
		case 'o': return { kEnd, "\"%07.7_ax \" 8/2 \" %06o \" \"\\n\"" };
		case 'x': return { kEnd, "\"%07.7_ax \" 8/2 \"   %04x \" \"\\n\"" };
		case 'C':
			return {
				"\"%08.8_Ax\n\"",
				"\"%08.8_ax  \" 8/1 \"%02x \" \"  \" 8/1 \"%02x \" ",
				"\"  |\" 16/1 \"%_p\" \"|\\n\"",
			};
		default:  return { kEnd, "\"%07.7_ax \" 8/2 \"%04x \" \"\\n\"" };
		}
	}

	static void addCannedFormat(char flag, DumpOptions& options) {
		const std::vector<std::string> strings = cannedFormatStrings(flag);
		options.hex_formats.push_back(flag);
		options.format_strings.insert(options.format_strings.end(), strings.begin(), strings.end());
	}

	static bool addFormatFile(Executor& exec, const std::string& path, DumpOptions& options) {
		std::vector<std::string> lines;
		if (!readAllLines(exec, path, lines)) {
			perr("hexdump", path + ": " + std::strerror(errno));
			return false;
		}

		for (const std::string& line : lines) {
			const std::size_t start = line.find_first_not_of(" \t\r\v\f");
			if (start == std::string::npos || line[start] == '#') continue;
			options.format_strings.push_back(line.substr(start));
		}

		return true;
	}

	static bool applyHexdumpHit(Executor& exec, const OptHit& hit, DumpOptions& options) {
		switch (hit.id) {
		case 'v':
			options.all_rows = true;
			return true;
		case 'n':
			return parseByteSize(hit.value, options.limit);
		case 's':
			return parseByteSize(hit.value, options.skip);
		case 'e':
			options.custom_format = true;
			options.format_strings.push_back(hit.value);
			return true;
		case 'f':
			options.custom_format = true;
			return addFormatFile(exec, hit.value, options);
		default:
			addCannedFormat(static_cast<char>(hit.id), options);
			return true;
		}
	}

	static bool parseHexdumpArgs(Executor& exec, const std::vector<std::string>& args,
	                             DumpOptions& options) {
		OptScanResult scan;
		if (!scanOptions("hexdump", args, kHexdumpOptionDefs, scan)) return false;

		for (const OptHit& hit : scan.hits) {
			if (!applyHexdumpHit(exec, hit, options)) return false;
		}

		options.files = scan.operands;
		if (options.hex_formats.empty()) options.hex_formats.push_back('h');
		if (options.files.empty()) options.files.push_back("-");
		return true;
	}

	static int runHexdump(Executor& exec, DumpOptions& options) {
		DumpInput input;
		input.exec = &exec;
		input.files = options.files;
		skipInput(input, options.skip, "hexdump");
		input.remaining = options.limit;

		std::vector<unsigned char> row(16, 0);
		std::vector<unsigned char> previous;
		unsigned long long offset = options.skip;
		bool squeezing = false;
		BlockWriter writer(cmdOut());
		input.output = &writer;
		for (;;) {
			if (input.stalls) writer.flush();
			const std::size_t got = readInput(input, row.data(), row.size(), "hexdump");
			if (got == 0 || stdoutFailed()) break;

			const bool repeat = !options.all_rows && got == row.size() && row == previous;
			if (repeat && !squeezing) writer.text() += "*\n";
			squeezing = repeat;
			for (const char format : options.hex_formats) {
				if (repeat) break;
				appendHexdumpLine(writer.text(), format, row.data(), got, offset);
				writer.text().push_back('\n');
			}

			previous.assign(row.begin(), row.begin() + static_cast<std::ptrdiff_t>(got));
			offset += got;
			writer.drain();
		}

		closeCurrent(input);
		appendInBase(writer.text(), offset, 16, options.hex_formats[0] == 'C' ? 8 : 7);
		writer.text().push_back('\n');
		writer.flush();
		std::fflush(cmdOut());
		return input.failed ? 1 : 0;
	}

	static bool buildFormatProgram(const DumpOptions& options, HexdumpProgram& program) {
		for (const std::string& text : options.format_strings) {
			std::string error;
			if (addHexdumpFormat(program, text, error)) continue;

			perr("hexdump", error);
			return false;
		}

		finishHexdumpProgram(program);
		return true;
	}

	static bool squeezedBlock(FormatRun& run, bool all_rows) {
		const bool repeat = !all_rows && run.have_previous && run.block == run.previous;
		if (repeat && !run.squeezing) std::fputs("*\n", cmdOut());
		run.squeezing = repeat;
		return repeat;
	}

	static void printFormattedBlock(const HexdumpProgram& program, const HexdumpBlock& block) {
		std::string text;
		renderHexdumpBlock(program, block, text);
		std::fwrite(text.data(), 1, text.size(), cmdOut());
	}

	// A short final block is zero-padded and never squeezed; returns the
	// offset just past the data.
	static unsigned long long dumpFormattedBlocks(DumpInput& input, const DumpOptions& options,
	                                              const HexdumpProgram& program) {
		FormatRun run;
		run.block.assign(program.block_size, 0);
		run.address = options.skip;
		while (program.block_size > 0 && !stdoutFailed()) {
			std::fill(run.block.begin(), run.block.end(), 0);
			const std::size_t got = readInput(input, run.block.data(), run.block.size(), "hexdump");
			if (got == 0) break;

			HexdumpBlock block;
			block.data = run.block.data();
			block.address = run.address;
			block.data_end = run.address + got;
			block.final = got < run.block.size();
			const bool shown = block.final || !squeezedBlock(run, options.all_rows);
			if (shown) printFormattedBlock(program, block);

			run.address += got;
			run.previous = run.block;
			run.have_previous = true;
			if (block.final) break;
		}

		return run.address;
	}

	static int runFormatProgram(Executor& exec, const DumpOptions& options) {
		HexdumpProgram program;
		if (!buildFormatProgram(options, program)) return 1;

		DumpInput input;
		input.exec = &exec;
		input.files = options.files;
		skipInput(input, options.skip, "hexdump");
		input.remaining = options.limit;
		const unsigned long long end = dumpFormattedBlocks(input, options, program);
		closeCurrent(input);

		std::string text;
		if (end != 0) renderHexdumpEnd(program, end, text);
		std::fwrite(text.data(), 1, text.size(), cmdOut());
		std::fflush(cmdOut());
		return input.failed ? 1 : 0;
	}

	static int builtin_hexdump(Executor& exec, const std::vector<std::string>& args) {
		DumpOptions options;
		if (!parseHexdumpArgs(exec, args, options)) {
			perr("hexdump", "usage: hexdump [-bcCdovx] [-e FORMAT] [-f FILE] [-n LENGTH] "
				"[-s OFFSET] [FILE]...");
			return 1;
		}

		if (options.custom_format) return runFormatProgram(exec, options);
		return runHexdump(exec, options);
	}

	static int builtin_hd(Executor& exec, const std::vector<std::string>& args) {
		std::vector<std::string> canonical = { "-C" };
		canonical.insert(canonical.end(), args.begin(), args.end());
		return builtin_hexdump(exec, canonical);
	}

	void registerDumpBuiltins(Executor& exec) {
		exec.registerBuiltin("od",      builtin_od);
		exec.registerBuiltin("hexdump", builtin_hexdump);
		exec.registerBuiltin("hd",      builtin_hd);
	}

}  // namespace wbsh
