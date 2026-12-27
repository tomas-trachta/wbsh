#include "jq_json.h"

#include <optional>
#include <utility>

namespace wbsh::jq_detail {

	static const std::size_t kMaxDepth = 10000;
	static const char kNoSeparator[] = "Expected separator between values";
	static const char kTooDeep[] = "Exceeds depth limit for parsing";
	static const char kNotAPair[] = "Objects must consist of key:value pairs";

	class TreeAssembler : public JsonAssembler {
	public:
		const char* addValue(Value value) override {
			if (pending_) return kNoSeparator;

			pending_ = std::move(value);
			return nullptr;
		}

		const char* addStructure(char token) override {
			switch (token) {
				case '[':
					return open(Value::array());
				case '{':
					return open(Value::object());
				case ':':
					return addKey();
				case ',':
					return addElement();
				case ']':
					return closeArray();
				default:
					return closeObject();
			}
		}

		bool take(Value& out) override {
			if (!levels_.empty() || !pending_) return false;

			out = std::move(*pending_);
			pending_.reset();
			return true;
		}

		bool isOpen() const override { return !levels_.empty(); }

		bool isTruncated(bool after_space, bool in_token) const override {
			return !after_space && (isOpen() || in_token || holdsTopNumber());
		}

		bool holdsTopNumber() const override {
			return !isOpen() && pending_ && pending_->is(Kind::Number);
		}

		Value path() const override { return Value(); }

		void reset() override {
			levels_.clear();
			pending_.reset();
		}

	private:
		struct Level {
			Value container;
			std::string key;
			bool has_key = false;
		};

		const char* open(Value container) {
			if (levels_.size() >= kMaxDepth) return kTooDeep;
			if (pending_) return kNoSeparator;

			levels_.push_back({ std::move(container), "", false });
			return nullptr;
		}

		bool inside(Kind kind) const {
			return isOpen() && levels_.back().container.is(kind);
		}

		const char* addKey() {
			if (!pending_) return "Expected string key before ':'";
			if (!inside(Kind::Object) || levels_.back().has_key) return "':' not as part of an object";
			if (!pending_->is(Kind::String)) return "Object keys must be strings";

			levels_.back().key = pending_->text();
			levels_.back().has_key = true;
			pending_.reset();
			return nullptr;
		}

		void store() {
			Level& level = levels_.back();
			if (level.container.is(Kind::Array)) {
				level.container.mutableItems().push_back(std::move(*pending_));
			} else {
				level.container.mutableFields().set(level.key, std::move(*pending_));
				level.has_key = false;
			}

			pending_.reset();
		}

		const char* addElement() {
			if (!pending_) return "Expected value before ','";
			if (!isOpen()) return "',' not as part of an object or array";
			if (inside(Kind::Object) && !levels_.back().has_key) return kNotAPair;

			store();
			return nullptr;
		}

		void close() {
			pending_ = std::move(levels_.back().container);
			levels_.pop_back();
		}

		const char* closeArray() {
			if (!inside(Kind::Array)) return "Unmatched ']'";
			if (pending_) store();
			else if (!levels_.back().container.items().empty()) return "Expected another array element";

			close();
			return nullptr;
		}

		const char* closeObject() {
			if (!isOpen()) return "Unmatched '}'";

			if (pending_) {
				if (!inside(Kind::Object) || !levels_.back().has_key) return kNotAPair;
				store();
			} else {
				if (!inside(Kind::Object) || levels_.back().has_key) return "Unmatched '}'";
				if (!levels_.back().container.fields().empty()) return "Expected another key-value pair";
			}

			close();
			return nullptr;
		}

		std::vector<Level> levels_;
		std::optional<Value> pending_;
	};

	// `--stream`: [path, leaf] for each leaf, and [path] where a container ends.
	class StreamAssembler : public JsonAssembler {
	public:
		const char* addValue(Value value) override {
			if (pending_ || seen_ == Seen::Value) return kNoSeparator;

			seen_ = path_.empty() ? Seen::Nothing : Seen::Value;
			pending_ = std::move(value);
			return nullptr;
		}

		const char* addStructure(char token) override {
			switch (token) {
				case '[':
					return open(Value::number(0), Seen::OpenArray, "'['");
				case '{':
					return open(Value(), Seen::OpenObject, "'{'");
				case ':':
					return addKey();
				case ',':
					return addElement();
				case ']':
					return closeArray();
				default:
					return closeObject();
			}
		}

