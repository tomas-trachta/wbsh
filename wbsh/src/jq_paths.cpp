#include "jq_ops.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <utility>

namespace wbsh::jq_detail {

	// Far more than any real array; keeps `.[1e9] = 1` from eating the memory.
	static const std::size_t kMaxItems = 536870911;
	static const std::size_t kQuotedKeyLimit = 30;

	struct Slice {
		std::size_t start = 0;
		std::size_t end = 0;
	};

	Value sliceKey(Value start, Value end) {
		Value key = Value::object();
		key.mutableFields().set("start", std::move(start));
		key.mutableFields().set("end", std::move(end));
		return key;
	}

	static bool readBound(const Fields& key, const char* name, double fallback, double& bound) {
		const Value* value = key.find(name);
		bound = fallback;
		if (value == nullptr || value->is(Kind::Null)) return true;
		if (!value->is(Kind::Number)) return false;
		if (!std::isnan(value->asNumber())) bound = value->asNumber();

		return true;
	}

	// The start rounds down and the end up. Returns an error or null.
	static Value resolveSlice(const Fields& key, std::size_t size, Slice& slice) {
		const double length = static_cast<double>(size);
		double start = 0;
		double end = 0;
		if (!readBound(key, "start", 0, start) || !readBound(key, "end", length, end)) {
			return Value::error("Array/string slice indices must be integers");
		}

		if (start < 0) start = (std::max)(0.0, start + length);
		if (end < 0) end += length;

		start = std::floor((std::min)(start, length));
		end = std::ceil((std::min)(end, length));
		slice.start = static_cast<std::size_t>(start);
		slice.end = static_cast<std::size_t>((std::max)(start, end));
		return Value();
	}

	static Value sliceItems(const Items& items, const Fields& key) {
		Slice slice;
		const Value problem = resolveSlice(key, items.size(), slice);
		if (problem.is(Kind::Error)) return problem;

		const auto first = items.begin();
		return Value::array(Items(first + static_cast<std::ptrdiff_t>(slice.start),
			first + static_cast<std::ptrdiff_t>(slice.end)));
	}

	static Value sliceText(const std::string& text, const Fields& key) {
		Slice slice;
		const Value problem = resolveSlice(key, characterCount(text), slice);
		if (problem.is(Kind::Error)) return problem;

		const std::size_t start = skipCharacters(text, 0, slice.start);
		const std::size_t end = skipCharacters(text, start, slice.end - slice.start);
		return Value::string(text.substr(start, end - start));
	}

	static int integerIndex(double index) {
		return static_cast<int>((std::max)(static_cast<double>(INT_MIN),
			(std::min)(static_cast<double>(INT_MAX), index)));
	}

	static Value itemAt(const Items& items, double index) {
		if (std::isnan(index)) return Value();

		long long at = integerIndex(index);
		if (at < 0) at += static_cast<long long>(items.size());
		if (at < 0 || at >= static_cast<long long>(items.size())) return Value();
		return items[static_cast<std::size_t>(at)];
	}

	static Value indexError(const Value& container, const Value& key) {
		std::string message = "Cannot index " + std::string(kindName(container.kind())) + " with ";
		if (key.is(Kind::String) && key.text().size() < kQuotedKeyLimit) {
			message += "string \"" + key.text() + "\"";
		} else {
			message += kindName(key.kind());
		}

		return Value::error(message);
	}

	Value indexValue(const Value& container, const Value& key) {
		if (container.is(Kind::Object) && key.is(Kind::String)) {
			const Value* value = container.fields().find(key.text());
			return value != nullptr ? *value : Value();
		}

		if (container.is(Kind::Array)) {
			if (key.is(Kind::Number)) return itemAt(container.items(), key.asNumber());
			if (key.is(Kind::Object)) return sliceItems(container.items(), key.fields());
			if (key.is(Kind::Array)) return itemIndexes(container.items(), key.items());
		}

		if (container.is(Kind::String) && key.is(Kind::Object)) {
			return sliceText(container.text(), key.fields());
		}

		const bool plain_key = key.is(Kind::String) || key.is(Kind::Number) || key.is(Kind::Object);
		if (container.is(Kind::Null) && plain_key) return Value();
		return indexError(container, key);
	}

	Value hasKey(const Value& container, const Value& key) {
		if (container.is(Kind::Null)) return Value::boolean(false);
		if (container.is(Kind::Object) && key.is(Kind::String)) {
			return Value::boolean(container.fields().find(key.text()) != nullptr);
		}

		if (container.is(Kind::Array) && key.is(Kind::Number)) {
			const double at = std::trunc(key.asNumber());
			return Value::boolean(at >= 0 && at < static_cast<double>(container.items().size()));
		}

		return Value::error(std::string("Cannot check whether ") + kindName(container.kind())
			+ " has a " + kindName(key.kind()) + " key");
	}

