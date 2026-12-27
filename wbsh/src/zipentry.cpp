/**
 * @file zipentry.cpp
 * @brief Unpacking, packing and copying single zip entries.
 */

#include "zipentry.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "bytestream.h"
#include "deflate.h"
#include "inflate.h"
#include "interrupt.h"
#include "zipformat.h"

namespace wbsh::zipentry_detail {

	static const std::size_t kChunkSize = 65536;

	/// Counts and checksums what passes, and stops at Ctrl+C or past @p limit.
	class CheckingSink : public ByteSink {
	public:
		CheckingSink(ByteSink& next, std::uint64_t limit) : next_(next), limit_(limit) {}

		bool write(const std::uint8_t* data, std::size_t size) override {
			if (ctrlCPending()) return false;
			if (size > limit_ - count_) {
				overflowed_ = true;
				return false;
			}

			crc_ = crc32Of(crc_, data, size);
			count_ += size;
			refused_ = !next_.write(data, size);
			return !refused_;
		}

		std::uint32_t crc() const { return crc_; }
		std::uint64_t count() const { return count_; }
		bool overflowed() const { return overflowed_; }
		bool refused() const { return refused_; }

	private:
		ByteSink& next_;
		std::uint64_t limit_;
		std::uint64_t count_ = 0;
		std::uint32_t crc_ = 0;
		bool overflowed_ = false;
		bool refused_ = false;
	};

	static bool copyStored(ByteSource& source, ByteSink& sink) {
		std::vector<std::uint8_t> chunk(kChunkSize);
		while (const std::size_t got = source.read(chunk.data(), chunk.size())) {
			if (!sink.write(chunk.data(), got)) return false;
		}

		return !source.failed();
	}

	static bool inflateEntry(ByteSource& source, ByteSink& sink) {
		InputBuffer input(source);
		LzWindow window(sink, kDeflateWindow);
		return inflateStream(input, window) && window.flush() && window.ok();
	}

	static std::string crcError(std::uint32_t found, std::uint32_t expected) {
		char text[64];
		std::snprintf(text, sizeof(text), "bad CRC %08x  (should be %08x)", found, expected);
		return text;
	}

	static UnpackResult failure(const std::string& error, bool unsupported) {
		UnpackResult result;
		result.error = error;
		result.unsupported = unsupported;
		return result;
	}

	static UnpackResult checkedResult(const CheckingSink& sink, const ZipEntry& entry,
			bool decoded) {
		UnpackResult result;
		result.interrupted = ctrlCPending();
		if (result.interrupted) result.error = "interrupted";
		else if (sink.refused()) return result;
		else if (sink.overflowed()) result.error = "more data than the archive says";
		else if (!decoded) result.error = "invalid compressed data";
		else if (sink.count() != entry.size) result.error = "less data than the archive says";
		else if (sink.crc() != entry.crc) result.error = crcError(sink.crc(), entry.crc);

		result.ok = result.error.empty();
		return result;
	}

	static bool readChunk(std::FILE* in, std::vector<std::uint8_t>& chunk, std::size_t& got) {
		got = std::fread(chunk.data(), 1, chunk.size(), in);
		return got != 0 || std::ferror(in) == 0;
	}

	static PackStatus deflateFile(std::FILE* in, std::FILE* out, int level, ZipEntry& entry) {
		FileSink file_sink(out);
		CountingSink counter(file_sink);
		DeflateEncoder encoder(counter, level);
		std::vector<std::uint8_t> chunk(kChunkSize);
		std::size_t got = 0;
		do {
			if (ctrlCPending()) return PackStatus::Interrupted;
			if (!readChunk(in, chunk, got)) return PackStatus::ReadFailed;
			if (!encoder.write(chunk.data(), got)) return PackStatus::WriteFailed;

			entry.crc = crc32Of(entry.crc, chunk.data(), got);
			entry.size += got;
		} while (got != 0);

		if (!encoder.finish()) return PackStatus::WriteFailed;

		entry.compressed_size = counter.count();
		return PackStatus::Ok;
	}

