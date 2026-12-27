/**
 * @file coreutils_tar.cpp
 * @brief tar: create, extract and list ustar archives, compressed with
 *        any codec the bundled tools know.
 *
 * Reading auto-detects gzip, bzip2, xz, lzma, lzop and compress; writing
 * uses the codec named by -z / -j / -J / --lzma / --lzop / -a, any of them
 * but compress. Long names are written as GNU 'L' records; pax 'x' headers
 * and base-256 sizes are understood on read.
 * Members are refused when they would land outside the target directory.
 * Archives stream in both directions: one member at a time, never the
 * whole archive in memory.
 */

#include "coreutils_internal.h"

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  define NOMINMAX
#  include <windows.h>
#  include <io.h>
#endif /* _WIN32 */

#include <algorithm>
#include <chrono>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

#include "archivepath.h"
#include "bytestream.h"
#include "codecs.h"
#include "commandio.h"
#include "executor.h"
#include "filemode.h"
#include "fnmatch.h"
#include "interrupt.h"
#include "numparse.h"
#include "pathconv.h"

namespace wbsh {

	namespace fs = std::filesystem;

	namespace tar_detail {

		enum class TarMode {
			None,
			Create,
			Extract,
			List,
		};

		struct TarOptions {
			TarMode mode = TarMode::None;
			std::string archive = "-";
			std::string directory;
			Codec codec = Codec::None;
			bool codec_forced = false;
			bool auto_compress = false;
			int verbose = 0;
			bool to_stdout = false;
			bool keep_old = false;
			bool no_mtime = false;
			bool dereference = false;
			bool absolute = false;
			int strip = 0;
			std::vector<std::string> excludes;
			std::vector<std::string> members;
			std::vector<std::string> list_files;
		};

		struct TarEntry {
			std::string name;
			std::string link;
			char type = '0';
			std::uint64_t size = 0;
			std::int64_t mtime = 0;
			unsigned mode = 0644;
			std::string owner = "root";
			std::string group = "root";
		};

		struct TarWriter {
			ByteSink* sink = nullptr;
			bool failed = false;
		};

		struct PendingNames {
			std::string long_name;
			std::string long_link;
			std::string pax_path;
			std::string pax_link;
			std::uint64_t pax_size = 0;
			bool has_pax_size = false;
		};

		struct ExtractState {
			std::vector<std::pair<fs::path, std::int64_t>> directory_times;
			std::vector<std::pair<fs::path, TarEntry>> deferred_links;
			bool warned_absolute = false;
			int failures = 0;
		};

	}  // namespace tar_detail

	using tar_detail::ExtractState;
	using tar_detail::PendingNames;
	using tar_detail::TarEntry;
	using tar_detail::TarMode;
	using tar_detail::TarOptions;
	using tar_detail::TarWriter;

	static const std::size_t kBlock = 512;
	static const std::int64_t kFileTimeEpochOffset = 11644473600LL;

	// ustar header field offsets and widths (POSIX.1-1988).
	static const std::size_t kNameOffset     = 0;
	static const std::size_t kNameWidth      = 100;
	static const std::size_t kModeOffset     = 100;
	static const std::size_t kUidOffset      = 108;
	static const std::size_t kGidOffset      = 116;
	static const std::size_t kSizeOffset     = 124;
	static const std::size_t kMtimeOffset    = 136;
	static const std::size_t kChecksumOffset = 148;
	static const std::size_t kTypeOffset     = 156;
	static const std::size_t kLinkOffset     = 157;
	static const std::size_t kMagicOffset    = 257;
	static const std::size_t kOwnerOffset    = 265;
	static const std::size_t kGroupOffset    = 297;
	static const std::size_t kPrefixOffset   = 345;
	static const std::size_t kPrefixWidth    = 155;

	static std::uint64_t paddedSize(std::uint64_t size) {
		return (size + kBlock - 1) / kBlock * kBlock;
	}

	static bool takeTarValue(const std::vector<std::string>& args, std::size_t& i,
	                         std::string& value) {
		if (i + 1 >= args.size()) return false;
		value = args[++i];
		return true;
	}

	static bool applyTarModeFlag(char flag, TarOptions& options) {
		switch (flag) {
		case 'c': options.mode = TarMode::Create;  return true;
		case 'x': options.mode = TarMode::Extract; return true;
		case 't': options.mode = TarMode::List;    return true;
		default:  return false;
		}
	}

	static bool applyTarCodecFlag(char flag, TarOptions& options) {
		Codec codec = Codec::None;
		switch (flag) {
		case 'z': codec = Codec::Gzip;     break;
		case 'j': codec = Codec::Bzip2;    break;
		case 'J': codec = Codec::Xz;       break;
		case 'Z': codec = Codec::Compress; break;
		case 'a':
			options.auto_compress = true;
			return true;
		default:
			return false;
		}

		options.codec = codec;
		options.codec_forced = true;
		return true;
	}

	static bool applyTarSimpleFlag(char flag, TarOptions& options) {
		switch (flag) {
		case 'v': ++options.verbose;           return true;
		case 'O': options.to_stdout = true;   return true;
		case 'k': options.keep_old = true;    return true;
		case 'm': options.no_mtime = true;    return true;
		case 'h': options.dereference = true; return true;
		case 'P': options.absolute = true;    return true;
		case 'p':
		case 'o':
		case 'B':
			return true;
		default:
			return applyTarModeFlag(flag, options) || applyTarCodecFlag(flag, options);
		}
	}

