#pragma once

/**
 * @file grep_feed.h
 * @brief The files a grep reads, in order, opened ahead of the search.
 *
 * The first open of a new file can take several milliseconds while a virus
 * scanner looks at it. A few threads open the next files meanwhile, so the
 * search, which stays on one thread and in order, rarely waits.
 */

#include <condition_variable>
#include <cstddef>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "coreutils_internal.h"

namespace wbsh {

	namespace grep_detail {

		struct FeedRules {
			std::vector<std::string> includes;
			std::vector<std::string> excludes;
			std::vector<std::string> exclude_dirs;
			bool recursive = false;
			bool dereference = false;
		};

		enum class FeedKind {
			File,
			SkippedDirectory,
			DirectoryLoop,
		};

		/// An operand or a file found below one. @p stream is set, or @p error
		/// holds errno, when @p opened; otherwise the reader opens @p path itself.
		struct FeedItem {
			FeedKind kind = FeedKind::File;
			std::string path;
			std::string shown;
			std::filesystem::path native;
			bool opened = false;
			std::FILE* stream = nullptr;
			int error = 0;
		};

		class GrepFeed {
		public:
			/// @p operands need kind, path, shown and native.
			GrepFeed(FeedRules rules, std::vector<FeedItem> operands);
			~GrepFeed();

			GrepFeed(const GrepFeed&) = delete;
			GrepFeed& operator=(const GrepFeed&) = delete;

			/// Waits for the next item; its stream is the caller's to close.
			bool next(FeedItem& out);

		private:
			struct Slot {
				FeedItem item;
				bool ready = false;
			};

			void walkOperands(std::vector<FeedItem> operands);
			void walkOperand(FeedItem& operand);
			void descendInto(const FeedItem& directory);
			void walkDirectory(const FeedItem& directory);
			void walkEntry(const std::filesystem::directory_entry& entry, const FeedItem& parent);
			bool fileWanted(const std::string& name) const;
			void push(FeedItem item, bool open_ahead);
			void addOpenerIfNeeded();
			void openFiles();

			const FeedRules rules_;
			std::vector<FileIdentity> ancestors_;

			std::mutex mutex_;
			std::condition_variable room_;
			std::condition_variable work_;
			std::condition_variable ready_;
			std::deque<std::shared_ptr<Slot>> order_;
			std::deque<std::shared_ptr<Slot>> unopened_;
			std::vector<std::thread> openers_;
			std::size_t idle_openers_ = 0;
			bool walked_ = false;
			bool cancelled_ = false;
			std::thread walker_;
		};

	}  // namespace grep_detail

}  // namespace wbsh
