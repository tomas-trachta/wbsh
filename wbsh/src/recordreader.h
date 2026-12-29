#pragma once

/**
 * @file recordreader.h
 * @brief Reads a stream record by record, a block at a time.
 */

#include <cstddef>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace wbsh {

	class BlockWriter;

	/**
	 * @brief Splits a stream into terminated records.
	 *
	 * Takes what has arrived instead of waiting for a full block, so a slow
	 * producer's lines are passed on as they come. It reads ahead: a caller
	 * that stops early has taken more from the stream than it was given.
	 */
	class RecordReader {
	public:
		/// @p output, when given, is flushed before each wait for more input.
		explicit RecordReader(std::FILE* stream, char terminator = '\n',
		                      BlockWriter* output = nullptr);

		/// Points @p record at the next one, without its terminator, until the
		/// next call. The last record may lack one, and counts unless it is empty.
		bool next(std::string_view& record);

		/// The same, copied.
		bool next(std::string& record);

		/// Whether the last record given had its terminator, which then
		/// follows it in memory.
		bool terminated() const { return terminated_; }

	private:
		bool refill();

		std::FILE* stream_;
		char terminator_;
		BlockWriter* output_;
		bool ended_ = false;
		bool terminated_ = false;
		std::vector<char> block_;
		std::size_t position_ = 0;
		std::size_t length_ = 0;
	};

}  // namespace wbsh
