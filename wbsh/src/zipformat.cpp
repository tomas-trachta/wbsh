/**
 * @file zipformat.cpp
 * @brief The zip container for `zip` and `unzip`.
 */

#include "zipformat.h"

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#endif

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <string>
#include <vector>

#include "pathconv.h"
#include "utf8.h"

namespace wbsh::zipformat_detail {

	static const std::uint32_t kLocalSignature = 0x04034B50u;
	static const std::uint32_t kCentralSignature = 0x02014B50u;
	static const std::uint32_t kEndSignature = 0x06054B50u;
	static const std::uint32_t kEnd64Signature = 0x06064B50u;
	static const std::uint32_t kLocator64Signature = 0x07064B50u;
	static const std::uint32_t kDescriptorSignature = 0x08074B50u;

	static const std::size_t kLocalSize = 30;
	static const std::size_t kCentralSize = 46;
	static const std::size_t kEndSize = 22;
	static const std::size_t kEnd64Size = 56;
	static const std::size_t kLocator64Size = 20;
	static const std::size_t kMaxCommentSize = 0xFFFF;

	static const std::uint16_t kZip64Extra = 0x0001;
	static const std::uint16_t kTimestampExtra = 0x5455;
	static const std::uint16_t kUnicodePathExtra = 0x7075;

	static const std::uint16_t kZip64Version = 45;
	static const std::uint32_t kMax32 = 0xFFFFFFFFu;
	static const std::uint16_t kMax16 = 0xFFFFu;
	static const std::uint16_t kFirstDosDate = (1 << 5) | 1;

	static void putLe(std::string& out, std::uint64_t value, int bytes) {
		for (int k = 0; k < bytes; ++k) out.push_back(static_cast<char>((value >> (8 * k)) & 0xFF));
	}

	static std::uint64_t getLe(const std::string& bytes, std::size_t at, int count) {
		std::uint64_t value = 0;
		for (int k = 0; k < count; ++k) {
			const auto byte = static_cast<unsigned char>(bytes[at + static_cast<std::size_t>(k)]);
			value |= static_cast<std::uint64_t>(byte) << (8 * k);
		}

		return value;
	}

	static std::uint16_t get16(const std::string& bytes, std::size_t at) {
		return static_cast<std::uint16_t>(getLe(bytes, at, 2));
	}

	static std::uint32_t get32(const std::string& bytes, std::size_t at) {
		return static_cast<std::uint32_t>(getLe(bytes, at, 4));
	}

	static bool readAt(std::FILE* file, std::uint64_t position, std::size_t size,
			std::string& bytes) {
		bytes.resize(size);
		if (!seekFile(file, position)) return false;
		return size == 0 || std::fread(&bytes[0], 1, size, file) == size;
	}

	static bool fileSize(std::FILE* file, std::uint64_t& size) {
		if (::_fseeki64(file, 0, SEEK_END) != 0) return false;

		size = filePosition(file);
		return true;
	}

	/// Where the directory is and what it holds, from the end record.
	struct End {
		std::uint64_t position = 0;
		std::uint64_t entries = 0;
		std::uint64_t size = 0;
		std::uint64_t offset = 0;
		std::string comment;
	};

	// The record stands at the end, behind it only the archive's comment.
	static bool findEnd(std::FILE* file, std::uint64_t file_size, End& end) {
		if (file_size < kEndSize) return false;

		const std::uint64_t window = std::min<std::uint64_t>(file_size, kEndSize + kMaxCommentSize);
		std::string tail;
		if (!readAt(file, file_size - window, static_cast<std::size_t>(window), tail)) return false;

		for (std::size_t at = tail.size() - kEndSize + 1; at-- > 0;) {
			if (get32(tail, at) != kEndSignature) continue;

			const std::size_t comment_size = get16(tail, at + 20);
			if (at + kEndSize + comment_size > tail.size()) continue;

			end.position = file_size - window + at;
			end.entries = get16(tail, at + 10);
			end.size = get32(tail, at + 12);
			end.offset = get32(tail, at + 16);
			end.comment = tail.substr(at + kEndSize, comment_size);
			return get16(tail, at + 4) == 0 || get16(tail, at + 4) == kMax16;
		}

		return false;
	}

