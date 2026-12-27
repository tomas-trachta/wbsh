#include "jq_eval.h"

#include <cmath>
#include <string>

#include "interrupt.h"
#include "jq_ops.h"

namespace wbsh::jq_detail {

	static const std::size_t kPathDumpLimit = 29;
	static const std::uint32_t kInterruptMask = 1023;
	static const int kInterruptedStatus = 130;
	static const std::size_t kMaxNativeArguments = 4;

	static const ScopePtr& ascend(const ScopePtr& scope, std::size_t hops) {
		const ScopePtr* at = &scope;
		for (; hops > 0; --hops) at = &(*at)->up;

		return *at;
	}

	static bool isSingle(const Node* node, const ScopePtr& scope) {
		if (node->outputs == Outputs::AtMostOne) return true;
		return node->outputs == Outputs::AtMostOneIfParameters && (scope == nullptr || scope->single);
	}

	static ScopePtr variableScope(ScopePtr up, Value value) {
		auto scope = std::make_shared<Scope>();
		scope->single = up == nullptr || up->single;
		scope->up = std::move(up);
		scope->value = std::move(value);
		return scope;
	}

	// ---- paths ----

	static PathPtr rootPath(const Value& value) {
		return std::make_shared<PathLink>(PathLink{ nullptr, Value(), value });
	}

	static PathPtr extended(const PathPtr& path, Value key, const Value& value) {
		if (path == nullptr) return nullptr;
		return std::make_shared<PathLink>(PathLink{ path, std::move(key), value });
	}

	static bool standsOnPath(const Item& item) {
		return item.path == nullptr || item.value.isIdentical(item.path->value);
	}

	static Value pathKeys(const PathPtr& path) {
		Items keys;
		for (const PathLink* link = path.get(); link->up != nullptr; link = link->up.get()) {
			keys.push_back(link->key);
		}

		return Value::array(Items(keys.rbegin(), keys.rend()));
	}

	// ---- running ----

	Evaluator::Evaluator(Host& host, std::size_t stack_bytes) : host_(host) {
		const char here = 0;
		stack_end_ = reinterpret_cast<std::uintptr_t>(&here) - stack_bytes;
	}

	Flow Evaluator::raise(Value message) {
		error_ = std::move(message);
		return Flow::Error;
	}

	Flow Evaluator::raise(const char* message) {
		return raise(Value::string(message));
	}

	Flow Evaluator::emitResult(Value value, PathPtr path, Sink out) {
		if (value.is(Kind::Error)) return raise(value.errorMessage());
		return out(Item{ std::move(value), std::move(path) });
	}

	Flow Evaluator::run(const Node* program, Value input, Borrowed<Flow(Value)> out) {
		error_ = Value();
		return eval(program, Item{ std::move(input), nullptr }, nullptr,
			[&](Item item) { return out(std::move(item.value)); });
	}

	bool Evaluator::isExhausted() {
		const char here = 0;
		return reinterpret_cast<std::uintptr_t>(&here) < stack_end_;
	}

	Flow Evaluator::eval(const Node* node, Item in, ScopePtr scope, Sink out) {
		if (isExhausted()) return raise("The program recurses too deeply");

		Task task{ node, std::move(in), std::move(scope) };
		while (true) {
			if ((++steps_ & kInterruptMask) == 0 && ctrlCPending()) {
				halt_code_ = kInterruptedStatus;
				return Flow::Halt;
			}

			const Step done = step(task, out);
			if (done) return *done;
		}
	}

	Flow Evaluator::evalOne(const Node* node, Item in, const ScopePtr& scope,
	                        std::optional<Item>& result) {
		if (node->op == Op::Identity) {
			result = std::move(in);
			return Flow::Next;
		}

		return eval(node, std::move(in), scope, [&](Item item) {
			result = std::move(item);
			return Flow::Next;
		});
	}

