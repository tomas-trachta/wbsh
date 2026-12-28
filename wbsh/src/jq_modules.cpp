#include "jq_modules.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <system_error>
#include <utility>

#include "coreutils_internal.h"
#include "commandio.h"
#include "executor.h"
#include "jq_json.h"
#include "pathconv.h"

namespace fs = std::filesystem;

namespace wbsh::jq_detail {

	// ---- files ----

	static bool isFile(Executor& exec, const std::string& path) {
		std::error_code ec;
		return fs::is_regular_file(toNative(exec, path), ec);
	}

	static bool readFile(Executor& exec, const std::string& path, std::string& text,
	                     std::string& problem) {
		static const std::size_t kChunk = 1 << 16;
		std::error_code ec;
		if (fs::is_directory(toNative(exec, path), ec)) {
			problem = "Could not open " + path + ": It's a directory";
			return false;
		}

		std::FILE* const file = fopenNative(exec, path, "rb");
		if (file == nullptr) {
			problem = "Could not open " + path + ": " + std::strerror(errno);
			return false;
		}

		std::size_t got = kChunk;
		while (got > 0) {
			const std::size_t size = text.size();
			text.resize(size + kChunk);
			got = std::fread(&text[size], 1, kChunk, file);
			text.resize(size + got);
		}

		const bool ok = std::ferror(file) == 0;
		std::fclose(file);
		if (!ok) problem = "Error reading from " + path;
		return ok;
	}

	bool readProgramFile(Executor& exec, const std::string& path, std::string& text,
	                     std::string& problem) {
		if (!readFile(exec, path, text, problem)) return false;

		text = repairUtf8(std::move(text));
		return true;
	}

	bool readJsonFile(Executor& exec, const std::string& path, Value& values, std::string& problem) {
		std::string text;
		if (!readFile(exec, path, text, problem)) return false;

		JsonReader reader{ JsonOptions() };
		reader.feed(text.data(), text.size(), true);
		Items items;
		Value value;
		JsonReader::Result result = reader.next(value);
		for (; result == JsonReader::Result::Value; result = reader.next(value)) {
			items.push_back(std::move(value));
		}

		if (result == JsonReader::Result::Error) {
			problem = value.text();
			return false;
		}

		values = Value::array(std::move(items));
		return true;
	}

	std::string absolutePath(Executor& exec, const std::string& path) {
		std::error_code ec;
		const fs::path native = fs::weakly_canonical(toNative(exec, path), ec);
		return ec ? path : exec.pathConv().toPosix(pathToUtf8(native));
	}

	static std::string directoryOf(const std::string& path) {
		const std::size_t slash = path.find_last_of("/\\");
		return slash == std::string::npos ? "." : path.substr(0, (std::max)(slash, std::size_t{ 1 }));
	}

	static bool isAbsolute(const std::string& path) {
		if (path.empty()) return false;
		return path[0] == '/' || path[0] == '\\' || (path.size() > 1 && path[1] == ':');
	}

	static int reportError(const std::string& message) {
		std::fprintf(cmdErr(), "jq: error: %s\n", message.c_str());
		return 1;
	}

	// ---- module names ----

	/// What is wrong with @p name, or an empty string.
	static std::string invalidName(const std::string& name) {
		if (name.find('\\') != std::string::npos) {
			return "Modules must be named by relative paths using '/', not '\\' (" + name + ")";
		}

		std::string previous;
		bool first = true;
		for (std::size_t start = 0; start <= name.size();) {
			const std::size_t end = (std::min)(name.find('/', start), name.size());
			const std::string part = name.substr(start, end - start);
			if (part == "..") {
				return "Relative paths to modules may not traverse to parent directories (" + name + ")";
			}

			if (!first && part == previous) {
				return "module names must not have equal consecutive components: " + name;
			}

			previous = part;
			first = false;
			start = end + 1;
		}

		return "";
	}

	static const Value* metadataField(const Import& import, const char* key) {
		return import.metadata.is(Kind::Object) ? import.metadata.fields().find(key) : nullptr;
	}

	static bool hasFlag(const Import& import, const char* key) {
		const Value* const flag = metadataField(import, key);
		return flag != nullptr && flag->is(Kind::True);
	}

	static std::vector<std::string> stringsOf(const Value& value) {
		if (value.is(Kind::String)) return { value.text() };
		if (!value.is(Kind::Array)) return {};

		std::vector<std::string> strings;
		for (const Value& item : value.items()) {
			if (item.is(Kind::String)) strings.push_back(item.text());
		}

		return strings;
	}

	static void addDefinitions(const Names& definitions, const std::string& alias, Names& names) {
		for (Name name : definitions) {
			if (!alias.empty()) name.name = alias + "::" + name.name;
			names.push_back(std::move(name));
		}
	}

	static void addConstant(const std::string& name, const Value& value, Names& names) {
		Name entry;
		entry.kind = Name::Kind::Constant;
		entry.name = name;
		entry.constant = value;
		names.push_back(std::move(entry));
	}

	// ---- the tree ----

	ModuleTree::ModuleTree(Executor& exec, Program& program, const Names& prelude,
	                       std::vector<std::string> library_paths)
		: exec_(exec), program_(program), prelude_(prelude),
		  library_paths_(std::move(library_paths)) {
	}

	std::string ModuleTree::home() const {
		const std::string home = exec_.env().get("HOME");
		return home.empty() ? exec_.env().get("USERPROFILE") : home;
	}

