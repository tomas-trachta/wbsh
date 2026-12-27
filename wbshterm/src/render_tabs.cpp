/**
 * @file render_tabs.cpp
 * @brief The tab strip: a tab per session, the shown one in the grid's own
 *        colour so it reads as the top of the terminal below it, the rest
 *        quiet on the caption, and the new-tab button after them.
 */

#include "render.h"

#include <algorithm>
#include <cmath>
#include <iterator>

namespace wbshterm {

	namespace tabs_detail {

		static const float kCornerRadius   = 7.0f;
		static const float kTabGap         = 1.0f;
		static const float kCaptionTint    = 0.05f;
		static const float kEdgeTint       = 0.16f;
		static const float kHoverTint      = 0.10f;
		static const float kSeparatorTint  = 0.20f;
		static const float kSeparatorInset = 9.0f;
		static const float kGlyphHoverTint = 0.20f;
		static const float kGlyphPressTint = 0.28f;
		static const float kGlyphRadius    = 4.0f;
		static const float kCrossReach     = 3.5f;
		static const float kPlusReach      = 5.0f;
		static const float kGlyphStroke    = 1.2f;
		static const float kColorBar       = 3.0f;
		static const float kRenameInset    = 5.0f;
		static const float kLetterWidth    = 7.0f;
		static const float kMarkReach      = 3.0f;
		static const float kMarkInset      = 6.5f;
		static const float kMarkStroke     = 1.5f;
		static const int   kRed            = 1;
		static const int   kGreen          = 2;
		static const int   kYellow         = 3;

		static D2D1_POINT_2F centreOf(const D2D1_RECT_F& rect) {
			return D2D1::Point2F((rect.left + rect.right) * 0.5f, (rect.top + rect.bottom) * 0.5f);
		}

		static bool tabIsLit(const TabStrip& strip, int index) {
			const TabHit& hovered = strip.hovered();
			return index == strip.active()
				|| (hovered.part != TabPart::None && hovered.index == index);
		}

		static float titleInk(bool active, bool window_active) {
			if (active) return window_active ? 0.90f : 0.65f;
			return window_active ? 0.60f : 0.42f;
		}

	} /* namespace tabs_detail */

	void Renderer::drawTabStrip(const TabStripCanvas& canvas) {
		if (canvas.strip == nullptr || !prepareBrush(canvas.target)) return;

		const D2D1_RECT_F& bounds = canvas.strip->bounds();
		if (bounds.right <= bounds.left || bounds.bottom <= bounds.top) return;

		drawTabBackdrop(canvas);

		canvas.target->PushAxisAlignedClip(bounds, D2D1_ANTIALIAS_MODE_ALIASED);
		drawTabSeparators(canvas);
		for (int index = 0; index < canvas.strip->count(); ++index) {
			if (canvas.strip->tabShown(index)) drawTab(canvas, index);
		}

		drawNewTabButton(canvas);
		if (canvas.strip->listShown()) drawTabListButton(canvas);
		canvas.target->PopAxisAlignedClip();
	}

	// The band under a system frame is the caption the window does not
	// have: the same shade, and the same hairline parting it from the grid.
	void Renderer::drawTabBackdrop(const TabStripCanvas& canvas) {
		const D2D1_RECT_F& band = canvas.backdrop;
		if (band.bottom <= band.top) return;

		const Palette& palette = config_.palette;
		setBrushColor(blend(palette.background, palette.foreground, tabs_detail::kCaptionTint),
			1.0f);
		canvas.target->FillRectangle(band, brush_.Get());

		setBrushColor(blend(palette.background, palette.foreground, tabs_detail::kEdgeTint), 1.0f);
		canvas.target->FillRectangle(
			D2D1::RectF(band.left, band.bottom - 1.0f, band.right, band.bottom), brush_.Get());
	}

	// A hairline parts two quiet tabs; beside a lit one its fill does that.
	void Renderer::drawTabSeparators(const TabStripCanvas& canvas) {
		const TabStrip& strip = *canvas.strip;
		const Palette& palette = config_.palette;
		setBrushColor(blend(palette.background, palette.foreground, tabs_detail::kSeparatorTint),
			1.0f);

		for (int index = 0; index + 1 < strip.count(); ++index) {
			if (!strip.tabShown(index) || !strip.tabShown(index + 1)) continue;
			if (tabs_detail::tabIsLit(strip, index) || tabs_detail::tabIsLit(strip, index + 1)) {
				continue;
			}

			const D2D1_RECT_F tab = strip.tabRect(index);
			const float x = std::floor(tab.right);
			canvas.target->FillRectangle(D2D1::RectF(x, tab.top + tabs_detail::kSeparatorInset,
				x + 1.0f, tab.bottom - tabs_detail::kSeparatorInset), brush_.Get());
		}
	}

