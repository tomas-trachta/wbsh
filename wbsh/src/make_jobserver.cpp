/**
 * @file make_jobserver.cpp
 * @brief The job slots a make shares with the makes its recipes start: a
 *        named semaphore, announced in MAKEFLAGS as GNU make on Windows does
 *        it, so that `-j4` means four jobs in the whole tree.
 *
 * Every make owns one slot that is not in the semaphore; it holds jobs - 1.
 */

#include "make_internal.h"

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  define NOMINMAX
#  include <windows.h>
#endif /* _WIN32 */

#include <atomic>
#include <string>

#include "pathconv.h"

namespace wbsh::make_detail {

	static std::string uniqueName(const char* prefix) {
		static std::atomic<unsigned> serial{ 0 };
		return prefix + std::to_string(::GetCurrentProcessId()) + "_" + std::to_string(++serial);
	}

	static HANDLE openPool(const std::string& name) {
		return ::OpenSemaphoreW(SEMAPHORE_MODIFY_STATE | SYNCHRONIZE, FALSE, utf8ToWide(name).c_str());
	}

	static HANDLE openOutputLock(const std::string& name) {
		return ::OpenMutexW(MUTEX_MODIFY_STATE | SYNCHRONIZE, FALSE, utf8ToWide(name).c_str());
	}

	void* jobServerHandle(const Make& make) {
		return make.job_pool;
	}

	void checkInheritedJobs(MakeOptions& options, int level) {
		if (options.job_server.empty()) return;

		const HANDLE pool = openPool(options.job_server);
		if (pool != nullptr) {
			::CloseHandle(pool);
			return;
		}

		reportPlainWarning(level,
			"jobserver unavailable: using -j1.  Add '+' to parent make rule.");
		options.job_server.clear();
		options.output_lock.clear();
		options.jobs = 1;
	}

	static void createPool(Make& make) {
		make.options.job_server = uniqueName("gmake_semaphore_");
		const long spare = make.options.jobs - 1;
		make.job_pool = ::CreateSemaphoreW(nullptr, spare, spare,
			utf8ToWide(make.options.job_server).c_str());
		if (make.job_pool == nullptr) make.options.job_server.clear();
	}

	static void createOutputLock(Make& make) {
		make.options.output_lock = uniqueName("gmake_output_");
		make.output_lock = ::CreateMutexW(nullptr, FALSE,
			utf8ToWide(make.options.output_lock).c_str());
		if (make.output_lock == nullptr) make.options.output_lock.clear();
	}

	void openJobServer(Make& make) {
		if (make.options.jobs == 1) return;

		if (!make.options.job_server.empty()) make.job_pool = openPool(make.options.job_server);
		else if (make.options.jobs > 1) createPool(make);

		if (make.options.output_sync == OutputSync::None) return;

		if (!make.options.output_lock.empty()) {
			make.output_lock = openOutputLock(make.options.output_lock);
		} else {
			createOutputLock(make);
		}
	}

	void closeJobServer(Make& make) {
		if (make.job_pool != nullptr) ::CloseHandle(make.job_pool);
		if (make.output_lock != nullptr) ::CloseHandle(make.output_lock);
		make.job_pool = nullptr;
		make.output_lock = nullptr;
	}

}  // namespace wbsh::make_detail