	// Value-taking letters in a cluster take the following arguments in
	// order, so `tar -cfT out.tar list` and `tar cvf a.tar dir` both work.
	static bool applyTarCluster(const std::vector<std::string>& args, std::size_t& i,
	                            std::size_t start, TarOptions& options) {
		const std::string cluster = args[i];
		std::size_t value_index = i;
		for (std::size_t k = start; k < cluster.size(); ++k) {
			const char flag = cluster[k];
			if (applyTarSimpleFlag(flag, options)) continue;

			std::string value;
			if (!takeTarValue(args, value_index, value)) return false;
			if (flag == 'f')      options.archive = value;
			else if (flag == 'C') options.directory = value;
			else if (flag == 'T') options.list_files.push_back(value);
			else if (flag == 'X') options.list_files.push_back("\x01" + value);
			else return false;
		}

		i = value_index;
		return true;
	}

	static bool parseStripCount(const std::string& value, TarOptions& options) {
		return parseInt(value, options.strip) && options.strip >= 0;
	}

	static bool applyTarLongValue(const std::string& arg, TarOptions& options) {
		const std::size_t eq = arg.find('=');
		if (eq == std::string::npos) return false;

		const std::string key = arg.substr(0, eq);
		const std::string value = arg.substr(eq + 1);
		if (key == "--file")                options.archive = value;
		else if (key == "--directory")      options.directory = value;
		else if (key == "--exclude")        options.excludes.push_back(value);
		else if (key == "--files-from")     options.list_files.push_back(value);
		else if (key == "--exclude-from")   options.list_files.push_back("\x01" + value);
		else if (key == "--strip-components") return parseStripCount(value, options);
		else return false;
		return true;
	}

	static bool forceTarCodec(Codec codec, TarOptions& options) {
		options.codec = codec;
		options.codec_forced = true;
		return true;
	}

	static bool applyTarLongFlag(const std::string& arg, TarOptions& options) {
		static const struct { const char* name; char flag; } kLongFlags[] = {
			{ "--create", 'c' }, { "--extract", 'x' }, { "--get", 'x' }, { "--list", 't' },
			{ "--gzip", 'z' }, { "--gunzip", 'z' }, { "--bzip2", 'j' }, { "--xz", 'J' },
			{ "--compress", 'Z' }, { "--auto-compress", 'a' }, { "--verbose", 'v' },
			{ "--to-stdout", 'O' }, { "--keep-old-files", 'k' }, { "--touch", 'm' },
			{ "--dereference", 'h' }, { "--absolute-names", 'P' }, { "--no-same-owner", 'o' },
			{ "--same-permissions", 'p' }, { "--preserve-permissions", 'p' },
		};
		for (const auto& entry : kLongFlags) {
			if (arg == entry.name) return applyTarSimpleFlag(entry.flag, options);
		}

		if (arg == "--lzma") return forceTarCodec(Codec::Lzma, options);
		if (arg == "--lzop") return forceTarCodec(Codec::Lzop, options);
		return arg == "--overwrite" || arg == "--no-recursion" || applyTarLongValue(arg, options);
	}

	static bool parseTarArgs(const std::vector<std::string>& args, TarOptions& options) {
		for (std::size_t i = 0; i < args.size(); ++i) {
			const std::string& arg = args[i];
			const bool bundled_first = i == 0 && !arg.empty() && arg[0] != '-';
			if (bundled_first || (arg.size() > 1 && arg[0] == '-' && arg[1] != '-')) {
				if (applyTarCluster(args, i, bundled_first ? 0 : 1, options)) continue;
				perr("tar", "invalid option -- '" + arg + "'");
				return false;
			}

			if (arg.size() > 2 && arg.compare(0, 2, "--") == 0) {
				if (applyTarLongFlag(arg, options)) continue;
				perr("tar", "unrecognized option '" + arg + "'");
				return false;
			}

			if (arg == "--") continue;
			options.members.push_back(arg);
		}

		if (options.mode != TarMode::None) return true;
		perr("tar", "you must specify one of the '-c', '-t', '-x' options");
		return false;
	}

	static bool loadListFiles(Executor& exec, TarOptions& options) {
		for (const std::string& spec : options.list_files) {
			const bool exclude = !spec.empty() && spec[0] == '\x01';
			const std::string file = exclude ? spec.substr(1) : spec;
			std::vector<std::string> lines;
			if (!readAllLines(exec, file, lines)) {
				perr("tar", file + ": " + std::strerror(errno));
				return false;
			}

			for (const std::string& line : lines) {
				if (line.empty()) continue;
				if (exclude) options.excludes.push_back(line);
				else         options.members.push_back(line);
			}
		}

		return true;
	}

	static std::string baseName(const std::string& path) {
		const std::size_t slash = path.find_last_of('/');
		return slash == std::string::npos ? path : path.substr(slash + 1);
	}

	static bool isExcluded(const TarOptions& options, const std::string& name) {
		std::string trimmed = name;
		while (trimmed.size() > 1 && trimmed.back() == '/') trimmed.pop_back();
		for (const std::string& pattern : options.excludes) {
			if (fnmatchFull(pattern, trimmed)) return true;
			if (fnmatchFull(pattern, baseName(trimmed))) return true;
		}

		return false;
	}

	static void putText(std::uint8_t* header, std::size_t offset, std::size_t width,
	                    const std::string& text) {
		std::memcpy(header + offset, text.data(), (std::min)(width, text.size()));
	}

