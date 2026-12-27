/**
 * @file helpbuiltin.cpp
 * @brief The `help` builtin: topics for the shell's builtins, its keywords
 *        and the commands wbsh carries.
 */

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "diagnostics.h"
#include "executor.h"
#include "fnmatch.h"
#include "help_topics.h"
#include "man_pages.h"

namespace wbsh {

	namespace help_detail {

		static const std::size_t kColumns = 5;
		static const int kUsageStatus = 2;

		enum class Style { Full, Summary, Synopsis, Manual };

		struct Topic {
			std::string name;
			std::string synopsis;
			std::string summary;
			bool shell = false;    // a builtin of bash or a keyword
			bool page = false;     // `man` has it
		};

		static Topic builtinTopic(Executor& exec, const std::string& name) {
			Topic topic;
			topic.name = name;
			const PluginCommand* plugin = exec.pluginCommand(name);
			const ManPage* page = plugin != nullptr ? nullptr : findManPage(name);
			if (page != nullptr) {
				topic.synopsis = page->synopsis;
				topic.summary = page->summary;
				topic.shell = page->kind == ManKind::Shell;
				topic.page = true;
			} else if (plugin != nullptr) {
				topic.synopsis = plugin->usage;
				topic.summary = plugin->summary.empty() ? "a command added by a util"
					: plugin->summary;
			}

			return topic;
		}

		// Names that start with `__` are hooks for the tests.
		static std::vector<Topic> allTopics(Executor& exec) {
			std::vector<Topic> topics;
			for (const std::string& name : exec.builtinNames()) {
				if (name.compare(0, 2, "__") != 0) topics.push_back(builtinTopic(exec, name));
			}

			for (const KeywordTopic* at = keywordTopicsBegin(); at != keywordTopicsEnd(); ++at) {
				topics.push_back({ at->name, at->synopsis, at->summary, true, false });
			}

			std::sort(topics.begin(), topics.end(),
				[](const Topic& left, const Topic& right) { return left.name < right.name; });
			return topics;
		}

		template <typename Matches>
		static std::vector<Topic> selected(const std::vector<Topic>& topics, Matches matches) {
			std::vector<Topic> found;
			std::copy_if(topics.begin(), topics.end(), std::back_inserter(found), matches);
			return found;
		}

		// As in bash, a pattern that matches no name as a whole is taken as
		// the start of one.
		static std::vector<Topic> matching(const std::vector<Topic>& topics,
		                                   const std::string& pattern) {
			std::vector<Topic> found = selected(topics, [&pattern](const Topic& topic) {
				return topic.name == pattern;
			});
			if (!found.empty()) return found;

			found = selected(topics, [&pattern](const Topic& topic) {
				return fnmatchFull(pattern, topic.name);
			});
			if (!found.empty()) return found;

			return selected(topics, [&pattern](const Topic& topic) {
				return topic.name.compare(0, pattern.size(), pattern) == 0;
			});
		}

		static void printColumns(const std::vector<Topic>& topics, bool shell) {
			std::size_t shown = 0;
			for (const Topic& topic : topics) {
				if (topic.shell != shell) continue;

				const bool last = ++shown % kColumns == 0;
				if (last) std::printf("  %s\n", topic.name.c_str());
				else      std::printf("  %-14s", topic.name.c_str());
			}

			if (shown % kColumns != 0) std::printf("\n");
		}

		static void printIndex(const std::vector<Topic>& topics) {
			std::printf("Shell builtins and keywords; `help NAME` explains one:\n\n");
			printColumns(topics, true);
			std::printf("\nCommands built into wbsh; `man NAME` or `NAME --help` tells more:\n\n");
			printColumns(topics, false);
		}

		static void printSynopsis(const Topic& topic) {
			std::string line = topic.name + ": ";
			for (const char letter : topic.synopsis.empty() ? topic.name : topic.synopsis) {
				line.push_back(letter);
				if (letter == '\n') line += topic.name + ": ";
			}

			std::printf("%s\n", line.c_str());
		}

		static void printFull(const Topic& topic) {
			printSynopsis(topic);
			if (!topic.summary.empty()) std::printf("    %s\n", topic.summary.c_str());
			if (topic.shell) {
				printHelpText(topic.name);
			} else if (topic.page) {
				std::printf("\n    See `man %s` for more.\n", topic.name.c_str());
			}
		}

		static void printTopic(Executor& exec, const Topic& topic, Style style) {
			switch (style) {
				case Style::Summary:
					std::printf("%s - %s\n", topic.name.c_str(), topic.summary.c_str());
					return;
				case Style::Synopsis:
					printSynopsis(topic);
					return;
				case Style::Manual:
					if (!topic.page) break;

					std::fflush(stdout);
					exec.executeText("man -- " + topic.name, "help");
					return;
				default:
					break;
			}

			printFull(topic);
		}

		static bool takeOption(char letter, Style& style) {
			switch (letter) {
				case 'd':
					style = Style::Summary;
					return true;
				case 's':
					style = Style::Synopsis;
					return true;
				case 'm':
					style = Style::Manual;
					return true;
				default:
					shellErrorf("help: -%c: invalid option\n", letter);
					std::fprintf(stderr, "help: usage: help [-dms] [PATTERN ...]\n");
					return false;
			}
		}

		static bool takeOptions(const std::vector<std::string>& args, std::size_t& first,
		                        Style& style) {
			for (first = 0; first < args.size(); ++first) {
				const std::string& arg = args[first];
				if (arg.size() < 2 || arg[0] != '-') return true;
				if (arg == "--") {
					++first;
					return true;
				}

				for (std::size_t i = 1; i < arg.size(); ++i) {
					if (!takeOption(arg[i], style)) return false;
				}
			}

			return true;
		}

	}  // namespace help_detail

	void printHelpText(const std::string& name) {
		const char* text = helpText(name);
		if (text == nullptr) return;

		std::string out = "\n    ";
		for (const char* at = text; *at != '\0'; ++at) {
			out.push_back(*at);
			const bool more = *at == '\n' && at[1] != '\n' && at[1] != '\0';
			if (more) out += "    ";
		}

		std::printf("%s\n", out.c_str());
	}

	int helpBuiltin(Executor& exec, const std::vector<std::string>& args) {
		help_detail::Style style = help_detail::Style::Full;
		std::size_t first = 0;
		if (!help_detail::takeOptions(args, first, style)) return help_detail::kUsageStatus;

		const std::vector<help_detail::Topic> topics = help_detail::allTopics(exec);
		if (first == args.size()) {
			help_detail::printIndex(topics);
			return 0;
		}

		int status = 0;
		bool separate = false;
		for (std::size_t i = first; i < args.size(); ++i) {
			const std::vector<help_detail::Topic> found = help_detail::matching(topics, args[i]);
			if (found.empty()) {
				shellErrorf("help: no help topics match '%s'\n", args[i].c_str());
				status = 1;
			}

			for (const help_detail::Topic& topic : found) {
				if (separate && style == help_detail::Style::Full) std::printf("\n");
				help_detail::printTopic(exec, topic, style);
				separate = true;
			}
		}

		return status;
	}

}  // namespace wbsh
