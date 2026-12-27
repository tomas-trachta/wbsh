/**
 * @file placement.cpp
 * @brief The remembered place as text, and the arithmetic of screens.
 */

#include "placement.h"

#include <algorithm>
#include <cstdlib>
#include <sstream>

namespace wbshterm {

	namespace placement_detail {

		static const char* const kHeader = "wbshterm-window 1";
		static const LONG kGrabWidth  = 100;
		static const LONG kGrabHeight = 32;

		static LONG widthOf(const RECT& area) {
			return area.right - area.left;
		}

		static LONG heightOf(const RECT& area) {
			return area.bottom - area.top;
		}

		static bool readFields(std::istringstream& in, WindowPlace& out_place) {
			std::string word;
			int maximized = 0;

			in >> word >> out_place.bounds.left >> out_place.bounds.top
				>> out_place.bounds.right >> out_place.bounds.bottom;
			if (!in || word != "bounds") return false;

			in >> word >> out_place.dpi;
			if (!in || word != "dpi") return false;

			in >> word >> out_place.columns >> out_place.rows;
			if (!in || word != "grid") return false;

			in >> word >> maximized;
			out_place.maximized = maximized != 0;
			return !in.fail() && word == "maximized";
		}

		static bool grabbableIn(const RECT& bounds, const RECT& work) {
			const RECT edge = { bounds.left, bounds.top, bounds.right, bounds.top + kGrabHeight };

			RECT shared{};
			if (::IntersectRect(&shared, &edge, &work) == 0) return false;

			return widthOf(shared) >= std::min(kGrabWidth, widthOf(bounds))
				&& heightOf(shared) >= kGrabHeight / 2;
		}

		static long long gapBetween(LONG first_low, LONG first_high, LONG low, LONG high) {
			if (first_high < low) return static_cast<long long>(low) - first_high;
			if (first_low > high) return static_cast<long long>(first_low) - high;
			return 0;
		}

		static long long distanceTo(const RECT& bounds, const RECT& work) {
			const long long across = gapBetween(bounds.left, bounds.right, work.left, work.right);
			const long long down = gapBetween(bounds.top, bounds.bottom, work.top, work.bottom);
			return across * across + down * down;
		}

		static RECT fittedInto(const RECT& bounds, const RECT& work) {
			const LONG width = std::min(widthOf(bounds), widthOf(work));
			const LONG height = std::min(heightOf(bounds), heightOf(work));
			const LONG left = std::clamp(bounds.left, work.left, work.right - width);
			const LONG top = std::clamp(bounds.top, work.top, work.bottom - height);
			return { left, top, left + width, top + height };
		}

		static bool cornerTaken(const RECT& bounds, const std::vector<RECT>& taken, int step) {
			for (const RECT& other : taken) {
				const bool close_across = std::abs(other.left - bounds.left) < step / 2;
				const bool close_down = std::abs(other.top - bounds.top) < step / 2;
				if (close_across && close_down) return true;
			}

			return false;
		}

	} /* namespace placement_detail */

	std::string placeText(const WindowPlace& place) {
		std::ostringstream out;
		out << placement_detail::kHeader << "\n"
			<< "bounds " << place.bounds.left << " " << place.bounds.top << " "
			<< place.bounds.right << " " << place.bounds.bottom << "\n"
			<< "dpi " << place.dpi << "\n"
			<< "grid " << place.columns << " " << place.rows << "\n"
			<< "maximized " << (place.maximized ? 1 : 0) << "\n";
		return out.str();
	}

	bool parsePlace(const std::string& text, WindowPlace& out_place) {
		std::istringstream in(text);
		std::string header;
		std::getline(in, header);
		if (!header.empty() && header.back() == '\r') header.pop_back();
		if (header != placement_detail::kHeader) return false;

		WindowPlace read;
		if (!placement_detail::readFields(in, read)) return false;
		if (::IsRectEmpty(&read.bounds) != 0 || read.dpi <= 0) return false;

		out_place = read;
		return true;
	}

	std::wstring placeFilePath(const std::wstring& config_path) {
		const std::size_t slash = config_path.find_last_of(L"\\/");
		if (slash == std::wstring::npos) return std::wstring();

		return config_path.substr(0, slash + 1) + L"window.txt";
	}

	RECT reachableBounds(const RECT& bounds, const std::vector<RECT>& work_areas) {
		if (work_areas.empty()) return bounds;

		for (const RECT& work : work_areas) {
			if (placement_detail::grabbableIn(bounds, work)) return bounds;
		}

		const auto nearest = std::min_element(work_areas.begin(), work_areas.end(),
			[&bounds](const RECT& left, const RECT& right) {
				return placement_detail::distanceTo(bounds, left)
					< placement_detail::distanceTo(bounds, right);
			});
		return placement_detail::fittedInto(bounds, *nearest);
	}

	RECT steppedAside(const RECT& bounds, const std::vector<RECT>& taken, int step) {
		RECT moved = bounds;
		for (std::size_t tries = 0; tries < taken.size(); ++tries) {
			if (!placement_detail::cornerTaken(moved, taken, step)) break;

			::OffsetRect(&moved, step, step);
		}

		return moved;
	}

	RECT rescaled(const RECT& bounds, int from_dpi, int to_dpi) {
		const int width = ::MulDiv(placement_detail::widthOf(bounds), to_dpi, from_dpi);
		const int height = ::MulDiv(placement_detail::heightOf(bounds), to_dpi, from_dpi);
		return { bounds.left, bounds.top, bounds.left + width, bounds.top + height };
	}

	LONG_PTR fullScreenStyle(LONG_PTR style) {
		return style & ~static_cast<LONG_PTR>(WS_OVERLAPPEDWINDOW | WS_MAXIMIZE);
	}

} /* namespace wbshterm */