	// Fields too large for octal switch to GNU's base-256 form: the top
	// bit of the first byte set, then the value big-endian.
	static void putNumber(std::uint8_t* header, std::size_t offset, std::size_t width,
	                      std::uint64_t value) {
		const std::uint64_t octal_limit = 1ULL << (3 * (width - 1));
		if (value < octal_limit) {
			char text[32];
			std::snprintf(text, sizeof(text), "%0*llo", static_cast<int>(width - 1), value);
			std::memcpy(header + offset, text, width - 1);
			return;
		}

		header[offset] = 0x80;
		for (std::size_t k = width - 1; k > 0; --k) {
			header[offset + k] = static_cast<std::uint8_t>(value & 0xFF);
			value >>= 8;
		}
	}

	static void putChecksum(std::uint8_t* header) {
		std::memset(header + kChecksumOffset, ' ', 8);
		unsigned sum = 0;
		for (std::size_t k = 0; k < kBlock; ++k) sum += header[k];

		char text[8];
		std::snprintf(text, sizeof(text), "%06o", sum);
		std::memcpy(header + kChecksumOffset, text, 7);
	}

	static bool splitUstarName(const std::string& name, std::string& prefix, std::string& rest) {
		if (name.size() <= kNameWidth) {
			rest = name;
			return true;
		}

		for (std::size_t slash = name.find('/'); slash != std::string::npos;
		     slash = name.find('/', slash + 1)) {
			if (slash > kPrefixWidth) return false;
			if (name.size() - slash - 1 > kNameWidth || slash + 1 == name.size()) continue;
			prefix = name.substr(0, slash);
			rest = name.substr(slash + 1);
			return true;
		}

		return false;
	}

	static void writeBytes(TarWriter& writer, const std::uint8_t* data, std::size_t size) {
		if (!writer.failed && !writer.sink->write(data, size)) writer.failed = true;
	}

	static void writePadding(TarWriter& writer, std::uint64_t size) {
		static const std::uint8_t kZeros[kBlock] = {};
		const std::size_t pad = static_cast<std::size_t>(paddedSize(size) - size);
		if (pad != 0) writeBytes(writer, kZeros, pad);
	}

	static void writeHeader(TarWriter& writer, const TarEntry& entry, const std::string& name) {
		std::uint8_t header[kBlock] = {};
		std::string prefix;
		std::string rest;
		splitUstarName(name, prefix, rest);
		putText(header, kNameOffset, kNameWidth, rest);
		putNumber(header, kModeOffset, 8, entry.mode);
		putNumber(header, kUidOffset, 8, 0);
		putNumber(header, kGidOffset, 8, 0);
		putNumber(header, kSizeOffset, 12, entry.size);
		putNumber(header, kMtimeOffset, 12, static_cast<std::uint64_t>((std::max)(entry.mtime,
			static_cast<std::int64_t>(0))));
		header[kTypeOffset] = static_cast<std::uint8_t>(entry.type);
		putText(header, kLinkOffset, kNameWidth, entry.link);
		putText(header, kMagicOffset, 8, std::string("ustar\0" "00", 8));
		putText(header, kOwnerOffset, 32, entry.owner);
		putText(header, kGroupOffset, 32, entry.group);
		putText(header, kPrefixOffset, kPrefixWidth, prefix);
		putChecksum(header);
		writeBytes(writer, header, kBlock);
	}

	static void writeLongRecord(TarWriter& writer, char type, const std::string& text) {
		TarEntry record;
		record.type = type;
		record.size = text.size() + 1;
		record.mode = 0644;
		writeHeader(writer, record, "././@LongLink");
		writeBytes(writer, reinterpret_cast<const std::uint8_t*>(text.c_str()), text.size() + 1);
		writePadding(writer, text.size() + 1);
	}

	static void writeEntry(TarWriter& writer, const TarEntry& entry) {
		std::string prefix;
		std::string rest;
		if (!splitUstarName(entry.name, prefix, rest)) writeLongRecord(writer, 'L', entry.name);
		if (entry.link.size() > kNameWidth) writeLongRecord(writer, 'K', entry.link);

		std::string stored = entry.name;
		if (!splitUstarName(entry.name, prefix, rest)) stored = entry.name.substr(0, kNameWidth);
		writeHeader(writer, entry, stored);
	}

	static std::int64_t epochOf(fs::file_time_type stamp) {
		const long long seconds = std::chrono::duration_cast<std::chrono::seconds>(
			stamp.time_since_epoch()).count();
		return seconds - kFileTimeEpochOffset;
	}

	static fs::file_time_type fileTimeOf(std::int64_t epoch) {
		const auto since = std::chrono::seconds(epoch + kFileTimeEpochOffset);
		return fs::file_time_type(std::chrono::duration_cast<fs::file_time_type::duration>(since));
	}

	// Windows ignores the read-only attribute of a directory (Explorer uses it
	// to mark customised folders), so an archive does not carry it.
	static unsigned modeFor(const fs::path& path, fs::file_type type) {
		if (type == fs::file_type::symlink) return 0777;
		if (type == fs::file_type::directory) return filePermissions(path, true, false);

		std::error_code ec;
		const fs::perms perms = fs::status(path, ec).permissions();
		const bool read_only = (perms & fs::perms::owner_write) == fs::perms::none;
		return filePermissions(path, false, read_only);
	}

	static void printVerboseName(const TarOptions& options, const std::string& name) {
		std::FILE* stream = options.archive == "-" ? cmdErr() : cmdOut();
		std::fprintf(stream, "%s\n", name.c_str());
	}

