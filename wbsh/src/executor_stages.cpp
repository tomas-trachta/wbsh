/**
 * @file executor_stages.cpp
 * @brief Pipeline stages that run inside the shell: carried filters on
 *        threads of their own, the last of a pipeline of nothing else on
 *        the shell's thread.
 *
 * A stage process costs several milliseconds, mostly in starting it. A
 * filter (see pipefilter.h) needs nothing of a process but its standard
 * streams and its own copy of the variables, and a thread can have both.
 */

#include "executor.h"

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif /* WIN32_LEAN_AND_MEAN */
#  include <windows.h>
#  include <fcntl.h>
#  include <io.h>
#endif /* _WIN32 */

#include <cstdio>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "commandio.h"
#include "diagnostics.h"
#include "executor_internal.h"
#include "exitstatus.h"
#include "fdinherit.h"
#include "pipefilter.h"
#include "stdinsync.h"

#ifdef _WIN32

namespace wbsh {

	using Stage = PipelineStage;
	using Plan = PipelinePlan;

	namespace stages_detail {

		// Far above any descriptor a script names, so that a redirection made
		// while a stage runs cannot take one of its numbers.
		static const int kFirstStageFd = 1000;

		static const std::size_t kStreamCount = 3;

		static bool isLiteral(const Word& word) {
			return word.segments.size() == 1
				&& word.segments[0].kind == WordSegment::Kind::Literal;
		}

		// $BASHPID and $BASH_SUBSHELL differ in every stage.
		static bool namesShellItself(const std::vector<Word>& words) {
			for (const Word& word : words) {
				if (word.raw.find("BASH") != std::string::npos) return true;
			}

			return false;
		}

		static bool isLocaleOrZone(const Assignment& assignment) {
			const std::string& name = assignment.name;
			const bool plain = !assignment.append && !assignment.has_subscript && !assignment.is_array;
			return plain && (name.compare(0, 3, "LC_") == 0 || name == "LANG" || name == "TZ");
		}

		static bool setsOnlyLocale(const std::vector<Assignment>& assignments) {
			for (const Assignment& assignment : assignments) {
				if (!isLocaleOrZone(assignment)) return false;
			}

			return executor_detail::assignmentsExpandHere(assignments);
		}

		static bool closesDescriptor(const Redirection& redirection) {
			const std::string& target = redirection.target.raw;
			return !target.empty() && target.back() == '-'
				&& (redirection.op == RedirOp::LessAnd || redirection.op == RedirOp::GreatAnd);
		}

		static bool redirectsStandardStream(const Redirection& redirection) {
			switch (redirection.op) {
				case RedirOp::DLess:
				case RedirOp::DLessDash:
				case RedirOp::TLess:
				case RedirOp::LessGreat:
					return false;
				default:
					return redirection.fd <= 2 && redirection.fd_variable.empty()
						&& !closesDescriptor(redirection)
						&& executor_detail::wordsExpandHere({ redirection.target });
			}
		}

		static bool redirectsOnlyStandardStreams(const std::vector<Redirection>& redirections) {
			for (const Redirection& redirection : redirections) {
				if (!redirectsStandardStream(redirection)) return false;
			}

			return true;
		}

		static bool standardHandlesOpen() {
			for (int fd = 0; fd < static_cast<int>(kStreamCount); ++fd) {
				const HANDLE handle = executor_detail::standardHandle(fd);
				if (handle == INVALID_HANDLE_VALUE || handle == nullptr) return false;
			}

			return true;
		}

		// These print or read nothing of the pipe they are given, so run here
		// they would end before a writer that is still starting.
		static bool ignoresInput(const std::string& name) {
			return name == "echo" || name == "printf" || name == "seq" || name == "yes";
		}

		static int openHandle(HANDLE handle, int flags) {
			HANDLE copy = nullptr;
			const HANDLE self = ::GetCurrentProcess();
			if (::DuplicateHandle(self, handle, self, &copy, 0, FALSE, DUPLICATE_SAME_ACCESS) == 0) {
				return -1;
			}

			const int fd = _open_osfhandle(reinterpret_cast<intptr_t>(copy), flags);
			if (fd < 0) ::CloseHandle(copy);
			return fd;
		}