	static ZipReadStatus readEnd64(std::FILE* file, End& end) {
		std::string locator;
		if (end.position < kLocator64Size) return ZipReadStatus::Ok;
		if (!readAt(file, end.position - kLocator64Size, kLocator64Size, locator)) {
			return ZipReadStatus::Damaged;
		}

		if (get32(locator, 0) != kLocator64Signature) return ZipReadStatus::Ok;
		if (get32(locator, 16) > 1) return ZipReadStatus::MultiDisk;

		std::string record;
		const std::uint64_t position = getLe(locator, 8, 8);
		if (!readAt(file, position, kEnd64Size, record)) return ZipReadStatus::Damaged;
		if (get32(record, 0) != kEnd64Signature) return ZipReadStatus::Damaged;

		end.position = position;
		end.entries = getLe(record, 32, 8);
		end.size = getLe(record, 40, 8);
		end.offset = getLe(record, 48, 8);
		return ZipReadStatus::Ok;
	}

	// The body of the extra field @p id, and whether there is one.
	static bool findExtra(const std::string& extra, std::uint16_t id, std::string& body) {
		std::size_t at = 0;
		while (at + 4 <= extra.size()) {
			const std::size_t size = get16(extra, at + 2);
			if (at + 4 + size > extra.size()) return false;
			if (get16(extra, at) == id) {
				body = extra.substr(at + 4, size);
				return true;
			}

			at += 4 + size;
		}

		return false;
	}

	static std::string withoutExtra(const std::string& extra, std::uint16_t id) {
		std::string kept;
		std::size_t at = 0;
		while (at + 4 <= extra.size()) {
			const std::size_t size = 4 + get16(extra, at + 2);
			if (at + size > extra.size()) break;
			if (get16(extra, at) != id) kept += extra.substr(at, size);
			at += size;
		}

		return kept;
	}

	// The 64-bit values are there, in this order, for each field that is all ones.
	static bool applyZip64(ZipEntry& entry) {
		const bool wanted = entry.size == kMax32 || entry.compressed_size == kMax32
			|| entry.offset == kMax32;
		std::string body;
		if (!wanted || !findExtra(entry.extra, kZip64Extra, body)) return true;

		std::size_t at = 0;
		for (std::uint64_t* field : { &entry.size, &entry.compressed_size, &entry.offset }) {
			if (*field != kMax32) continue;
			if (at + 8 > body.size()) return false;

			*field = getLe(body, at, 8);
			at += 8;
		}

		return true;
	}

	static std::string fromOemCodePage(const std::string& bytes) {
#ifdef _WIN32
		const int size = static_cast<int>(bytes.size());
		const int length = ::MultiByteToWideChar(CP_OEMCP, 0, bytes.data(), size, nullptr, 0);
		if (length <= 0) return bytes;

		std::wstring wide(static_cast<std::size_t>(length), L'\0');
		::MultiByteToWideChar(CP_OEMCP, 0, bytes.data(), size, &wide[0], length);
		return wideToUtf8(wide);
#else
		return bytes;
#endif
	}

	// Many tools, older versions of wbsh among them, store UTF-8 without saying
	// so. Text in another encoding is hardly ever valid UTF-8.
	static std::string decodedName(const ZipEntry& entry) {
		static const std::size_t kUnicodePathHeader = 5;
		if ((entry.flags & kZipFlagUtf8) != 0) return entry.stored_name;

		std::string body;
		if (findExtra(entry.extra, kUnicodePathExtra, body) && body.size() > kUnicodePathHeader) {
			const std::string& stored = entry.stored_name;
			const auto* const bytes = reinterpret_cast<const std::uint8_t*>(stored.data());
			const std::uint32_t crc = crc32Of(0, bytes, stored.size());
			if (crc == get32(body, 1)) return body.substr(kUnicodePathHeader);
		}

		if (isValidUtf8(entry.stored_name)) return entry.stored_name;
		return fromOemCodePage(entry.stored_name);
	}

