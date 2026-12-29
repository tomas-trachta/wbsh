/**
 * @file recordreader.cpp
 * @brief Reads a stream record by record, a block at a time.
 */

#include "recordreader.h"

#include <cstring>

#include "blockwriter.h"
#include "coreutils_internal.h"

namespace wbsh {

	static const std::size_t kRecordBlock = 64 * 1024;

	RecordReader::RecordReader(std::FILE* stream, char terminator, BlockWriter* output)
		: stream_(stream), terminator_(terminator), output_(output), block_(kRecordBlock) {
	}

	// Moves the record that has begun to the front and reads on behind it.
	bool RecordReader::refill() {
		if (ended_) return false;
		if (output_ != nullptr) output_->flush();

		length_ -= position_;
		std::memmove(block_.data(), block_.data() + position_, length_);
		position_ = 0;
		if (length_ > block_.size() / 2) block_.resize(block_.size() * 2);

		const std::size_t got = readAvailable(stream_, block_.data() + length_,
			block_.size() - length_);
		length_ += got;
		ended_ = got == 0;
		return !ended_;
	}

	bool RecordReader::next(std::string_view& record) {
		std::size_t searched = 0;
		const void* found = nullptr;
		for (;;) {
			const std::size_t available = length_ - position_;
			found = std::memchr(block_.data() + position_ + searched, terminator_,
				available - searched);
			searched = available;
			if (found != nullptr || !refill()) break;
		}

		const char* start = block_.data() + position_;
		const std::size_t size = found == nullptr ? length_ - position_
			: static_cast<std::size_t>(static_cast<const char*>(found) - start);
		record = std::string_view(start, size);
		terminated_ = found != nullptr;
		position_ += size + (terminated_ ? 1 : 0);
		return terminated_ || size > 0;
	}

	bool RecordReader::next(std::string& record) {
		std::string_view found;
		const bool any = next(found);
		record.assign(found);
		return any;
	}

}  // namespace wbsh
