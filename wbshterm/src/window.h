#pragma once

/**
 * @file window.h
 * @brief The terminal window: pty bytes in, painted grid out.
 */

#include "box_input.h"
#include "close_request.h"
#include "config.h"
#include "copy_mode.h"
#include "drop_down.h"
#include "file_links.h"
#include "hotkey.h"
#include "keyboard_hook.h"
#include "keymap.h"
#include "kitty_keys.h"
#include "layout_store.h"
#include "menu.h"
#include "mouse.h"
#include "notifier.h"
#include "pane_tree.h"
#include "placement.h"
#include "profile.h"
#include "render.h"
#include "script.h"
#include "search.h"
#include "scrollbar.h"
#include "sysinfo.h"
#include "tabs.h"
#include "uia_host.h"
#include "utf8.h"
#include "view.h"

#include <bitset>
#include <memory>
#include <string>
#include <vector>

namespace wbshterm {

	/** An OSC 7 directory as CreateProcess wants it: backslashes, UTF-16. */
	std::wstring nativeDirectory(const std::string& reported);

	/** What to run in every tab without a profile, and how to open the first. */
	struct WindowStart {
		std::wstring command_line;
		TabStart     tab;
		bool         asked_for = false;   ///< tab came from the command line
		bool         drop_down = false;
	};

	/** The link Ctrl is held over, in absolute rows; no pane when there is none. */
	struct HoveredLink {
		const Pane* pane = nullptr;
		GridPoint   first;
		GridPoint   last;
	};

	/**
	 * @brief One window hosting a tree of panes, each with its own shell.
	 *
	 * Everything except the pty read happens on the thread that calls
	 * create(): the reader posts a message and this class drains the
	 * bytes, so the grid is only ever touched here.
	 */
	class TerminalWindow : public TmuxHandler, public ScriptActions, public UiaHost {
	public:
		bool create(const WindowStart& start, const Config& config,
			const std::wstring& config_path, std::string& out_error);
		int runMessageLoop();

		void recordTo(const std::wstring& path) { record_path_ = path; }

		void tmuxAttach() override;

		void newWindow() override;
		void copySelected() override;
		void pasteClipboard() override;
		void copyLastOutput() override;
		void copyCommandOutput() override;
		void rerunCommand() override;
		void sendText(const std::string& text) override;
		void scrollLines(int lines) override;
		void fontSizeStep(int delta) override;
		void fontSizeReset() override;
		bool setTheme(const std::string& name) override;
		void openSearch() override;
		void copyMode() override;
		void jumpCommand(bool backwards) override;
		void splitPane(SplitAxis axis) override;
		void closePane() override;
		void zoomPane() override;
		void toggleFullScreen() override;
		void movePane(PaneMove move) override;
		void reloadSettings() override;
		void newTab() override;
		void duplicateTab() override;
		void closeTab() override;
		void cycleTab(int delta) override;
		void selectTab(int index) override;
		void moveTab(int delta) override;
		void renameTab(const std::string& name) override;
		bool setTabColor(const std::string& name) override;
		bool openProfile(const std::string& name) override;

		HWND  uiaWindow() const override { return window_; }
		Pane* uiaFocusedPane() const override;
		bool  uiaPaneAlive(const Pane* pane) const override;
		UiaPaneGeometry uiaGeometry(const Pane& pane) const override;
		Pane* uiaPaneAt(float x, float y) const override;
		void  uiaRepaint() override;

	private:
		static constexpr UINT kMessageAskClose = WM_APP + 3;
		static constexpr UINT kMessageNotice   = WM_APP + 4;
		static constexpr UINT kMessageOpenTab  = WM_APP + 5;
		static constexpr int kHotkeyDropDown = 2;
		static constexpr UINT_PTR kTimerSelect = 8;
		static constexpr UINT kSelectScrollMs = 50;

		static LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wparam,
			LPARAM lparam);
		LRESULT handleMessage(UINT message, WPARAM wparam, LPARAM lparam);
		LRESULT routeMessage(UINT message, WPARAM wparam, LPARAM lparam);

