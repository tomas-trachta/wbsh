#pragma once

/**
 * @file jq_eval.h
 * @brief Runs a compiled jq program.
 *
 * jq's backtracking is written as callbacks: an expression calls its sink
 * once per value it produces. What stands in tail position runs in a loop
 * instead of a nested call, so `def f: ... | f` needs no stack.
 */

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "jq_ast.h"
#include "jq_borrowed.h"
#include "jq_natives.h"
#include "jq_value.h"

namespace wbsh::jq_detail {

	/// Why an expression stopped: Next when it has no more values.
	enum class Flow { Next, Break, Error, Halt };

	struct Scope;
	using ScopePtr = std::shared_ptr<const Scope>;

	struct Closure {
		const Node* node = nullptr;
		ScopePtr scope;
	};

	/// A variable, a label or the arguments of a call.
	struct Scope {
		ScopePtr up;
		Value value;
		std::vector<Closure> arguments;
		std::uint64_t label = 0;
		/// No argument in reach gives more than one value.
		bool single = true;
	};

	struct PathLink;
	using PathPtr = std::shared_ptr<const PathLink>;

	/// The last step of a path and the value it led to.
	struct PathLink {
		PathPtr up;
		Value key;
		Value value;
	};

	/// A value, and inside `path(...)` how it was reached.
	struct Item {
		Value value;
		PathPtr path;
	};

	using Sink = Borrowed<Flow(Item)>;

	class Evaluator {
	public:
		/// @p stack_bytes is how much of the caller's stack a program may use.
		Evaluator(Host& host, std::size_t stack_bytes);

		Flow run(const Node* program, Value input, Borrowed<Flow(Value)> out);

		/// After Flow::Error.
		const Value& errorMessage() const { return error_; }

		/// After Flow::Halt; no message for a plain `halt`.
		const std::optional<Value>& haltMessage() const { return halt_message_; }
		int haltCode() const { return halt_code_; }

	private:
		struct Task {
			const Node* node;
			Item in;
			ScopePtr scope;
		};

		struct Arguments {
			const Node* node;
			Value input;
			const ScopePtr& scope;
			Value* values;
			/// The first argument may take the input itself, not a copy.
			bool gives_input;
		};

		using Step = std::optional<Flow>;
		using Update = Borrowed<Flow(Value, std::optional<Value>&)>;
		using Matched = Borrowed<Flow()>;

		Flow eval(const Node* node, Item in, ScopePtr scope, Sink out);
		Flow evalOne(const Node* node, Item in, const ScopePtr& scope, std::optional<Item>& result);
		Flow evalFirst(const Node* node, Value in, const ScopePtr& scope, std::optional<Value>& result);
		Step step(Task& task, Sink out);
		Step stepComposed(Task& task, Sink out);
		Flow stepValue(Task& task, Sink out);
		bool isExhausted();

		Step stepPipe(Task& task, Sink out);
		Step stepComma(Task& task, Sink out);
		Step stepIf(Task& task, Sink out);
		Step stepAlternative(Task& task, Sink out);
		Step stepTry(Task& task, Sink out);
		Step stepBind(Task& task, Sink out);
		void enterFunction(Task& task);
		void enterParameter(Task& task);

		Flow fill(Arguments& args, std::size_t left, Matched done);
		Flow evalBinary(Task& task, Sink out);
		Flow evalNegate(Task& task, Sink out);
		Flow evalNative(Task& task, Sink out);
		Flow evalText(Task& task, Sink out);
		Flow evalFormat(Task& task, Sink out);
		Flow evalLogic(Task& task, Sink out);
		Flow evalArray(Task& task, Sink out);
		Flow evalObject(Task& task, Sink out);
		Flow buildObject(const Task& task, std::size_t at, Value object, Sink out);
		Flow objectValue(const Task& task, const Node* value, const Value& key, Sink out);

		Flow evalIndex(Task& task, Sink out);
		Flow evalSlice(Task& task, Sink out);
		Flow access(Item object, const Value& key, bool optional, Sink out);
		Flow iterate(Item container, bool optional, Sink out);
		Flow recurse(Item item, Sink out);

		Flow evalReduce(Task& task, Sink out);
		Flow evalForeach(Task& task, Sink out);
		Flow evalLabel(Task& task, Sink out);
		Flow bind(const Binding& binding, const Value& value, const Task& task,
		          Borrowed<Flow(ScopePtr)> body);
		Flow match(const Pattern& pattern, const Value& value, const Task& task,
		           std::vector<Value>& slots, Matched done);
		Flow matchPart(const Pattern& pattern, std::size_t at, const Value& value, const Task& task,
		               std::vector<Value>& slots, Matched done);

		Flow evalSpecial(Task& task, Sink out);
		Flow evalPath(Task& task, Sink out);
		Flow evalGetPath(Task& task, Sink out);
		Flow evalRange(Task& task, Sink out);
		Flow evalSelect(Task& task, Sink out);
		Flow evalHaltError(Task& task);

		Flow collectPaths(const Node* node, const Value& input, const ScopePtr& scope, Items& paths);
		Flow evalAssign(Task& task, Sink out);
		Flow evalModify(Task& task, Sink out);
		Flow evalUpdate(Task& task, Sink out);
		Flow withRightSide(Task& task, Borrowed<Flow(Item, const Value&)> apply);
		Flow modify(const Node* paths, Item in, const ScopePtr& scope, Update update, Sink out);

		Flow raise(Value message);
		Flow raise(const char* message);
		Flow emitResult(Value value, PathPtr path, Sink out);

		Host& host_;
		std::uintptr_t stack_end_ = 0;
		std::uint32_t steps_ = 0;
		std::uint64_t labels_ = 0;
		std::uint64_t break_target_ = 0;
		Value error_;
		std::optional<Value> halt_message_;
		int halt_code_ = 0;
	};

}  // namespace wbsh::jq_detail
