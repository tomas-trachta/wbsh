/**
 * @file jq_builtins.cpp
 * @brief The jq builtins on values: types, sorting, containers, input and errors.
 */

#include "jq_natives.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <numeric>
#include <utility>

#include "jq_json.h"
#include "jq_ops.h"

namespace wbsh::jq_detail {

	static Value count(std::size_t value) {
		return Value::number(static_cast<double>(value));
	}

	// ---- conversion ----

	static Value toJson(Host&, Value* args) {
		return Value::string(dumpCompact(args[0]));
	}

	static Value fromJson(Host&, Value* args) {
		if (!args[0].is(Kind::String)) return typeError(args[0], "only strings can be parsed");
		return parseJson(args[0].text());
	}

	static Value toNumber(Host&, Value* args) {
		if (args[0].is(Kind::Number)) return std::move(args[0]);
		if (args[0].is(Kind::String)) {
			Value parsed = parseJson(args[0].text());
			if (parsed.is(Kind::Number) || parsed.is(Kind::Error)) return parsed;
		}

		return typeError(args[0], "cannot be parsed as a number");
	}

	static Value toString(Host&, Value* args) {
		if (args[0].is(Kind::String)) return std::move(args[0]);
		return Value::string(dumpCompact(args[0]));
	}

	static Value typeOf(Host&, Value* args) {
		return Value::string(kindName(args[0].kind()));
	}

	static Value logicalNot(Host&, Value* args) {
		return Value::boolean(!args[0].truthy());
	}

	// ---- numbers ----

	static Value isInfinite(Host&, Value* args) {
		return Value::boolean(args[0].is(Kind::Number) && std::isinf(args[0].asNumber()));
	}

	static Value isNan(Host&, Value* args) {
		return Value::boolean(args[0].is(Kind::Number) && std::isnan(args[0].asNumber()));
	}

	static Value isNormal(Host&, Value* args) {
		return Value::boolean(args[0].is(Kind::Number) && std::isnormal(args[0].asNumber()));
	}

	static Value infinite(Host&, Value*) {
		return Value::number(std::numeric_limits<double>::infinity());
	}

	static Value notANumber(Host&, Value*) {
		return Value::number(std::numeric_limits<double>::quiet_NaN());
	}

	// ---- containers ----

	static Value length(Host&, Value* args) {
		const Value& value = args[0];
		switch (value.kind()) {
			case Kind::Null:
				return Value::number(0);
			case Kind::Number:
				return Value::number(std::fabs(value.asNumber()));
			case Kind::String:
				return count(characterCount(value.text()));
			case Kind::Array:
				return count(value.items().size());
			case Kind::Object:
				return count(value.fields().size());
			default:
				return typeError(value, "has no length");
		}
	}

	static Value byteLength(Host&, Value* args) {
		if (args[0].is(Kind::String)) return count(args[0].text().size());
		return typeError(args[0], "only strings have UTF-8 byte length");
	}

	static Value arrayKeys(const Items& items) {
		Items keys;
		keys.reserve(items.size());
		for (std::size_t i = 0; i < items.size(); ++i) keys.push_back(count(i));
		return Value::array(std::move(keys));
	}

	static Value sortedKeys(Host&, Value* args) {
		if (args[0].is(Kind::Array)) return arrayKeys(args[0].items());
		if (!args[0].is(Kind::Object)) return typeError(args[0], "has no keys");

		Items keys;
		for (const Field* field : args[0].fields().sorted()) keys.push_back(Value::string(field->key));
		return Value::array(std::move(keys));
	}

	static Value keysUnsorted(Host&, Value* args) {
		if (args[0].is(Kind::Array)) return arrayKeys(args[0].items());
		if (!args[0].is(Kind::Object)) return typeError(args[0], "has no keys");

		Items keys;
		for (const Field& field : args[0].fields()) keys.push_back(Value::string(field.key));
		return Value::array(std::move(keys));
	}

	static Value has(Host&, Value* args) {
		return hasKey(args[0], args[1]);
	}

	static Value contains(Host&, Value* args) {
		const bool both_booleans = args[0].isBoolean() && args[1].isBoolean();
		if (args[0].kind() == args[1].kind() || both_booleans) {
			return Value::boolean(containsValue(args[0], args[1]));
		}

		return typeError(args[0], args[1], "cannot have their containment checked");
	}

	static Value setPathOf(Host&, Value* args) {
		return setPath(std::move(args[0]), args[1], std::move(args[2]));
	}