	static PackStatus storeFile(std::FILE* in, std::FILE* out, ZipEntry& entry) {
		FileSink sink(out);
		std::vector<std::uint8_t> chunk(kChunkSize);
		std::size_t got = 0;
		do {
			if (ctrlCPending()) return PackStatus::Interrupted;
			if (!readChunk(in, chunk, got)) return PackStatus::ReadFailed;
			if (!sink.write(chunk.data(), got)) return PackStatus::WriteFailed;

			entry.crc = crc32Of(entry.crc, chunk.data(), got);
			entry.size += got;
		} while (got != 0);

		entry.compressed_size = entry.size;
		return PackStatus::Ok;
	}

	static void forgetData(ZipEntry& entry) {
		entry.crc = 0;
		entry.size = 0;
		entry.compressed_size = 0;
	}

	static PackStatus packData(std::FILE* in, std::FILE* out, int level, ZipEntry& entry) {
		const std::uint64_t data_start = filePosition(out);
		entry.method = level == 0 ? kZipStored : kZipDeflated;
		forgetData(entry);
		if (level == 0) return storeFile(in, out, entry);

		const PackStatus status = deflateFile(in, out, level, entry);
		if (status != PackStatus::Ok || entry.compressed_size < entry.size) return status;
		if (!seekFile(in, 0)) return PackStatus::Ok;
		if (!seekFile(out, data_start)) return PackStatus::WriteFailed;

		entry.method = kZipStored;
		forgetData(entry);
		return storeFile(in, out, entry);
	}

	static bool writeAll(std::FILE* out, const std::string& bytes) {
		return std::fwrite(bytes.data(), 1, bytes.size(), out) == bytes.size();
	}

	static bool rewriteHeader(std::FILE* out, const ZipEntry& entry, bool zip64) {
		const std::uint64_t end = filePosition(out);
		return seekFile(out, entry.offset) && writeAll(out, zipLocalHeader(entry, zip64))
			&& seekFile(out, end);
	}

	static PackStatus packAt(std::FILE* in, std::FILE* out, const PackSettings& settings,
			ZipEntry& entry) {
		forgetData(entry);
		if (!writeAll(out, zipLocalHeader(entry, settings.zip64))) return PackStatus::WriteFailed;

		const PackStatus status = packData(in, out, settings.level, entry);
		if (status != PackStatus::Ok) return status;

		// The file grew past 4 GB after its size was looked at.
		const bool too_large = needsZip64(entry.size) || needsZip64(entry.compressed_size);
		if (too_large && !settings.zip64) return PackStatus::ReadFailed;
		return rewriteHeader(out, entry, settings.zip64) ? PackStatus::Ok : PackStatus::WriteFailed;
	}

	static bool takesList(const std::string& list_options, char letter) {
		return list_options.find(letter) != std::string::npos;
	}

	// Where in the cluster @p arg an option that takes a list stands, or npos.
	static std::size_t listOptionAt(const std::string& arg, const std::string& list_options,
			const std::string& value_options) {
		if (arg.size() < 2 || arg[0] != '-' || arg[1] == '-') return std::string::npos;

		for (std::size_t k = 1; k < arg.size(); ++k) {
			if (takesList(value_options, arg[k])) return std::string::npos;
			if (takesList(list_options, arg[k])) return k;
		}

		return std::string::npos;
	}

	static bool endsWithValueOption(const std::string& arg, const std::string& value_options) {
		if (arg.size() < 2 || arg[0] != '-' || arg[1] == '-') return false;
		return arg.find_first_of(value_options, 1) == arg.size() - 1;
	}

}  // namespace wbsh::zipentry_detail

namespace wbsh {

	using namespace zipentry_detail;

	UnpackResult unpackZipEntry(std::FILE* file, const ZipEntry& entry, ByteSink& sink) {
		if ((entry.flags & kZipFlagEncrypted) != 0) return failure("encrypted, skipping", true);
		if (entry.method != kZipStored && entry.method != kZipDeflated) {
			return failure("unsupported compression method " + std::to_string(entry.method), true);
		}

		if (!seekToZipData(file, entry)) return failure("bad local header", false);

		BoundedFileSource source(file, entry.compressed_size);
		CheckingSink checked(sink, entry.size);
		const bool decoded = entry.method == kZipStored ? copyStored(source, checked)
			: inflateEntry(source, checked);
		return checkedResult(checked, entry, decoded);
	}

