#pragma once

/**
 * @file render.h
 * @brief Direct2D painting of a Screen onto any render target.
 */

#include "config.h"
#include "copy_mode.h"
#include "font.h"
#include "picker.h"
#include "search.h"
#include "screen.h"
#include "scrollbar.h"
#include "attention.h"
#include "tab_name.h"
#include "tab_strip.h"
#include "titlebar.h"
#include "view.h"

#include <d2d1_1.h>
#include <wrl/client.h>

#include "status.h"

#include <string>
#include <unordered_map>
#include <vector>

namespace wbshterm {

	/** A colour @p amount of the way from @p from to @p to, channel by channel. */
	std::uint32_t blend(std::uint32_t from, std::uint32_t to, float amount);

	/**
	 * @brief How text is to be smoothed on a target with an opaque background.
	 *
	 * Direct2D picks grayscale by itself for any target that has an alpha
	 * channel, the retained grid among them, whatever has been painted on
	 * it; so the choice is made here and set on every target.
	 */
	D2D1_TEXT_ANTIALIAS_MODE textModeFor(TextAntialias wanted, bool system_cleartype);

	/** Whether Windows is set to smooth fonts with ClearType. */
	bool systemUsesClearType();

	/** One pane's rectangle in a target, and what it shows there. */
	struct PaneCanvas {
		ID2D1RenderTarget*  target  = nullptr;
		D2D1_RECT_F         bounds{};
		const Screen*       screen  = nullptr;
		const TerminalView* view    = nullptr;
		bool                focused = true;
	};

	/**
	 * @brief The bar along the bottom: segments at each end, and its look.
	 *
	 * Both ends are given in segments so that, when the window is too
	 * narrow for all of them, whole segments go rather than half a word.
	 * In pane mode the bar takes tmux's green, so typing `tmux` shows;
	 * the rest of the time it is a quiet strip in the theme's own colours.
	 */
	struct StatusBarCanvas {
		ID2D1RenderTarget*         target = nullptr;
		D2D1_RECT_F                bounds{};
		std::vector<StatusSegment> left;
		std::vector<StatusSegment> right;
		bool                       tmux = false;
	};

	/** The colours one status bar is painted in, settled once per frame. */
	struct StatusInk {
		std::uint32_t fill = 0;
		std::uint32_t edge = 0;
		std::uint32_t text = 0;
		float         label_alpha   = 1.0f;
		float         value_alpha   = 1.0f;
		float         divider_alpha = 1.0f;
		bool          tinted        = true;
	};

	/** The window's own caption: what it says, and how it is feeling. */
	struct TitleBarCanvas {
		ID2D1RenderTarget* target = nullptr;
		const TitleBar*    bar    = nullptr;
		std::wstring       title;
		bool               zoomed = false;
	};

	/**
	 * @brief The tabs along the top: where the strip puts them, what each says,
	 *        and whether the window is the one in use.
	 *
	 * backdrop is filled first when the strip has a band of its own under a
	 * system frame; in the custom caption it stays empty, since the caption
	 * is already painted there.
	 */
	struct TabStripCanvas {
		ID2D1RenderTarget*        target = nullptr;
		const TabStrip*           strip  = nullptr;
		std::vector<std::wstring> titles;
		std::vector<int>          colors;        ///< ANSI colour per tab, 0 for none
		std::vector<TabMark>      marks;
		const TabRename*          rename  = nullptr;
		int                       renamed = -1;  ///< the tab being renamed
		D2D1_RECT_F               backdrop{};
		bool                      window_active = true;
	};

	/**
	 * @brief Draws grids. The target is supplied per paint, so the same
	 *        renderer serves a window and an off-screen snapshot.
	 */
	class Renderer {
	public:
		bool create(const Config& config, std::string& out_error);

		/** Re-reads colours, padding and cursor style; fonts need create(). */
		void applyConfig(const Config& config);

		/** Re-reads Windows' font smoothing; true when text now looks different. */
		bool followSystemSmoothing();

		ID2D1Factory* factory() const { return factory_.Get(); }
		const CellMetrics& metrics() const { return font_.metrics(); }
		const Palette& palette() const { return config_.palette; }
		float padding() const { return static_cast<float>(config_.window.padding); }

		/** Cursor drawing alternates with this; the window drives the phase. */
		void setCursorVisible(bool visible) { cursor_phase_ = visible; }

		/** Blinking text alternates with this one, which the window drives too. */
		void setBlinkingTextShown(bool shown) { blinking_shown_ = shown; }
		bool blinkingTextShown() const { return blinking_shown_; }