	static bool parseCentral(const std::string& bytes, std::size_t& at, ZipEntry& entry) {
		if (at + kCentralSize > bytes.size() || get32(bytes, at) != kCentralSignature) return false;

		const std::size_t name_size = get16(bytes, at + 28);
		const std::size_t extra_size = get16(bytes, at + 30);
		const std::size_t comment_size = get16(bytes, at + 32);
		const std::size_t name_at = at + kCentralSize;
		const std::size_t end = name_at + name_size + extra_size + comment_size;
		if (end > bytes.size()) return false;

		entry.version_made = get16(bytes, at + 4);
		entry.version_needed = get16(bytes, at + 6);
		entry.flags = get16(bytes, at + 8);
		entry.method = get16(bytes, at + 10);
		entry.dos_time = get16(bytes, at + 12);
		entry.dos_date = get16(bytes, at + 14);
		entry.crc = get32(bytes, at + 16);
		entry.compressed_size = get32(bytes, at + 20);
		entry.size = get32(bytes, at + 24);
		entry.internal_attributes = get16(bytes, at + 36);
		entry.external_attributes = get32(bytes, at + 38);
		entry.offset = get32(bytes, at + 42);
		entry.stored_name = bytes.substr(name_at, name_size);
		entry.extra = bytes.substr(name_at + name_size, extra_size);
		entry.comment = bytes.substr(name_at + name_size + extra_size, comment_size);
		entry.name = decodedName(entry);
		at = end;
		return applyZip64(entry);
	}

	static std::string zip64Field(const std::vector<std::uint64_t>& values) {
		std::string field;
		putLe(field, kZip64Extra, 2);
		putLe(field, values.size() * 8, 2);
		for (const std::uint64_t value : values) putLe(field, value, 8);
		return field;
	}

	static std::uint64_t clamped(std::uint64_t value) {
		return needsZip64(value) ? kMax32 : value;
	}

	static std::string centralHeader(const ZipEntry& entry) {
		std::vector<std::uint64_t> large;
		for (const std::uint64_t value : { entry.size, entry.compressed_size, entry.offset }) {
			if (needsZip64(value)) large.push_back(value);
		}

		std::string extra = withoutExtra(entry.extra, kZip64Extra);
		if (!large.empty()) extra = zip64Field(large) + extra;
		const std::uint16_t needed = large.empty() ? entry.version_needed
			: (std::max)(entry.version_needed, kZip64Version);

		std::string out;
		putLe(out, kCentralSignature, 4);
		putLe(out, entry.version_made, 2);
		putLe(out, needed, 2);
		putLe(out, entry.flags, 2);
		putLe(out, entry.method, 2);
		putLe(out, entry.dos_time, 2);
		putLe(out, entry.dos_date, 2);
		putLe(out, entry.crc, 4);
		putLe(out, clamped(entry.compressed_size), 4);
		putLe(out, clamped(entry.size), 4);
		putLe(out, entry.stored_name.size(), 2);
		putLe(out, extra.size(), 2);
		putLe(out, entry.comment.size(), 2);
		putLe(out, 0, 2);                               // disk
		putLe(out, entry.internal_attributes, 2);
		putLe(out, entry.external_attributes, 4);
		putLe(out, clamped(entry.offset), 4);
		return out + entry.stored_name + extra + entry.comment;
	}

	static std::string end64Records(const End& end) {
		std::string out;
		putLe(out, kEnd64Signature, 4);
		putLe(out, kEnd64Size - 12, 8);                 // size of the rest of this record
		putLe(out, kZip64Version, 2);                   // version made
		putLe(out, kZip64Version, 2);                   // version needed
		putLe(out, 0, 4);                               // this disk
		putLe(out, 0, 4);                               // central dir disk
		putLe(out, end.entries, 8);                     // entries on this disk
		putLe(out, end.entries, 8);                     // entries total
		putLe(out, end.size, 8);
		putLe(out, end.offset, 8);

		putLe(out, kLocator64Signature, 4);
		putLe(out, 0, 4);                               // disk of the record above
		putLe(out, end.position, 8);
		putLe(out, 1, 4);                               // disks
		return out;
	}