	static bool addFileContents(TarWriter& writer, const fs::path& path, std::uint64_t size) {
		std::FILE* in = ::_wfopen(path.c_str(), L"rb");
		if (in == nullptr) return false;

		std::vector<std::uint8_t> chunk(64 * 1024);
		std::uint64_t left = size;
		while (left > 0) {
			const std::size_t want = left < chunk.size() ? static_cast<std::size_t>(left)
				: chunk.size();
			const std::size_t got = readBlock(chunk.data(), want, in);
			if (commandInterrupted()) break;
			if (got == 0) {
				std::vector<std::uint8_t> zeros(static_cast<std::size_t>((std::min)(left,
					static_cast<std::uint64_t>(chunk.size()))), 0);
				writeBytes(writer, zeros.data(), zeros.size());
				left -= zeros.size();
				continue;
			}

			writeBytes(writer, chunk.data(), got);
			left -= got;
		}

		std::fclose(in);
		writePadding(writer, size);
		return true;
	}

	static void addTree(Executor& exec, TarWriter& writer, const fs::path& path,
	                    const std::string& name, const TarOptions& options);

	static void addDirectoryChildren(Executor& exec, TarWriter& writer, const fs::path& path,
	                                 const std::string& name, const TarOptions& options) {
		std::error_code ec;
		std::vector<fs::path> children;
		for (fs::directory_iterator it(path, ec), end; !ec && it != end; it.increment(ec)) {
			children.push_back(longPathSafe(it->path()));
		}

		std::sort(children.begin(), children.end());
		for (const fs::path& child : children) {
			addTree(exec, writer, child, name + pathToUtf8(child.filename()), options);
		}
	}

	static TarEntry entryFor(const fs::path& path, const std::string& name, fs::file_type type) {
		std::error_code ec;
		TarEntry entry;
		entry.name = name;
		entry.mode = modeFor(path, type);
		entry.mtime = epochOf(fs::last_write_time(path, ec));
		if (type == fs::file_type::directory) {
			entry.type = '5';
			if (entry.name.empty() || entry.name.back() != '/') entry.name.push_back('/');
		} else if (type == fs::file_type::symlink) {
			entry.type = '2';
			entry.link = pathToUtf8(fs::read_symlink(path, ec).generic_wstring());
		} else {
			entry.size = fs::file_size(path, ec);
		}

		return entry;
	}

	static void addTree(Executor& exec, TarWriter& writer, const fs::path& path,
	                    const std::string& name, const TarOptions& options) {
		if (commandInterrupted() || isExcluded(options, name)) return;

		std::error_code ec;
		const fs::file_status status = options.dereference ? fs::status(path, ec)
			: fs::symlink_status(path, ec);
		if (ec || !fs::exists(status)) {
			perr("tar", name + ": Cannot stat: No such file or directory");
			return;
		}

		const TarEntry entry = entryFor(path, name, status.type());
		if (options.verbose > 0) printVerboseName(options, entry.name);
		writeEntry(writer, entry);
		if (entry.type == '0' && !addFileContents(writer, path, entry.size)) {
			perr("tar", name + ": Cannot open: " + std::strerror(errno));
		}

		if (entry.type == '5') addDirectoryChildren(exec, writer, path, entry.name, options);
	}

	static std::string archiveName(const std::string& item, bool absolute) {
		std::string name = item;
		for (char& c : name) {
			if (c == '\\') c = '/';
		}

		if (name.size() >= 2 && name[1] == ':') name.erase(0, 2);
		while (!absolute && !name.empty() && name[0] == '/') name.erase(0, 1);
		while (name.size() > 1 && name.back() == '/') name.pop_back();
		return name.empty() ? "." : name;
	}

	static std::FILE* openArchiveOutput(Executor& exec, const TarOptions& options) {
		if (options.archive != "-") return fopenNative(exec, options.archive, "wb");
		if (isConsoleStream(cmdOut())) {
			perr("tar", "Refusing to write archive contents to terminal (missing -f option?)");
			return nullptr;
		}

		return cmdOut();
	}

	static bool finishArchive(TarWriter& writer, Compressor& compressor) {
		static const std::uint8_t kTrailer[kBlock * 2] = {};
		writeBytes(writer, kTrailer, sizeof(kTrailer));
		return !writer.failed && compressor.finish();
	}

	static fs::path baseDirectory(Executor& exec, const TarOptions& options) {
		if (options.directory.empty()) return fs::path();
		return toNative(exec, options.directory);
	}

	static int createArchive(Executor& exec, const TarOptions& options) {
		if (options.members.empty()) {
			perr("tar", "Cowardly refusing to create an empty archive");
			return 2;
		}

		Codec codec = options.codec;
		if (options.auto_compress && !options.codec_forced) codec = codecForSuffix(options.archive);
		if (!canCompress(codec)) {
			perr("tar", "writing this compression format is not supported");
			return 2;
		}

		std::FILE* file = openArchiveOutput(exec, options);
		if (file == nullptr) {
			if (options.archive != "-") perr("tar", options.archive + ": " + std::strerror(errno));
			return 2;
		}

		FileSink file_sink(file);
		std::string error;
		const std::unique_ptr<Compressor> compressor = makeCompressor(codec, 6, file_sink, error);
		TarWriter writer;
		writer.sink = compressor.get();
		const fs::path base = baseDirectory(exec, options);
		for (const std::string& item : options.members) {
			const fs::path native = base.empty() ? toNative(exec, item) : base / utf8ToPath(item);
			addTree(exec, writer, native, archiveName(item, options.absolute), options);
		}

		bool ok = finishArchive(writer, *compressor);
		if (file != cmdOut()) ok = std::fclose(file) == 0 && ok;
		std::fflush(cmdOut());
		if (!ok) perr("tar", options.archive + ": Cannot write");
		return ok ? 0 : 2;
	}

