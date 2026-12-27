#pragma once

/**
 * @file jq_natives.h
 * @brief jq's builtin functions that are written in C++.
 *
 * The rest is written in jq: jq_prelude.h.
 */

#include <cstddef>
#include <string>
#include <vector>

#include "jq_value.h"

namespace wbsh::jq_detail {

	/// What a program can ask of the command it runs in.
	class Host {
	public:
		virtual ~Host() = default;
		/// The next input, or the error `input` fails with.
		virtual Value nextInput() = 0;
		virtual Value inputFile() const = 0;
		virtual double inputLine() const = 0;
		virtual const Value& environment() = 0;
		virtual Value searchList() const = 0;
		virtual Value moduleInfo(const std::string& name) = 0;
		virtual Value builtinNames() = 0;
		virtual void writeError(const std::string& text) = 0;
	};

	/// @p args starts with the input; the function may take the values apart.
	using NativeCall = Value (*)(Host& host, Value* args);

	struct NativeFunction {
		const char* name;
		std::size_t arity;
		NativeCall call;
	};

	const NativeFunction* findNative(const std::string& name, std::size_t arity);
	std::vector<std::string> nativeNames();

	Value formatValue(const Value& value, const std::string& format);

	using NativeTable = std::vector<NativeFunction>;
	const NativeTable& coreNatives();
	const NativeTable& textNatives();
	const NativeTable& mathNatives();
	const NativeTable& dateNatives();

	/// `_match_impl(regex; flags; test_only)`.
	Value matchRegex(Host& host, Value* args);

}  // namespace wbsh::jq_detail
