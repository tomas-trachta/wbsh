#pragma once

/**
 * @file zipentry.h
 * @brief Unpacking, packing and copying single zip entries, and the few
 *        other things that `zip` and `unzip` share beyond the file format.
 */

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "bytestream.h"
#include "zipformat.h"

namespace wbsh {

	struct UnpackResult {
		bool ok = false;
		bool unsupported = false;
		bool interrupted = false;
		std::string error;
	};

	/// Decompresses one entry and checks its size and CRC. Not ok with an
	/// empty error means that the sink refused the data.
	UnpackResult unpackZipEntry(std::FILE* file, const ZipEntry& entry, ByteSink& sink);

	enum class PackStatus { Ok, ReadFailed, WriteFailed, Interrupted };

	struct PackSettings {
		/// 0 stores, 1 to 9 deflate.
		int level = 6;
		/// Reserves 64-bit sizes; needed when the input may reach 4 GB.
		bool zip64 = false;
	};

	/// Appends @p in to the archive @p out as @p entry, whose sizes, CRC,
	/// method and offset are filled in. Data that does not get smaller is
	/// stored when @p in can be read again. On failure @p out is back where
	/// it was.
	PackStatus packZipEntry(std::FILE* in, std::FILE* out, const PackSettings& settings,
	                        ZipEntry& entry);

	/// Copies an entry of the archive @p in to @p out as it is, compressed
	/// data and local header included, and moves entry.offset.
	PackStatus copyZipEntry(std::FILE* in, std::FILE* out, ZipEntry& entry);

	/// Copies @p size bytes from where @p in stands.
	PackStatus copyBytes(std::FILE* in, std::FILE* out, std::uint64_t size);

	/// Info-ZIP's "deflated 53%".
	int zipSavedPercent(std::uint64_t size, std::uint64_t compressed);

	const char* zipProblemText(ZipReadStatus status);

	/// Info-ZIP's list options take every word up to the next option or a
	/// lone `@`: `-x a b` becomes `-x a -x b`. @p list_options are their
	/// letters, @p value_options those that take one value.
	std::vector<std::string> withRepeatedListOptions(const std::vector<std::string>& args,
	                                                 const std::string& list_options,
	                                                 const std::string& value_options);

}  // namespace wbsh
