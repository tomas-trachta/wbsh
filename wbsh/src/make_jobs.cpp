/**
 * @file make_jobs.cpp
 * @brief `make -j`: updates that wait take turns on one thread, each on a
 *        fiber of its own, so a recipe can run while the walk through the
 *        dependencies goes on; and the slots that limit how many run.
 *
 * Nothing runs at the same time inside make: a fiber goes on until it waits
 * for a process, a slot, a file another fiber updates, or the updates it
 * started. Without `-j` there is no scheduler and all of this is a plain call.
 */

#include "make_internal.h"

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  define NOMINMAX
#  include <windows.h>
#endif /* _WIN32 */

#include <algorithm>
#include <deque>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

namespace wbsh::make_detail {

	static const int kMaxProcesses = MAXIMUM_WAIT_OBJECTS - 1;
	static const SIZE_T kStackCommit = 64 * 1024;
	static const SIZE_T kStackReserve = sizeof(void*) == 8 ? 16 * 1024 * 1024 : 1024 * 1024;

	struct JobFiber {
		JobScheduler* scheduler = nullptr;
		void* handle = nullptr;
		std::function<void()> work;
		JobGroup* group = nullptr;
		HANDLE process = nullptr;
		const FileNode* file = nullptr;
		int commands_started = 0;
		bool granted = false;
	};

	struct JobScheduler {
		explicit JobScheduler(Make& owner) : make(owner) {}

		Make& make;
		void* main_fiber = nullptr;
		JobFiber* current = nullptr;
		std::vector<std::unique_ptr<JobFiber>> fibers;
		std::vector<JobFiber*> idle;
		std::deque<JobFiber*> ready;
		std::deque<JobFiber*> for_slot;
		std::vector<JobFiber*> for_turn;
		std::vector<JobFiber*> for_process;
		std::vector<JobFiber*> for_file;
		const JobFiber* stdin_owner = nullptr;
		int running = 0;
		int tokens = 0;
		bool failed = false;
		bool announced = false;
		bool stuck = false;
	};

	bool isStopping(const Make& make) {
		return make.jobs != nullptr && (make.fatal || make.interrupted || make.jobs->failed);
	}

	void noteFailure(Make& make) {
		if (make.jobs != nullptr && !make.options.keep_going) make.jobs->failed = true;
	}

	// The fiber is in one of the waiting lists by now, or done.
	static void yieldToScheduler(JobScheduler& scheduler) {
		::SwitchToFiber(scheduler.main_fiber);
	}

	static void finishWork(JobFiber& fiber) {
		JobScheduler& scheduler = *fiber.scheduler;
		JobGroup& group = *fiber.group;
		fiber.work = nullptr;
		group.commands_started += scheduler.make.commands_started;
		--group.active;
		if (group.active == 0 && group.waiter != nullptr) {
			scheduler.ready.push_back(group.waiter);
			group.waiter = nullptr;
		}

		scheduler.idle.push_back(&fiber);
	}

	static void CALLBACK fiberMain(void* parameter) {
		JobFiber& fiber = *static_cast<JobFiber*>(parameter);
		for (;;) {
			fiber.work();
			finishWork(fiber);
			yieldToScheduler(*fiber.scheduler);
		}
	}

	static JobFiber* takeFiber(JobScheduler& scheduler) {
		if (!scheduler.idle.empty()) {
			JobFiber* const fiber = scheduler.idle.back();
			scheduler.idle.pop_back();
			return fiber;
		}

		auto fiber = std::make_unique<JobFiber>();
		fiber->scheduler = &scheduler;
		fiber->handle = ::CreateFiberEx(kStackCommit, kStackReserve, FIBER_FLAG_FLOAT_SWITCH,
			fiberMain, fiber.get());
		if (fiber->handle == nullptr) return nullptr;

		scheduler.fibers.push_back(std::move(fiber));
		return scheduler.fibers.back().get();
	}

	// Each fiber counts the commands it started, so a goal can tell whether
	// anything was done for it.
	static void resume(JobScheduler& scheduler, JobFiber& fiber) {
		scheduler.current = &fiber;
		scheduler.make.commands_started = fiber.commands_started;
		::SwitchToFiber(fiber.handle);
		fiber.commands_started = scheduler.make.commands_started;
		scheduler.current = nullptr;
	}

