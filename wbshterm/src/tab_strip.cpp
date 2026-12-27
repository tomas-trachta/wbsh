/**
 * @file tab_strip.cpp
 * @brief Where each tab lands, and which part of the strip the pointer is over.
 */

#include "tab_strip.h"

#include <algorithm>
#include <cmath>

namespace wbshterm {

	static const float kNewGap      = 4.0f;
	static const float kNewInset    = 4.0f;
	static const float kTitleLead   = 12.0f;
	static const float kTitleTail   = 10.0f;
	static const float kCloseMargin = 8.0f;
	static const float kCloseGap    = 4.0f;

	bool operator==(const TabHit& left, const TabHit& right) {
		return left.part == right.part && left.index == right.index;
	}

	bool operator!=(const TabHit& left, const TabHit& right) {
		return !(left == right);
	}

	static bool rectHolds(const D2D1_RECT_F& rect, float x, float y) {
		return x >= rect.left && x < rect.right && y >= rect.top && y < rect.bottom;
	}

	void TabStrip::setTabs(int count, int active) {
		const int shown = std::min(std::max(active, 0), std::max(count - 1, 0));
		const bool changed = count != count_ || shown != active_;
		count_  = std::max(count, 0);
		active_ = shown;

		if (changed) reveal(active_);
		holdFirst();
	}

	void TabStrip::setBounds(const D2D1_RECT_F& bounds) {
		const bool resized = bounds.left != bounds_.left || bounds.right != bounds_.right;
		bounds_ = bounds;

		if (resized) reveal(active_);
		holdFirst();
	}

	void TabStrip::reveal(int index) {
		const int shown = shownCount();
		if (index < first_) first_ = index;
		if (index >= first_ + shown) first_ = index - shown + 1;
		holdFirst();
	}

	bool TabStrip::scrollBy(int tabs) {
		const int before = first_;
		first_ += tabs;
		holdFirst();
		return first_ != before;
	}

	void TabStrip::holdFirst() {
		first_ = std::min(std::max(first_, 0), std::max(count_ - shownCount(), 0));
	}

	float TabStrip::firstLeft() const {
		return bounds_.left + metrics_.lead;
	}

	float TabStrip::tabTop() const {
		return std::min(bounds_.top + metrics_.top_inset, bounds_.bottom);
	}

	float TabStrip::roomForTabs(bool with_list) const {
		const float room = bounds_.right - firstLeft() - metrics_.new_width - kNewGap
			- metrics_.drag_room;
		return with_list ? room - metrics_.list_width : room;
	}

	bool TabStrip::overflows() const {
		return static_cast<float>(count_) * metrics_.min_width > roomForTabs(list_wanted_);
	}

	int TabStrip::shownCount() const {
		if (!overflows()) return count_;

		const int fitting = static_cast<int>(roomForTabs(true) / metrics_.min_width);
		return std::min(std::max(fitting, 1), count_);
	}

	bool TabStrip::tabShown(int index) const {
		return index >= first_ && index < std::min(first_ + shownCount(), count_);
	}

	float TabStrip::tabWidth() const {
		if (count_ == 0) return 0.0f;

		const float share = roomForTabs(listShown()) / static_cast<float>(shownCount());
		return std::floor(std::min(std::max(share, metrics_.min_width), metrics_.max_width));
	}

	D2D1_RECT_F TabStrip::tabRect(int index) const {
		if (!tabShown(index)) return D2D1_RECT_F{};

		const float width = tabWidth();
		const float left = firstLeft() + width * static_cast<float>(index - first_);
		return D2D1::RectF(left, tabTop(), left + width, bounds_.bottom);
	}

	D2D1_RECT_F TabStrip::closeRect(int index) const {
		const D2D1_RECT_F tab = tabRect(index);
		const float size = metrics_.close_size;
		const float middle = (tab.top + tab.bottom) * 0.5f;
		const float right = tab.right - kCloseMargin;
		return D2D1::RectF(right - size, middle - size * 0.5f, right, middle + size * 0.5f);
	}

	D2D1_RECT_F TabStrip::titleRect(int index) const {
		const D2D1_RECT_F tab = tabRect(index);
		const float right = closeFits(index)
			? closeRect(index).left - kCloseGap
			: tab.right - kTitleTail;
		return D2D1::RectF(tab.left + kTitleLead, tab.top, std::max(right, tab.left), tab.bottom);
	}

	D2D1_RECT_F TabStrip::newRect() const {
		const float left = count_ > 0
			? tabRect(first_ + shownCount() - 1).right + kNewGap
			: firstLeft();
		return D2D1::RectF(left, tabTop() + kNewInset, left + metrics_.new_width,
			bounds_.bottom - kNewInset);
	}

	D2D1_RECT_F TabStrip::listRect() const {
		if (!listShown()) return D2D1_RECT_F{};

		const D2D1_RECT_F button = newRect();
		return D2D1::RectF(button.right, button.top, button.right + metrics_.list_width,
			button.bottom);
	}

	bool TabStrip::closeFits(int index) const {
		return index == active_ || tabWidth() >= metrics_.close_width;
	}

	bool TabStrip::closeShown(int index) const {
		if (!closeFits(index)) return false;

		return index == active_ || (hovered_.part != TabPart::None && hovered_.index == index);
	}

	bool TabStrip::holdsPoint(float x, float y) const {
		return rectHolds(bounds_, x, y);
	}

	TabHit TabStrip::hitAt(float x, float y) const {
		TabHit hit;
		if (!holdsPoint(x, y) || y < tabTop()) return hit;

		if (rectHolds(newRect(), x, y)) {
			hit.part = TabPart::New;
			return hit;
		}

		if (rectHolds(listRect(), x, y)) {
			hit.part = TabPart::List;
			return hit;
		}

		for (int index = 0; index < count_; ++index) {
			if (!rectHolds(tabRect(index), x, y)) continue;

			const bool on_close = closeFits(index) && rectHolds(closeRect(index), x, y);
			hit.part  = on_close ? TabPart::Close : TabPart::Tab;
			hit.index = index;
			return hit;
		}

		return hit;
	}

	int TabStrip::slotAt(float x) const {
		const float width = tabWidth();
		if (count_ == 0 || width <= 0.0f) return 0;

		const int slot = first_ + static_cast<int>(std::floor((x - firstLeft()) / width));
		const int lowest = std::max(first_ - 1, 0);
		const int highest = std::min(first_ + shownCount(), count_ - 1);
		return std::min(std::max(slot, lowest), highest);
	}

	bool TabStrip::setHovered(const TabHit& hit) {
		if (hovered_ == hit) return false;

		hovered_ = hit;
		return true;
	}

} /* namespace wbshterm */
