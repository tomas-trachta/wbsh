#pragma once

/**
 * @file jq_ops.h
 * @brief What jq's operators and path functions do to values.
 *
 * Every function that can fail returns an error value (@ref Kind::Error).
 */

#include <string>

#include "jq_ast.h"
#include "jq_value.h"

namespace wbsh::jq_detail {

	Value typeError(const Value& value, const std::string& problem);
	Value typeError(const Value& a, const Value& b, const std::string& problem);

	Value applyBinary(Binary op, Value a, const Value& b);
	Value negate(const Value& value);

	/// `container[key]`, a slice where @p key is `{"start": ..., "end": ...}`.
	Value indexValue(const Value& container, const Value& key);
	Value sliceKey(Value start, Value end);
	Value hasKey(const Value& container, const Value& key);

	Value getPath(Value root, const Value& path);

	/// Both change @p root in place where nobody else holds it.
	Value setPath(Value root, const Value& path, Value value);
	Value deletePaths(Value root, const Value& paths);

	/// Moves the value at @p path out of @p root and leaves null there, so
	/// that an update can work on it without a copy.
	Value takePath(Value& root, const Value& path);

	Value splitText(const std::string& text, const std::string& separator);
	Value itemIndexes(const Items& items, const Items& wanted);
	Value textIndexes(const std::string& text, const std::string& wanted);
	bool containsValue(const Value& a, const Value& b);

	/// Byte offset of the @p count-th character of @p text from @p start on.
	std::size_t skipCharacters(const std::string& text, std::size_t start, std::size_t count);
	std::size_t characterCount(const std::string& text);

}  // namespace wbsh::jq_detail
