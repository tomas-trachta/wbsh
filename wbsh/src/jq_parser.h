#pragma once

/**
 * @file jq_parser.h
 * @brief Compiles jq source to the tree of jq_ast.h.
 */

#include <cstddef>
#include <string>
#include <vector>

#include "jq_ast.h"

namespace wbsh::jq_detail {

	/// Something the source can name.
	struct Name {
		enum class Kind { Function, Parameter, Variable, Constant, Label };

		Kind kind = Kind::Function;
		std::string name;
		std::size_t arity = 0;
		std::size_t depth = 0;
		std::size_t parameter = 0;
		const Function* function = nullptr;
		Value constant;
	};

	using Names = std::vector<Name>;

	/// An `import` or `include` as `modulemeta` describes it.
	struct Import {
		std::string path;
		std::string alias;
		bool is_data = false;
		Value metadata;
	};

	class ModuleLoader {
	public:
		virtual ~ModuleLoader() = default;
		/// Adds the names of the module to @p names. Reports its own errors
		/// and returns how many there were.
		virtual int load(const Import& import, const std::string& origin, Names& names) = 0;
	};

	struct Source {
		std::string text;
		std::string name = "<top-level>";
		/// The directory that relative module paths start from.
		std::string origin;
	};

	struct Compiled {
		const Node* main = nullptr;
		Names definitions;
		std::vector<Import> imports;
		Value metadata;
		std::vector<std::string> errors;
	};

	/// @p globals are the names known at the start. Without @p loader,
	/// imports are only listed.
	Compiled compile(Program& program, const Source& source, const Names& globals,
	                 ModuleLoader* loader);

}  // namespace wbsh::jq_detail