		static int openStageFd(HANDLE handle, int flags) {
			const int low = openHandle(handle, flags);
			if (low < 0) return -1;

			int fd = kFirstStageFd;
			while (_get_osfhandle(fd) != -1) ++fd;

			const bool moved = _dup2(low, fd) == 0;
			_close(low);
			if (!moved) return -1;

			keepFdFromChildren(fd);
			return fd;
		}

		static bool isConsole(HANDLE handle) {
			DWORD mode = 0;
			return ::GetConsoleMode(handle, &mode) != 0;
		}

		class StageStreams {
		public:
			explicit StageStreams(const StdioHandles& stdio)
				: in_(open(stdio.in, _O_RDONLY | (isConsole(stdio.in) ? _O_TEXT : _O_BINARY), "r")),
				  out_(open(stdio.out, _O_WRONLY | _O_BINARY, "wb")),
				  err_(open(stdio.err, _O_WRONLY | _O_BINARY, "wb")) {
				if (err_ != nullptr) std::setvbuf(err_, nullptr, _IONBF, 0);
			}

			~StageStreams() {
				for (std::FILE* stream : { in_, out_, err_ }) {
					if (stream != nullptr) std::fclose(stream);
				}
			}

			StageStreams(const StageStreams&) = delete;
			StageStreams& operator=(const StageStreams&) = delete;

			bool ready() const {
				return in_ != nullptr && out_ != nullptr && err_ != nullptr;
			}

			StandardStreams streams() const {
				return StandardStreams{ in_, out_, err_ };
			}

		private:
			static std::FILE* open(HANDLE handle, int flags, const char* mode) {
				const int fd = openStageFd(handle, flags);
				if (fd < 0) return nullptr;

				std::FILE* stream = _fdopen(fd, mode);
				if (stream == nullptr) _close(fd);
				return stream;
			}

			std::FILE* in_;
			std::FILE* out_;
			std::FILE* err_;
		};