	static std::string endRecord(const End& end) {
		std::string out;
		const std::uint64_t entries = std::min<std::uint64_t>(end.entries, kMax16);
		putLe(out, kEndSignature, 4);
		putLe(out, 0, 2);                               // this disk
		putLe(out, 0, 2);                               // central dir disk
		putLe(out, entries, 2);                         // entries on this disk
		putLe(out, entries, 2);                         // entries total
		putLe(out, clamped(end.size), 4);
		putLe(out, clamped(end.offset), 4);
		putLe(out, end.comment.size(), 2);
		return out + end.comment;
	}

	static bool localParts(std::time_t when, std::tm& parts) {
#ifdef _WIN32
		return localtime_s(&parts, &when) == 0;
#else
		return localtime_r(&when, &parts) != nullptr;
#endif
	}

	static std::time_t dosTimeToEpoch(std::uint16_t date, std::uint16_t time) {
		std::tm parts{};
		parts.tm_year = (date >> 9) + 80;
		parts.tm_mon = ((date >> 5) & 0x0F) - 1;
		parts.tm_mday = date & 0x1F;
		parts.tm_hour = time >> 11;
		parts.tm_min = (time >> 5) & 0x3F;
		parts.tm_sec = (time & 0x1F) * 2;
		parts.tm_isdst = -1;
		return std::mktime(&parts);
	}

}  // namespace wbsh::zipformat_detail

namespace wbsh {

	using namespace zipformat_detail;

	bool seekFile(std::FILE* file, std::uint64_t position) {
		return position <= INT64_MAX
			&& ::_fseeki64(file, static_cast<long long>(position), SEEK_SET) == 0;
	}

	std::uint64_t filePosition(std::FILE* file) {
		return static_cast<std::uint64_t>(::_ftelli64(file));
	}

	bool needsZip64(std::uint64_t value) {
		return value >= kMax32;
	}

	ZipReadStatus readZipDirectory(std::FILE* file, ZipDirectory& directory) {
		std::uint64_t file_size = 0;
		End end;
		if (!fileSize(file, file_size) || !findEnd(file, file_size, end)) {
			return ZipReadStatus::NoSignature;
		}

		const ZipReadStatus status = readEnd64(file, end);
		if (status != ZipReadStatus::Ok) return status;
		if (end.size > end.position || end.offset > end.position - end.size) {
			return ZipReadStatus::Damaged;
		}

		// Data in front of the archive, as in a self-extracting program,
		// moves everything behind the recorded offsets.
		const std::uint64_t start = end.position - end.size;
		const std::uint64_t moved = start - end.offset;
		std::string bytes;
		if (!readAt(file, start, static_cast<std::size_t>(end.size), bytes)) {
			return ZipReadStatus::Damaged;
		}

		std::size_t at = 0;
		for (std::uint64_t k = 0; k < end.entries; ++k) {
			ZipEntry entry;
			if (!parseCentral(bytes, at, entry)) return ZipReadStatus::Damaged;

			entry.offset += moved;
			directory.entries.push_back(std::move(entry));
		}

		directory.comment = end.comment;
		return ZipReadStatus::Ok;
	}

	bool readZipLocalHeader(std::FILE* file, const ZipEntry& entry, std::string& header) {
		if (!readAt(file, entry.offset, kLocalSize, header)) return false;
		if (get32(header, 0) != kLocalSignature) return false;

		const std::size_t rest = static_cast<std::size_t>(get16(header, 26)) + get16(header, 28);
		std::string names;
		if (!readAt(file, entry.offset + kLocalSize, rest, names)) return false;

		header += names;
		return true;
	}

	bool seekToZipData(std::FILE* file, const ZipEntry& entry) {
		std::string header;
		return readZipLocalHeader(file, entry, header);
	}

