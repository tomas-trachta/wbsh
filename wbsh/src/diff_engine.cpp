/**
 * @file diff_engine.cpp
 * @brief The comparison behind `diff`: Myers' O(ND) algorithm in its
 *        linear-space, divide-and-conquer form.
 */

#include "diff_internal.h"

#include <algorithm>
#include <climits>
#include <cstddef>
#include <utility>
#include <vector>

#include "interrupt.h"

namespace wbsh::diff_detail {

	// Edits a search spends on one box before it settles for its best split.
	static const int kEditLimit = 2048;

	/// A side of the comparison without the lines that cannot match: ids are
	/// the classes, at the line numbers they stand for.
	struct Side {
		std::vector<int> ids;
		std::vector<int> at;
		std::vector<char> changed;
	};

	struct Box {
		int left_begin;
		int left_end;
		int right_begin;
		int right_end;
	};

	struct Point {
		int left;
		int right;
	};

	/// The diagonals (left - right) a search has reached from one corner.
	struct Reach {
		int low;
		int high;
	};

	class Matcher {
	public:
		Matcher(Side& left, Side& right, bool minimal);

		/// Marks what changed. False when Ctrl+C stopped it.
		bool run();

	private:
		void trim(Box& box) const;
		void markAll(const Box& box);
		Point split(const Box& box);
		void openForward(const Box& box, Reach& reach);
		void openBackward(const Box& box, Reach& reach);
		int advance(const Box& box, int diagonal) const;
		int retreat(const Box& box, int diagonal) const;
		Point bestSoFar(const Box& box, const Reach& forward, const Reach& backward) const;

		int& forwardAt(int diagonal) { return forward_[diagonal + offset_]; }
		int& backwardAt(int diagonal) { return backward_[diagonal + offset_]; }
		int forwardAt(int diagonal) const { return forward_[diagonal + offset_]; }
		int backwardAt(int diagonal) const { return backward_[diagonal + offset_]; }

		Side& left_;
		Side& right_;
		int edit_limit_;
		int offset_;
		std::vector<int> forward_;
		std::vector<int> backward_;
	};

	Matcher::Matcher(Side& left, Side& right, bool minimal)
		: left_(left), right_(right), edit_limit_(minimal ? INT_MAX : kEditLimit),
		  offset_(static_cast<int>(right.ids.size()) + 1),
		  forward_(left.ids.size() + right.ids.size() + 3),
		  backward_(left.ids.size() + right.ids.size() + 3) {
	}

	void Matcher::trim(Box& box) const {
		while (box.left_begin < box.left_end && box.right_begin < box.right_end
				&& left_.ids[box.left_begin] == right_.ids[box.right_begin]) {
			++box.left_begin;
			++box.right_begin;
		}

		while (box.left_begin < box.left_end && box.right_begin < box.right_end
				&& left_.ids[box.left_end - 1] == right_.ids[box.right_end - 1]) {
			--box.left_end;
			--box.right_end;
		}
	}

	void Matcher::markAll(const Box& box) {
		for (int i = box.left_begin; i < box.left_end; ++i) left_.changed[left_.at[i]] = 1;
		for (int i = box.right_begin; i < box.right_end; ++i) right_.changed[right_.at[i]] = 1;
	}

	// Widens the search by a diagonal on either side, or narrows it where
	// the box ends. The new neighbours get a value every real one beats.
	void Matcher::openForward(const Box& box, Reach& reach) {
		if (reach.low > box.left_begin - box.right_end) forwardAt(--reach.low - 1) = -1;
		else ++reach.low;

		if (reach.high < box.left_end - box.right_begin) forwardAt(++reach.high + 1) = -1;
		else --reach.high;
	}

	void Matcher::openBackward(const Box& box, Reach& reach) {
		if (reach.low > box.left_begin - box.right_end) backwardAt(--reach.low - 1) = INT_MAX;
		else ++reach.low;

		if (reach.high < box.left_end - box.right_begin) backwardAt(++reach.high + 1) = INT_MAX;
		else --reach.high;
	}

	// One more edit from the nearer neighbour, then along equal lines.
	int Matcher::advance(const Box& box, int diagonal) const {
		int left = std::max(forwardAt(diagonal - 1) + 1, forwardAt(diagonal + 1));
		int right = left - diagonal;
		while (left < box.left_end && right < box.right_end
				&& left_.ids[left] == right_.ids[right]) {
			++left;
			++right;
		}

		return left;
	}

	int Matcher::retreat(const Box& box, int diagonal) const {
		int left = std::min(backwardAt(diagonal - 1), backwardAt(diagonal + 1) - 1);
		int right = left - diagonal;
		while (left > box.left_begin && right > box.right_begin
				&& left_.ids[left - 1] == right_.ids[right - 1]) {
			--left;
			--right;
		}

		return left;
	}