	// The first value of @p node; the others are not even computed.
	Flow Evaluator::evalFirst(const Node* node, Value in, const ScopePtr& scope,
	                          std::optional<Value>& result) {
		const std::uint64_t label = ++labels_;
		const Flow flow = eval(node, Item{ std::move(in), nullptr }, scope, [&](Item item) {
			result = std::move(item.value);
			break_target_ = label;
			return Flow::Break;
		});

		return flow == Flow::Break && break_target_ == label ? Flow::Next : flow;
	}

	// One step of @p task. Without a result, the task was replaced by what is
	// left to do in its place.
	Evaluator::Step Evaluator::step(Task& task, Sink out) {
		switch (task.node->op) {
			case Op::Identity:
				return out(std::move(task.in));
			case Op::Constant:
				task.in.value = task.node->value;
				return out(std::move(task.in));
			case Op::Variable:
				task.in.value = ascend(task.scope, task.node->hops)->value;
				return out(std::move(task.in));
			case Op::Pipe:
				return stepPipe(task, out);
			case Op::Comma:
				return stepComma(task, out);
			case Op::CallFunction:
				enterFunction(task);
				return std::nullopt;
			case Op::CallParameter:
				enterParameter(task);
				return std::nullopt;
			default:
				return stepComposed(task, out);
		}
	}

	Evaluator::Step Evaluator::stepComposed(Task& task, Sink out) {
		switch (task.node->op) {
			case Op::If:
				return stepIf(task, out);
			case Op::Alternative:
				return stepAlternative(task, out);
			case Op::Try:
				return stepTry(task, out);
			case Op::Bind:
				return stepBind(task, out);
			case Op::Label:
				return evalLabel(task, out);
			case Op::Break:
				break_target_ = ascend(task.scope, task.node->hops)->label;
				return Flow::Break;
			case Op::Reduce:
				return evalReduce(task, out);
			case Op::Foreach:
				return evalForeach(task, out);
			case Op::Assign:
				return evalAssign(task, out);
			case Op::Modify:
				return evalModify(task, out);
			case Op::UpdateBinary:
			case Op::UpdateAlternative:
				return evalUpdate(task, out);
			case Op::CallSpecial:
				return evalSpecial(task, out);
			default:
				return stepValue(task, out);
		}
	}

	Flow Evaluator::stepValue(Task& task, Sink out) {
		switch (task.node->op) {
			case Op::Index:
				return evalIndex(task, out);
			case Op::Slice:
				return evalSlice(task, out);
			case Op::Iterate:
				return eval(task.node->kids[0], std::move(task.in), task.scope, [&](Item container) {
					return iterate(std::move(container), task.node->optional, out);
				});
			case Op::RecurseAll:
				return recurse(std::move(task.in), out);
			case Op::Binary:
				return evalBinary(task, out);
			case Op::Negate:
				return evalNegate(task, out);
			case Op::And:
			case Op::Or:
				return evalLogic(task, out);
			case Op::Array:
				return evalArray(task, out);
			case Op::Object:
				return evalObject(task, out);
			case Op::Text:
				return evalText(task, out);
			case Op::Format:
				return evalFormat(task, out);
			default:
				return evalNative(task, out);
		}
	}

	// ---- control flow ----

	Evaluator::Step Evaluator::stepPipe(Task& task, Sink out) {
		const Node* left = task.node->kids[0];
		const Node* right = task.node->kids[1];
		if (!isSingle(left, task.scope)) {
			return eval(left, std::move(task.in), task.scope,
				[&](Item item) { return eval(right, std::move(item), task.scope, out); });
		}

		std::optional<Item> middle;
		const Flow flow = evalOne(left, std::move(task.in), task.scope, middle);
		if (flow != Flow::Next || !middle) return flow;

		task.in = std::move(*middle);
		task.node = right;
		return std::nullopt;
	}

	Evaluator::Step Evaluator::stepComma(Task& task, Sink out) {
		const Flow flow = eval(task.node->kids[0], task.in, task.scope, out);
		if (flow != Flow::Next) return flow;

		task.node = task.node->kids[1];
		return std::nullopt;
	}

