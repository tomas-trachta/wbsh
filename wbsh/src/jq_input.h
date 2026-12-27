#pragma once

/**
 * @file jq_input.h
 * @brief The inputs of the bundled `jq`: standard input or the named files.
 */

#include <cstdio>
#include <string>
#include <vector>

#include "jq_json.h"
#include "jq_value.h"

namespace wbsh {
	class Executor;
}

namespace wbsh::jq_detail {

	struct InputOptions {
		/// Lines as strings instead of JSON.
		bool raw = false;
		/// Everything in one value.
		bool slurp = false;
		JsonOptions json;
	};

	/// Reads the files one after the other, as if they were one, and line by
	/// line, so that messages can name the line an input ends on.
	class InputReader {
	public:
		enum class Result { Value, Error, End };

		InputReader(Executor& exec, const InputOptions& options, std::vector<std::string> files);
		~InputReader();
		InputReader(const InputReader&) = delete;
		InputReader& operator=(const InputReader&) = delete;

		/// The next input, or a parse error's message, in @p out.
		Result next(Value& out);

		/// `file:line`, or `<unknown>` when no file is open.
		std::string position() const;
		Value fileName() const;
		double lineNumber() const { return static_cast<double>(line_); }

		/// How many files could not be read.
		int failures() const { return failures_; }

	private:
		Result nextLine(Value& out);
		Result nextJson(Value& out);
		bool readMore();
		void openNextFile();
		void closeFile();
		void readLine();
		bool fillBuffer();

		Executor& exec_;
		InputOptions options_;
		std::vector<std::string> files_;
		std::size_t next_file_ = 0;
		JsonReader reader_;

		std::FILE* file_ = nullptr;
		std::string name_;
		std::string buffer_;
		std::size_t at_ = 0;
		const char* chunk_ = "";
		std::size_t chunk_size_ = 0;
		bool file_ended_ = false;
		std::size_t line_ = 0;
		int failures_ = 0;

		bool was_last_ = false;
		bool slurped_ = false;
		Items values_;
	};

}  // namespace wbsh::jq_detail
