#pragma once

/**
 * @file zipformat.h
 * @brief The zip container for `zip` and `unzip`: reading the central
 *        directory and writing headers, Zip64 included. Everything works on
 *        seekable files, so archives of any size need little memory.
 */

#include <cstdint>
#include <cstdio>
#include <ctime>
#include <string>
#include <vector>

#include "bytestream.h"

namespace wbsh {

	constexpr std::uint16_t kZipStored = 0;
	constexpr std::uint16_t kZipDeflated = 8;

	constexpr std::uint16_t kZipFlagEncrypted = 1u << 0;
	constexpr std::uint16_t kZipFlagDescriptor = 1u << 3;
	constexpr std::uint16_t kZipFlagUtf8 = 1u << 11;

	struct ZipEntry {
		/// UTF-8, whatever the archive holds.
		std::string name;
		/// The bytes in the archive.
		std::string stored_name;
		std::string extra;
		std::string comment;
		std::uint16_t version_made = 0;
		std::uint16_t version_needed = 0;
		std::uint16_t flags = 0;
		std::uint16_t method = 0;
		std::uint16_t dos_time = 0;
		std::uint16_t dos_date = 0;
		std::uint16_t internal_attributes = 0;
		std::uint32_t external_attributes = 0;
		std::uint32_t crc = 0;
		std::uint64_t compressed_size = 0;
		std::uint64_t size = 0;
		/// Of the local header, from the start of the file.
		std::uint64_t offset = 0;

		bool isDirectory() const { return !name.empty() && name.back() == '/'; }
	};

	struct ZipDirectory {
		std::vector<ZipEntry> entries;
		std::string comment;
	};

	enum class ZipReadStatus {
		Ok,
		NoSignature, ///< no end-of-central-directory record: not a zip file, or cut off
		Damaged,     ///< the directory does not fit the file
		MultiDisk,
	};

	ZipReadStatus readZipDirectory(std::FILE* file, ZipDirectory& directory);

	/// Leaves @p file at the entry's compressed data; false when its local
	/// header is not where the directory says.
	bool seekToZipData(std::FILE* file, const ZipEntry& entry);

	/// The local header with name and extra field as they are in @p file,
	/// which is left at the compressed data.
	bool readZipLocalHeader(std::FILE* file, const ZipEntry& entry, std::string& header);

	/// @p with_zip64 reserves room for 64-bit sizes, which must then be
	/// asked for again when the header is rewritten with the final sizes.
	std::string zipLocalHeader(const ZipEntry& entry, bool with_zip64);

	/// The data descriptor that follows an entry with kZipFlagDescriptor.
	std::string zipDataDescriptor(const ZipEntry& entry, const std::string& local_header);

	/// The central directory and end records for @p directory, to stand at @p offset.
	std::string zipDirectoryBytes(const ZipDirectory& directory, std::uint64_t offset);

	/// Whether an entry's sizes or a position need Zip64 fields.
	bool needsZip64(std::uint64_t value);

	/// Bytes of a bounded stretch of a file.
	class BoundedFileSource : public ByteSource {
	public:
		BoundedFileSource(std::FILE* file, std::uint64_t size) : file_(file), left_(size) {}
		std::size_t read(std::uint8_t* data, std::size_t size) override;
		bool failed() const override { return failed_; }
		std::string error() const override { return "unexpected end of file"; }

	private:
		std::FILE* file_;
		std::uint64_t left_;
		bool failed_ = false;
	};

	/// The modification time as the archive has it: UTC seconds from the
	/// extended timestamp field where there is one, else the local DOS time.
	std::time_t zipModificationTime(const ZipEntry& entry);

	/// Stores @p when as the DOS time and in an extended timestamp field.
	void setZipModificationTime(ZipEntry& entry, std::time_t when, bool with_extra);

	void setZipName(ZipEntry& entry, const std::string& utf8_name);

	/// 64-bit fseek from the start and ftell.
	bool seekFile(std::FILE* file, std::uint64_t position);
	std::uint64_t filePosition(std::FILE* file);

}  // namespace wbsh
