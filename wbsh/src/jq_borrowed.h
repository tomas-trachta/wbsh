#pragma once

/**
 * @file jq_borrowed.h
 * @brief A reference to a callable, for callbacks that do not outlive a call.
 */

#include <memory>
#include <type_traits>
#include <utility>

namespace wbsh::jq_detail {

	/// A callable that is only borrowed, without the cost of std::function.
	template <typename Signature>
	class Borrowed;

	template <typename Result, typename... Args>
	class Borrowed<Result(Args...)> {
	public:
		template <typename Callable,
			typename = std::enable_if_t<!std::is_same_v<std::decay_t<Callable>, Borrowed>>>
		Borrowed(Callable&& callable)
			: target_(const_cast<void*>(static_cast<const void*>(std::addressof(callable)))),
			  call_([](void* target, Args... args) -> Result {
				  return (*static_cast<std::remove_reference_t<Callable>*>(target))(
					  std::forward<Args>(args)...);
			  }) {}

		Result operator()(Args... args) const { return call_(target_, std::forward<Args>(args)...); }

	private:
		void* target_;
		Result (*call_)(void*, Args...);
	};

}  // namespace wbsh::jq_detail
