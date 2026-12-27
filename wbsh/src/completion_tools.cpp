/**
 * @file completion_tools.cpp
 * @brief Completion words read from files and from the system: make targets,
 *        ssh hosts, signals, processes, scoop's apps.
 */

#include "completion_tools.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "coreutils_internal.h"
#include "environment.h"
#include "executor.h"
#include "fnmatch.h"
#include "pathconv.h"
#include "signals.h"

namespace wbsh {

	namespace fs = std::filesystem;

	namespace completion_tools_detail {

		static fs::path nativePath(Executor& exec, const std::string& path) {
			return utf8ToPath(exec.pathConv().toWin32(path));
		}

		static bool isFile(const fs::path& path) {
			std::error_code ec;
			return fs::is_regular_file(path, ec);
		}

		static bool startsWith(const std::string& text, const char* prefix) {
			return text.rfind(prefix, 0) == 0;
		}

		static std::vector<std::string> sortedNames(const std::set<std::string>& names) {
			return std::vector<std::string>(names.begin(), names.end());
		}

		static std::vector<std::string> wordsOf(const std::string& text) {
			std::istringstream stream(text);
			std::vector<std::string> words;
			std::string word;
			while (stream >> word) words.push_back(word);
			return words;
		}

	}  // namespace completion_tools_detail

	namespace completion_tools_detail {

		// The value of an option given as `-C dir`, `-Cdir` or `--directory=dir`.
		static std::string optionValue(const TypedWords& words, const std::string& letter,
		                               const std::string& name) {
			std::string value;
			for (std::size_t i = 1; i < words.size(); ++i) {
				const std::string& word = words[i];
				const bool separate = word == letter || word == name;
				if (separate && i + 1 < words.size()) {
					value = words[++i];
				} else if (word.rfind(name + "=", 0) == 0) {
					value = word.substr(name.size() + 1);
				} else if (word.rfind(letter, 0) == 0 && word != letter) {
					value = word.substr(letter.size());
				}
			}

			return value;
		}

		static fs::path makefileFor(Executor& exec, const TypedWords& words) {
			const std::string directory = optionValue(words, "-C", "--directory");
			const fs::path base = nativePath(exec, directory.empty() ? "." : directory);
			const std::string given = optionValue(words, "-f", "--file");
			if (!given.empty()) return base / nativePath(exec, given);

			for (const char* const name : { "GNUmakefile", "makefile", "Makefile" }) {
				if (isFile(base / name)) return base / name;
			}

			return {};
		}

		// The targets named before the colon of a rule, or nothing for a
		// recipe, an assignment, a pattern rule or a name made of variables.
		static std::vector<std::string> targetsOf(const std::string& line) {
			const bool names_target = !line.empty()
				&& (std::isalnum(static_cast<unsigned char>(line[0])) || line[0] == '_');
			const std::size_t colon = line.find(':');
			if (!names_target || colon == std::string::npos) return {};
			if (line.find_first_of("=$%#") < colon) return {};

			const std::size_t after = line.find_first_not_of(':', colon);
			if (after != std::string::npos && line[after] == '=') return {};

			return wordsOf(line.substr(0, colon));
		}

	}  // namespace completion_tools_detail

	std::vector<std::string> makeTargets(Executor& exec, const TypedWords& words) {
		std::ifstream file(completion_tools_detail::makefileFor(exec, words));
		std::set<std::string> targets;
		std::string line;
		while (std::getline(file, line)) {
			for (const std::string& target : completion_tools_detail::targetsOf(line)) {
				targets.insert(target);
			}
		}

		return completion_tools_detail::sortedNames(targets);
	}

	namespace completion_tools_detail {

		static const int kMaxIncludeDepth = 4;

		static void addConfigHosts(const fs::path& file, int depth, std::set<std::string>& hosts);

		// `Include` takes patterns in the last component, relative to ~/.ssh.
		static void addIncludedHosts(const fs::path& ssh_dir, const std::string& pattern,
		                             int depth, std::set<std::string>& hosts) {
			const fs::path given = utf8ToPath(pattern);
			const fs::path full = given.is_absolute() ? given : ssh_dir / given;
			const std::string wanted = pathToUtf8(full.filename());
			std::error_code ec;
			for (const auto& entry : fs::directory_iterator(full.parent_path(), ec)) {
				const std::string name = pathToUtf8(entry.path().filename());
				if (fnmatchFull(wanted, name)) addConfigHosts(entry.path(), depth + 1, hosts);
			}
		}

