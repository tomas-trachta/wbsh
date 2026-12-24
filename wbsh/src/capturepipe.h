#pragma once

/**
 * @file capturepipe.h
 * @brief Captures `$(...)` output without a file, for when the temp
 *        directory cannot be written (an AppContainer, a bad %TEMP%).
 */

#include <memory>
#include <string>
#include <thread>

namespace wbsh {

	namespace capturepipe_detail {
		struct Collector;
	}

	class CapturePipe {
	public:
		/// Null when no pipe could be created.
		static std::unique_ptr<CapturePipe> open();

		CapturePipe(const CapturePipe&) = delete;
		CapturePipe& operator=(const CapturePipe&) = delete;
		~CapturePipe();

		/// The CRT descriptor to write into; the caller closes it.
		int writerFd() const { return writer_fd_; }

		/// Everything written so far. Call it once, with the caller's own
		/// writers closed. A background job that still holds the pipe is not
		/// waited for: what it writes later is read and dropped, so it never
		/// blocks or fails on it.
		std::string finish();

	private:
		CapturePipe() = default;

		std::shared_ptr<capturepipe_detail::Collector> collector_;
		std::thread                                    reader_;
		int                                            writer_fd_ = -1;
	};

}  // namespace wbsh