	Evaluator::Step Evaluator::stepIf(Task& task, Sink out) {
		static const Node kIdentity;
		const std::vector<const Node*>& kids = task.node->kids;
		const Node* otherwise = kids[2] != nullptr ? kids[2] : &kIdentity;

		if (!isSingle(kids[0], task.scope)) {
			return eval(kids[0], Item{ task.in.value, nullptr }, task.scope, [&](Item condition) {
				return eval(condition.value.truthy() ? kids[1] : otherwise, task.in, task.scope, out);
			});
		}

		std::optional<Item> condition;
		const Flow flow = evalOne(kids[0], Item{ task.in.value, nullptr }, task.scope, condition);
		if (flow != Flow::Next || !condition) return flow;

		task.node = condition->value.truthy() ? kids[1] : otherwise;
		return std::nullopt;
	}

	Evaluator::Step Evaluator::stepAlternative(Task& task, Sink out) {
		bool any = false;
		const Flow flow = eval(task.node->kids[0], task.in, task.scope, [&](Item item) {
			if (!item.value.truthy()) return Flow::Next;

			any = true;
			return out(std::move(item));
		});

		if (flow != Flow::Next || any) return flow;

		task.node = task.node->kids[1];
		return std::nullopt;
	}

	Evaluator::Step Evaluator::stepTry(Task& task, Sink out) {
		bool failed_later = false;
		const Flow flow = eval(task.node->kids[0], task.in, task.scope, [&](Item item) {
			const Flow later = out(std::move(item));
			failed_later = later == Flow::Error;
			return later;
		});

		if (flow != Flow::Error || failed_later) return flow;
		if (task.node->kids[1] == nullptr) return Flow::Next;

		task.in.value = std::move(error_);
		task.node = task.node->kids[1];
		return std::nullopt;
	}

	Evaluator::Step Evaluator::stepBind(Task& task, Sink out) {
		const Node* source = task.node->kids[0];
		const Node* body = task.node->kids[1];
		const Item input{ task.in.value, nullptr };
		if (!task.node->binding->isSimple() || !isSingle(source, task.scope)) {
			return eval(source, input, task.scope, [&](Item item) {
				return bind(*task.node->binding, item.value, task,
					[&](ScopePtr inner) { return eval(body, task.in, std::move(inner), out); });
			});
		}

		std::optional<Item> value;
		const Flow flow = evalOne(source, input, task.scope, value);
		if (flow != Flow::Next || !value) return flow;

		task.scope = variableScope(std::move(task.scope), std::move(value->value));
		task.node = body;
		return std::nullopt;
	}

	void Evaluator::enterParameter(Task& task) {
		const Closure closure = ascend(task.scope, task.node->hops)->arguments[task.node->parameter];
		task.node = closure.node;
		task.scope = closure.scope;
	}

	void Evaluator::enterFunction(Task& task) {
		const Node& call = *task.node;
		ScopePtr outer = call.hops == kToRoot ? nullptr : ascend(task.scope, call.hops);
		task.node = call.function->body;
		if (call.kids.empty()) {
			task.scope = std::move(outer);
			return;
		}

		auto frame = std::make_shared<Scope>();
		frame->single = outer == nullptr || outer->single;
		frame->arguments.reserve(call.kids.size());
		for (const Node* kid : call.kids) {
			Closure closure{ kid, task.scope };
			if (kid->op == Op::CallParameter) {
				closure = ascend(task.scope, kid->hops)->arguments[kid->parameter];
			}

			frame->single = frame->single && isSingle(closure.node, closure.scope);
			frame->arguments.push_back(std::move(closure));
		}

		frame->up = std::move(outer);
		task.scope = std::move(frame);
	}

	Flow Evaluator::evalLabel(Task& task, Sink out) {
		auto scope = std::make_shared<Scope>();
		scope->single = task.scope == nullptr || task.scope->single;
		scope->up = task.scope;
		scope->label = ++labels_;

		const std::uint64_t label = scope->label;
		const Flow flow = eval(task.node->kids[0], std::move(task.in), std::move(scope), out);
		return flow == Flow::Break && break_target_ == label ? Flow::Next : flow;
	}