	std::string ModuleTree::expanded(const std::string& directory, const std::string& origin) const {
		static const std::string kOrigin = "$ORIGIN/";
		if (directory == ".") return directory;
		if (directory.compare(0, 2, "~/") == 0) return home() + directory.substr(1);
		if (directory.compare(0, kOrigin.size(), kOrigin) == 0) {
			const std::string self = exec_.pathConv().toPosix(selfExecutablePath());
			return directoryOf(self) + "/" + directory.substr(kOrigin.size());
		}

		return origin.empty() || isAbsolute(directory) ? directory : origin + "/" + directory;
	}

	std::string ModuleTree::find(const std::string& name, const std::vector<std::string>& search,
	                             const std::string& origin, const char* suffix) const {
		const std::string base = name.substr(name.rfind('/') + 1);
		for (const std::string& directory : search) {
			if (directory.empty()) continue;

			const std::string stem = expanded(directory, origin) + "/" + name;
			for (const std::string& candidate : { stem, stem + "/jq/main", stem + "/" + base }) {
				if (isFile(exec_, candidate + suffix)) return absolutePath(exec_, candidate + suffix);
			}
		}

		return "";
	}

	std::vector<std::string> ModuleTree::searchPaths(const Import& import) const {
		const Value* const search = metadataField(import, "search");
		if (search != nullptr) return stringsOf(*search);

		std::vector<std::string> paths = { "." };
		paths.insert(paths.end(), library_paths_.begin(), library_paths_.end());
		return paths;
	}

	const ModuleTree::Library& ModuleTree::library(const std::string& path) {
		const auto known = libraries_.find(path);
		if (known != libraries_.end()) {
			if (known->second.is_loading) {
				known->second.errors = reportError("module " + path + " imports itself");
			}

			return known->second;
		}

		Library& library = libraries_[path];
		Source source;
		std::string problem;
		if (!readProgramFile(exec_, path, source.text, problem)) {
			library.errors = reportError("error loading data file " + path + ": " + problem);
			return library;
		}

		source.name = path;
		source.origin = directoryOf(path);
		library.is_loading = true;
		Compiled compiled = compile(program_, source, prelude_, this);
		library.is_loading = false;
		library.errors += reportErrors(compiled);
		if (library.errors == 0 && compiled.main != nullptr) {
			library.errors = reportError("library should only have function definitions, not a main "
				"expression at " + path);
		}

		library.definitions = std::move(compiled.definitions);
		return library;
	}

	int ModuleTree::loadData(const Import& import, const std::string& path, Names& names) {
		Value data;
		std::string text;
		std::string problem;
		const bool raw = hasFlag(import, "raw");
		const bool ok = raw ? readProgramFile(exec_, path, text, problem)
			: readJsonFile(exec_, path, data, problem);
		if (!ok) return reportError("error loading data file " + path + ": " + problem);

		if (raw) data = Value::string(std::move(text));
		addConstant(import.alias + "::" + import.alias, data, names);
		addConstant(import.alias, data, names);
		return 0;
	}

	int ModuleTree::load(const Import& import, const std::string& origin, Names& names) {
		const std::string problem = invalidName(import.path);
		if (!problem.empty()) return reportError(problem);

		const char* const suffix = import.is_data ? ".json" : ".jq";
		const std::string path = find(import.path, searchPaths(import), origin, suffix);
		if (path.empty()) {
			return hasFlag(import, "optional") ? 0 : reportError("module not found: " + import.path);
		}

		if (import.is_data) return loadData(import, path, names);

		const Library& loaded = library(path);
		if (loaded.errors == 0) addDefinitions(loaded.definitions, import.alias, names);
		return loaded.errors;
	}

	int ModuleTree::loadPersonalFile(Names& names) {
		const std::string path = home() + "/.jq";
		if (home().empty() || !isFile(exec_, path)) return 0;

		const Library& loaded = library(absolutePath(exec_, path));
		if (loaded.errors == 0) addDefinitions(loaded.definitions, "", names);
		return loaded.errors;
	}

	static Value describeImport(const Import& import) {
		Value description = import.metadata.is(Kind::Object) ? import.metadata : Value::object();
		Fields& fields = description.mutableFields();
		if (!import.alias.empty()) fields.set("as", Value::string(import.alias));
		fields.set("is_data", Value::boolean(import.is_data));
		fields.set("relpath", Value::string(import.path));
		return description;
	}

	Value ModuleTree::describe(const std::string& name) {
		const std::string problem = invalidName(name);
		if (!problem.empty()) return Value::error(problem);

		const std::string path = find(name, library_paths_, "", ".jq");
		if (path.empty()) return Value::error("module not found: " + name);

		Source source;
		std::string read_problem;
		if (!readProgramFile(exec_, path, source.text, read_problem)) return Value();

		source.name = path;
		const Compiled compiled = compile(program_, source, prelude_, nullptr);
		Items imports;
		for (const Import& import : compiled.imports) imports.push_back(describeImport(import));
		Items definitions;
		for (const Name& definition : compiled.definitions) {
			definitions.push_back(Value::string(definition.name + "/" + std::to_string(definition.arity)));
		}

		Value description = compiled.metadata.is(Kind::Object) ? compiled.metadata : Value::object();
		description.mutableFields().set("deps", Value::array(std::move(imports)));
		description.mutableFields().set("defs", Value::array(std::move(definitions)));
		return description;
	}

	Value ModuleTree::searchList() const {
		Items paths;
		for (const std::string& path : library_paths_) paths.push_back(Value::string(path));
		return Value::array(std::move(paths));
	}

	int reportErrors(const Compiled& compiled) {
		for (const std::string& error : compiled.errors) {
			if (!error.empty()) std::fprintf(cmdErr(), "%s\n", error.c_str());
		}

		return static_cast<int>(compiled.errors.size());
	}

}  // namespace wbsh::jq_detail