		void draw(const PaneCanvas& canvas);

		/** Paints the overlay over a drawn grid; does nothing when inactive. */
		void drawPicker(const PaneCanvas& canvas, const Picker& picker);

		/** A one-line prompt in the pane's top-right corner; nothing when closed. */
		void drawSearchBox(const PaneCanvas& canvas, const SearchBox& search);

		/** A tint over every match in sight; the one selected keeps its own colour. */
		void drawSearchHits(const PaneCanvas& canvas, const std::vector<SearchHit>& hits);

		/** Copy mode's own cursor and its name in the corner; nothing when it is off. */
		void drawCopyMode(const PaneCanvas& canvas, const CopyMode& mode);

		/** A lit bar is one under the pointer or being dragged. */
		void drawScrollbar(const PaneCanvas& canvas, const ScrollbarShape& shape, bool lit);

		/** Each marked command's status in the margin and its time beside it. */
		void drawCommandMarks(const PaneCanvas& canvas);

		/** A line under the cells from @p first to @p last, both in absolute rows. */
		void drawLinkUnderline(const PaneCanvas& canvas, GridPoint first, GridPoint last);

		void drawDivider(ID2D1RenderTarget* target, const D2D1_RECT_F& bounds);
		void drawStatusBar(const StatusBarCanvas& canvas);
		void drawTitleBar(const TitleBarCanvas& canvas);
		void drawTabStrip(const TabStripCanvas& canvas);
		void drawFocusBorder(ID2D1RenderTarget* target, const D2D1_RECT_F& bounds);

		/** Lets go of a closed pane's retained grid before its address is reused. */
		void forgetGrid(const Screen* screen) { grid_caches_.erase(screen); }

	private:
		/** A pane's grid as last drawn, and what it was drawn from. */
		struct GridCache {
			Microsoft::WRL::ComPtr<ID2D1BitmapRenderTarget> bitmap;
			Microsoft::WRL::ComPtr<ID2D1RenderTarget>       owner;
			D2D1_SIZE_F size{};
			float       dpi        = 0.0f;
			unsigned    generation = 0;
			int         top        = -1;
			int         history    = -1;
			int         columns    = 0;
			int         rows       = 0;
			bool        selection  = false;
			bool        blinking_shown = true;
		};

		/** Which rows a frame draws again. */
		enum class Damage {
			Whole,
			DirtyRows,
			DirtyAndBlinkingRows,
		};

		void drawGrid(const PaneCanvas& canvas, Damage damage);
		static bool rowNeedsDrawing(const PaneCanvas& canvas, int absolute_row, Damage damage);
		Damage damageSince(const GridCache& cache, const PaneCanvas& canvas) const;
		void drawRow(const PaneCanvas& canvas, int absolute_row, int viewport_row);
		GridCache* gridCacheFor(const PaneCanvas& canvas);
		bool gridCacheIsCurrent(const GridCache& cache, const PaneCanvas& canvas) const;
		void rememberGrid(GridCache& cache, const PaneCanvas& canvas) const;
		bool drawRetainedGrid(const PaneCanvas& canvas);
		bool blitGrid(const GridCache& cache, const PaneCanvas& canvas);

		struct CursorLook {
			CursorStyle style  = CursorStyle::Block;
			bool        blinks = true;
		};

		std::uint32_t markColor(const CommandBlock& block) const;
		void drawGutterMark(const PaneCanvas& canvas, const CommandBlock& block, int viewport_row);
		void drawBlockLabel(const PaneCanvas& canvas, const CommandBlock& block, int viewport_row);

		CursorLook cursorLookFor(CursorShape shape) const;
		bool prepareBrush(ID2D1RenderTarget* target);

		/** Where the pane's top-left cell sits inside its bounds. */
		D2D1_POINT_2F originOf(const PaneCanvas& canvas) const;

		void drawRowBackgrounds(const PaneCanvas& canvas, int absolute_row, int viewport_row);
		void fillBackgroundRuns(const PaneCanvas& canvas, int absolute_row, int viewport_row);
		void drawRowText(const PaneCanvas& canvas, int absolute_row, int viewport_row);
		/** Where a run of text goes, in cells; centred text sits mid-span. */
		struct RunPlacement {
			int  row     = 0;
			int  column  = 0;
			int  cells   = 0;
			bool centred = false;
		};