	// ---- operators ----

	// Computes the first @p left arguments, the last of them outermost, and
	// calls @p done for each combination.
	Flow Evaluator::fill(Arguments& args, std::size_t left, Matched done) {
		if (left == 0) return done();

		const Node* kid = args.node->kids[left - 1];
		Value& place = args.values[left - 1];
		if (!isSingle(kid, args.scope)) {
			return eval(kid, Item{ args.input, nullptr }, args.scope, [&](Item item) {
				place = std::move(item.value);
				return fill(args, left - 1, done);
			});
		}

		const bool gives = args.gives_input && left == 1;
		std::optional<Item> result;
		Item input{ gives ? std::move(args.input) : args.input, nullptr };
		const Flow flow = evalOne(kid, std::move(input), args.scope, result);
		if (flow != Flow::Next || !result) return flow;

		place = std::move(result->value);
		return fill(args, left - 1, done);
	}

	Flow Evaluator::evalBinary(Task& task, Sink out) {
		Value values[2];
		const bool single = isSingle(task.node, task.scope);
		Arguments args{ task.node, std::move(task.in.value), task.scope, values, single };
		return fill(args, 2, [&] {
			return emitResult(applyBinary(task.node->binary, std::move(values[0]), values[1]),
				task.in.path, out);
		});
	}

	Flow Evaluator::evalNegate(Task& task, Sink out) {
		return eval(task.node->kids[0], Item{ std::move(task.in.value), nullptr }, task.scope,
			[&](Item item) { return emitResult(negate(item.value), task.in.path, out); });
	}

	Flow Evaluator::evalNative(Task& task, Sink out) {
		const NativeFunction& native = *task.node->native;
		const bool single = isSingle(task.node, task.scope);
		Value values[kMaxNativeArguments];
		Arguments args{ task.node, std::move(task.in.value), task.scope, values + 1, false };
		return fill(args, native.arity, [&] {
			if (single) {
				values[0] = std::move(args.input);
				return emitResult(native.call(host_, values), task.in.path, out);
			}

			Value copies[kMaxNativeArguments];
			copies[0] = args.input;
			for (std::size_t i = 1; i <= native.arity; ++i) copies[i] = values[i];
			return emitResult(native.call(host_, copies), task.in.path, out);
		});
	}

	Flow Evaluator::evalText(Task& task, Sink out) {
		const std::vector<const Node*>& parts = task.node->kids;
		std::vector<Value> values(parts.size());
		Arguments args{ task.node, task.in.value, task.scope, values.data(), false };
		return fill(args, parts.size(), [&] {
			std::string text;
			for (std::size_t i = 0; i < parts.size(); ++i) {
				const bool literal = parts[i]->op == Op::Constant;
				const Value part = literal ? values[i]
					: formatValue(values[i], task.node->value.text());
				if (part.is(Kind::Error)) return raise(part.errorMessage());
				text += part.text();
			}

			return out(Item{ Value::string(std::move(text)), task.in.path });
		});
	}

	Flow Evaluator::evalFormat(Task& task, Sink out) {
		const Value& format = task.node->value;
		return eval(task.node->kids[0], Item{ task.in.value, nullptr }, task.scope, [&](Item item) {
			if (format.is(Kind::Null)) return out(std::move(item));
			return emitResult(formatValue(item.value, format.text()), task.in.path, out);
		});
	}

	Flow Evaluator::evalLogic(Task& task, Sink out) {
		const Item input{ task.in.value, nullptr };
		const bool decided_by = task.node->op == Op::Or;
		return eval(task.node->kids[0], input, task.scope, [&](Item left) {
			if (left.value.truthy() == decided_by) {
				return out(Item{ Value::boolean(decided_by), task.in.path });
			}

			return eval(task.node->kids[1], input, task.scope, [&](Item right) {
				return out(Item{ Value::boolean(right.value.truthy()), task.in.path });
			});
		});
	}