	// The place of a plain key in @p container, made there if it is missing.
	// Returns nullptr and sets @p problem where there can be none.
	static Value* placeOf(Value& container, const Value& key, Value& problem) {
		if (key.is(Kind::String)) {
			if (container.is(Kind::Null)) container = Value::object();
			Fields& fields = container.mutableFields();
			if (fields.find(key.text()) == nullptr) fields.set(key.text(), Value());
			return fields.find(key.text());
		}

		if (std::isnan(key.asNumber())) {
			problem = Value::error("Cannot set array element at NaN index");
			return nullptr;
		}

		if (container.is(Kind::Null)) container = Value::array();
		Items& items = container.mutableItems();
		long long at = integerIndex(key.asNumber());
		if (at < 0) at += static_cast<long long>(items.size());

		const bool too_large = at > static_cast<long long>(kMaxItems);
		if (at < 0 || too_large) {
			problem = Value::error(too_large ? "Array index too large"
				: "Out of bounds negative array index");
			return nullptr;
		}

		const std::size_t index = static_cast<std::size_t>(at);
		if (index >= items.size()) items.resize(index + 1);
		return &items[index];
	}

	static Value setSlice(Value container, const Value& key, const Value& value) {
		if (container.is(Kind::Null)) container = Value::array();

		Slice slice;
		const Value problem = resolveSlice(key.fields(), container.items().size(), slice);
		if (problem.is(Kind::Error)) return problem;
		if (!value.is(Kind::Array)) {
			return Value::error("A slice of an array can only be assigned another array");
		}

		Items& items = container.mutableItems();
		const Items inserted = value.items();
		const auto first = items.begin() + static_cast<std::ptrdiff_t>(slice.start);
		const auto last = items.begin() + static_cast<std::ptrdiff_t>(slice.end);
		const auto place = items.erase(first, last);
		items.insert(place, inserted.begin(), inserted.end());
		return container;
	}

	static Value updateError(const Value& container, const Value& key) {
		if (container.is(Kind::String) && key.is(Kind::Object)) {
			return Value::error("Cannot update string slices");
		}

		return Value::error(std::string("Cannot update field at ") + kindName(key.kind())
			+ " index of " + kindName(container.kind()));
	}

	static bool hasPlace(const Value& container, const Value& key) {
		const bool is_null = container.is(Kind::Null);
		return (key.is(Kind::String) && (is_null || container.is(Kind::Object)))
			|| (key.is(Kind::Number) && (is_null || container.is(Kind::Array)));
	}

	static Value setFrom(Value root, const Items& path, std::size_t level, Value value) {
		if (level == path.size()) return value;

		const Value& key = path[level];
		if (hasPlace(root, key)) {
			Value problem;
			Value* place = placeOf(root, key, problem);
			if (place == nullptr) return problem;

			Value nested = std::move(*place);
			*place = Value();
			nested = setFrom(std::move(nested), path, level + 1, std::move(value));
			if (nested.is(Kind::Error)) return nested;

			*place = std::move(nested);
			return root;
		}

		Value nested = indexValue(root, key);
		if (!nested.is(Kind::Error)) {
			nested = setFrom(std::move(nested), path, level + 1, std::move(value));
		}

		if (nested.is(Kind::Error)) return nested;
		const bool slice = key.is(Kind::Object) && (root.is(Kind::Null) || root.is(Kind::Array));
		return slice ? setSlice(std::move(root), key, nested) : updateError(root, key);
	}

	static Value notAPath() {
		return Value::error("Path must be specified as an array");
	}

	Value setPath(Value root, const Value& path, Value value) {
		if (!path.is(Kind::Array)) return notAPath();
		return setFrom(std::move(root), path.items(), 0, std::move(value));
	}

	Value getPath(Value root, const Value& path) {
		if (!path.is(Kind::Array)) return notAPath();

		for (const Value& key : path.items()) {
			root = indexValue(root, key);
			if (root.is(Kind::Error)) break;
		}

		return root;
	}