	std::string zipLocalHeader(const ZipEntry& entry, bool with_zip64) {
		std::string extra = withoutExtra(entry.extra, kZip64Extra);
		if (with_zip64) extra = zip64Field({ entry.size, entry.compressed_size }) + extra;

		std::string out;
		putLe(out, kLocalSignature, 4);
		putLe(out, with_zip64 ? kZip64Version : entry.version_needed, 2);
		putLe(out, entry.flags, 2);
		putLe(out, entry.method, 2);
		putLe(out, entry.dos_time, 2);
		putLe(out, entry.dos_date, 2);
		putLe(out, entry.crc, 4);
		putLe(out, with_zip64 ? kMax32 : entry.compressed_size, 4);
		putLe(out, with_zip64 ? kMax32 : entry.size, 4);
		putLe(out, entry.stored_name.size(), 2);
		putLe(out, extra.size(), 2);
		return out + entry.stored_name + extra;
	}

	std::string zipDataDescriptor(const ZipEntry& entry, const std::string& local_header) {
		std::string body;
		const std::size_t name_size = get16(local_header, 26);
		const std::string extra = local_header.substr(kLocalSize + name_size);
		const bool zip64 = findExtra(extra, kZip64Extra, body);
		const int width = zip64 ? 8 : 4;

		std::string out;
		putLe(out, kDescriptorSignature, 4);
		putLe(out, entry.crc, 4);
		putLe(out, entry.compressed_size, width);
		putLe(out, entry.size, width);
		return out;
	}

	std::string zipDirectoryBytes(const ZipDirectory& directory, std::uint64_t offset) {
		std::string out;
		for (const ZipEntry& entry : directory.entries) out += centralHeader(entry);

		End end;
		end.entries = directory.entries.size();
		end.size = out.size();
		end.offset = offset;
		end.position = offset + out.size();
		end.comment = directory.comment;
		if (end.entries >= kMax16 || needsZip64(end.size) || needsZip64(end.offset)) {
			out += end64Records(end);
		}

		return out + endRecord(end);
	}

	std::size_t BoundedFileSource::read(std::uint8_t* data, std::size_t size) {
		const std::size_t wanted = static_cast<std::size_t>(std::min<std::uint64_t>(size, left_));
		if (wanted == 0) return 0;

		const std::size_t got = std::fread(data, 1, wanted, file_);
		left_ -= got;
		if (got == 0) failed_ = true;
		return got;
	}

	std::time_t zipModificationTime(const ZipEntry& entry) {
		std::string body;
		const bool has_time = findExtra(entry.extra, kTimestampExtra, body) && body.size() >= 5
			&& (body[0] & 1) != 0;
		if (has_time) return static_cast<std::int32_t>(get32(body, 1));
		return dosTimeToEpoch(entry.dos_date, entry.dos_time);
	}

	void setZipModificationTime(ZipEntry& entry, std::time_t when, bool with_extra) {
		std::tm parts{};
		entry.dos_date = kFirstDosDate;
		entry.dos_time = 0;
		if (localParts(when, parts) && parts.tm_year >= 80 && parts.tm_year < 208) {
			entry.dos_date = static_cast<std::uint16_t>(((parts.tm_year - 80) << 9)
				| ((parts.tm_mon + 1) << 5) | parts.tm_mday);
			entry.dos_time = static_cast<std::uint16_t>((parts.tm_hour << 11)
				| (parts.tm_min << 5) | ((std::min)(parts.tm_sec, 59) / 2));
		}

		const bool fits = when >= INT32_MIN && when <= INT32_MAX;
		if (!with_extra || !fits) return;

		putLe(entry.extra, kTimestampExtra, 2);
		putLe(entry.extra, 5, 2);
		putLe(entry.extra, 1, 1);                       // only the modification time
		putLe(entry.extra, static_cast<std::uint32_t>(when), 4);
	}

	void setZipName(ZipEntry& entry, const std::string& utf8_name) {
		entry.name = utf8_name;
		entry.stored_name = utf8_name;
		const bool ascii = std::all_of(utf8_name.begin(), utf8_name.end(),
			[](char c) { return static_cast<unsigned char>(c) < 0x80; });
		if (!ascii) entry.flags |= kZipFlagUtf8;
	}

}  // namespace wbsh