	Flow Evaluator::evalArray(Task& task, Sink out) {
		Items items;
		const Flow flow = eval(task.node->kids[0], Item{ std::move(task.in.value), nullptr },
			task.scope, [&](Item item) {
				items.push_back(std::move(item.value));
				return Flow::Next;
			});
		if (flow != Flow::Next) return flow;

		return out(Item{ Value::array(std::move(items)), std::move(task.in.path) });
	}

	Flow Evaluator::evalObject(Task& task, Sink out) {
		return buildObject(task, 0, Value::object(), out);
	}

	Flow Evaluator::objectValue(const Task& task, const Node* value, const Value& key, Sink out) {
		if (value == nullptr) return emitResult(indexValue(task.in.value, key), nullptr, out);
		return eval(value, Item{ task.in.value, nullptr }, task.scope, out);
	}

	static Value badKey(const Value& key) {
		return Value::string(std::string("Cannot use ") + kindName(key.kind()) + " ("
			+ dumpShort(key) + ") as object key");
	}

	// Adds the fields from the @p at-th child on; the first one is outermost.
	Flow Evaluator::buildObject(const Task& task, std::size_t at, Value object, Sink out) {
		const std::vector<const Node*>& kids = task.node->kids;
		if (at == kids.size()) return out(Item{ std::move(object), task.in.path });

		const Node* value_node = kids[at + 1];
		const bool single = isSingle(kids[at], task.scope)
			&& (value_node == nullptr || isSingle(value_node, task.scope));
		return eval(kids[at], Item{ task.in.value, nullptr }, task.scope, [&](Item key) {
			return objectValue(task, value_node, key.value, [&](Item value) {
				if (!key.value.is(Kind::String)) return raise(badKey(key.value));

				Value longer = single ? std::move(object) : object;
				longer.mutableFields().set(key.value.text(), std::move(value.value));
				return buildObject(task, at + 2, std::move(longer), out);
			});
		});
	}

	// ---- reaching into values ----

	static Value lostPath(const char* attempt, const Value& value) {
		return Value::string("Invalid path expression " + std::string(attempt)
			+ dumpShort(value, kPathDumpLimit));
	}

	Flow Evaluator::access(Item object, const Value& key, bool optional, Sink out) {
		if (!standsOnPath(object)) {
			const std::string attempt = "near attempt to access element " + dumpShort(key) + " of ";
			return raise(lostPath(attempt.c_str(), object.value));
		}

		Value found = indexValue(object.value, key);
		if (found.is(Kind::Error)) return optional ? Flow::Next : raise(found.errorMessage());

		PathPtr path = extended(object.path, key, found);
		return out(Item{ std::move(found), std::move(path) });
	}

	Flow Evaluator::evalIndex(Task& task, Sink out) {
		const Node& node = *task.node;
		const Node* object = node.kids[0];
		const Node* key = node.kids[1];
		if (key->op == Op::Constant) {
			if (object->op == Op::Identity) return access(std::move(task.in), key->value, node.optional, out);
			return eval(object, std::move(task.in), task.scope, [&](Item item) {
				return access(std::move(item), key->value, node.optional, out);
			});
		}

		return eval(key, Item{ task.in.value, nullptr }, task.scope, [&](Item found) {
			return eval(object, task.in, task.scope, [&](Item item) {
				return access(std::move(item), found.value, node.optional, out);
			});
		});
	}

	Flow Evaluator::evalSlice(Task& task, Sink out) {
		const std::vector<const Node*>& kids = task.node->kids;
		const Item input{ task.in.value, nullptr };
		return eval(kids[2], input, task.scope, [&](Item start) {
			return eval(kids[1], input, task.scope, [&](Item end) {
				const Value key = sliceKey(start.value, end.value);
				return eval(kids[0], task.in, task.scope, [&](Item object) {
					return access(std::move(object), key, task.node->optional, out);
				});
			});
		});
	}