	// The shown tab's shape runs on past the bottom of the strip, where the
	// clip cuts it square, so only its top corners are round and it opens
	// straight into the grid below.
	void Renderer::drawTab(const TabStripCanvas& canvas, int index) {
		const TabStrip& strip = *canvas.strip;
		const bool active = index == strip.active();

		if (tabs_detail::tabIsLit(strip, index)) {
			const Palette& palette = config_.palette;
			const D2D1_RECT_F tab = strip.tabRect(index);
			const D2D1_RECT_F shape = D2D1::RectF(tab.left + tabs_detail::kTabGap, tab.top,
				tab.right - tabs_detail::kTabGap, tab.bottom + tabs_detail::kCornerRadius);
			const float radius = tabs_detail::kCornerRadius;

			setBrushColor(active
				? palette.background
				: blend(palette.background, palette.foreground, tabs_detail::kHoverTint), 1.0f);
			canvas.target->FillRoundedRectangle(D2D1::RoundedRect(shape, radius, radius),
				brush_.Get());
		}

		drawTabColor(canvas, index);
		if (index == canvas.renamed && canvas.rename != nullptr) {
			drawTabRename(canvas, index);
			return;
		}

		drawTabMark(canvas, index);
		drawTabTitle(canvas, index);
		if (strip.closeShown(index)) drawTabClose(canvas, index);
	}

	void Renderer::drawTabColor(const TabStripCanvas& canvas, int index) {
		const auto slot = static_cast<std::size_t>(index);
		const int color = slot < canvas.colors.size() ? canvas.colors[slot] : 0;
		if (color <= 0 || color >= static_cast<int>(std::size(config_.palette.ansi))) return;

		const D2D1_RECT_F tab = canvas.strip->tabRect(index);
		const float inset = tabs_detail::kCornerRadius;
		setBrushColor(config_.palette.ansi[color], 1.0f);
		canvas.target->FillRectangle(D2D1::RectF(tab.left + inset, tab.top, tab.right - inset,
			tab.top + tabs_detail::kColorBar), brush_.Get());
	}

	// Each mark has a shape of its own, for eyes that do not tell the
	// colours apart. It sits left of the title, where even the narrowest
	// tab has room.
	void Renderer::drawTabMark(const TabStripCanvas& canvas, int index) {
		const auto slot = static_cast<std::size_t>(index);
		const TabMark mark = slot < canvas.marks.size() ? canvas.marks[slot] : TabMark::None;
		if (mark == TabMark::None) return;

		const D2D1_RECT_F tab = canvas.strip->tabRect(index);
		const float reach = tabs_detail::kMarkReach;
		const D2D1_POINT_2F centre = D2D1::Point2F(tab.left + tabs_detail::kMarkInset,
			(tab.top + tab.bottom) * 0.5f);
		const D2D1_ELLIPSE dot = D2D1::Ellipse(centre, reach, reach);

		if (mark == TabMark::Done) {
			setBrushColor(config_.palette.ansi[tabs_detail::kGreen], 1.0f);
			canvas.target->FillEllipse(dot, brush_.Get());
		} else if (mark == TabMark::Failed) {
			setBrushColor(config_.palette.ansi[tabs_detail::kRed], 1.0f);
			canvas.target->FillRectangle(D2D1::RectF(centre.x - reach, centre.y - reach,
				centre.x + reach, centre.y + reach), brush_.Get());
		} else {
			setBrushColor(config_.palette.ansi[tabs_detail::kYellow], 1.0f);
			canvas.target->DrawEllipse(dot, brush_.Get(), tabs_detail::kMarkStroke);
		}
	}

	// A narrow tab has little room, so the text runs over the place of the
	// close mark while it is being typed.
	void Renderer::drawTabRename(const TabStripCanvas& canvas, int index) {
		IDWriteTextFormat* format = font_.tabFormat();
		if (format == nullptr) return;

		const D2D1_RECT_F tab = canvas.strip->tabRect(index);
		const D2D1_RECT_F box = D2D1::RectF(tab.left + tabs_detail::kRenameInset,
			tab.top + tabs_detail::kRenameInset, tab.right - tabs_detail::kRenameInset,
			tab.bottom - tabs_detail::kRenameInset);
		setBrushColor(config_.palette.selection, 1.0f);
		canvas.target->FillRectangle(box, brush_.Get());

		const float letters = (box.right - box.left) / tabs_detail::kLetterWidth;
		const std::wstring text = canvas.rename->shown(static_cast<std::size_t>(
			std::max(1.0f, letters - 2.0f)));
		setBrushColor(config_.palette.foreground, 1.0f);
		canvas.target->DrawText(text.c_str(), static_cast<UINT32>(text.size()), format,
			D2D1::RectF(box.left + 2.0f, box.top, box.right, box.bottom), brush_.Get(),
			D2D1_DRAW_TEXT_OPTIONS_CLIP);
	}