	static bool isPlainTar(InputBuffer& in) {
		const std::uint8_t* data = nullptr;
		return in.peek(data, kMagicOffset + 5) == kMagicOffset + 5
			&& std::memcmp(data + kMagicOffset, "ustar", 5) == 0;
	}

	static std::string fieldText(const std::uint8_t* header, std::size_t offset,
	                             std::size_t width) {
		const char* start = reinterpret_cast<const char*>(header + offset);
		return std::string(start, ::strnlen(start, width));
	}

	static std::uint64_t fieldNumber(const std::uint8_t* header, std::size_t offset,
	                                 std::size_t width) {
		std::uint64_t value = 0;
		if ((header[offset] & 0x80) != 0) {
			for (std::size_t k = 1; k < width; ++k) value = (value << 8) | header[offset + k];
			return value;
		}

		for (std::size_t k = 0; k < width; ++k) {
			const std::uint8_t digit = header[offset + k];
			if (digit == ' ' && value == 0) continue;
			if (digit < '0' || digit > '7') break;
			value = (value << 3) | static_cast<std::uint64_t>(digit - '0');
		}

		return value;
	}

	static bool checksumMatches(const std::uint8_t* header) {
		unsigned unsigned_sum = 0;
		int signed_sum = 0;
		for (std::size_t k = 0; k < kBlock; ++k) {
			const bool in_field = k >= kChecksumOffset && k < kChecksumOffset + 8;
			const std::uint8_t byte = in_field ? ' ' : header[k];
			unsigned_sum += byte;
			signed_sum += static_cast<signed char>(byte);
		}

		const std::uint64_t stored = fieldNumber(header, kChecksumOffset, 8);
		return stored == unsigned_sum || static_cast<std::int64_t>(stored) == signed_sum;
	}

	static bool isZeroBlock(const std::uint8_t* header) {
		for (std::size_t k = 0; k < kBlock; ++k) {
			if (header[k] != 0) return false;
		}

		return true;
	}

	static void applyPaxRecord(const std::string& record, PendingNames& pending) {
		const std::size_t eq = record.find('=');
		if (eq == std::string::npos) return;

		const std::string key = record.substr(0, eq);
		const std::string value = record.substr(eq + 1);
		if (key == "path") pending.pax_path = value;
		if (key == "linkpath") pending.pax_link = value;
		if (key == "size") pending.has_pax_size = parseULL(value, pending.pax_size);
	}

	static void parsePax(const std::uint8_t* data, std::size_t size, PendingNames& pending) {
		std::size_t at = 0;
		while (at < size) {
			const std::size_t space = std::string(reinterpret_cast<const char*>(data + at),
				size - at).find(' ');
			unsigned long long length = 0;
			if (space == std::string::npos
			    || !parseULL(std::string(reinterpret_cast<const char*>(data + at), space), length)
			    || length <= space + 1 || at + length > size) {
				return;
			}

			const std::size_t body = at + space + 1;
			const std::size_t body_length = static_cast<std::size_t>(length) - space - 2;
			const char* text = reinterpret_cast<const char*>(data + body);
			applyPaxRecord(std::string(text, body_length), pending);
			at += static_cast<std::size_t>(length);
		}
	}

	static std::string trimmedText(const std::uint8_t* data, std::uint64_t size) {
		std::string text(reinterpret_cast<const char*>(data), static_cast<std::size_t>(size));
		while (!text.empty() && text.back() == '\0') text.pop_back();
		return text;
	}

	static TarEntry entryFromHeader(const std::uint8_t* header, const PendingNames& pending) {
		TarEntry entry;
		entry.type = static_cast<char>(header[kTypeOffset]);
		entry.size = pending.has_pax_size ? pending.pax_size : fieldNumber(header, kSizeOffset, 12);
		entry.mtime = static_cast<std::int64_t>(fieldNumber(header, kMtimeOffset, 12));
		entry.mode = static_cast<unsigned>(fieldNumber(header, kModeOffset, 8));
		entry.owner = fieldText(header, kOwnerOffset, 32);
		entry.group = fieldText(header, kGroupOffset, 32);
		entry.link = fieldText(header, kLinkOffset, kNameWidth);

		const std::string prefix = fieldText(header, kPrefixOffset, kPrefixWidth);
		const bool ustar = std::memcmp(header + kMagicOffset, "ustar", 5) == 0;
		entry.name = fieldText(header, kNameOffset, kNameWidth);
		if (ustar && !prefix.empty()) entry.name = prefix + "/" + entry.name;
		if (!pending.long_name.empty()) entry.name = pending.long_name;
		if (!pending.pax_path.empty()) entry.name = pending.pax_path;
		if (!pending.long_link.empty()) entry.link = pending.long_link;
		if (!pending.pax_link.empty()) entry.link = pending.pax_link;
		return entry;
	}