		// A forked writer dies of SIGPIPE when its reader is gone.
		static int statusAfterWriting(int status) {
			std::fflush(cmdOut());
			if (std::ferror(cmdOut()) == 0) return status;

			const HANDLE out = reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(cmdOut())));
			return ::GetFileType(out) == FILE_TYPE_PIPE ? kSigPipeStatus : status;
		}

		static int runFilter(Executor& exec, const Stage& stage) {
			const std::vector<std::string> args(stage.argv.begin() + 1, stage.argv.end());
			return executor_detail::callBuiltinWithAssigns(exec, stage.argv[0], args, stage.assigns);
		}

	}  // namespace stages_detail

	// A stage on a thread. All it shares with the shell is the process:
	// what it needs of the shell's state is copied before it starts.
	class Executor::StageThread {
	public:
		StageThread(const Executor& shell, Stage stage, const StdioHandles& stdio)
			: env_(shell.env_), paths_(shell.path_conv_), stage_(std::move(stage)),
			  builtin_(shell.builtins_.at(stage_.argv[0])),
			  streams_(std::make_unique<stages_detail::StageStreams>(stdio)) {
			if (streams_->ready()) thread_ = std::thread([this] { run(); });
			else streams_.reset();
		}

		~StageThread() {
			if (thread_.joinable()) thread_.join();
		}

		int finish() {
			if (thread_.joinable()) thread_.join();
			return status_;
		}

	private:
		// The neighbours see the end of the pipe when the streams close.
		void run() {
			status_ = runBuiltin();
			streams_.reset();
		}

		int runBuiltin() {
			const CommandStreams streams(streams_->streams());
			const ThreadDiagnostics diagnostics(env_);
			Executor exec(env_, paths_);
			exec.registerBuiltin(stage_.argv[0], builtin_);

			const int status = stages_detail::runFilter(exec, stage_);
			giveBackStdinReadAhead();
			return stages_detail::statusAfterWriting(status);
		}

		Environment env_;
		PathConv paths_;
		Stage stage_;
		BuiltinFn builtin_;
		std::unique_ptr<stages_detail::StageStreams> streams_;
		int status_ = 1;
		std::thread thread_;
	};

	Executor::StageThreads::StageThreads() = default;
	Executor::StageThreads::~StageThreads() = default;

	void Executor::StageThreads::start(std::size_t index, std::unique_ptr<StageThread> thread) {
		threads_.emplace_back(index, std::move(thread));
	}

	void Executor::StageThreads::finish(std::vector<int>& stage_status) {
		for (const auto& thread : threads_) stage_status[thread.first] = thread.second->finish();
		threads_.clear();
	}

	bool Executor::namesCommandFile(const std::string& name) {
		if (isBuiltin(name) || isFunction(name) || isAlias(name)) return false;
		if (isBuiltin(systemBinCommand(name))) return false;

		const std::string path = findExecutable(systemBinCommand(name));
		return !path.empty() && !runsAsScript(path);
	}

	// launchPipelineElement starts these without a shell in between.
	bool Executor::isProgramStage(const Node& node) {
		if (node.kind != Node::Kind::SimpleCommand) return false;

		const auto& command = static_cast<const SimpleCommand&>(node);
		return !command.words.empty() && stages_detail::isLiteral(command.words[0])
			&& command.redirs.empty() && namesCommandFile(command.words[0].segments[0].text)
			&& executor_detail::wordsExpandHere(command.words)
			&& executor_detail::assignmentsExpandHere(command.assignments);
	}

	bool Executor::mayBeFilterStage(const Node& node, std::size_t index) const {
		if (node.kind != Node::Kind::SimpleCommand) return false;

		const auto& command = static_cast<const SimpleCommand&>(node);
		if (command.words.empty() || !stages_detail::isLiteral(command.words[0])) return false;

		const std::string& name = command.words[0].segments[0].text;
		if (!isPipelineFilter(name) || !isBuiltin(name) || isFunction(name) || isAlias(name)) {
			return false;
		}

		if (index > 0 && stages_detail::ignoresInput(name)) return false;

		return !stages_detail::namesShellItself(command.words)
			&& executor_detail::wordsExpandHere(command.words)
			&& stages_detail::setsOnlyLocale(command.assignments)
			&& stages_detail::redirectsOnlyStandardStreams(command.redirs);
	}

	Stage Executor::planFilterStage(const Node& node) {
		const auto& command = static_cast<const SimpleCommand&>(node);
		Stage stage;
		if (!executor_detail::expandStageWords(expander_, command.words, stage.argv)) {
			expander_.takeFatalError();
			stage.kind = Stage::Kind::Failed;
			return stage;
		}

		const std::vector<std::string> args(stage.argv.begin() + 1, stage.argv.end());
		const FilterUse use = filterUse(stage.argv[0], args);
		if (use == FilterUse::Process) return stage;

		stage.kind = Stage::Kind::Filter;
		stage.opens_files = use == FilterUse::OpensFiles;
		stage.assigns = executor_detail::expandPrefixAssignments(expander_, command.assignments);
		return stage;
	}

	// A traced command is written by the process that runs it, and a DEBUG
	// trap may change what the next stage expands to.
	bool Executor::filtersMayRunHere() const {
		return !env_.xtrace() && !hasTrap("DEBUG") && stages_detail::standardHandlesOpen();
	}

	// Ctrl+Z stops the processes of a job, which a thread cannot be part of:
	// under job control a pipeline is run here whole or not at all.
	bool Executor::runsWithoutJobControl() const {
		return !env_.options().monitor && !jobControlActive();
	}

	Plan Executor::planPipeline(const Pipeline& pipeline) {
		const std::size_t count = pipeline.commands.size();
		Plan plan;
		plan.local = chooseLocalStage();
		plan.stages.resize(count);
		if (!filtersMayRunHere()) return plan;

		std::size_t filters = 0;
		std::vector<bool> candidate(count);
		for (std::size_t i = 0; i < count; ++i) {
			candidate[i] = mayBeFilterStage(*pipeline.commands[i], i);
			if (candidate[i]) ++filters;
		}

		const bool mixes = runsWithoutJobControl();
		if (filters == 0 || (!mixes && filters != count)) return plan;

		for (std::size_t i = 0; i < count; ++i) {
			const Node& node = *pipeline.commands[i];
			if (candidate[i]) plan.stages[i] = planFilterStage(node);
			else if (isProgramStage(node)) plan.stages[i].kind = Stage::Kind::Program;
		}

		placeFilters(plan, mixes);
		return plan;
	}

	static bool anyStageIs(const Plan& plan, Stage::Kind kind) {
		for (const Stage& stage : plan.stages) {
			if (stage.kind == kind) return true;
		}

		return false;
	}

	// A pipeline of filters alone has its last one on the shell's thread and
	// its own stdout. Beside a program that thread waits instead, to pass on
	// a signal. Filters may open files as long as no code of the script runs
	// there. The console expects a write at a time, which a process does.
	void Executor::placeFilters(Plan& plan, bool mixes) {
		const bool all_known = !anyStageIs(plan, Stage::Kind::Other);
		if (!all_known && !mixes) return;

		Stage& last = plan.stages.back();
		const bool only_filters = all_known && !anyStageIs(plan, Stage::Kind::Program);
		const bool last_here = only_filters && last.kind == Stage::Kind::Filter;
		if (last_here) plan.local = PipelineLocalStage::LastFilter;
		else if (all_known) plan.local = PipelineLocalStage::None;

		const bool console = stages_detail::isConsole(executor_detail::standardHandle(1));
		const bool shell_idle = all_known || plan.local == PipelineLocalStage::None;
		for (Stage& stage : plan.stages) {
			const bool to_console = &stage == &last && console;
			stage.on_thread = stage.kind == Stage::Kind::Filter && !to_console
				&& (shell_idle || !stage.opens_files);
		}

		if (plan.local == PipelineLocalStage::FirstInSubshell) plan.stages.front().on_thread = false;
		if (last_here || plan.local == PipelineLocalStage::LastHere) last.on_thread = false;
	}

	static void useHandleAs(HANDLE handle, int fd, int flags) {
		const int opened = stages_detail::openHandle(handle, flags | _O_BINARY);
		if (opened >= 0) executor_detail::moveFdTo(opened, fd);
	}

	// Applied to the shell's own descriptors, as they are for a program,
	// and copied from there.
	bool Executor::startRedirectedStage(StageThreads& threads, std::size_t index, Stage stage,
	                                    const std::vector<Redirection>& redirections,
	                                    const StdioHandles& stdio) {
		RedirState state;
		for (const int fd : { 0, 1, 2 }) saveFd(state, fd);
		useHandleAs(stdio.in, 0, _O_RDONLY);
		useHandleAs(stdio.out, 1, _O_WRONLY);
		useHandleAs(stdio.err, 2, _O_WRONLY);
		if (!applyRedirectionsOrUndo(redirections, state)) return false;

		const StdioHandles redirected{ executor_detail::standardHandle(0),
			executor_detail::standardHandle(1), executor_detail::standardHandle(2) };
		threads.start(index, std::make_unique<StageThread>(*this, std::move(stage), redirected));
		undoRedirections(state);
		return true;
	}

	bool Executor::startStageThread(StageThreads& threads, std::size_t index, Stage stage,
	                                const Node& node, const StdioHandles& stdio) {
		const auto& command = static_cast<const SimpleCommand&>(node);
		if (index == 0) giveBackStdinReadAhead();
		if (!command.redirs.empty()) {
			return startRedirectedStage(threads, index, std::move(stage), command.redirs, stdio);
		}

		threads.start(index, std::make_unique<StageThread>(*this, std::move(stage), stdio));
		return true;
	}

	// The last filter writes to the shell's own stdout, whatever that is,
	// and ends no more of the shell than its process would.
	int Executor::runLastFilterHere(const Stage& stage, const Node& node, HANDLE input) {
		const auto& command = static_cast<const SimpleCommand&>(node);
		RedirState state;
		saveFd(state, 0);
		useHandleAs(input, 0, _O_RDONLY);
		::CloseHandle(input);
		if (!applyRedirectionsOrUndo(command.redirs, state)) return 1;

		const int status = stages_detail::statusAfterWriting(
			stages_detail::runFilter(*this, stage));
		std::clearerr(cmdOut());
		undoRedirections(state);
		return status;
	}

}  // namespace wbsh

#endif  // _WIN32
