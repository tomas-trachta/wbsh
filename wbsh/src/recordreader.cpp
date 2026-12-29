/**
 * @file recordreader.cpp
 * @brief Reads a stream record by record, a block at a time.
 */

#include "recordreader.h"

#include <cstring>

#include "coreutils_internal.h"

namespace wbsh {

	static const std::size_t kRecordBlock = 64 * 1024;

	RecordReader::RecordReader(std::FILE* stream, char terminator)
		: stream_(stream), terminator_(terminator), block_(kRecordBlock) {
	}

	bool RecordReader::refill() {
		if (ended_) return false;

		position_ = 0;
		length_ = readAvailable(stream_, block_.data(), block_.size());
		ended_ = length_ == 0;
		return !ended_;
	}

	bool RecordReader::next(std::string& record) {
		record.clear();
		for (;;) {
			if (position_ == length_ && !refill()) return !record.empty();

			const char* start = block_.data() + position_;
			const std::size_t available = length_ - position_;
			const void* found = std::memchr(start, terminator_, available);
			if (found == nullptr) {
				record.append(start, available);
				position_ = length_;
				continue;
			}

			const std::size_t size =
				static_cast<std::size_t>(static_cast<const char*>(found) - start);
			record.append(start, size);
			position_ += size + 1;
			return true;
		}
	}

}  // namespace wbsh
