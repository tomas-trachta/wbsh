/**
 * @file make_output.cpp
 * @brief `make -O`: what a recipe writes is held in temporary files and
 *        printed in one piece, so parallel jobs do not mix their output.
 */

#include "make_internal.h"

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  define NOMINMAX
#  include <windows.h>

#  include <io.h>
#endif /* _WIN32 */

#include <cstdio>
#include <string>

#include "capturefile.h"
#include "commandio.h"

namespace wbsh::make_detail {

	using CompareHandlesFn = BOOL (WINAPI*)(HANDLE, HANDLE);

	static bool isConsole(HANDLE handle) {
		DWORD mode = 0;
		return ::GetConsoleMode(handle, &mode) != 0;
	}

	// With one destination one file is enough, and it keeps the order of the
	// lines on stdout and stderr.
	static bool sameDestination() {
		const HANDLE out = reinterpret_cast<HANDLE>(_get_osfhandle(1));
		const HANDLE err = reinterpret_cast<HANDLE>(_get_osfhandle(2));
		if (isConsole(out) && isConsole(err)) return true;

		static const CompareHandlesFn same_object = reinterpret_cast<CompareHandlesFn>(
			reinterpret_cast<void*>(::GetProcAddress(::GetModuleHandleW(L"kernelbase.dll"),
				"CompareObjectHandles")));
		return same_object != nullptr && same_object(out, err) != 0;
	}

	bool openHeldOutput(HeldOutput& held) {
		if (held.out != nullptr) return true;

		held.out = takeCaptureFile();
		if (held.out == nullptr || sameDestination()) return held.out != nullptr;

		held.err = takeCaptureFile();
		return true;
	}

	static void printHeld(const std::string& text, std::FILE* stream) {
		std::fwrite(text.data(), 1, text.size(), stream);
		std::fflush(stream);
	}

	static std::string takeText(void*& file) {
		if (file == nullptr) return {};

		const std::string text = readCaptureFile(file);
		releaseCaptureFile(file);
		file = nullptr;
		return text;
	}

	static void lockOutput(const Make& make) {
		if (make.output_lock != nullptr) ::WaitForSingleObject(make.output_lock, INFINITE);
	}

	static void unlockOutput(const Make& make) {
		if (make.output_lock != nullptr) ::ReleaseMutex(make.output_lock);
	}

	void printHeldOutput(Make& make, HeldOutput& held) {
		const std::string out = takeText(held.out);
		const std::string err = takeText(held.err);
		if (out.empty() && err.empty()) return;

		lockOutput(make);
		if (make.brackets_output) announceDirectory(make, "Entering");
		printHeld(out, cmdOut());
		printHeld(err, cmdErr());
		if (make.brackets_output) announceDirectory(make, "Leaving");
		unlockOutput(make);
	}

	static int replaceFd(int fd, void* file) {
		const int saved = _dup(fd);
		const int target = openCaptureFd(file);
		if (target < 0) return saved;

		_dup2(target, fd);
		_close(target);
		return saved;
	}

	static void restoreFd(int fd, int saved) {
		if (saved < 0) return;

		_dup2(saved, fd);
		_close(saved);
	}

	OutputRedirect::OutputRedirect(const HeldOutput& held) {
		if (held.out == nullptr) return;

		std::fflush(cmdOut());
		std::fflush(cmdErr());
		saved_out_ = replaceFd(1, held.out);
		saved_err_ = replaceFd(2, held.err == nullptr ? held.out : held.err);
	}

	OutputRedirect::~OutputRedirect() {
		std::fflush(cmdOut());
		std::fflush(cmdErr());
		restoreFd(1, saved_out_);
		restoreFd(2, saved_err_);
	}

}  // namespace wbsh::make_detail
