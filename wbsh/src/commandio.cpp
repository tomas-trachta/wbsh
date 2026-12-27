/**
 * @file commandio.cpp
 * @brief The standard streams of the command running on this thread.
 */

#include "commandio.h"

namespace wbsh {

	static thread_local StandardStreams t_streams{ nullptr, nullptr, nullptr };

	std::FILE* cmdIn() {
		return t_streams.in != nullptr ? t_streams.in : stdin;
	}

	std::FILE* cmdOut() {
		return t_streams.out != nullptr ? t_streams.out : stdout;
	}

	std::FILE* cmdErr() {
		return t_streams.err != nullptr ? t_streams.err : stderr;
	}

	StandardStreams commandStreams() {
		return StandardStreams{ cmdIn(), cmdOut(), cmdErr() };
	}

	CommandStreams::CommandStreams(const StandardStreams& streams) : outer_(t_streams) {
		t_streams = streams;
	}

	CommandStreams::~CommandStreams() {
		t_streams = outer_;
	}

}  // namespace wbsh
