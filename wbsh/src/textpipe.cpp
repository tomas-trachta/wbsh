/**
 * @file textpipe.cpp
 * @brief The pipe and writer thread behind a descriptor that reads a text.
 */

#include "textpipe.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <fcntl.h>
#include <io.h>

#include <cerrno>
#include <string>
#include <thread>
#include <utility>

namespace wbsh {

	// Runs until the text is written or the reader has gone.
	static void feedText(HANDLE write_end, std::string text) {
		std::size_t sent = 0;
		while (sent < text.size()) {
			DWORD written = 0;
			const DWORD chunk = static_cast<DWORD>(text.size() - sent);
			if (::WriteFile(write_end, text.data() + sent, chunk, &written, nullptr) == 0) break;
			sent += written;
		}

		::CloseHandle(write_end);
	}

	int openTextPipe(std::string text) {
		HANDLE read_end = nullptr;
		HANDLE write_end = nullptr;
		if (::CreatePipe(&read_end, &write_end, nullptr, 0) == 0) {
			errno = EMFILE;
			return -1;
		}

		const int fd = _open_osfhandle(reinterpret_cast<intptr_t>(read_end), _O_RDONLY | _O_BINARY);
		if (fd < 0) {
			::CloseHandle(read_end);
			::CloseHandle(write_end);
			return -1;
		}

		std::thread(feedText, write_end, std::move(text)).detach();
		return fd;
	}

}  // namespace wbsh