		bool registerClass(std::string& out_error);
		bool createWindow(std::string& out_error);
		void createFramedWindow();
		bool createTarget(std::string& out_error);
		void applyFrameAppearance();
		void applyCornerRegion();
		bool customFrame() const;
		float titleHeight() const;
		int resizeBorder() const;
		LRESULT onCalcSize(WPARAM wparam, LPARAM lparam);
		LRESULT onHitTest(LPARAM lparam);
		LRESULT frameEdgeAt(int x, int y, const RECT& client) const;
		void runTitleButton(TitleButton which);
		bool titleBarTakesPress(LPARAM lparam);
		bool titleBarTakesRelease(LPARAM lparam);
		void armMouseLeave();
		void trackTitleHover(LPARAM lparam);
		void clearTitleHover();
		void trackScrollbarHover(LPARAM lparam);
		void clearScrollbarHover();
		void clearHovers();
		void setWindowActive(bool active);
		std::wstring captionText() const;
		void applyWindowSettings();
		void reloadConfigIfChanged();
		void followFontSmoothing();
		void onTimer(WPARAM timer);
		void onBlinkTick();
		bool advanceCursorBlink();
		bool advanceTextBlink();
		bool showCursorSolid();
		bool anyPaneHoldingPaint();
		void repaintAfterOutput();
		void disarmSyncGrace();

		Pane& focused();
		const Pane& focused() const;
		bool startPane(Pane& pane, std::string& out_error);
		void splitFocused(SplitAxis axis);
		void focusNeighbour(PaneDirection direction);
		void focusNextPane();
		void toggleZoom();
		bool paneKeyTaken(const KeyPress& press);
		bool paneCharacterTaken(char32_t character);
		void runPaneCommand(char32_t character);
		float statusHeight() const;
		bool tmuxBarShown() const;
		std::vector<StatusSegment> statusLeft();
		std::vector<StatusSegment> statusRight();
		StatusContext statusContext() const;
		void appendScriptError(std::vector<StatusSegment>& segments) const;
		void loadScript();
		bool scriptKeyTaken(const KeyPress& press);
		void openScriptFile();
		void announceStartupFetch() const;
		void armScriptTimer();
		void onScriptTick();
		void showBasePalette();
		bool statusClockChanged();
		void armSystemTimer();
		void armNewWindowHotkey();
		void disarmNewWindowHotkey();
		void refreshSystemInfo();
		void layoutPanes();
		void scheduleGridCommit();
		void commitGridSizes();
		PaneCanvas canvasFor(const PaneNode& leaf) const;