	static Value deletePathsOf(Host&, Value* args) {
		return deletePaths(std::move(args[0]), args[1]);
	}

	/// Of an array; the prelude handles everything else.
	static Value addItems(Host&, Value* args) {
		Value sum;
		for (const Value& item : args[0].items()) {
			sum = applyBinary(Binary::Add, std::move(sum), item);
			if (sum.is(Kind::Error)) return sum;
		}

		return sum;
	}

	static Value joinPiece(const Value& item) {
		if (item.is(Kind::Null)) return Value::string("");
		if (item.isBoolean() || item.is(Kind::Number)) return Value::string(dumpCompact(item));
		return item;
	}

	static Value joinItems(Host&, Value* args) {
		Value joined = Value::string("");
		bool first = true;
		for (const Value& item : args[0].items()) {
			if (!first) joined = applyBinary(Binary::Add, std::move(joined), args[1]);
			if (joined.is(Kind::Error)) return joined;

			joined = applyBinary(Binary::Add, std::move(joined), joinPiece(item));
			if (joined.is(Kind::Error)) return joined;
			first = false;
		}

		return joined;
	}

	static void flattenInto(const Items& items, double depth, Items& out) {
		for (const Value& item : items) {
			if (item.is(Kind::Array) && depth != 0) flattenInto(item.items(), depth - 1, out);
			else out.push_back(item);
		}
	}

	static Value flattenItems(Host&, Value* args) {
		if (!args[1].is(Kind::Number)) return typeError(args[1], "flatten depth must be a number");

		Items out;
		flattenInto(args[0].items(), args[1].asNumber(), out);
		return Value::array(std::move(out));
	}

	static Value reverseItems(Host&, Value* args) {
		Items& items = args[0].mutableItems();
		std::reverse(items.begin(), items.end());
		return std::move(args[0]);
	}

	// ---- sorting ----

	static std::vector<std::size_t> sortedOrder(const Items& keys) {
		std::vector<std::size_t> order(keys.size());
		std::iota(order.begin(), order.end(), std::size_t{ 0 });
		std::stable_sort(order.begin(), order.end(), [&keys](std::size_t a, std::size_t b) {
			return compareValues(keys[a], keys[b]) < 0;
		});
		return order;
	}

	static Value sortWithKeys(const Items& items, const Items& keys) {
		Items sorted;
		sorted.reserve(items.size());
		for (const std::size_t index : sortedOrder(keys)) sorted.push_back(items[index]);
		return Value::array(std::move(sorted));
	}

	static bool haveMatchingItems(const Value* args) {
		return args[0].is(Kind::Array) && args[1].is(Kind::Array)
			&& args[0].items().size() == args[1].items().size();
	}

	static Value sort(Host&, Value* args) {
		if (args[0].is(Kind::Array)) return sortWithKeys(args[0].items(), args[0].items());
		return typeError(args[0], "cannot be sorted, as it is not an array");
	}

	static Value sortBy(Host&, Value* args) {
		if (haveMatchingItems(args)) return sortWithKeys(args[0].items(), args[1].items());
		return typeError(args[0], args[1], "cannot be sorted, as they are not both arrays");
	}

	static Value groupBy(Host&, Value* args) {
		if (!haveMatchingItems(args)) {
			return typeError(args[0], args[1], "cannot be sorted, as they are not both arrays");
		}

		const Items& items = args[0].items();
		const Items& keys = args[1].items();
		Items groups;
		const Value* group_key = nullptr;
		for (const std::size_t index : sortedOrder(keys)) {
			const bool continues = group_key != nullptr && compareValues(*group_key, keys[index]) == 0;
			if (!continues) groups.push_back(Value::array());

			groups.back().mutableItems().push_back(items[index]);
			group_key = &keys[index];
		}

		return Value::array(std::move(groups));
	}

	// Of equal items `min` takes the first and `max` the last.
	static Value extreme(const Value& values, const Value& keys, bool smallest) {
		if (!values.is(Kind::Array) || !keys.is(Kind::Array)) {
			return typeError(values, keys, "cannot be iterated over");
		}

		if (values.items().size() != keys.items().size()) {
			return typeError(values, keys, "have wrong length");
		}

		if (values.items().empty()) return Value();

		std::size_t best = 0;
		for (std::size_t i = 1; i < keys.items().size(); ++i) {
			const bool less = compareValues(keys.items()[i], keys.items()[best]) < 0;
			if (less == smallest) best = i;
		}

		return values.items()[best];
	}

