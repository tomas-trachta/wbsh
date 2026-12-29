/**
 * @file blockwriter.cpp
 * @brief Collects a command's output and writes it in large blocks.
 */

#include "blockwriter.h"

#include <charconv>

namespace wbsh {

	static const std::size_t kOutputBlock = 64 * 1024;

	BlockWriter::BlockWriter(std::FILE* stream) : stream_(stream) {
	}

	BlockWriter::~BlockWriter() {
		flush();
	}

	bool BlockWriter::drain() {
		if (text_.size() >= kOutputBlock) flush();
		return !failed_;
	}

	bool BlockWriter::flush() {
		if (!text_.empty()) std::fwrite(text_.data(), 1, text_.size(), stream_);

		text_.clear();
		failed_ = std::ferror(stream_) != 0;
		return !failed_;
	}

	void appendDecimal(std::string& out, long long number) {
		char digits[24];
		const std::to_chars_result result = std::to_chars(digits, digits + sizeof(digits), number);
		out.append(digits, result.ptr);
	}

	void appendPadded(std::string& out, std::string_view text, std::size_t width, char pad) {
		if (text.size() < width) out.append(width - text.size(), pad);
		out.append(text);
	}

	void appendInBase(std::string& out, unsigned long long number, int base, std::size_t width,
	                  char pad) {
		char digits[64];
		const std::to_chars_result result =
			std::to_chars(digits, digits + sizeof(digits), number, base);
		const std::size_t length = static_cast<std::size_t>(result.ptr - digits);
		appendPadded(out, std::string_view(digits, length), width, pad);
	}

}  // namespace wbsh