		void onPaint();
		void paintPanes();
		void paintSearch(const PaneCanvas& canvas);
		void paintStatusBar();
		void paintCaption();
		void onResize();
		void onDestroy();
		void onPtyData();
		bool drainEveryPane();
		void closeExitedPanes();
		bool closeExitedPanesIn(Tab& tab, bool& out_emptied);
		void onText(wchar_t unit);
		void onCharacter(char32_t character);
		bool onKeyMessage(UINT message, WPARAM wparam, LPARAM lparam);
		bool onKeyDown(WPARAM key, LPARAM lparam);
		bool onKeyUp(WPARAM key, LPARAM lparam);
		bool sendKeyToProgram(const KeyPress& press, LPARAM lparam);
		bool programTakesKeys() const;
		bool win32InputTakesKeys() const;
		bool kittyTakesKeys() const;
		std::u32string takeTypedText();
		KeyPress withoutAltGr(const KeyPress& press, bool& out_typed) const;
		KittyKey kittyKeyFor(const KeyPress& press, LPARAM lparam) const;
		void sendKittyKeyDown(const KeyPress& press, LPARAM lparam);
		void sendKittyKeyUp(unsigned int virtual_key, LPARAM lparam);
		bool characterFollows() const;
		bool sendWin32KeyDown(const KeyPress& press, LPARAM lparam);
		void sendWin32Character(wchar_t unit);
		void sendKeyedCharacter(wchar_t unit);
		void sendKeylessCharacter(wchar_t unit);
		void writeWin32Key(const Win32KeyEvent& event, bool typing);
		void flushPendingKey();
		void releaseHeldKeys();
		void noteFocusMessage(UINT message);
		void syncFocusReports();
		Pane* livePane(const Pane* pane) const;
		void reportFocus(Pane& pane, bool focused);
		POINT cursorPixels() const;
		void positionImeWindow();
		bool rightAltTakesKey(const KeyPress& press);
		bool boxOpen() const;
		bool boxTakesKey(const KeyPress& press);
		bool pickerTakesKey(BoxKey key);
		bool searchTakesKey(BoxKey key, bool shift);
		void typeIntoBox(char32_t character);
		void pasteIntoBox(const std::string& text);
		void openSearchBox();
		void runSearch(bool backwards);
		void searchTyped();
		void continueSearch();
		void searchOn();
		void followSearchedPane();
		void countAfterOutput();
		void armSearchTimer();
		void showSearchHit(Pane& pane, const SearchHit& hit);
		void settleHistory(Pane& pane);
		void answerPick(const std::string& choice);
		void pasteFromClipboard();
		void onDropFiles(WPARAM wparam);
		KeyModes currentModes() const;
		void onDpiChanged(WPARAM wparam, LPARAM lparam);
		void onMouseWheel(WPARAM wparam, LPARAM lparam);
		void onMouseDown(LPARAM lparam);
		void onMouseMove(WPARAM wparam, LPARAM lparam);
		void onMouseUp(LPARAM lparam);
		void onCaptureLost();
		bool onMouseMessage(UINT message, WPARAM wparam, LPARAM lparam);
		void onMouseTilt(WPARAM wparam, LPARAM lparam);
		void onMiddleClick(LPARAM lparam);
		bool mouseReportsTo(const Pane& pane) const;
		PaneNode* textLeafAt(D2D1_POINT_2F point) const;
		PaneNode* reportingLeafAt(D2D1_POINT_2F point) const;
		bool mouseLeafAlive() const;
		GridPoint cellAtDips(const PaneNode& leaf, D2D1_POINT_2F mouse) const;
		MouseReport mouseReportAt(const PaneNode& leaf, D2D1_POINT_2F mouse,
			MouseAction action, MouseButton button) const;
		void sendMouseReport(const PaneNode& leaf, const MouseReport& report);
		bool reportMousePress(MouseButton button, LPARAM lparam);
		bool reportMouseRelease(MouseButton button, LPARAM lparam);
		bool reportMouseMotion(WPARAM wparam, LPARAM lparam);
		bool reportWheel(const PaneNode& leaf, D2D1_POINT_2F point, int delta, bool tilt);
		bool alternateScrollTakes(Pane& pane, int lines);
		void forgetMouseReporting();
		bool beginDividerDrag(LPARAM lparam);
		void continueDividerDrag(LPARAM lparam);
		ScrollbarShape scrollbarOf(const PaneNode& leaf) const;
		bool scrollbarLit(const PaneNode& leaf) const;
		bool beginScrollbarDrag(LPARAM lparam);
		void continueScrollbarDrag(LPARAM lparam);
		void endScrollbarDrag();
		bool pointerOverScrollbar(float x, float y) const;
		bool onSetCursor();
		void showSystemMenu(int screen_x, int screen_y);
		bool pointIsOnCaption(int screen_x, int screen_y) const;
		void onContextMenu(LPARAM lparam);
		void runMenuChoice(const MenuChoice& choice);
		void applyChangedConfig(bool font_changed);
		void openConfigFile();
		void openThemesFolder();
		void stepFontSize(unsigned int virtual_key);
		void applyFontSize(float size);
		bool handleViewShortcut(const KeyPress& press);
		void copySelection();
		bool jumpToCommand(bool backwards);
		void copyLastCommandOutput();

		// window_blocks.cpp: one marked command, printed paths, the layout.
		const CommandBlock* currentBlock() const;
		const CommandBlock* menuBlock() const;
		void copyBlockOutput(const CommandBlock& block);
		void selectBlock(const CommandBlock& block);
		void rerunBlock(const CommandBlock& block);
		bool runBlockChoice(const MenuChoice& choice);
		void saveLayout() const;
		bool loadLayout(SavedSession& out_session) const;
		bool splitIntoDirectory(SplitAxis axis, const std::string& directory);
		void rebuildSplits(const SavedPane& node, PaneNode* leaf);
		void restoreSplits(const SavedPane& root);
		void restoreSession(const SavedSession& saved);
		bool openFirstTabs(const WindowStart& start, std::string& out_error);
		TabStart savedTabStart(const SavedSession& saved, std::size_t index) const;
		D2D1_POINT_2F dipsOf(POINT pixels) const;
		D2D1_POINT_2F mouseDips(LPARAM lparam) const;
		void applyWindowDpi(UINT dpi);
		void sizeWindowForDpi(const RECT& client_dips);
		PaneNode* leafFromMouse(LPARAM lparam) const;
		GridPoint pointInLeaf(const PaneNode& leaf, LPARAM lparam) const;
		GridPoint textPointAt(const PaneNode& leaf, D2D1_POINT_2F mouse) const;
		int clickCountAt(GridPoint point);
		void stopEveryPane();
		void applyScrollbackLimit();

		void sendBytes(const char* data, std::size_t length);
		void syncTitle();

