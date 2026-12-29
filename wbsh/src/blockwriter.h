#pragma once

/**
 * @file blockwriter.h
 * @brief Collects a command's output and writes it in large blocks.
 */

#include <cstdio>
#include <string>
#include <string_view>

namespace wbsh {

	/**
	 * @brief Text on its way to a stream, written a block at a time.
	 *
	 * A write per line, or per byte, takes the stream's lock each time, which
	 * cost the text tools more than the work on the text. A RecordReader
	 * given the writer flushes it before waiting for more input, so batching
	 * does not hold back what a slow producer's lines turned into.
	 */
	class BlockWriter {
	public:
		explicit BlockWriter(std::FILE* stream);
		~BlockWriter();

		BlockWriter(const BlockWriter&) = delete;
		BlockWriter& operator=(const BlockWriter&) = delete;

		/// Append here, then call drain().
		std::string& text() { return text_; }

		/// Writes the text once there is a block of it; false when the stream has failed.
		bool drain();

		/// Writes the text now; false when the stream has failed.
		bool flush();

	private:
		std::FILE* stream_;
		std::string text_;
		bool failed_ = false;
	};

	/// Appends @p number in decimal.
	void appendDecimal(std::string& out, long long number);

	/// Appends @p text with @p pad in front up to @p width.
	void appendPadded(std::string& out, std::string_view text, std::size_t width, char pad = ' ');

	/// Appends @p number in @p base (2 to 16), padded.
	void appendInBase(std::string& out, unsigned long long number, int base, std::size_t width,
	                  char pad = '0');

}  // namespace wbsh
