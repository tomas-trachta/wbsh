#pragma once

/**
 * @file jq_ast.h
 * @brief A compiled jq program: a tree whose names are already resolved.
 *
 * Scoping is static, so the parser turns each name into a place. At run time
 * the variables and call frames in scope form a chain (@ref Scope in
 * jq_eval.h); a name becomes the number of links to follow.
 */

#include <cstddef>
#include <deque>
#include <memory>
#include <string>
#include <vector>

#include "jq_value.h"

namespace wbsh::jq_detail {

	enum class Op {
		Identity, Constant, Index, Slice, Iterate, RecurseAll,
		Pipe, Comma, Negate, Binary, And, Or, Alternative,
		Assign, Modify, UpdateBinary, UpdateAlternative,
		If, Try, Reduce, Foreach, Bind, Label, Break,
		Array, Object, Text, Format,
		Variable, CallFunction, CallParameter, CallNative, CallSpecial, Failed,
	};

	enum class Binary {
		Add, Subtract, Multiply, Divide, Modulo,
		Equal, NotEqual, Less, LessEqual, Greater, GreaterEqual,
	};

	/// Forms that need more than the values of their arguments.
	enum class Special { Empty, Path, GetPath, Range, Select, Halt, HaltError };

	/// How often a node can produce a value. Where it is at most once, the
	/// evaluator passes values on without nesting a call, which keeps
	/// recursion in tail position flat.
	enum class Outputs { AtMostOne, AtMostOneIfParameters, Any };

	struct Function;
	struct NativeFunction;
	struct Node;
	struct Pattern;

	/// A variable a pattern sets: its place among the binding's variables.
	/// A name set twice in one pattern keeps one of the values; the other
	/// place is kNoSlot.
	struct Target {
		static constexpr std::size_t kNoSlot = static_cast<std::size_t>(-1);

		std::string name;
		std::size_t slot = kNoSlot;
	};

	/// One element of an array or object pattern. `{$a: [$b]}` has all three.
	struct PatternPart {
		const Node* key = nullptr;
		Target target;
		Pattern* pattern = nullptr;
	};

	struct Pattern {
		enum class Shape { Variable, Array, Object };

		Shape shape = Shape::Variable;
		Target target;
		std::vector<PatternPart> parts;
	};

	struct Binding {
		/// More than one with `?//`; every variable of all is then bound.
		std::vector<Pattern*> alternatives;
		std::vector<std::string> variables;

		bool isSimple() const {
			return alternatives.size() == 1 && alternatives[0]->shape == Pattern::Shape::Variable;
		}
	};

	/// Hops to the outermost scope, however deep the node is.
	static constexpr std::size_t kToRoot = static_cast<std::size_t>(-1);

	struct Node {
		Op op = Op::Identity;
		Outputs outputs = Outputs::AtMostOne;
		std::vector<const Node*> kids;

		Value value;                              ///< Constant; Format, Text: the format's name
		bool optional = false;                    ///< Index, Slice, Iterate: `?` directly behind
		Binary binary = Binary::Add;
		Special special = Special::Empty;
		std::size_t hops = 0;                     ///< scopes to leave to reach what is named
		std::size_t parameter = 0;
		const Function* function = nullptr;
		const NativeFunction* native = nullptr;
		const Binding* binding = nullptr;
	};

	struct Function {
		std::string name;
		std::vector<std::string> parameters;
		const Node* body = nullptr;
		Outputs outputs = Outputs::Any;
		std::size_t depth = 0;
	};

	/// Owns everything a compiled program consists of.
	class Program {
	public:
		Node* addNode(Op op);
		Function* addFunction(const std::string& name);
		Pattern* addPattern(Pattern::Shape shape);
		Binding* addBinding();

		const Node* main = nullptr;

	private:
		std::deque<Node> nodes_;
		std::deque<Function> functions_;
		std::deque<Pattern> patterns_;
		std::deque<Binding> bindings_;
	};

}  // namespace wbsh::jq_detail