		bool take(Value& out) override {
			if (path_.empty() && pending_) return takePending(out);
			if (events_.empty()) return false;

			out = std::move(events_.front());
			events_.erase(events_.begin());
			return true;
		}

		bool isOpen() const override { return !path_.empty(); }

		bool isTruncated(bool, bool) const override {
			return isOpen() || (pending_ && pending_->kind() <= Kind::Number);
		}

		bool holdsTopNumber() const override {
			return !isOpen() && pending_ && pending_->is(Kind::Number);
		}

		Value path() const override { return Value::array(path_); }

		void reset() override {
			path_.clear();
			events_.clear();
			pending_.reset();
			seen_ = Seen::Nothing;
		}

	private:
		enum class Seen { Nothing, OpenArray, OpenObject, Colon, Comma, Value };

		bool takePending(Value& out) {
			out = leafEvent(std::move(*pending_));
			pending_.reset();
			return true;
		}

		Value leafEvent(Value leaf) const {
			return Value::array({ path(), std::move(leaf) });
		}

		bool insideArray() const { return isOpen() && path_.back().is(Kind::Number); }

		const char* open(Value key, Seen seen, const char* token) {
			if (path_.size() >= kMaxDepth) return kTooDeep;
			if (pending_ || seen_ == Seen::Value) return "Expected a separator between values";

			const bool needs_key = seen_ == Seen::OpenObject || (seen_ == Seen::Comma && !insideArray());
			if (needs_key) {
				message_ = seen_ == Seen::Comma ? "Expected string key after ',' in object, not "
					: "Expected string key after '{', not ";
				message_ += token;
				return message_.c_str();
			}

			path_.push_back(std::move(key));
			seen_ = seen;
			return nullptr;
		}

		const char* addKey() {
			if (!isOpen() || insideArray()) return "':' not as part of an object";
			if (!pending_ || seen_ == Seen::Nothing) return "Expected string key before ':'";
			if (!pending_->is(Kind::String)) return "Object keys must be strings";
			if (!path_.back().is(Kind::Null)) return "':' should follow a key";

			seen_ = Seen::Colon;
			path_.back() = std::move(*pending_);
			pending_.reset();
			return nullptr;
		}

		void storeLeaf() {
			if (!pending_) return;

			events_.push_back(leafEvent(std::move(*pending_)));
			pending_.reset();
		}

		const char* addElement() {
			if (seen_ != Seen::Value) return "Expected value before ','";
			if (!isOpen()) return "',' not as part of an object or array";
			if (path_.back().is(Kind::Null)) return kNotAPair;

			storeLeaf();
			path_.back() = insideArray() ? Value::number(path_.back().asNumber() + 1) : Value();
			seen_ = Seen::Comma;
			return nullptr;
		}

		// An empty container is a leaf itself; any other one ends with an event.
		void close(Value empty, bool is_empty) {
			storeLeaf();
			if (!is_empty) events_.push_back(Value::array({ path() }));

			path_.pop_back();
			if (is_empty) events_.push_back(leafEvent(std::move(empty)));
			seen_ = isOpen() ? Seen::Value : Seen::Nothing;
		}

		const char* closeArray() {
			if (!isOpen()) return "Unmatched ']' at the top-level";
			if (seen_ == Seen::Comma) return "Expected another array element";
			if (!insideArray()) return "Unmatched ']' in the middle of an object";

			close(Value::array(), seen_ == Seen::OpenArray);
			return nullptr;
		}

		const char* closeObject() {
			if (!isOpen()) return "Unmatched '}' at the top-level";
			if (seen_ == Seen::Comma) return "Expected another key:value pair";
			if (insideArray()) return "Unmatched '}' in the middle of an array";
			if (pending_ && path_.back().is(Kind::Null)) return kNotAPair;
			if (seen_ == Seen::Colon) return "Missing value in key:value pair";

			close(Value::object(), seen_ == Seen::OpenObject);
			return nullptr;
		}

		Items path_;
		Items events_;
		std::optional<Value> pending_;
		Seen seen_ = Seen::Nothing;
		std::string message_;
	};

	std::unique_ptr<JsonAssembler> makeTreeAssembler() {
		return std::make_unique<TreeAssembler>();
	}

	std::unique_ptr<JsonAssembler> makeStreamAssembler() {
		return std::make_unique<StreamAssembler>();
	}

}  // namespace wbsh::jq_detail