	// The furthest point either search got to.
	Point Matcher::bestSoFar(const Box& box, const Reach& forward, const Reach& backward) const {
		Point ahead{ box.left_begin, box.right_begin };
		for (int diagonal = forward.low; diagonal <= forward.high; diagonal += 2) {
			const int left = std::min(forwardAt(diagonal), box.left_end);
			const int right = std::min(left - diagonal, box.right_end);
			const Point point{ right + diagonal, right };
			if (point.left + point.right > ahead.left + ahead.right) ahead = point;
		}

		Point behind{ box.left_end, box.right_end };
		for (int diagonal = backward.low; diagonal <= backward.high; diagonal += 2) {
			const int left = std::max(backwardAt(diagonal), box.left_begin);
			const int right = std::max(left - diagonal, box.right_begin);
			const Point point{ right + diagonal, right };
			if (point.left + point.right < behind.left + behind.right) behind = point;
		}

		const int gone_ahead = ahead.left + ahead.right - box.left_begin - box.right_begin;
		const int gone_back = box.left_end + box.right_end - behind.left - behind.right;
		return gone_ahead >= gone_back ? ahead : behind;
	}

	// A point on a shortest path through the box, where the searches from
	// its two corners meet.
	Point Matcher::split(const Box& box) {
		const int start = box.left_begin - box.right_begin;
		const int finish = box.left_end - box.right_end;
		const bool meets_going_forward = ((start - finish) & 1) != 0;
		Reach forward{ start, start };
		Reach backward{ finish, finish };
		forwardAt(start) = box.left_begin;
		backwardAt(finish) = box.left_end;

		for (int edits = 1; edits < edit_limit_; ++edits) {
			openForward(box, forward);
			for (int d = forward.high; d >= forward.low; d -= 2) {
				const int left = advance(box, d);
				forwardAt(d) = left;
				if (!meets_going_forward || d < backward.low || d > backward.high) continue;
				if (backwardAt(d) <= left) return { left, left - d };
			}

			openBackward(box, backward);
			for (int d = backward.high; d >= backward.low; d -= 2) {
				const int left = retreat(box, d);
				backwardAt(d) = left;
				if (meets_going_forward || d < forward.low || d > forward.high) continue;
				if (forwardAt(d) >= left) return { left, left - d };
			}
		}

		return bestSoFar(box, forward, backward);
	}

	bool Matcher::run() {
		std::vector<Box> pending;
		pending.push_back({ 0, static_cast<int>(left_.ids.size()), 0,
			static_cast<int>(right_.ids.size()) });
		while (!pending.empty()) {
			Box box = pending.back();
			pending.pop_back();
			trim(box);
			if (box.left_begin == box.left_end || box.right_begin == box.right_end) {
				markAll(box);
				continue;
			}

			if (ctrlCPending()) return false;

			const Point middle = split(box);
			pending.push_back({ box.left_begin, middle.left, box.right_begin, middle.right });
			pending.push_back({ middle.left, box.left_end, middle.right, box.right_end });
		}

		return true;
	}

	static std::vector<int> countClasses(const std::vector<int>& classes, int class_count) {
		std::vector<int> counts(static_cast<std::size_t>(class_count));
		for (const int id : classes) ++counts[id];
		return counts;
	}

	// A line the other file has nowhere is a change without any search.
	static Side usefulLines(const std::vector<int>& classes, const std::vector<int>& other_counts) {
		Side side;
		side.changed.resize(classes.size());
		for (std::size_t i = 0; i < classes.size(); ++i) {
			if (other_counts[classes[i]] == 0) {
				side.changed[i] = 1;
				continue;
			}

			side.ids.push_back(classes[i]);
			side.at.push_back(static_cast<int>(i));
		}

		return side;
	}

	/// Adjacent changed lines of one file, after `common` lines both files share.
	struct Run {
		std::size_t start = 0;
		std::size_t length = 0;
		std::size_t common = 0;
	};

	static std::vector<Run> runsOf(const std::vector<char>& changed) {
		std::vector<Run> runs;
		std::size_t common = 0;
		for (std::size_t i = 0; i < changed.size(); ++i) {
			if (changed[i] == 0) {
				++common;
				continue;
			}

			const bool continues = i > 0 && changed[i - 1] != 0;
			if (continues) ++runs.back().length;
			else runs.push_back({ i, 1, common });
		}

		return runs;
	}

	static std::vector<char> gapsWithRuns(const std::vector<Run>& runs, std::size_t common_lines) {
		std::vector<char> gaps(common_lines + 1);
		for (const Run& run : runs) gaps[run.common] = 1;
		return gaps;
	}