	static bool memberSelected(const TarOptions& options, const std::string& name) {
		if (options.members.empty()) return true;

		std::string trimmed = name;
		while (trimmed.size() > 1 && trimmed.back() == '/') trimmed.pop_back();
		for (std::string wanted : options.members) {
			while (wanted.size() > 1 && wanted.back() == '/') wanted.pop_back();
			if (trimmed == wanted) return true;
			if (trimmed.compare(0, wanted.size() + 1, wanted + "/") == 0) return true;
			if (fnmatchFull(wanted, trimmed)) return true;
		}

		return false;
	}

	static const char* typeLetter(char type) {
		switch (type) {
		case '5': return "d";
		case '2': return "l";
		case '1': return "h";
		case '3': return "c";
		case '4': return "b";
		case '6': return "p";
		default:  return "-";
		}
	}

	static std::string permissionText(const TarEntry& entry) {
		static const char kLetters[] = "rwxrwxrwx";
		std::string text = typeLetter(entry.type);
		for (int bit = 0; bit < 9; ++bit) {
			text.push_back((entry.mode & (0400u >> bit)) != 0 ? kLetters[bit] : '-');
		}

		return text;
	}

	static void printLongListing(const TarEntry& entry) {
		const std::time_t when = static_cast<std::time_t>(entry.mtime);
		std::tm local{};
		localtime_s(&local, &when);
		char stamp[32];
		std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M", &local);

		const std::string owner = (entry.owner.empty() ? "0" : entry.owner) + "/"
			+ (entry.group.empty() ? "0" : entry.group);
		std::fprintf(cmdOut(), "%s %s %8llu %s %s", permissionText(entry).c_str(), owner.c_str(),
			static_cast<unsigned long long>(entry.size), stamp, entry.name.c_str());
		if (entry.type == '2') std::fprintf(cmdOut(), " -> %s", entry.link.c_str());
		if (entry.type == '1') std::fprintf(cmdOut(), " link to %s", entry.link.c_str());
		std::fprintf(cmdOut(), "\n");
	}

	static bool stripComponents(std::string& name, int count) {
		for (int k = 0; k < count; ++k) {
			const std::size_t slash = name.find('/');
			if (slash == std::string::npos) return false;
			name.erase(0, slash + 1);
		}

		return !name.empty();
	}

	static void stripAbsolutePrefix(ExtractState& state, std::string& name) {
		if (!stripMemberRoot(name) || state.warned_absolute) return;

		std::fprintf(cmdErr(), "tar: Removing leading '/' from member names\n");
		state.warned_absolute = true;
	}

	static bool safeMemberName(const TarOptions& options, ExtractState& state, std::string& name) {
		if (!options.absolute) stripAbsolutePrefix(state, name);

		if (!options.absolute && memberEscapes(name)) {
			std::fprintf(cmdErr(), "tar: %s: Member name contains '..'\n", name.c_str());
			++state.failures;
			return false;
		}

		return stripComponents(name, options.strip) && name != "." && name != "./";
	}

	static fs::path outputPath(Executor& exec, const TarOptions& options, const std::string& name) {
		const fs::path base = baseDirectory(exec, options);
		if (base.empty()) return toNative(exec, name);
		return base / utf8ToPath(name);
	}

