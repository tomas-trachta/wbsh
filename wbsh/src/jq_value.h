#pragma once

/**
 * @file jq_value.h
 * @brief The JSON values the bundled `jq` works on.
 *
 * Copy on write: copying a value costs a reference count, and changing one
 * that nobody else holds happens in place. That keeps a `reduce` that grows
 * an array or an object linear.
 */

#include <cstddef>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace wbsh::jq_detail {

	/// JSON's kinds in the order jq sorts them. Error is a failed operation's
	/// result; it carries the message and never reaches a program as a value.
	enum class Kind { Error, Null, False, True, Number, String, Array, Object };

	class Fields;
	class Value;
	using Items = std::vector<Value>;

	class Value {
	public:
		Value() = default;

		static Value boolean(bool value);
		static Value number(double value);
		/// A number as it was written, @p text being its canonical spelling.
		static Value literal(double value, std::string text);
		static Value string(std::string text);
		static Value array(Items items = {});
		static Value object();
		static Value error(Value message);
		static Value error(const std::string& message);

		Kind kind() const { return kind_; }
		bool is(Kind kind) const { return kind_ == kind; }
		bool isBoolean() const { return kind_ == Kind::False || kind_ == Kind::True; }
		bool truthy() const { return kind_ > Kind::False; }

		double asNumber() const { return number_; }
		const std::string* literalText() const;
		const std::string& text() const { return *static_cast<const std::string*>(data_.get()); }
		const Items& items() const { return *static_cast<const Items*>(data_.get()); }
		const Fields& fields() const { return *static_cast<const Fields*>(data_.get()); }
		const Value& errorMessage() const { return *static_cast<const Value*>(data_.get()); }

		std::string& mutableText();
		Items& mutableItems();
		Fields& mutableFields();

		/// The very same value, not merely an equal one: what decides whether
		/// a path expression still stands on its path.
		bool isIdentical(const Value& other) const;

	private:
		Value(Kind kind, std::shared_ptr<void> data) : kind_(kind), data_(std::move(data)) {}

		Kind kind_ = Kind::Null;
		double number_ = 0;
		std::shared_ptr<void> data_;
	};

	struct Field {
		std::string key;
		Value value;
	};

	/// An object's fields in the order they were added.
	class Fields {
	public:
		const Value* find(const std::string& key) const;
		Value* find(const std::string& key);
		void set(const std::string& key, Value value);
		void remove(const std::string& key);

		std::size_t size() const { return entries_.size(); }
		bool empty() const { return entries_.empty(); }
		std::vector<Field>::const_iterator begin() const { return entries_.begin(); }
		std::vector<Field>::const_iterator end() const { return entries_.end(); }

		/// The fields by key, as `keys` and `-S` show them.
		std::vector<const Field*> sorted() const;

	private:
		static constexpr std::size_t kMissing = static_cast<std::size_t>(-1);

		std::size_t indexOf(const std::string& key) const;
		void rebuildIndex();

		std::vector<Field> entries_;
		std::unordered_map<std::string, std::size_t> index_;
	};

	const char* kindName(Kind kind);

	int compareValues(const Value& a, const Value& b);
	bool sameValue(const Value& a, const Value& b);

	/// JSON's number syntax, a little wider as in jq (`+1`, `.5`, `nan`, `Infinity`).
	bool parseNumber(const std::string& text, Value& value);
	std::string numberText(const Value& value);

	struct DumpStyle {
		bool pretty = false;
		bool tabs = false;
		int indent = 2;
		bool sorted = false;
		bool ascii = false;
		/// Escape sequences by kind and for keys; nullptr for plain text.
		const struct Colors* colors = nullptr;
	};

	struct Colors {
		std::string null = "\x1b[0;90m";
		std::string falsity = "\x1b[0;39m";
		std::string truth = "\x1b[0;39m";
		std::string number = "\x1b[0;39m";
		std::string string = "\x1b[0;32m";
		std::string array = "\x1b[1;39m";
		std::string object = "\x1b[1;39m";
		std::string key = "\x1b[1;34m";
	};

	void dumpValue(const Value& value, const DumpStyle& style, std::string& out);
	std::string dumpCompact(const Value& value);

	/// The start of @p value's JSON text in at most @p limit bytes, for messages.
	std::string dumpShort(const Value& value, std::size_t limit = 14);

	/// @p text with every byte that is not UTF-8 replaced by U+FFFD.
	std::string repairUtf8(std::string text);

}  // namespace wbsh::jq_detail
