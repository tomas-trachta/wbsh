#pragma once

/**
 * @file fzf_options.h
 * @brief The command line of the built-in `fzf`, and `$FZF_DEFAULT_OPTS`.
 */

#include <cstddef>
#include <string>
#include <vector>

#include "fzf_match.h"

namespace wbsh {

	class Executor;

	/// `--height`: rows, or percent of the screen, or what the screen has less that many.
	struct FzfHeight {
		std::size_t amount = 0;       ///< 0 is the usual height
		bool percent = false;
		bool less_than_screen = false;
	};

	struct FzfOptions {
		enum class Action { Pick, Filter, ShowHelp, ShowVersion, ShowBashSetup };

		Action action = Action::Pick;
		FzfSearchOptions search;
		std::string query;
		std::string prompt = "> ";
		std::vector<std::string> header;
		std::size_t header_lines = 0;
		std::size_t most_chosen = 1;    ///< `--multi`
		FzfHeight height;
		bool sort = true;
		bool tac = false;
		bool ansi = false;
		bool cycle = false;
		bool read_zero = false;
		bool print_zero = false;
		bool print_query = false;
		bool select_one = false;
		bool exit_zero = false;

		bool multi() const { return most_chosen > 1; }

		/// Whether a list that knows none of the options would do as well.
		bool plain() const;
	};

	/// Reads `$FZF_DEFAULT_OPTS`, then @p args. False once an error is reported.
	/// What only the real fzf knows is an error in @p args, and left out of the variable.
	bool parseFzfOptions(Executor& exec, const std::vector<std::string>& args, FzfOptions& out);

	std::string fzfHelpText();
	std::string fzfBashSetup();

}  // namespace wbsh