	Flow Evaluator::iterate(Item container, bool optional, Sink out) {
		if (!standsOnPath(container)) {
			return raise(lostPath("near attempt to iterate through ", container.value));
		}

		const Value& value = container.value;
		if (value.is(Kind::Array)) {
			double at = 0;
			for (const Value& item : value.items()) {
				const Flow flow = out(Item{ item, extended(container.path, Value::number(at++), item) });
				if (flow != Flow::Next) return flow;
			}

			return Flow::Next;
		}

		if (value.is(Kind::Object)) {
			for (const Field& field : value.fields()) {
				PathPtr path = container.path == nullptr ? nullptr
					: extended(container.path, Value::string(field.key), field.value);
				const Flow flow = out(Item{ field.value, std::move(path) });
				if (flow != Flow::Next) return flow;
			}

			return Flow::Next;
		}

		if (optional) return Flow::Next;
		return raise(Value::string(std::string("Cannot iterate over ") + kindName(value.kind())
			+ " (" + dumpShort(value) + ")"));
	}

	Flow Evaluator::recurse(Item item, Sink out) {
		if (isExhausted()) return raise("The program recurses too deeply");

		const Flow flow = out(item);
		if (flow != Flow::Next) return flow;
		return iterate(std::move(item), true,
			[&](Item nested) { return recurse(std::move(nested), out); });
	}

	// ---- variables and loops ----

	// With `?//`, an error with one pattern, also one in the body, moves on
	// to the next.
	Flow Evaluator::bind(const Binding& binding, const Value& value, const Task& task,
	                     Borrowed<Flow(ScopePtr)> body) {
		if (binding.isSimple()) return body(variableScope(task.scope, value));

		Flow flow = Flow::Next;
		for (const Pattern* pattern : binding.alternatives) {
			std::vector<Value> slots(binding.variables.size());
			flow = match(*pattern, value, task, slots, [&] {
				ScopePtr scope = task.scope;
				for (const Value& slot : slots) scope = variableScope(std::move(scope), slot);

				return body(std::move(scope));
			});

			if (flow != Flow::Error) break;
		}

		return flow;
	}

	static void setSlot(const Target& target, const Value& value, std::vector<Value>& slots) {
		if (target.slot != Target::kNoSlot) slots[target.slot] = value;
	}

	Flow Evaluator::match(const Pattern& pattern, const Value& value, const Task& task,
	                      std::vector<Value>& slots, Matched done) {
		if (pattern.shape != Pattern::Shape::Variable) {
			return matchPart(pattern, 0, value, task, slots, done);
		}

		setSlot(pattern.target, value, slots);
		return done();
	}

	Flow Evaluator::matchPart(const Pattern& pattern, std::size_t at, const Value& value,
	                          const Task& task, std::vector<Value>& slots, Matched done) {
		if (at == pattern.parts.size()) return done();

		const PatternPart& part = pattern.parts[at];
		const auto matchKey = [&](const Value& key) {
			const Value found = indexValue(value, key);
			if (found.is(Kind::Error)) return raise(found.errorMessage());

			setSlot(part.target, found, slots);
			const auto rest = [&] { return matchPart(pattern, at + 1, value, task, slots, done); };
			return part.pattern == nullptr ? rest() : match(*part.pattern, found, task, slots, rest);
		};

		if (part.key == nullptr) return matchKey(Value::number(static_cast<double>(at)));
		return eval(part.key, Item{ task.in.value, nullptr }, task.scope, [&](Item key) {
			if (!key.value.is(Kind::String)) return raise(indexValue(value, key.value).is(Kind::Error)
				? indexValue(value, key.value).errorMessage() : badKey(key.value));
			return matchKey(key.value);
		});
	}

	Flow Evaluator::evalReduce(Task& task, Sink out) {
		const std::vector<const Node*>& kids = task.node->kids;
		const bool keeps_state = !task.node->binding->isSimple();
		return eval(kids[1], task.in, task.scope, [&](Item init) {
			Value state = std::move(init.value);
			const auto update = [&](const PathPtr& path, ScopePtr scope) {
				Value current = keeps_state ? state : std::move(state);
				std::optional<Value> last;
				const Flow flow = eval(kids[2], Item{ std::move(current), path }, std::move(scope),
					[&](Item item) {
						last = std::move(item.value);
						return Flow::Next;
					});
				if (flow == Flow::Next) state = last ? std::move(*last) : Value();
				return flow;
			};

			const Flow flow = eval(kids[0], task.in, task.scope, [&](Item item) {
				return bind(*task.node->binding, item.value, task,
					[&](ScopePtr scope) { return update(item.path, std::move(scope)); });
			});
			if (flow != Flow::Next) return flow;

			return out(Item{ std::move(state), task.in.path });
		});
	}