	static int slotLimit(const Make& make) {
		const int wanted = make.options.jobs;
		return wanted > 0 && wanted < kMaxProcesses ? wanted : kMaxProcesses;
	}

	static bool takeToken(JobScheduler& scheduler) {
		if (scheduler.running >= slotLimit(scheduler.make)) return false;

		const HANDLE pool = jobServerHandle(scheduler.make);
		if (scheduler.running > 0 && pool != nullptr) {
			if (::WaitForSingleObject(pool, 0) != WAIT_OBJECT_0) return false;
			++scheduler.tokens;
		}

		++scheduler.running;
		return true;
	}

	static void moveAllToReady(JobScheduler& scheduler, std::vector<JobFiber*>& waiting) {
		scheduler.ready.insert(scheduler.ready.end(), waiting.begin(), waiting.end());
		waiting.clear();
	}

	static void answerFirst(JobScheduler& scheduler, bool granted) {
		JobFiber* const first = scheduler.for_slot.front();
		scheduler.for_slot.pop_front();
		first->granted = granted;
		scheduler.ready.push_back(first);
	}

	static void answerSlotRequests(JobScheduler& scheduler) {
		if (isStopping(scheduler.make)) {
			while (!scheduler.for_slot.empty()) answerFirst(scheduler, false);
		}

		while (!scheduler.for_slot.empty() && takeToken(scheduler)) answerFirst(scheduler, true);
		if (scheduler.for_slot.empty()) moveAllToReady(scheduler, scheduler.for_turn);
	}

	static void announceUnfinished(JobScheduler& scheduler) {
		const Make& make = scheduler.make;
		if (scheduler.announced || make.interrupted || !isStopping(make)) return;

		scheduler.announced = true;
		reportError(make, "*** Waiting for unfinished jobs....");
	}

	// Cannot happen as long as takePrereq() sees every circle; ending with
	// an error is better than hanging if it ever does.
	static void breakDeadlock(JobScheduler& scheduler) {
		reportFatal(scheduler.make, Location{}, "The jobs wait for each other");
		scheduler.stuck = true;
		moveAllToReady(scheduler, scheduler.for_file);
	}

	static void waitForEvent(JobScheduler& scheduler) {
		std::vector<HANDLE> handles;
		for (const JobFiber* fiber : scheduler.for_process) handles.push_back(fiber->process);

		const HANDLE pool = jobServerHandle(scheduler.make);
		const std::size_t processes = handles.size();
		if (processes == 0) {
			breakDeadlock(scheduler);
			return;
		}

		if (pool != nullptr && !scheduler.for_slot.empty()
				&& scheduler.running < slotLimit(scheduler.make)) {
			handles.push_back(pool);
		}

		announceUnfinished(scheduler);
		const DWORD woke = ::WaitForMultipleObjects(static_cast<DWORD>(handles.size()),
			handles.data(), FALSE, INFINITE);
		const std::size_t which = woke - WAIT_OBJECT_0;
		if (which < processes) {
			scheduler.ready.push_back(scheduler.for_process[which]);
			scheduler.for_process.erase(scheduler.for_process.begin()
				+ static_cast<std::ptrdiff_t>(which));
			return;
		}

		++scheduler.tokens;
		++scheduler.running;
		answerFirst(scheduler, true);
	}

	static void runUntilDone(JobScheduler& scheduler, const JobGroup& group) {
		while (group.active > 0) {
			if (scheduler.ready.empty()) answerSlotRequests(scheduler);
			if (scheduler.ready.empty()) {
				waitForEvent(scheduler);
				continue;
			}

			JobFiber* const next = scheduler.ready.front();
			scheduler.ready.pop_front();
			resume(scheduler, *next);
		}
	}

	static void assignWork(JobFiber& fiber, JobGroup& group, std::function<void()> work) {
		fiber.work = std::move(work);
		fiber.group = &group;
		fiber.commands_started = 0;
		++group.active;
	}

