#include "jq_input.h"

#include <cerrno>
#include <cstring>
#include <utility>

#include "coreutils_internal.h"
#include "commandio.h"
#include "interrupt.h"

namespace wbsh::jq_detail {

	static const std::size_t kBufferSize = 1 << 16;

	InputReader::InputReader(Executor& exec, const InputOptions& options,
	                         std::vector<std::string> files)
		: exec_(exec), options_(options), files_(std::move(files)), reader_(options.json) {
		if (files_.empty()) files_.push_back("-");
	}

	InputReader::~InputReader() {
		closeFile();
	}

	// ---- bytes ----

	void InputReader::closeFile() {
		if (file_ == cmdIn()) std::clearerr(cmdIn());
		else if (file_ != nullptr) std::fclose(file_);

		file_ = nullptr;
		name_.clear();
		line_ = 0;
		file_ended_ = false;
	}

	void InputReader::openNextFile() {
		if (next_file_ == files_.size()) return;

		const std::string& name = files_[next_file_++];
		buffer_.clear();
		at_ = 0;
		file_ = name == "-" ? cmdIn() : fopenNative(exec_, name, "rb");
		name_ = name == "-" ? "<stdin>" : name;
		if (file_ != nullptr) return;

		std::fprintf(cmdErr(), "jq: error: Could not open file %s: %s\n", name.c_str(),
			std::strerror(errno));
		++failures_;
	}

	// What was written so far goes out before a read that may have to wait.
	bool InputReader::fillBuffer() {
		if (ctrlCPending()) return false;
		if (!isDiskStream(file_)) std::fflush(cmdOut());

		buffer_.erase(0, at_);
		at_ = 0;
		const std::size_t size = buffer_.size();
		buffer_.resize(size + kBufferSize);
		const std::size_t got = readAvailable(file_, &buffer_[size], kBufferSize);
		buffer_.resize(size + got);
		if (got > 0) return true;

		if (std::ferror(file_) == 0) return false;

		std::fprintf(cmdErr(), "jq: error: %s\n", std::strerror(errno));
		++failures_;
		return false;
	}

	// A line that does not end within a buffer's length comes in pieces.
	void InputReader::readLine() {
		std::size_t searched = at_;
		while (true) {
			const std::size_t newline = buffer_.find('\n', searched);
			if (newline != std::string::npos) {
				chunk_size_ = newline + 1 - at_;
				++line_;
				break;
			}

			if (buffer_.size() - at_ >= kBufferSize) {
				chunk_size_ = buffer_.size() - at_;
				break;
			}

			const std::size_t unread = buffer_.size() - at_;
			if (!fillBuffer()) {
				file_ended_ = true;
				chunk_size_ = buffer_.size() - at_;
				break;
			}

			searched = unread;
		}

		chunk_ = buffer_.data() + at_;
		at_ += chunk_size_;
	}

	// One more piece in chunk_. True when it is the last one of all files.
	bool InputReader::readMore() {
		if (file_ == nullptr || file_ended_) {
			closeFile();
			openNextFile();
		}

		chunk_size_ = 0;
		if (file_ != nullptr) readLine();
		return next_file_ == files_.size() && (file_ == nullptr || file_ended_);
	}

	// ---- values ----

	InputReader::Result InputReader::nextLine(Value& out) {
		std::string text;
		bool found = false;
		bool is_last = false;
		while (!is_last) {
			is_last = readMore();
			if (chunk_size_ == 0) continue;

			found = true;
			const bool whole_line = chunk_[chunk_size_ - 1] == '\n' && !options_.slurp;
			text.append(chunk_, chunk_size_ - (whole_line ? 1 : 0));
			if (whole_line) break;
		}

		if (!found && (!options_.slurp || slurped_)) return Result::End;

		slurped_ = true;
		out = Value::string(repairUtf8(std::move(text)));
		return Result::Value;
	}

	InputReader::Result InputReader::nextJson(Value& out) {
		while (true) {
			if (!reader_.hasInput()) {
				was_last_ = readMore();
				reader_.feed(chunk_, chunk_size_, was_last_);
			}

			const JsonReader::Result result = reader_.next(out);
			if (result == JsonReader::Result::Error) return Result::Error;
			if (result == JsonReader::Result::Value) {
				if (!options_.slurp) return Result::Value;
				values_.push_back(std::move(out));
				continue;
			}

			if (was_last_) break;
		}

		if (!options_.slurp || slurped_) return Result::End;

		slurped_ = true;
		out = Value::array(std::move(values_));
		return Result::Value;
	}

	InputReader::Result InputReader::next(Value& out) {
		return options_.raw ? nextLine(out) : nextJson(out);
	}

	std::string InputReader::position() const {
		return name_.empty() ? "<unknown>" : name_ + ":" + std::to_string(line_);
	}

	Value InputReader::fileName() const {
		return name_.empty() ? Value() : Value::string(name_);
	}

}  // namespace wbsh::jq_detail