	void Renderer::drawTabTitle(const TabStripCanvas& canvas, int index) {
		IDWriteTextFormat* format = font_.tabFormat();
		const auto slot = static_cast<std::size_t>(index);
		if (format == nullptr || slot >= canvas.titles.size()) return;

		const D2D1_RECT_F box = canvas.strip->titleRect(index);
		const std::wstring& title = canvas.titles[slot];
		if (box.right <= box.left || title.empty()) return;

		const bool active = index == canvas.strip->active();
		setBrushColor(blend(config_.palette.background, config_.palette.foreground,
			tabs_detail::titleInk(active, canvas.window_active)), 1.0f);
		canvas.target->DrawText(title.c_str(), static_cast<UINT32>(title.size()), format, box,
			brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
	}

	void Renderer::drawTabGlyphBackdrop(const TabStripCanvas& canvas, const D2D1_RECT_F& box,
			const TabHit& which) {
		const TabStrip& strip = *canvas.strip;
		const bool pressed = strip.pressed() == which;
		if (!pressed && strip.hovered() != which) return;

		const float tint = pressed ? tabs_detail::kGlyphPressTint : tabs_detail::kGlyphHoverTint;
		const float radius = tabs_detail::kGlyphRadius;
		setBrushColor(blend(config_.palette.background, config_.palette.foreground, tint), 1.0f);
		canvas.target->FillRoundedRectangle(D2D1::RoundedRect(box, radius, radius), brush_.Get());
	}

	void Renderer::drawTabClose(const TabStripCanvas& canvas, int index) {
		const TabStrip& strip = *canvas.strip;
		const D2D1_RECT_F box = strip.closeRect(index);
		drawTabGlyphBackdrop(canvas, box, TabHit{ TabPart::Close, index });

		const D2D1_POINT_2F centre = tabs_detail::centreOf(box);
		const float reach = tabs_detail::kCrossReach;
		const bool active = index == strip.active();
		setBrushColor(blend(config_.palette.background, config_.palette.foreground,
			tabs_detail::titleInk(active, canvas.window_active)), 1.0f);

		canvas.target->DrawLine(D2D1::Point2F(centre.x - reach, centre.y - reach),
			D2D1::Point2F(centre.x + reach, centre.y + reach), brush_.Get(),
			tabs_detail::kGlyphStroke);
		canvas.target->DrawLine(D2D1::Point2F(centre.x - reach, centre.y + reach),
			D2D1::Point2F(centre.x + reach, centre.y - reach), brush_.Get(),
			tabs_detail::kGlyphStroke);
	}

	void Renderer::drawNewTabButton(const TabStripCanvas& canvas) {
		const D2D1_RECT_F box = canvas.strip->newRect();
		drawTabGlyphBackdrop(canvas, box, TabHit{ TabPart::New, -1 });

		const D2D1_POINT_2F centre = tabs_detail::centreOf(box);
		const float reach = tabs_detail::kPlusReach;
		setBrushColor(blend(config_.palette.background, config_.palette.foreground,
			tabs_detail::titleInk(false, canvas.window_active)), 1.0f);

		canvas.target->DrawLine(D2D1::Point2F(centre.x - reach, centre.y),
			D2D1::Point2F(centre.x + reach, centre.y), brush_.Get(), tabs_detail::kGlyphStroke);
		canvas.target->DrawLine(D2D1::Point2F(centre.x, centre.y - reach),
			D2D1::Point2F(centre.x, centre.y + reach), brush_.Get(), tabs_detail::kGlyphStroke);
	}

	void Renderer::drawTabListButton(const TabStripCanvas& canvas) {
		const D2D1_RECT_F box = canvas.strip->listRect();
		drawTabGlyphBackdrop(canvas, box, TabHit{ TabPart::List, -1 });

		const D2D1_POINT_2F centre = tabs_detail::centreOf(box);
		const float reach = tabs_detail::kCrossReach;
		const D2D1_POINT_2F point = D2D1::Point2F(centre.x, centre.y + reach * 0.5f);
		setBrushColor(blend(config_.palette.background, config_.palette.foreground,
			tabs_detail::titleInk(false, canvas.window_active)), 1.0f);

		canvas.target->DrawLine(D2D1::Point2F(centre.x - reach, centre.y - reach * 0.5f), point,
			brush_.Get(), tabs_detail::kGlyphStroke);
		canvas.target->DrawLine(point, D2D1::Point2F(centre.x + reach, centre.y - reach * 0.5f),
			brush_.Get(), tabs_detail::kGlyphStroke);
	}

} /* namespace wbshterm */