	static void runScheduled(Make& make, const std::function<void()>& work) {
		JobScheduler scheduler(make);
		JobGroup group;
		const bool was_fiber = ::IsThreadAFiber() != FALSE;
		scheduler.main_fiber = was_fiber
			? ::GetCurrentFiber()
			: ::ConvertThreadToFiberEx(nullptr, FIBER_FLAG_FLOAT_SWITCH);
		JobFiber* const first = scheduler.main_fiber == nullptr ? nullptr : takeFiber(scheduler);
		if (first == nullptr) {
			work();
		} else {
			make.jobs = &scheduler;
			assignWork(*first, group, work);
			scheduler.ready.push_back(first);
			runUntilDone(scheduler, group);
			make.jobs = nullptr;
			make.commands_started = group.commands_started;
		}

		for (const auto& fiber : scheduler.fibers) ::DeleteFiber(fiber->handle);
		if (!was_fiber && scheduler.main_fiber != nullptr) ::ConvertFiberToThread();
	}

	void runWithJobs(Make& make, const std::function<void()>& work) {
		const bool pretending = make.options.dry_run || make.options.question || make.options.touch;
		if (make.options.jobs == 1 || make.special.not_parallel || pretending) work();
		else runScheduled(make, work);
	}

	// A walk that has nowhere to run its recipe stops here, as in GNU make;
	// that also bounds the number of fibers.
	static void waitForTurn(JobScheduler& scheduler) {
		while (!scheduler.for_slot.empty() && !isStopping(scheduler.make)) {
			scheduler.for_turn.push_back(scheduler.current);
			yieldToScheduler(scheduler);
		}
	}

	void startJob(Make& make, JobGroup& group, std::function<void()> work) {
		if (make.jobs == nullptr) {
			work();
			return;
		}

		JobScheduler& scheduler = *make.jobs;
		waitForTurn(scheduler);
		JobFiber* const fiber = takeFiber(scheduler);
		if (fiber == nullptr) {
			work();
			return;
		}

		assignWork(*fiber, group, std::move(work));
		scheduler.ready.push_front(scheduler.current);
		scheduler.ready.push_front(fiber);
		yieldToScheduler(scheduler);
	}

	void finishJobs(Make& make, JobGroup& group) {
		if (make.jobs == nullptr) return;

		while (group.active > 0) {
			group.waiter = make.jobs->current;
			yieldToScheduler(*make.jobs);
		}

		make.commands_started += group.commands_started;
		group.commands_started = 0;
	}

	bool takeJobSlot(Make& make) {
		if (make.jobs == nullptr) return true;

		JobScheduler& scheduler = *make.jobs;
		if (isStopping(make)) return false;
		if (scheduler.for_slot.empty() && takeToken(scheduler)) return true;

		JobFiber& self = *scheduler.current;
		scheduler.for_slot.push_back(&self);
		yieldToScheduler(scheduler);
		return self.granted;
	}

	void returnJobSlot(Make& make) {
		if (make.jobs == nullptr) return;

		--make.jobs->running;
		if (make.jobs->tokens == 0) return;

		--make.jobs->tokens;
		::ReleaseSemaphore(jobServerHandle(make), 1, nullptr);
	}

	void waitForProcess(Make& make, void* process) {
		if (make.jobs == nullptr) return;

		JobScheduler& scheduler = *make.jobs;
		scheduler.current->process = process;
		scheduler.for_process.push_back(scheduler.current);
		yieldToScheduler(scheduler);
	}

	void waitForFile(Make& make, const FileNode& file) {
		if (make.jobs == nullptr) return;

		JobScheduler& scheduler = *make.jobs;
		while (file.state == UpdateState::Running && !scheduler.stuck) {
			scheduler.current->file = &file;
			scheduler.for_file.push_back(scheduler.current);
			yieldToScheduler(scheduler);
		}
	}

	void fileSettled(Make& make, const FileNode& file) {
		if (make.jobs == nullptr) return;

		std::vector<JobFiber*>& waiting = make.jobs->for_file;
		const auto others = std::stable_partition(waiting.begin(), waiting.end(),
			[&file](const JobFiber* fiber) { return fiber->file != &file; });
		make.jobs->ready.insert(make.jobs->ready.end(), others, waiting.end());
		waiting.erase(others, waiting.end());
	}

	bool claimStdin(Make& make) {
		if (make.jobs == nullptr) return true;
		if (make.jobs->stdin_owner != nullptr) return false;

		make.jobs->stdin_owner = make.jobs->current;
		return true;
	}

	void releaseStdin(Make& make) {
		if (make.jobs == nullptr || make.jobs->stdin_owner != make.jobs->current) return;

		make.jobs->stdin_owner = nullptr;
	}

}  // namespace wbsh::make_detail