	// Through the handle that wrote the data: a virus scanner makes opening a
	// file that was just written slow.
	static void setTimes(std::FILE* out, const TarEntry& entry, const TarOptions& options) {
		if (options.no_mtime || std::fflush(out) != 0) return;

		ULARGE_INTEGER ticks{};
		ticks.QuadPart = static_cast<ULONGLONG>(fileTimeOf(entry.mtime).time_since_epoch().count());
		const FILETIME when = { ticks.LowPart, ticks.HighPart };
		::SetFileTime(reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(out))), nullptr, nullptr, &when);
	}

	static const std::size_t kCopyChunk = 64 * 1024;
	static const std::size_t kKeptStart = 2;

	// Copies @p size archive bytes to @p out (nullptr discards them) and keeps
	// the first few in @p start; false when the archive ends first.
	static bool copyData(InputBuffer& in, std::uint64_t size, std::FILE* out, bool& write_ok,
	                     std::string& start) {
		std::vector<std::uint8_t> chunk(kCopyChunk);
		while (size > 0) {
			const std::size_t want = static_cast<std::size_t>((std::min<std::uint64_t>)(size, chunk.size()));
			if (!in.readExact(chunk.data(), want)) return false;
			if (start.empty()) start.assign(chunk.begin(), chunk.begin() + (std::min)(want, kKeptStart));
			if (out != nullptr && write_ok) write_ok = std::fwrite(chunk.data(), 1, want, out) == want;
			size -= want;
		}

		return true;
	}

	static bool skipData(InputBuffer& in, std::uint64_t size) {
		bool ignored = true;
		std::string start;
		return copyData(in, size, nullptr, ignored, start);
	}

	// The data of the member being handled: whoever reads it says so, and
	// the walker skips whatever was left unread.
	struct MemberData {
		InputBuffer& in;
		std::uint64_t size = 0;
		bool consumed = false;
		bool truncated = false;
		std::string start;

		bool copyTo(std::FILE* out) {
			bool write_ok = true;
			consumed = true;
			truncated = !copyData(in, size, out, write_ok, start);
			return write_ok && !truncated;
		}
	};

	// The standard library sets the read-only attribute only when no one is left
	// to write.
	static const fs::perms kEveryWrite = fs::perms::owner_write | fs::perms::group_write
		| fs::perms::others_write;

	// An execute bit is stored only when it differs from what the name and
	// content already imply, so most members get no mode stream.
	static void applyMemberMode(const fs::path& path, unsigned mode, bool executes) {
		std::error_code ec;
		const bool execute = (mode & 0100) != 0;
		if (execute != executes) {
			setFilePermissions(path, mode & 0777, ec);
			return;
		}

		if ((mode & 0200) != 0) return;

		fs::permissions(path, kEveryWrite, fs::perm_options::remove, ec);
	}

	static bool writeMemberFile(const fs::path& path, const TarEntry& entry,
	                            const TarOptions& options, MemberData& data) {
		std::error_code ec;
		const bool replaced = fs::exists(path, ec);
		if (options.keep_old && replaced) {
			std::fprintf(cmdErr(), "tar: %s: Cannot open: File exists\n", entry.name.c_str());
			return false;
		}

		fs::create_directories(path.parent_path(), ec);
		if (replaced) fs::permissions(path, fs::perms::owner_write, fs::perm_options::add, ec);

		std::FILE* out = ::_wfopen(path.c_str(), L"wb");
		if (out == nullptr) {
			std::fprintf(cmdErr(), "tar: %s: Cannot open: %s\n", entry.name.c_str(),
				std::strerror(errno));
			return false;
		}

		bool ok = data.copyTo(out);
		setTimes(out, entry, options);
		ok = std::fclose(out) == 0 && ok;

		const bool executes = replaced
			? hasOwnerExecute(path, false)
			: executesByDefault(path, data.start);
		applyMemberMode(path, entry.mode, executes);
		return ok;
	}

	// Windows needs Developer Mode or an elevated shell for symbolic
	// links; without either, a link to a regular file falls back to a copy.
	static bool writeMemberLink(const fs::path& path, const TarEntry& entry,
	                            const fs::path& hard_target) {
		std::error_code ec;
		fs::create_directories(path.parent_path(), ec);
		fs::remove(path, ec);

		const fs::copy_options overwrite = fs::copy_options::overwrite_existing;
		if (entry.type == '1') {
			fs::create_hard_link(hard_target, path, ec);
			if (ec) fs::copy_file(hard_target, path, overwrite, ec);
		} else {
			const fs::path target = utf8ToPath(entry.link);
			fs::create_symlink(target, path, ec);
			if (ec) fs::copy_file(path.parent_path() / target, path, overwrite, ec);
		}

		if (!ec) return true;
		std::fprintf(cmdErr(), "tar: %s: Cannot create link: %s\n", entry.name.c_str(),
			ec.message().c_str());
		return false;
	}

	static fs::path hardLinkTarget(Executor& exec, const TarOptions& options,
	                               const TarEntry& entry) {
		std::string target = entry.link;
		if (!options.absolute) stripMemberRoot(target);
		if (!options.absolute && memberEscapes(target)) return fs::path();
		if (!stripComponents(target, options.strip)) return fs::path();
		return outputPath(exec, options, target);
	}

	// A link that may lead out of the extraction directory is made only after
	// every other member, so nothing in the archive is written through it
	// (GNU tar and busybox do the same).
	static void writeOrDeferSymlink(const fs::path& path, const TarEntry& entry,
	                                const TarOptions& options, ExtractState& state) {
		if (!options.absolute && isEscapingLinkTarget(entry.link)) {
			state.deferred_links.emplace_back(path, entry);
			return;
		}

		if (!writeMemberLink(path, entry, fs::path())) ++state.failures;
	}

	static void createDeferredLinks(ExtractState& state) {
		for (const auto& link : state.deferred_links) {
			if (!writeMemberLink(link.first, link.second, fs::path())) ++state.failures;
		}
	}

	static bool isRegularType(char type) {
		return type == '0' || type == '\0' || type == '7';
	}

	static void extractToDisk(Executor& exec, const TarOptions& options, const TarEntry& entry,
	                          MemberData& data, ExtractState& state) {
		if (options.verbose > 0) std::fprintf(cmdOut(), "%s\n", entry.name.c_str());
		const fs::path path = outputPath(exec, options, entry.name);
		std::error_code ec;
		switch (entry.type) {
			case '5':
				fs::create_directories(path, ec);
				state.directory_times.emplace_back(path, entry.mtime);
				break;
			case '1':
				if (!writeMemberLink(path, entry, hardLinkTarget(exec, options, entry))) ++state.failures;
				break;
			case '2':
				writeOrDeferSymlink(path, entry, options, state);
				break;
			case '0':
			case '\0':
			case '7':
				if (!writeMemberFile(path, entry, options, data)) ++state.failures;
				break;
			default:
				std::fprintf(cmdErr(), "tar: %s: Unsupported member type '%c'\n",
					entry.name.c_str(), entry.type);
				break;
		}
	}

	static void extractMember(Executor& exec, const TarOptions& options, TarEntry entry,
	                          MemberData& data, ExtractState& state) {
		if (!safeMemberName(options, state, entry.name)) return;

		if (options.to_stdout) {
			if (isRegularType(entry.type)) data.copyTo(cmdOut());
			return;
		}

		extractToDisk(exec, options, entry, data, state);
	}

	static void handleMember(Executor& exec, const TarOptions& options, const TarEntry& entry,
	                         MemberData& data, ExtractState& state) {
		if (!memberSelected(options, entry.name) || isExcluded(options, entry.name)) return;

		if (options.mode == TarMode::Extract) {
			extractMember(exec, options, entry, data, state);
			return;
		}

		if (options.verbose > 0) printLongListing(entry);
		else                     std::fprintf(cmdOut(), "%s\n", entry.name.c_str());
	}

	static bool consumeSpecialHeader(const TarEntry& raw, const std::uint8_t* data,
	                                 PendingNames& pending) {
		switch (raw.type) {
			case 'L':
				pending.long_name = trimmedText(data, raw.size);
				return true;
			case 'K':
				pending.long_link = trimmedText(data, raw.size);
				return true;
			case 'x':
				parsePax(data, static_cast<std::size_t>(raw.size), pending);
				return true;
			case 'g':
				return true;
			default:
				return false;
		}
	}

	static bool isSpecialType(char type) {
		return type == 'L' || type == 'K' || type == 'x' || type == 'g';
	}

	static const std::uint64_t kMaxSpecialRecord = 64ULL * 1024 * 1024;

	static int unexpectedEof() {
		perr("tar", "Unexpected EOF in archive");
		return 2;
	}

	static int readSpecialRecord(InputBuffer& in, const TarEntry& raw, PendingNames& pending) {
		if (raw.size > kMaxSpecialRecord) {
			perr("tar", "Archive header record too large");
			return 2;
		}

		std::vector<std::uint8_t> record(static_cast<std::size_t>(raw.size));
		if (!in.readExact(record.data(), record.size())) return unexpectedEof();
		if (!skipData(in, paddedSize(raw.size) - raw.size)) return unexpectedEof();

		consumeSpecialHeader(raw, record.data(), pending);
		return 0;
	}

	static int processMember(Executor& exec, const TarOptions& options, InputBuffer& in,
	                         const TarEntry& entry, ExtractState& state) {
		MemberData data{ in, entry.size };
		handleMember(exec, options, entry, data, state);
		if (data.truncated) return unexpectedEof();
		if (!data.consumed && !skipData(in, entry.size)) return unexpectedEof();
		if (!skipData(in, paddedSize(entry.size) - entry.size)) return unexpectedEof();
		return 0;
	}

	static int walkArchive(Executor& exec, const TarOptions& options, ByteSource& source,
	                       ExtractState& state) {
		InputBuffer in(source);
		PendingNames pending;
		std::uint8_t header[kBlock];
		while (in.readExact(header, kBlock)) {
			if (isZeroBlock(header)) break;
			if (!checksumMatches(header)) {
				perr("tar", "This does not look like a tar archive");
				return 2;
			}

			const TarEntry entry = entryFromHeader(header, pending);
			const int status = isSpecialType(entry.type) ? readSpecialRecord(in, entry, pending)
				: processMember(exec, options, in, entry, state);
			if (status != 0) return status;
			if (!isSpecialType(entry.type)) pending = PendingNames();
		}

		return 0;
	}

	static void applyDirectoryTimes(const ExtractState& state, const TarOptions& options) {
		if (options.no_mtime) return;
		for (auto it = state.directory_times.rbegin(); it != state.directory_times.rend(); ++it) {
			std::error_code ec;
			fs::last_write_time(it->first, fileTimeOf(it->second), ec);
		}
	}

	struct DecodeJob {
		Codec codec;
		InputBuffer* input;
	};

	static bool decodeArchive(void* context, ByteSink& out, std::string& error) {
		DecodeJob& job = *static_cast<DecodeJob*>(context);
		return decompressStream(job.codec, *job.input, out, error);
	}

	static Codec archiveCodec(const TarOptions& options, InputBuffer& raw) {
		if (options.codec_forced) return options.codec;
		return isPlainTar(raw) ? Codec::None : detectCodec(raw);
	}

	// A compressed archive is decoded on a second thread, so tar reads it
	// member by member as the decoder produces it.
	static int walkInput(Executor& exec, const TarOptions& options, InputBuffer& raw, ExtractState& state) {
		DecodeJob job{ archiveCodec(options, raw), &raw };
		if (job.codec == Codec::None) {
			BufferedSource plain(raw);
			return walkArchive(exec, options, plain, state);
		}

		ProducerSource decoded(decodeArchive, &job);
		const int status = walkArchive(exec, options, decoded, state);
		if (!decoded.failed()) return status;

		perr("tar", "Child returned status 1: " + decoded.error());
		return 2;
	}

	static int readArchive(Executor& exec, const TarOptions& options) {
		std::FILE* file = options.archive == "-" ? cmdIn() : fopenNative(exec, options.archive,
			"rb");
		if (file == nullptr) {
			perr("tar", options.archive + ": Cannot open: " + std::strerror(errno));
			return 2;
		}

		FileSource source(file);
		InputBuffer raw(source);
		ExtractState state;
		const int status = walkInput(exec, options, raw, state);
		if (file != cmdIn()) std::fclose(file);

		createDeferredLinks(state);
		applyDirectoryTimes(state, options);
		std::fflush(cmdOut());
		if (status != 0) return status;
		return state.failures == 0 ? 0 : 2;
	}

	static int builtin_tar(Executor& exec, const std::vector<std::string>& args) {
		if (std::find(args.begin(), args.end(), "--version") != args.end()) {
			return showToolVersion("tar");
		}

		TarOptions options;
		if (!parseTarArgs(args, options) || !loadListFiles(exec, options)) return 2;
		if (options.mode == TarMode::Create) return createArchive(exec, options);
		return readArchive(exec, options);
	}

	void registerTarBuiltin(Executor& exec) {
		exec.registerBuiltin("tar", builtin_tar);
	}

}  // namespace wbsh