		static std::string lowerCase(std::string text) {
			for (char& letter : text) {
				letter = static_cast<char>(std::tolower(static_cast<unsigned char>(letter)));
			}

			return text;
		}

		static bool isHostPattern(const std::string& word) {
			return word.find_first_of("*?!") != std::string::npos;
		}

		static void addConfigHosts(const fs::path& file, int depth, std::set<std::string>& hosts) {
			if (depth > kMaxIncludeDepth) return;

			std::ifstream config(file);
			std::string line;
			while (std::getline(config, line)) {
				std::vector<std::string> words = wordsOf(line);
				if (words.size() < 2) continue;

				const std::string keyword = lowerCase(words[0]);
				words.erase(words.begin());
				for (const std::string& word : words) {
					if (keyword == "include") {
						addIncludedHosts(file.parent_path(), word, depth, hosts);
					} else if (keyword == "host" && !isHostPattern(word)) {
						hosts.insert(word);
					}
				}
			}
		}

		// `[host]:port` as `host`.
		static std::string withoutPort(const std::string& host) {
			const std::size_t bracket = host.find(']');
			if (host.empty() || host[0] != '[' || bracket == std::string::npos) return host;

			return host.substr(1, bracket - 1);
		}

		// Hashed names (`|1|...`) and marked lines (`@revoked ...`) say nothing.
		static void addKnownHosts(const fs::path& file, std::set<std::string>& hosts) {
			std::ifstream known(file);
			std::string line;
			while (std::getline(known, line)) {
				if (line.empty() || line.find_first_of("|@#") == 0) continue;

				std::istringstream names(line.substr(0, line.find(' ')));
				std::string name;
				while (std::getline(names, name, ',')) hosts.insert(withoutPort(name));
			}
		}

	}  // namespace completion_tools_detail

	std::vector<std::string> sshHosts(Executor& exec) {
		const fs::path ssh_dir =
			completion_tools_detail::nativePath(exec, exec.env().get("HOME")) / ".ssh";
		std::set<std::string> hosts;
		completion_tools_detail::addConfigHosts(ssh_dir / "config", 0, hosts);
		completion_tools_detail::addKnownHosts(ssh_dir / "known_hosts", hosts);
		return completion_tools_detail::sortedNames(hosts);
	}

	std::vector<std::string> signalOptions() {
		std::vector<std::string> options;
		for (int number = 1; number <= signalCount(); ++number) {
			const char* const name = signalName(number);
			if (name != nullptr) options.push_back(std::string("-") + name);
		}

		return options;
	}

	std::vector<std::string> describedProcessIds() {
		std::vector<std::string> ids;
		for (const ProcessInfo& process : listProcesses()) {
			if (process.pid != 0) ids.push_back(std::to_string(process.pid) + "\t" + process.name);
		}

		return ids;
	}

	std::vector<std::string> processNames() {
		std::set<std::string> names;
		for (const ProcessInfo& process : listProcesses()) {
			if (process.pid != 0) names.insert(process.name);
		}

		return completion_tools_detail::sortedNames(names);
	}

	std::vector<std::string> yarnCommands() {
		return completion_tools_detail::wordsOf(
			"add audit autoclean bin cache config create dedupe dlx exec global help import info"
			" init install licenses link list login logout node outdated owner pack publish"
			" remove run search set tag team test unlink unplug up upgrade upgrade-interactive"
			" version versions why workspace workspaces");
	}

	std::vector<std::string> scoopWords(Executor& exec, const TypedWords& words) {
		using completion_tools_detail::wordsOf;
		if (words.size() == 1) {
			return wordsOf(
				"alias bucket cache cat checkup cleanup config create depends download export help"
				" hold home import info install list prefix reset search shim status unhold"
				" uninstall update virustotal which");
		}

		const std::vector<std::string> takes_app = wordsOf(
			"cat cleanup depends hold home info prefix reset unhold uninstall update virustotal");
		const bool wants_app =
			std::find(takes_app.begin(), takes_app.end(), words[1]) != takes_app.end();
		if (!wants_app) return {};

		const std::string given = exec.env().get("SCOOP");
		const std::string root = given.empty() ? exec.env().get("HOME") + "/scoop" : given;
		std::set<std::string> apps;
		std::error_code ec;
		const fs::path folder = completion_tools_detail::nativePath(exec, root) / "apps";
		for (const auto& entry : fs::directory_iterator(folder, ec)) {
			apps.insert(pathToUtf8(entry.path().filename()));
		}

		return completion_tools_detail::sortedNames(apps);
	}

}  // namespace wbsh