		bool sitsOnGrid(const Screen& screen, const Cell& cell) const;
		void drawLoneCell(const PaneCanvas& canvas, const Cell& cell, int row, int column);
		void drawRun(const PaneCanvas& canvas, const std::wstring& text, const Cell& style,
			const RunPlacement& placement);
		void drawRunText(const PaneCanvas& canvas, const std::wstring& text, const Cell& style,
			const D2D1_RECT_F& box, bool centred);
		void drawRunLines(ID2D1RenderTarget* target, const Cell& style, const D2D1_RECT_F& box,
			float alpha);
		void drawUnderline(ID2D1RenderTarget* target, std::uint16_t attributes,
			const D2D1_RECT_F& span);
		void drawCurlyUnderline(ID2D1RenderTarget* target, const D2D1_RECT_F& span);
		void drawBrokenUnderline(ID2D1RenderTarget* target, const D2D1_RECT_F& span, float on,
			float off);
		IDWriteTextLayout* layoutFor(const std::wstring& text, bool bold, bool italic);
		void drawCursor(const PaneCanvas& canvas);
		void drawBlockCursor(const PaneCanvas& canvas, const D2D1_RECT_F& box);
		void drawSearchSwitch(const PaneCanvas& canvas, const wchar_t* name, bool on, float left);
		void fillCells(const PaneCanvas& canvas, GridPoint first, GridPoint last);
		void drawPickerRow(const PaneCanvas& canvas, const std::wstring& text, float top,
			float width, bool highlighted);
		void drawStatusBackdrop(const StatusBarCanvas& canvas, const StatusInk& ink);
		float drawStatusRow(const StatusBarCanvas& canvas, const StatusInk& ink,
			const std::vector<StatusSegment>& segments, std::size_t first, float left);
		float drawStatusSegment(const StatusBarCanvas& canvas, const StatusInk& ink,
			const StatusSegment& segment, float left);
		float drawStatusRun(const StatusBarCanvas& canvas, const std::string& text, float left);
		void drawStatusDivider(const StatusBarCanvas& canvas, const StatusInk& ink, float center);
		void drawTitleLights(const TitleBarCanvas& canvas);
		void drawTitleText(const TitleBarCanvas& canvas);
		void drawTitleGlyph(const TitleBarCanvas& canvas, TitleButton which);
		void drawZoomArrows(const TitleBarCanvas& canvas, const D2D1_ELLIPSE& circle,
			float reach);
		void drawPickerMatches(const PaneCanvas& canvas, const Picker& picker, float top,
			float width, int visible_rows);
		void drawTabBackdrop(const TabStripCanvas& canvas);
		void drawTabSeparators(const TabStripCanvas& canvas);
		void drawTab(const TabStripCanvas& canvas, int index);
		void drawTabTitle(const TabStripCanvas& canvas, int index);
		void drawTabClose(const TabStripCanvas& canvas, int index);
		void drawNewTabButton(const TabStripCanvas& canvas);
		void drawTabListButton(const TabStripCanvas& canvas);
		void drawTabColor(const TabStripCanvas& canvas, int index);
		void drawTabMark(const TabStripCanvas& canvas, int index);
		void drawTabRename(const TabStripCanvas& canvas, int index);
		void drawTabGlyphBackdrop(const TabStripCanvas& canvas, const D2D1_RECT_F& box,
			const TabHit& which);

		std::uint32_t backgroundFor(const PaneCanvas& canvas, int absolute_row,
			int column) const;
		std::uint32_t resolveColor(std::uint32_t color, std::uint32_t fallback) const;
		std::uint32_t resolveForeground(const Cell& cell) const;
		std::uint32_t resolveBackground(const Cell& cell) const;
		void setBrushColor(std::uint32_t rgb, float alpha);

		using LayoutCache =
			std::unordered_map<std::wstring, Microsoft::WRL::ComPtr<IDWriteTextLayout>>;

		Microsoft::WRL::ComPtr<ID2D1Factory>         factory_;
		Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
		LayoutCache                                  layouts_[4];
		LayoutCache                                  older_layouts_[4];
		std::unordered_map<const Screen*, GridCache> grid_caches_;
		unsigned                                     generation_ = 1;
		ID2D1RenderTarget*                           brush_owner_ = nullptr;
		FontSet                                      font_;
		Config                                       config_;
		bool                                         cursor_phase_ = true;
		bool                                         blinking_shown_ = true;
		bool                                         color_fonts_  = false;
		D2D1_TEXT_ANTIALIAS_MODE                     text_mode_    =
			D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE;
		D2D1_DRAW_TEXT_OPTIONS                       text_options_ =
			D2D1_DRAW_TEXT_OPTIONS_CLIP;
	};

} /* namespace wbshterm */
