#include "jq_value.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

#include "utf8.h"

namespace wbsh::jq_detail {

	// Below this many fields a linear search beats hashing the key.
	static const std::size_t kIndexedSize = 16;

	Value Value::boolean(bool value) {
		return Value(value ? Kind::True : Kind::False, nullptr);
	}

	Value Value::number(double value) {
		Value result(Kind::Number, nullptr);
		result.number_ = value;
		return result;
	}

	Value Value::literal(double value, std::string text) {
		Value result(Kind::Number, std::make_shared<std::string>(std::move(text)));
		result.number_ = value;
		return result;
	}

	Value Value::string(std::string text) {
		return Value(Kind::String, std::make_shared<std::string>(std::move(text)));
	}

	Value Value::array(Items items) {
		return Value(Kind::Array, std::make_shared<Items>(std::move(items)));
	}

	Value Value::object() {
		return Value(Kind::Object, std::make_shared<Fields>());
	}

	Value Value::error(Value message) {
		return Value(Kind::Error, std::make_shared<Value>(std::move(message)));
	}

	Value Value::error(const std::string& message) {
		return error(string(message));
	}

	const std::string* Value::literalText() const {
		return kind_ == Kind::Number ? static_cast<const std::string*>(data_.get()) : nullptr;
	}

	template <typename Payload>
	static Payload& ownedPayload(std::shared_ptr<void>& data) {
		if (data.use_count() != 1) {
			data = std::make_shared<Payload>(*static_cast<const Payload*>(data.get()));
		}

		return *static_cast<Payload*>(data.get());
	}

	std::string& Value::mutableText() {
		return ownedPayload<std::string>(data_);
	}

	Items& Value::mutableItems() {
		return ownedPayload<Items>(data_);
	}

	Fields& Value::mutableFields() {
		return ownedPayload<Fields>(data_);
	}

	bool Value::isIdentical(const Value& other) const {
		if (kind_ != other.kind_) return false;
		if (kind_ == Kind::Number) {
			return std::memcmp(&number_, &other.number_, sizeof(number_)) == 0;
		}

		return data_ == other.data_;
	}

	std::size_t Fields::indexOf(const std::string& key) const {
		if (!index_.empty()) {
			const auto found = index_.find(key);
			return found == index_.end() ? kMissing : found->second;
		}

		for (std::size_t i = 0; i < entries_.size(); ++i) {
			if (entries_[i].key == key) return i;
		}

		return kMissing;
	}

	const Value* Fields::find(const std::string& key) const {
		const std::size_t at = indexOf(key);
		return at == kMissing ? nullptr : &entries_[at].value;
	}

	Value* Fields::find(const std::string& key) {
		const std::size_t at = indexOf(key);
		return at == kMissing ? nullptr : &entries_[at].value;
	}

	void Fields::rebuildIndex() {
		index_.clear();
		if (entries_.size() <= kIndexedSize) return;

		for (std::size_t i = 0; i < entries_.size(); ++i) index_.emplace(entries_[i].key, i);
	}

	void Fields::set(const std::string& key, Value value) {
		const std::size_t at = indexOf(key);
		if (at != kMissing) {
			entries_[at].value = std::move(value);
			return;
		}

		entries_.push_back({ key, std::move(value) });
		if (!index_.empty()) index_.emplace(key, entries_.size() - 1);
		else if (entries_.size() > kIndexedSize) rebuildIndex();
	}

	void Fields::remove(const std::string& key) {
		const std::size_t at = indexOf(key);
		if (at == kMissing) return;

		entries_.erase(entries_.begin() + static_cast<std::ptrdiff_t>(at));
		rebuildIndex();
	}

	std::vector<const Field*> Fields::sorted() const {
		std::vector<const Field*> order;
		order.reserve(entries_.size());
		for (const Field& field : entries_) order.push_back(&field);

		std::sort(order.begin(), order.end(),
			[](const Field* a, const Field* b) { return a->key < b->key; });
		return order;
	}

	const char* kindName(Kind kind) {
		switch (kind) {
			case Kind::Null:
				return "null";
			case Kind::False:
			case Kind::True:
				return "boolean";
			case Kind::Number:
				return "number";
			case Kind::String:
				return "string";
			case Kind::Array:
				return "array";
			case Kind::Object:
				return "object";
			case Kind::Error:
				break;
		}

		return "<invalid>";
	}

	std::string repairUtf8(std::string text) {
		if (isValidUtf8(text)) return text;

		std::string repaired;
		for (std::size_t at = 0; at < text.size();) {
			const Utf8Char next = decodeUtf8(text, at);
			if (isValidUtf8(text, at, at + next.length)) repaired.append(text, at, next.length);
			else appendUtf8(repaired, 0xFFFD);

			at += next.length;
		}

		return repaired;
	}

}  // namespace wbsh::jq_detail