	static Value* existingPlace(Value& container, const Value& key) {
		if (container.is(Kind::Object) && key.is(Kind::String)) {
			return container.mutableFields().find(key.text());
		}

		if (!container.is(Kind::Array) || !key.is(Kind::Number)) return nullptr;
		if (std::isnan(key.asNumber())) return nullptr;

		Items& items = container.mutableItems();
		long long at = integerIndex(key.asNumber());
		if (at < 0) at += static_cast<long long>(items.size());
		if (at < 0 || at >= static_cast<long long>(items.size())) return nullptr;
		return &items[static_cast<std::size_t>(at)];
	}

	Value takePath(Value& root, const Value& path) {
		Value* place = &root;
		for (const Value& key : path.items()) {
			place = existingPlace(*place, key);
			if (place == nullptr) return getPath(root, path);
		}

		Value taken = std::move(*place);
		*place = Value();
		return taken;
	}

	static Value markDeleted(const Value& key, std::vector<bool>& deleted) {
		if (key.is(Kind::Number)) {
			long long at = integerIndex(key.asNumber());
			if (at < 0) at += static_cast<long long>(deleted.size());
			if (at >= 0 && at < static_cast<long long>(deleted.size())) {
				deleted[static_cast<std::size_t>(at)] = true;
			}

			return Value();
		}

		if (!key.is(Kind::Object)) {
			return Value::error(std::string("Cannot delete ") + kindName(key.kind())
				+ " element of array");
		}

		Slice slice;
		const Value problem = resolveSlice(key.fields(), deleted.size(), slice);
		for (std::size_t i = slice.start; i < slice.end; ++i) deleted[i] = true;
		return problem;
	}

	static Value deleteItems(Value container, const Items& keys) {
		std::vector<bool> deleted(container.items().size(), false);
		for (const Value& key : keys) {
			const Value problem = markDeleted(key, deleted);
			if (problem.is(Kind::Error)) return problem;
		}

		Items& items = container.mutableItems();
		std::size_t kept = 0;
		for (std::size_t i = 0; i < items.size(); ++i) {
			if (deleted[i]) continue;
			if (kept != i) items[kept] = std::move(items[i]);
			++kept;
		}

		items.resize(kept);
		return container;
	}

	static Value deleteFields(Value container, const Items& keys) {
		for (const Value& key : keys) {
			if (!key.is(Kind::String)) {
				return Value::error(std::string("Cannot delete ") + kindName(key.kind())
					+ " field of object");
			}

			container.mutableFields().remove(key.text());
		}

		return container;
	}

	static Value deleteKeys(Value container, const Items& keys) {
		if (container.is(Kind::Null) || keys.empty()) return container;
		if (container.is(Kind::Array)) return deleteItems(std::move(container), keys);
		if (container.is(Kind::Object)) return deleteFields(std::move(container), keys);
		return Value::error(std::string("Cannot delete fields from ") + kindName(container.kind()));
	}

	using PathIterator = Items::const_iterator;

	static Value deleteSorted(Value root, PathIterator begin, PathIterator end, std::size_t level);

	// Deletes below one key, which all paths from @p begin to @p end share.
	static Value deleteBelow(Value root, PathIterator begin, PathIterator end, std::size_t level) {
		const Value key = begin->items()[level];
		const Value step = Value::array({ key });
		const Value present = indexValue(root, key);
		if (present.is(Kind::Error)) return present;
		if (present.is(Kind::Null)) return root;

		Value nested = deleteSorted(present, begin, end, level + 1);
		return nested.is(Kind::Error) ? nested : setPath(std::move(root), step, std::move(nested));
	}

	static Value deleteSorted(Value root, PathIterator begin, PathIterator end, std::size_t level) {
		Items keys;
		while (begin != end) {
			const Value& key = begin->items()[level];
			const PathIterator next = std::find_if(begin, end,
				[&](const Value& path) { return !sameValue(path.items()[level], key); });

			if (begin->items().size() == level + 1) keys.push_back(key);
			else root = deleteBelow(std::move(root), begin, next, level);

			if (root.is(Kind::Error)) return root;
			begin = next;
		}

		return deleteKeys(std::move(root), keys);
	}

	Value deletePaths(Value root, const Value& paths) {
		if (!paths.is(Kind::Array)) return Value::error("Paths must be specified as an array");

		Items sorted = paths.items();
		for (const Value& path : sorted) {
			if (!path.is(Kind::Array)) return notAPath();
		}

		std::stable_sort(sorted.begin(), sorted.end(),
			[](const Value& a, const Value& b) { return compareValues(a, b) < 0; });
		if (sorted.empty()) return root;
		if (sorted.front().items().empty()) return Value();
		return deleteSorted(std::move(root), sorted.begin(), sorted.end(), 0);
	}

}  // namespace wbsh::jq_detail
