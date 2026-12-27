#pragma once

/**
 * @file jq_modules.h
 * @brief Finds and compiles what a jq program imports.
 */

#include <map>
#include <string>
#include <vector>

#include "jq_parser.h"

namespace wbsh {
	class Executor;
}

namespace wbsh::jq_detail {

	/// The whole of @p path, or a message without the program's name.
	bool readProgramFile(Executor& exec, const std::string& path, std::string& text,
	                     std::string& problem);

	/// The JSON values of @p path as an array.
	bool readJsonFile(Executor& exec, const std::string& path, Value& values, std::string& problem);

	/// Prints the errors of @p compiled and returns how many there are.
	int reportErrors(const Compiled& compiled);

	/// @p path as an absolute POSIX path.
	std::string absolutePath(Executor& exec, const std::string& path);

	class ModuleTree : public ModuleLoader {
	public:
		ModuleTree(Executor& exec, Program& program, const Names& prelude,
		           std::vector<std::string> library_paths);

		int load(const Import& import, const std::string& origin, Names& names) override;

		/// `~/.jq`, where it is a file. Returns the number of errors.
		int loadPersonalFile(Names& names);

		/// What `modulemeta` gives.
		Value describe(const std::string& name);

		Value searchList() const;

	private:
		struct Library {
			Names definitions;
			int errors = 0;
			bool is_loading = false;
		};

		const Library& library(const std::string& path);
		int loadData(const Import& import, const std::string& path, Names& names);
		std::string find(const std::string& name, const std::vector<std::string>& search,
		                 const std::string& origin, const char* suffix) const;
		std::string expanded(const std::string& directory, const std::string& origin) const;
		std::vector<std::string> searchPaths(const Import& import) const;
		std::string home() const;

		Executor& exec_;
		Program& program_;
		const Names& prelude_;
		std::vector<std::string> library_paths_;
		std::map<std::string, Library> libraries_;
	};

}  // namespace wbsh::jq_detail
