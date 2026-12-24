/**
 * @file capturepipe.cpp
 * @brief The pipe and reader thread behind a `$(...)` capture without a file.
 */

#include "capturepipe.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <fcntl.h>
#include <io.h>

#include <atomic>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace wbsh {

	static const DWORD kCapturePipeBytes = 64 * 1024;
	static const DWORD kCancelRetryMs = 1;

	namespace capturepipe_detail {

		struct Collector {
			HANDLE            read_end = nullptr;
			HANDLE            collected = nullptr;
			HANDLE            may_discard = nullptr;
			std::atomic<bool> stopping{ false };
			std::string       text;

			~Collector() {
				if (read_end != nullptr) ::CloseHandle(read_end);
				if (collected != nullptr) ::CloseHandle(collected);
				if (may_discard != nullptr) ::CloseHandle(may_discard);
			}
		};

		enum class ReadResult { Data, Interrupted, Ended };

		static ReadResult readChunk(HANDLE pipe, std::vector<char>& chunk, DWORD& out_got) {
			out_got = 0;
			const DWORD wanted = static_cast<DWORD>(chunk.size());
			if (::ReadFile(pipe, chunk.data(), wanted, &out_got, nullptr) != 0) {
				return ReadResult::Data;
			}

			return ::GetLastError() == ERROR_OPERATION_ABORTED
				? ReadResult::Interrupted
				: ReadResult::Ended;
		}

		static void collectWhileRunning(Collector& collector, std::vector<char>& chunk) {
			while (!collector.stopping) {
				DWORD got = 0;
				if (readChunk(collector.read_end, chunk, got) == ReadResult::Ended) return;

				collector.text.append(chunk.data(), got);
			}
		}

		// Takes only what is in the pipe now, so a background job that never
		// stops writing cannot keep the substitution from ending.
		static void collectBuffered(Collector& collector, std::vector<char>& chunk) {
			DWORD left = 0;
			const HANDLE pipe = collector.read_end;
			if (::PeekNamedPipe(pipe, nullptr, 0, nullptr, &left, nullptr) == 0) return;

			while (left > 0) {
				DWORD got = 0;
				if (readChunk(pipe, chunk, got) == ReadResult::Ended) return;

				collector.text.append(chunk.data(), got);
				left -= got < left ? got : left;
			}
		}

		static void discardRest(HANDLE pipe, std::vector<char>& chunk) {
			DWORD got = 0;
			while (readChunk(pipe, chunk, got) != ReadResult::Ended) continue;
		}

		// CancelSynchronousIo can go on to wait for a read that starts right
		// after the one it cancelled, so the next blocking read is held back
		// until finish() has made its last cancel.
		static void runReader(const std::shared_ptr<Collector>& collector) {
			std::vector<char> chunk(kCapturePipeBytes);
			collectWhileRunning(*collector, chunk);
			collectBuffered(*collector, chunk);
			::SetEvent(collector->collected);

			::WaitForSingleObject(collector->may_discard, INFINITE);
			discardRest(collector->read_end, chunk);
		}

	}  // namespace capturepipe_detail

	using capturepipe_detail::Collector;

	static bool createEvents(Collector& collector) {
		collector.collected = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
		collector.may_discard = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
		return collector.collected != nullptr && collector.may_discard != nullptr;
	}

	static int openPipeWriter(Collector& collector) {
		HANDLE write_end = nullptr;
		if (::CreatePipe(&collector.read_end, &write_end, nullptr, kCapturePipeBytes) == 0) {
			return -1;
		}

		const intptr_t os_handle = reinterpret_cast<intptr_t>(write_end);
		const int fd = _open_osfhandle(os_handle, _O_WRONLY | _O_BINARY);
		if (fd < 0) ::CloseHandle(write_end);
		return fd;
	}

	std::unique_ptr<CapturePipe> CapturePipe::open() {
		auto collector = std::make_shared<Collector>();
		if (!createEvents(*collector)) return nullptr;

		const int writer_fd = openPipeWriter(*collector);
		if (writer_fd < 0) return nullptr;

		std::unique_ptr<CapturePipe> pipe(new CapturePipe());
		pipe->writer_fd_ = writer_fd;
		pipe->reader_ = std::thread(capturepipe_detail::runReader, collector);
		pipe->collector_ = std::move(collector);
		return pipe;
	}

	CapturePipe::~CapturePipe() {
		if (!reader_.joinable()) return;

		::SetEvent(collector_->may_discard);
		reader_.detach();
	}

	// The cancel is repeated because one that lands just before the reader
	// enters ReadFile has no effect.
	std::string CapturePipe::finish() {
		collector_->stopping = true;
		while (::WaitForSingleObject(collector_->collected, kCancelRetryMs) == WAIT_TIMEOUT) {
			::CancelSynchronousIo(reader_.native_handle());
		}

		::SetEvent(collector_->may_discard);
		return std::move(collector_->text);
	}

}  // namespace wbsh