	Flow Evaluator::evalForeach(Task& task, Sink out) {
		const std::vector<const Node*>& kids = task.node->kids;
		const bool keeps_state = !task.node->binding->isSimple();
		return eval(kids[1], task.in, task.scope, [&](Item init) {
			Value state = std::move(init.value);
			const auto update = [&](const PathPtr& path, const ScopePtr& scope) {
				Value current = keeps_state ? state : std::move(state);
				if (!keeps_state) state = Value();
				return eval(kids[2], Item{ std::move(current), path }, scope, [&](Item item) {
					state = item.value;
					return eval(kids[3], std::move(item), scope, out);
				});
			};

			return eval(kids[0], task.in, task.scope, [&](Item item) {
				return bind(*task.node->binding, item.value, task,
					[&](ScopePtr scope) { return update(item.path, scope); });
			});
		});
	}

	// ---- special forms ----

	Flow Evaluator::evalSpecial(Task& task, Sink out) {
		switch (task.node->special) {
			case Special::Path:
				return evalPath(task, out);
			case Special::GetPath:
				return evalGetPath(task, out);
			case Special::Range:
				return evalRange(task, out);
			case Special::Select:
				return evalSelect(task, out);
			case Special::Halt:
				return Flow::Halt;
			case Special::HaltError:
				return evalHaltError(task);
			default:
				return Flow::Next;
		}
	}

	Flow Evaluator::evalPath(Task& task, Sink out) {
		Item tracked{ task.in.value, rootPath(task.in.value) };
		return eval(task.node->kids[0], std::move(tracked), task.scope, [&](Item item) {
			if (!standsOnPath(item)) return raise(lostPath("with result ", item.value));
			return out(Item{ pathKeys(item.path), task.in.path });
		});
	}

	Flow Evaluator::evalGetPath(Task& task, Sink out) {
		return eval(task.node->kids[0], Item{ task.in.value, nullptr }, task.scope, [&](Item keys) {
			const Value found = getPath(task.in.value, keys.value);
			if (found.is(Kind::Error)) return raise(found.errorMessage());
			if (task.in.path == nullptr) return out(Item{ found, nullptr });
			if (!standsOnPath(task.in)) return raise(lostPath("with result ", task.in.value));

			PathPtr path = keys.value.items().empty() ? task.in.path : nullptr;
			PathPtr link = task.in.path;
			for (const Value& key : keys.value.items()) path = link = extended(link, key, found);

			return out(Item{ found, std::move(path) });
		});
	}

	Flow Evaluator::evalRange(Task& task, Sink out) {
		const std::vector<const Node*>& kids = task.node->kids;
		const Item input{ task.in.value, nullptr };
		return eval(kids[0], input, task.scope, [&](Item from) {
			return eval(kids[1], input, task.scope, [&](Item upto) {
				if (!from.value.is(Kind::Number) || !upto.value.is(Kind::Number)) {
					return raise("Range bounds must be numeric");
				}

				for (double at = from.value.asNumber(); at < upto.value.asNumber(); ++at) {
					const Flow flow = out(Item{ Value::number(at), task.in.path });
					if (flow != Flow::Next) return flow;
				}

				return Flow::Next;
			});
		});
	}

	Flow Evaluator::evalSelect(Task& task, Sink out) {
		const Item input{ task.in.value, nullptr };
		return eval(task.node->kids[0], input, task.scope, [&](Item condition) {
			return condition.value.truthy() ? out(task.in) : Flow::Next;
		});
	}