	/// Where a run can stand differs when lines around it repeat: removing
	/// either of two equal neighbours comes to the same. As GNU diff does,
	/// each run joins the runs it can reach and then goes as far down as it
	/// can, or to the last place where the other file changes too.
	class RunSlider {
	public:
		RunSlider(const std::vector<int>& classes, const std::vector<Run>& runs,
				const std::vector<char>& other_gaps)
			: classes_(classes), runs_(runs), other_gaps_(other_gaps) {
		}

		std::vector<Run> slide() {
			while (next_ < runs_.size()) {
				Run run = runs_[next_++];
				settle(run);
				settled_.push_back(run);
			}

			return std::move(settled_);
		}

	private:
		void settle(Run& run) {
			static const std::size_t kNoGap = static_cast<std::size_t>(-1);
			std::size_t shared_gap = kNoGap;
			std::size_t length = 0;
			do {
				length = run.length;
				moveUp(run);
				shared_gap = other_gaps_[run.common] != 0 ? run.common : kNoGap;
				moveDown(run, shared_gap);
			} while (run.length != length);

			if (shared_gap == kNoGap) return;

			run.start -= run.common - shared_gap;
			run.common = shared_gap;
		}

		void moveUp(Run& run) {
			while (run.start > 0
					&& classes_[run.start - 1] == classes_[run.start + run.length - 1]) {
				--run.start;
				--run.common;
				joinPrevious(run);
			}
		}

		void joinPrevious(Run& run) {
			if (settled_.empty()) return;

			const Run& previous = settled_.back();
			if (previous.start + previous.length != run.start) return;

			run.start = previous.start;
			run.length += previous.length;
			settled_.pop_back();
		}

		void moveDown(Run& run, std::size_t& shared_gap) {
			while (run.start + run.length < classes_.size()
					&& classes_[run.start] == classes_[run.start + run.length]) {
				++run.start;
				++run.common;
				joinNext(run);
				if (other_gaps_[run.common] != 0) shared_gap = run.common;
			}
		}

		void joinNext(Run& run) {
			if (next_ >= runs_.size() || runs_[next_].start != run.start + run.length) return;

			run.length += runs_[next_].length;
			++next_;
		}

		const std::vector<int>& classes_;
		const std::vector<Run>& runs_;
		const std::vector<char>& other_gaps_;
		std::vector<Run> settled_;
		std::size_t next_ = 0;
	};

	// Runs with the same number of common lines before them are one change.
	static std::vector<Change> pairRuns(const std::vector<Run>& left,
	                                    const std::vector<Run>& right) {
		static const std::size_t kNoMore = static_cast<std::size_t>(-1);
		std::vector<Change> changes;
		std::size_t l = 0;
		std::size_t r = 0;
		std::size_t removed = 0;
		std::size_t added = 0;
		while (l < left.size() || r < right.size()) {
			const std::size_t left_gap = l < left.size() ? left[l].common : kNoMore;
			const std::size_t right_gap = r < right.size() ? right[r].common : kNoMore;
			const std::size_t common = std::min(left_gap, right_gap);

			Change change;
			change.old_start = common + removed;
			change.new_start = common + added;
			if (left_gap == common) change.removed = left[l++].length;
			if (right_gap == common) change.added = right[r++].length;

			removed += change.removed;
			added += change.added;
			changes.push_back(change);
		}

		return changes;
	}

	static int classCount(const std::vector<int>& left, const std::vector<int>& right) {
		int highest = -1;
		for (const int id : left) highest = std::max(highest, id);
		for (const int id : right) highest = std::max(highest, id);
		return highest + 1;
	}

	std::vector<Change> findChanges(const std::vector<int>& left, const std::vector<int>& right,
	                                bool minimal) {
		const int class_count = classCount(left, right);
		Side left_side = usefulLines(left, countClasses(right, class_count));
		Side right_side = usefulLines(right, countClasses(left, class_count));
		if (!Matcher(left_side, right_side, minimal).run()) return {};

		std::vector<Run> left_runs = runsOf(left_side.changed);
		std::vector<Run> right_runs = runsOf(right_side.changed);
		std::size_t changed_left = 0;
		for (const Run& run : left_runs) changed_left += run.length;
		const std::size_t common_lines = left.size() - changed_left;

		const std::vector<char> right_gaps = gapsWithRuns(right_runs, common_lines);
		left_runs = RunSlider(left, left_runs, right_gaps).slide();
		const std::vector<char> left_gaps = gapsWithRuns(left_runs, common_lines);
		right_runs = RunSlider(right, right_runs, left_gaps).slide();
		return pairRuns(left_runs, right_runs);
	}

}  // namespace wbsh::diff_detail
