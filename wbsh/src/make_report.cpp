/**
 * @file make_report.cpp
 * @brief make's diagnostics, worded the way GNU make words them.
 */

#include "make_internal.h"

#include <cstdio>
#include <string>

#include "commandio.h"
#include "executor.h"

namespace wbsh::make_detail {

	static std::string programNameAt(int level) {
		if (level == 0) return "make";
		return "make[" + std::to_string(level) + "]";
	}

	std::string programName(const Make& make) {
		return programNameAt(make.level);
	}

	static std::string locationPrefix(const Make& make, const Location& where) {
		if (where.file.empty()) return programName(make) + ": ";
		return where.file + ":" + std::to_string(where.line) + ": ";
	}

	static void writeStderr(const std::string& text) {
		std::fflush(cmdOut());
		std::fputs(text.c_str(), cmdErr());
		std::fflush(cmdErr());
	}

	void reportFatal(Make& make, const Location& where, const std::string& message) {
		if (make.fatal) return;

		make.fatal = true;
		writeStderr(locationPrefix(make, where) + "*** " + message + ".  Stop.\n");
	}

	void reportWarning(const Make& make, const Location& where, const std::string& message) {
		writeStderr(locationPrefix(make, where) + message + "\n");
	}

	void reportError(const Make& make, const std::string& message) {
		writeStderr(programName(make) + ": " + message + "\n");
	}

	void reportPlainWarning(int level, const std::string& message) {
		writeStderr(programNameAt(level) + ": warning: " + message + "\n");
	}

	void announceDirectory(const Make& make, const char* verb) {
		reportMessage(make, std::string(verb) + " directory '" + make.exec.env().get("PWD") + "'");
	}

	void reportMessage(const Make& make, const std::string& message) {
		printLine(programName(make) + ": " + message);
	}

	void printLine(const std::string& text) {
		std::fputs(text.c_str(), cmdOut());
		std::fputc('\n', cmdOut());
		std::fflush(cmdOut());
	}

}  // namespace wbsh::make_detail