	Flow Evaluator::evalHaltError(Task& task) {
		return eval(task.node->kids[0], Item{ task.in.value, nullptr }, task.scope, [&](Item code) {
			if (!code.value.is(Kind::Number)) {
				return raise(typeError(task.in.value, "halt_error/1: number required").errorMessage());
			}

			halt_code_ = static_cast<int>(code.value.asNumber());
			halt_message_ = task.in.value;
			return Flow::Halt;
		});
	}

	// ---- assignment ----

	Flow Evaluator::collectPaths(const Node* node, const Value& input, const ScopePtr& scope,
	                             Items& paths) {
		return eval(node, Item{ input, rootPath(input) }, scope, [&](Item item) {
			if (!standsOnPath(item)) return raise(lostPath("with result ", item.value));

			paths.push_back(pathKeys(item.path));
			return Flow::Next;
		});
	}

	// The right side sees the original input; each of its values gives one
	// result.
	Flow Evaluator::withRightSide(Task& task, Borrowed<Flow(Item, const Value&)> apply) {
		const Node* right = task.node->kids[1];
		if (!isSingle(right, task.scope)) {
			return eval(right, Item{ task.in.value, nullptr }, task.scope,
				[&](Item item) { return apply(task.in, item.value); });
		}

		std::optional<Item> value;
		const Flow flow = evalOne(right, Item{ task.in.value, nullptr }, task.scope, value);
		if (flow != Flow::Next || !value) return flow;
		return apply(std::move(task.in), value->value);
	}

	Flow Evaluator::evalAssign(Task& task, Sink out) {
		return withRightSide(task, [&](Item in, const Value& value) {
			Items paths;
			const Flow flow = collectPaths(task.node->kids[0], in.value, task.scope, paths);
			if (flow != Flow::Next) return flow;

			Value result = std::move(in.value);
			for (const Value& path : paths) {
				result = setPath(std::move(result), path, value);
				if (result.is(Kind::Error)) break;
			}

			return emitResult(std::move(result), std::move(in.path), out);
		});
	}

	// Where @p update gives nothing, the path is deleted at the end.
	Flow Evaluator::modify(const Node* paths_node, Item in, const ScopePtr& scope, Update update,
	                       Sink out) {
		Items paths;
		Flow flow = collectPaths(paths_node, in.value, scope, paths);
		if (flow != Flow::Next) return flow;

		Items deleted;
		Value result = std::move(in.value);
		for (const Value& path : paths) {
			Value current = takePath(result, path);
			if (current.is(Kind::Error)) return raise(current.errorMessage());

			std::optional<Value> updated;
			flow = update(std::move(current), updated);
			if (flow != Flow::Next) return flow;
			if (!updated) {
				deleted.push_back(path);
				continue;
			}

			result = setPath(std::move(result), path, std::move(*updated));
			if (result.is(Kind::Error)) return raise(result.errorMessage());
		}

		if (!deleted.empty()) result = deletePaths(std::move(result), Value::array(std::move(deleted)));
		return emitResult(std::move(result), std::move(in.path), out);
	}

	Flow Evaluator::evalModify(Task& task, Sink out) {
		const Node* change = task.node->kids[1];
		return modify(task.node->kids[0], std::move(task.in), task.scope,
			[&](Value current, std::optional<Value>& updated) {
				return evalFirst(change, std::move(current), task.scope, updated);
			}, out);
	}

	Flow Evaluator::evalUpdate(Task& task, Sink out) {
		const bool alternative = task.node->op == Op::UpdateAlternative;
		return withRightSide(task, [&](Item in, const Value& value) {
			const auto update = [&](Value current, std::optional<Value>& updated) {
				if (alternative) updated = current.truthy() ? std::move(current) : value;
				else updated = applyBinary(task.node->binary, std::move(current), value);

				return updated->is(Kind::Error) ? raise(Value(updated->errorMessage())) : Flow::Next;
			};

			return modify(task.node->kids[0], std::move(in), task.scope, update, out);
		});
	}

}  // namespace wbsh::jq_detail