		// window_tabs.cpp: the tabs, the strip that shows them, and their keys.
		PaneTree& panes();
		const PaneTree& panes() const;
		std::vector<PaneNode*> everyLeaf() const;
		bool tabsInUse() const;
		bool tabStripShown() const;
		float tabBandHeight() const;
		void layoutTabStrip(const D2D1_SIZE_F& size);
		void syncTabStrip();
		std::vector<std::string> tabNames() const;
		bool tabNamesChanged() const;
		void paintTabStrip();
		bool openTab(const TabStart& start, std::size_t index, std::string& out_error);
		void openNewTab();
		void openDuplicateTab(std::size_t index);
		void activateTab(std::size_t index);
		void stepTab(int delta);
		void shiftTab(int delta);
		void leaveShownTab();
		void showActiveTab();
		bool tabKeyTaken(const KeyPress& press);
		void runTabKey(TabKey key, std::size_t number, bool repeat);
		bool tabNumberKey(const KeyPress& press, std::size_t& out_index) const;
		bool runTabCommand(char32_t character);
		bool tabStripTakesPress(LPARAM lparam);
		bool tabStripTakesRelease(LPARAM lparam);
		bool tabStripTakesMotion(WPARAM wparam, LPARAM lparam);
		bool tabStripTakesMiddle(LPARAM lparam);
		void runTabButton(const TabHit& hit);
		void trackTabHover(LPARAM lparam);
		void clearTabHover();
		void continueTabDrag(LPARAM lparam);
		void endTabDrag();
		bool tabMenuTaken(int screen_x, int screen_y);
		void runTabMenuCommand(int command, std::size_t index);

		// window_tab_look.cpp: names, colours and the tabs that do not fit.
		bool tabStripTakesDoubleClick(LPARAM lparam);
		void beginTabRename(std::size_t index);
		void endTabRename(bool keep);
		std::size_t renamedTab() const;
		void followTabRename();
		bool tabRenameTakesKey(const KeyPress& press);
		void typeIntoTabName(const std::u32string& text);
		void colorTab(std::size_t index, int color);
		bool tabStripTakesWheel(const D2D1_POINT_2F& point, int delta);
		void showTabList();

		// window_profiles.cpp: other shells and themes, other processes' tabs.
		bool profileKnown(const std::string& name) const;
		const Profile* profileOf(const Tab& tab) const;
		std::wstring tabCommandLine() const;
		std::wstring startDirectory(const TabStart& start) const;
		void dressTab(Tab& tab, const std::string& profile) const;
		void readTabTheme(Tab& tab) const;
		void readEveryTabTheme();
		const Palette& basePalette() const;
		void applyLook();
		void followTabTheme();
		void aimPalettes();
		bool openTabOrSay(const TabStart& start);
		bool handoffMessageTaken(UINT message, LPARAM lparam, LRESULT& out_answer);
		bool acceptHandoff(LPARAM lparam);
		void openHandedTabs();
		void openAnotherWindow() const;

		// window_drop_down.cpp: one window that comes and goes on a key.
		HWND createDropDownWindow();
		void placeDropDown(const RECT& work_area);
		void toggleDropDown();
		void showDropDown();
		void hideDropDown(bool hand_back_focus);
		void moveBlind(bool down);
		void dropDownLostFocus();
		void hideIfUnfocused();
		void obeyDropDownOrder(WPARAM order);
		bool hotkeyMessageTaken(UINT message, WPARAM wparam);
		void followDisplayChange();
		void showFirstTime();

		// window_attention.cpp: panes the user is not looking at.
		void reactToNews(std::size_t index, Pane& pane);
		void markTab(std::size_t index, TabMark mark);
		void syncTaskbarProgress();
		void onNoticeMessage(LPARAM lparam);

		// window_links.cpp: links under the pointer while Ctrl is held.
		bool openLinkAt(const PaneNode& leaf, const GridPoint& point);
		bool openPath(const FileLink& file, const std::string& path) const;
		bool hoveredPathExists(const std::string& path);
		PaneNode* linkLeafAt(D2D1_POINT_2F point) const;
		HoveredLink linkUnderPointer();
		void refreshLinkHover();

		// window_select.cpp: selecting with the mouse and in copy mode.
		void pressForSelection(PaneNode& leaf, GridPoint point);
		void dragSelection();
		void releaseSelection();
		D2D1_POINT_2F pointerDips() const;
		int linesPastEdge() const;
		void armSelectTimer();
		void disarmSelectTimer();
		void onSelectTick();
		bool controlCCopies(const KeyPress& press);
		void endCopyMode();
		void leaveCopyMode();
		void followCopyMode();
		void takeCopyStep(CopyStep step);
		bool copyModeTakesKey(const KeyPress& press);

		// window_placement.cpp: full screen, and where the last window was.
		void enterFullScreen();
		void leaveFullScreen();
		void coverMonitor();
		bool fullScreenKeyTaken(const KeyPress& press);
		bool loadPlace(WindowPlace& out_place) const;
		void savePlace() const;
		void restorePlace();
		void rememberWindow() const;
		void noteSessionEnd(bool ending);