	static Value minimum(Host&, Value* args) {
		return extreme(args[0], args[0], true);
	}

	static Value maximum(Host&, Value* args) {
		return extreme(args[0], args[0], false);
	}

	static Value minimumBy(Host&, Value* args) {
		return extreme(args[0], args[1], true);
	}

	static Value maximumBy(Host&, Value* args) {
		return extreme(args[0], args[1], false);
	}

	// ---- the world outside ----

	static Value fail(Host&, Value* args) {
		return Value::error(std::move(args[0]));
	}

	static Value environment(Host& host, Value*) {
		return host.environment();
	}

	static Value nextInput(Host& host, Value*) {
		return host.nextInput();
	}

	static Value inputFile(Host& host, Value*) {
		return host.inputFile();
	}

	static Value inputLine(Host& host, Value*) {
		return Value::number(host.inputLine());
	}

	static Value debug(Host& host, Value* args) {
		host.writeError(dumpCompact(Value::array({ Value::string("DEBUG:"), args[0] })) + "\n");
		return std::move(args[0]);
	}

	static Value toStandardError(Host& host, Value* args) {
		host.writeError(args[0].is(Kind::String) ? args[0].text() : dumpCompact(args[0]));
		return std::move(args[0]);
	}

	static Value searchList(Host& host, Value*) {
		return host.searchList();
	}

	static Value moduleMetadata(Host& host, Value* args) {
		if (args[0].is(Kind::String)) return host.moduleInfo(args[0].text());
		return Value::error("modulemeta input module name must be a string");
	}

	static Value builtinNames(Host& host, Value*) {
		return host.builtinNames();
	}

	const NativeTable& coreNatives() {
		static const NativeTable table = {
			{ "tojson", 0, toJson },
			{ "fromjson", 0, fromJson },
			{ "tonumber", 0, toNumber },
			{ "tostring", 0, toString },
			{ "type", 0, typeOf },
			{ "not", 0, logicalNot },
			{ "isinfinite", 0, isInfinite },
			{ "isnan", 0, isNan },
			{ "isnormal", 0, isNormal },
			{ "infinite", 0, infinite },
			{ "nan", 0, notANumber },
			{ "length", 0, length },
			{ "utf8bytelength", 0, byteLength },
			{ "keys", 0, sortedKeys },
			{ "keys_unsorted", 0, keysUnsorted },
			{ "has", 1, has },
			{ "contains", 1, contains },
			{ "setpath", 2, setPathOf },
			{ "delpaths", 1, deletePathsOf },
			{ "_add", 0, addItems },
			{ "_join", 1, joinItems },
			{ "_flatten", 1, flattenItems },
			{ "_reverse", 0, reverseItems },
			{ "sort", 0, sort },
			{ "_sort_by_impl", 1, sortBy },
			{ "_group_by_impl", 1, groupBy },
			{ "min", 0, minimum },
			{ "max", 0, maximum },
			{ "_min_by_impl", 1, minimumBy },
			{ "_max_by_impl", 1, maximumBy },
			{ "error", 0, fail },
			{ "env", 0, environment },
			{ "input", 0, nextInput },
			{ "input_filename", 0, inputFile },
			{ "input_line_number", 0, inputLine },
			{ "debug", 0, debug },
			{ "stderr", 0, toStandardError },
			{ "get_search_list", 0, searchList },
			{ "modulemeta", 0, moduleMetadata },
			{ "builtins", 0, builtinNames },
		};
		return table;
	}

	using NativeIndex = std::map<std::pair<std::string, std::size_t>, const NativeFunction*>;

	static NativeIndex buildIndex() {
		NativeIndex index;
		const NativeTable* const tables[] = {
			&coreNatives(), &textNatives(), &mathNatives(), &dateNatives()
		};
		for (const NativeTable* table : tables) {
			for (const NativeFunction& native : *table) {
				index[{ native.name, native.arity }] = &native;
			}
		}

		return index;
	}

	static const NativeIndex& nativeIndex() {
		static const NativeIndex index = buildIndex();
		return index;
	}

	const NativeFunction* findNative(const std::string& name, std::size_t arity) {
		const auto found = nativeIndex().find({ name, arity });
		return found == nativeIndex().end() ? nullptr : found->second;
	}

	std::vector<std::string> nativeNames() {
		std::vector<std::string> names;
		for (const auto& entry : nativeIndex()) {
			names.push_back(entry.first.first + "/" + std::to_string(entry.first.second));
		}

		return names;
	}

}  // namespace wbsh::jq_detail
