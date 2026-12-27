/**
 * @file grep_feed.cpp
 * @brief The files a grep reads, in order, opened ahead of the search.
 */

#include "grep_feed.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <system_error>
#include <utility>

#include "fifo.h"
#include "fnmatch.h"
#include "pathconv.h"

namespace wbsh {

	namespace fs = std::filesystem;

	namespace grep_detail {

		static const std::size_t kMostAhead = 128;
		static const std::size_t kMostOpeners = 8;
		static const std::chrono::milliseconds kInterruptPoll{ 50 };

		static bool globListMatches(const std::vector<std::string>& globs,
				const std::string& name) {
			for (const std::string& glob : globs) {
				if (fnmatchFull(glob, name)) return true;
			}

			return false;
		}

		static std::string childPath(const std::string& directory, const std::string& name) {
			if (directory.empty() || directory == ".") return name;
			if (directory.back() == '/') return directory + name;
			return directory + "/" + name;
		}

		// N: a program that another part of the pipeline starts meanwhile must
		// not inherit the file.
		static void openItem(FeedItem& item) {
			errno = 0;
			item.stream = openUtf8(pathToUtf8(item.native), "rbN");
			item.error = item.stream == nullptr ? errno : 0;
			item.opened = true;
		}

		static std::vector<fs::directory_entry> sortedEntries(const fs::path& directory) {
			std::error_code ec;
			std::vector<fs::directory_entry> entries;
			fs::directory_iterator at(directory, ec);
			const fs::directory_iterator end;
			while (!ec && at != end) {
				entries.push_back(*at);
				at.increment(ec);
			}

			std::sort(entries.begin(), entries.end());
			return entries;
		}

		GrepFeed::GrepFeed(FeedRules rules, std::vector<FeedItem> operands)
				: rules_(std::move(rules)) {
			walker_ = std::thread([this, operands = std::move(operands)]() mutable {
				walkOperands(std::move(operands));
			});
		}

		GrepFeed::~GrepFeed() {
			std::unique_lock<std::mutex> lock(mutex_);
			cancelled_ = true;
			lock.unlock();

			room_.notify_all();
			work_.notify_all();
			walker_.join();
			for (std::thread& opener : openers_) opener.join();

			for (const std::shared_ptr<Slot>& slot : order_) {
				if (slot->item.stream != nullptr) std::fclose(slot->item.stream);
			}
		}

		bool GrepFeed::next(FeedItem& out) {
			std::unique_lock<std::mutex> lock(mutex_);
			const auto known = [this] { return order_.empty() ? walked_ : order_.front()->ready; };
			while (!ready_.wait_for(lock, kInterruptPoll, known)) {
				if (commandInterrupted()) return false;
			}

			if (order_.empty()) return false;

			out = std::move(order_.front()->item);
			order_.pop_front();
			lock.unlock();

			room_.notify_one();
			return true;
		}

		void GrepFeed::walkOperands(std::vector<FeedItem> operands) {
			for (FeedItem& operand : operands) walkOperand(operand);

			std::unique_lock<std::mutex> lock(mutex_);
			walked_ = true;
			lock.unlock();
			work_.notify_all();
			ready_.notify_all();
		}

		void GrepFeed::walkOperand(FeedItem& operand) {
			std::error_code ec;
			if (operand.path != "-" && fs::is_directory(operand.native, ec)) {
				if (rules_.recursive) {
					descendInto(operand);
					return;
				}

				operand.kind = FeedKind::SkippedDirectory;
				push(std::move(operand), false);
				return;
			}

			const bool plain_file = operand.path != "-" && fs::is_regular_file(operand.native, ec)
				&& !isFifoFile(operand.native);
			push(std::move(operand), plain_file);
		}

		void GrepFeed::descendInto(const FeedItem& directory) {
			FileIdentity identity;
			const bool tracked = rules_.dereference
				&& queryFileIdentity(directory.native, identity);
			if (!tracked) {
				walkDirectory(directory);
				return;
			}

			if (std::find(ancestors_.begin(), ancestors_.end(), identity) != ancestors_.end()) {
				FeedItem loop = directory;
				loop.kind = FeedKind::DirectoryLoop;
				push(std::move(loop), false);
				return;
			}

			ancestors_.push_back(identity);
			walkDirectory(directory);
			ancestors_.pop_back();
		}

		void GrepFeed::walkDirectory(const FeedItem& directory) {
			for (const fs::directory_entry& entry : sortedEntries(directory.native)) {
				std::unique_lock<std::mutex> lock(mutex_);
				if (cancelled_) return;

				lock.unlock();
				walkEntry(entry, directory);
			}
		}

		void GrepFeed::walkEntry(const fs::directory_entry& entry, const FeedItem& parent) {
			std::error_code ec;
			if (!rules_.dereference && isLinkStatus(entry.symlink_status(ec))) return;

			const std::string name = pathToUtf8(entry.path().filename());
			FeedItem child;
			child.path = childPath(parent.path, name);
			child.shown = childPath(parent.shown, name);
			child.native = entry.path();
			if (entry.is_directory(ec)) {
				if (!globListMatches(rules_.exclude_dirs, name)) descendInto(child);
				return;
			}

			if (!entry.is_regular_file(ec) || !fileWanted(name)) return;

			const bool open_ahead = !isFifoFile(child.native);
			push(std::move(child), open_ahead);
		}

		bool GrepFeed::fileWanted(const std::string& name) const {
			if (!rules_.includes.empty() && !globListMatches(rules_.includes, name)) return false;
			return !globListMatches(rules_.excludes, name);
		}

		void GrepFeed::push(FeedItem item, bool open_ahead) {
			auto slot = std::make_shared<Slot>();
			slot->item = std::move(item);
			slot->ready = !open_ahead;

			std::unique_lock<std::mutex> lock(mutex_);
			room_.wait(lock, [this] { return cancelled_ || order_.size() < kMostAhead; });
			if (cancelled_) return;

			order_.push_back(slot);
			if (open_ahead) {
				unopened_.push_back(slot);
				addOpenerIfNeeded();
			}

			lock.unlock();
			if (open_ahead) work_.notify_one();
			else            ready_.notify_one();
		}

		void GrepFeed::addOpenerIfNeeded() {
			if (unopened_.size() <= idle_openers_ || openers_.size() >= kMostOpeners) return;

			openers_.emplace_back([this] { openFiles(); });
		}

		void GrepFeed::openFiles() {
			std::unique_lock<std::mutex> lock(mutex_);
			for (;;) {
				++idle_openers_;
				work_.wait(lock, [this] { return cancelled_ || walked_ || !unopened_.empty(); });
				--idle_openers_;
				if (cancelled_ || unopened_.empty()) return;

				const std::shared_ptr<Slot> slot = unopened_.front();
				unopened_.pop_front();
				lock.unlock();
				openItem(slot->item);
				lock.lock();

				slot->ready = true;
				ready_.notify_one();
			}
		}

	}  // namespace grep_detail

}  // namespace wbsh