		// window_close.cpp: closing panes and tabs, and asking before it.
		void closeFocused();
		void closeTabs(CloseScope scope, std::size_t index);
		std::vector<std::string> commandsLostTo(const CloseRequest& request) const;
		bool closeMessageTaken(UINT message, WPARAM wparam);
		void requestClose(const CloseRequest& request);
		void askToClose();
		void carryOutClose(const CloseRequest& request);
		void discardPane(const Pane* pane);
		void discardTabs(const CloseRequest& request);
		void discardTab(std::size_t index);

		HWND         window_ = nullptr;
		Renderer     renderer_;
		TabList      tabs_;
		PaneTree     no_panes_;
		TabStrip     tab_strip_;
		int          tab_dragging_ = -1;
		TabRename    tab_rename_;
		WheelAccumulator tab_wheel_;
		Notifier      notifier_;
		TaskbarButton taskbar_;
		const Tab*    notified_tab_ = nullptr;   ///< compared, never followed
		CloseRequest close_request_;
		bool         close_asked_     = false;
		bool         session_ending_  = false;
		bool         binding_repeats_ = false;
		std::vector<std::string> shown_tab_names_;
		std::vector<TabStart> handed_tabs_;
		bool         drop_down_ = false;
		HWND         focus_before_drop_ = nullptr;
		Hotkey       drop_down_key_{ kHotkeyDropDown };
		std::wstring command_line_;
		std::wstring record_path_;
		std::wstring shown_title_;
		Config       config_;
		std::wstring config_path_;
		ScriptHost   script_;
		bool         title_scripted_ = false;
		unsigned long long script_started_ = 0;
		bool         palette_scripted_ = false;
		Palette      shown_palette_;
		unsigned long long config_stamp_ = 0;
		bool         cursor_phase_ = true;
		HoveredLink  hovered_link_;
		std::string  probed_path_;
		bool         probed_exists_ = false;
		GridPoint    last_click_;
		DWORD        last_click_time_ = 0;
		int          click_count_     = 0;
		UINT         dpi_ = USER_DEFAULT_SCREEN_DPI;
		bool         swallow_next_char_ = false;
		SurrogateJoiner surrogates_;
		WheelAccumulator wheel_;
		const Pane*  wheel_pane_ = nullptr;
		WheelAccumulator tilt_;
		PaneNode*    mouse_leaf_ = nullptr;
		int          mouse_buttons_ = 0;
		const PaneNode* motion_leaf_ = nullptr;
		GridPoint    motion_cell_;
		PaneNode*    dragging_ = nullptr;
		PaneNode*    scrolling_ = nullptr;
		PaneNode*    scrollbar_hover_ = nullptr;
		float        scroll_grab_ = 0.0f;
		std::wstring directory_hint_;
		int          menu_row_ = -1;
		std::string  shown_clock_;
		std::vector<StatusSegment> shown_system_;
		SystemMonitor monitor_;
		D2D1_RECT_F  status_bounds_{};
		TitleBar     title_bar_;
		bool         dwm_rounds_corners_ = false;
		bool         full_screen_ = false;
		bool         open_maximized_ = false;
		WINDOWPLACEMENT windowed_{};
		LONG_PTR     windowed_style_ = 0;
		bool         tmux_mode_ = false;
		bool         sync_grace_armed_ = false;
		KeyPress     prefix_;
		bool         prefix_pending_ = false;
		KeyboardHook new_window_hook_;
		SearchBox    search_;
		const Pane*  search_pane_ = nullptr;
		bool         search_timer_armed_ = false;
		CopyMode     copy_mode_;
		const Pane*  copy_pane_ = nullptr;
		SelectPress  select_press_ = SelectPress::None;
		const Pane*  select_pane_ = nullptr;
		Selection    selection_before_;
		bool         selection_kept_ = false;
		bool         select_timer_armed_ = false;
		bool         control_c_copied_ = false;
		Win32KeyEvent pending_key_;
		bool         pending_key_waiting_ = false;
		bool         pending_key_used_    = false;
		wchar_t      keyless_high_        = 0;
		std::bitset<256> keys_down_sent_;
		bool         has_focus_ = false;
		const Pane*  focus_reported_ = nullptr;
		Accessibility accessibility_;

		Microsoft::WRL::ComPtr<ID2D1HwndRenderTarget> target_;
	};

	/** The Windows setting that turns animations off. */
	bool animationsAllowed();

} /* namespace wbshterm */