	PackStatus packZipEntry(std::FILE* in, std::FILE* out, const PackSettings& settings,
			ZipEntry& entry) {
		entry.offset = filePosition(out);
		const PackStatus status = packAt(in, out, settings, entry);
		if (status == PackStatus::Ok) return status;
		return seekFile(out, entry.offset) ? status : PackStatus::WriteFailed;
	}

	PackStatus copyBytes(std::FILE* in, std::FILE* out, std::uint64_t size) {
		std::vector<std::uint8_t> chunk(kChunkSize);
		while (size > 0) {
			if (ctrlCPending()) return PackStatus::Interrupted;

			const std::size_t wanted =
				static_cast<std::size_t>(std::min<std::uint64_t>(size, chunk.size()));
			if (std::fread(chunk.data(), 1, wanted, in) != wanted) return PackStatus::ReadFailed;
			if (std::fwrite(chunk.data(), 1, wanted, out) != wanted) return PackStatus::WriteFailed;
			size -= wanted;
		}

		return PackStatus::Ok;
	}

	PackStatus copyZipEntry(std::FILE* in, std::FILE* out, ZipEntry& entry) {
		std::string header;
		if (!readZipLocalHeader(in, entry, header)) return PackStatus::ReadFailed;

		const std::uint64_t offset = filePosition(out);
		if (!writeAll(out, header)) return PackStatus::WriteFailed;

		const PackStatus status = copyBytes(in, out, entry.compressed_size);
		if (status != PackStatus::Ok) return status;

		const bool has_descriptor = (entry.flags & kZipFlagDescriptor) != 0;
		if (has_descriptor && !writeAll(out, zipDataDescriptor(entry, header))) {
			return PackStatus::WriteFailed;
		}

		entry.offset = offset;
		return PackStatus::Ok;
	}

	int zipSavedPercent(std::uint64_t size, std::uint64_t compressed) {
		if (size == 0) return 0;

		const double saved = static_cast<double>(size) - static_cast<double>(compressed);
		const long long doubled = static_cast<long long>(200.0 * saved / static_cast<double>(size));
		return static_cast<int>((doubled + 1) / 2);
	}

	const char* zipProblemText(ZipReadStatus status) {
		switch (status) {
			case ZipReadStatus::NoSignature:
				return "not a zip archive, or cut off: no end-of-central-directory record";
			case ZipReadStatus::Damaged:
				return "the archive's directory is damaged";
			case ZipReadStatus::MultiDisk:
				return "archives split into several files are not supported";
			case ZipReadStatus::Ok:
			default:
				return "";
		}
	}

	std::vector<std::string> withRepeatedListOptions(const std::vector<std::string>& args,
			const std::string& list_options, const std::string& value_options) {
		std::vector<std::string> out;
		std::size_t i = 0;
		while (i < args.size()) {
			const std::string& arg = args[i++];
			if (arg == "--") {
				out.push_back(arg);
				out.insert(out.end(), args.begin() + static_cast<std::ptrdiff_t>(i), args.end());
				return out;
			}

			const std::size_t at = listOptionAt(arg, list_options, value_options);
			if (at == std::string::npos) {
				out.push_back(arg);
				if (endsWithValueOption(arg, value_options) && i < args.size()) {
					out.push_back(args[i++]);
				}

				continue;
			}

			const std::string option = std::string("-") + arg[at];
			if (at > 1) out.push_back(arg.substr(0, at));
			if (at + 1 < arg.size()) out.push_back(option + arg.substr(at + 1));

			const std::size_t first = i;
			while (i < args.size() && args[i] != "@" && (args[i].empty() || args[i][0] != '-')) {
				out.push_back(option);
				out.push_back(args[i++]);
			}

			const bool no_value = i == first && at + 1 == arg.size();
			if (no_value) {
				out.push_back(option);
				return out;
			}

			if (i < args.size() && args[i] == "@") ++i;
		}

		return out;
	}

}  // namespace wbsh
