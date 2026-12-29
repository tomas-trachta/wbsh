/**
 * @file window.cpp
 * @brief Window creation, the message handlers, and key encoding.
 */

#include "window.h"

#include "handoff.h"

#include "font.h"
#include "utf8.h"
#include "utils.h"

#include <dwmapi.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <iterator>

#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "shell32.lib")

namespace wbshterm {

	static const UINT    kMessagePtyData = WM_APP + 1;
	static const UINT    kMessageReload  = WM_APP + 2;
	static const UINT_PTR kTimerBlink = 1;
	static const UINT_PTR kTimerConfig = 2;
	static const UINT     kBlinkMs = 530;
	static const UINT     kConfigPollMs = 1000;
	static const UINT_PTR kTimerResize = 3;
	static const UINT     kResizeSettleMs = 80;
	static const UINT_PTR kTimerSync = 4;
	static const UINT     kSyncGraceMs = 100;
	static const UINT_PTR kTimerSystem = 5;
	static const UINT_PTR kTimerScript = 6;
	static const UINT     kScriptTickMs = 33;
	static const UINT_PTR kTimerSearch = 7;
	static const UINT     kSearchGapMs = USER_TIMER_MINIMUM;
	static const std::chrono::milliseconds kSearchSlice(12);
	static const int      kHotkeyNewWindow = 1;
	static const int      kSystemRefreshFloorMs = 250;
	static const float    kDefaultFontSize = 11.0f;
	static const int     kWheelLines = 3;
	static const UINT    kMaxWheelLines = 100;
	static const float   kDividerSlop = 3.0f;
	static const std::string kImagePasteKey = "\x1bv";

	static bool keyIsDown(int virtual_key) {
		return (::GetKeyState(virtual_key) & 0x8000) != 0;
	}

	// Windows spells AltGr as Ctrl+Alt, pressing a Ctrl of its own along
	// with the right Alt; both down together is how the two are told apart
	// from a plain Alt.
	static bool altGrIsDown() {
		return keyIsDown(VK_RMENU) && keyIsDown(VK_CONTROL);
	}

	static void clearModifiers(BYTE* state) {
		static const int kModifiers[] = {
			VK_CONTROL, VK_LCONTROL, VK_RCONTROL, VK_MENU, VK_LMENU, VK_RMENU,
		};

		for (int key : kModifiers) state[key] = 0;
	}

	// The character the layout gives a key, with or without the Ctrl and
	// Alt currently held. The flag keeps ToUnicode from consuming a dead
	// key that is waiting for its letter.
	static std::wstring layoutTextFor(unsigned int virtual_key, bool with_modifiers) {
		static const UINT kLeaveKeyboardState = 0x4;

		BYTE state[256] = {};
		if (::GetKeyboardState(state) == 0) return std::wstring();
		if (!with_modifiers) clearModifiers(state);

		const UINT scan_code = ::MapVirtualKeyW(virtual_key, MAPVK_VK_TO_VSC);
		wchar_t text[8] = {};
		const int count = ::ToUnicode(virtual_key, scan_code, state, text,
			static_cast<int>(std::size(text)), kLeaveKeyboardState);
		if (count <= 0) return std::wstring();

		return std::wstring(text, static_cast<std::size_t>(count));
	}

	// Bit 30 of the message's lParam: the key was down before this press.
	static const LPARAM kKeyWasDownBit = 1 << 30;

	static KeyPress currentKeyPress(WPARAM key, LPARAM lparam) {
		KeyPress press;
		press.virtual_key = static_cast<unsigned int>(key);
		press.control     = keyIsDown(VK_CONTROL);
		press.alt         = keyIsDown(VK_MENU);
		press.shift       = keyIsDown(VK_SHIFT);
		press.repeat      = (lparam & kKeyWasDownBit) != 0;
		return press;
	}

	// Windows turns some of the keys handled here into a character message
	// as well; those need swallowing, and the rest must not set the flag or
	// it eats the next thing typed.
	static bool alsoProducesCharacter(const KeyPress& press) {
		switch (press.virtual_key) {
		case VK_SPACE:
		case VK_TAB:
		case VK_BACK:
		case VK_RETURN:
		case VK_ESCAPE:
			return true;
		default:
			return press.virtual_key >= '0' && press.virtual_key <= 'Z';
		}
	}

	static std::uint64_t historyDiskLimit(const Config& config) {
		return static_cast<std::uint64_t>(std::max(1, config.scrollback_disk_mb))
			* 1024ull * 1024ull;
	}

	static bool isSearchShortcut(const KeyPress& press) {
		return press.virtual_key == 'F' && press.control && press.shift && !press.alt;
	}

	static bool isCopyModeShortcut(const KeyPress& press) {
		return press.virtual_key == 'M' && press.control && press.shift && !press.alt;
	}

	static std::string clipboardText() {
		if (!::IsClipboardFormatAvailable(CF_UNICODETEXT)) return std::string();
		if (!::OpenClipboard(nullptr)) return std::string();

		std::string text;
		const HANDLE handle = ::GetClipboardData(CF_UNICODETEXT);
		const auto* wide = handle != nullptr
			? static_cast<const wchar_t*>(::GlobalLock(handle))
			: nullptr;

		if (wide != nullptr) {
			const int needed = ::WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0,
				nullptr, nullptr);
			if (needed > 1) {
				text.resize(static_cast<std::size_t>(needed) - 1);
				::WideCharToMultiByte(CP_UTF8, 0, wide, -1, text.data(), needed, nullptr, nullptr);
			}

			::GlobalUnlock(handle);
		}

		::CloseClipboard();
		return text;
	}


	Pane& TerminalWindow::focused() {
		return *panes().focused()->pane();
	}

	const Pane& TerminalWindow::focused() const {
		return *panes().focused()->pane();
	}

	// OSC 7 reports a Windows path with its slashes the POSIX way round;
	// CreateProcess wants them back.
	std::wstring nativeDirectory(const std::string& reported) {
		if (reported.empty()) return std::wstring();

		const int needed = ::MultiByteToWideChar(CP_UTF8, 0, reported.c_str(),
			static_cast<int>(reported.size()), nullptr, 0);
		if (needed <= 0) return std::wstring();

		std::wstring wide(static_cast<std::size_t>(needed), L'\0');
		::MultiByteToWideChar(CP_UTF8, 0, reported.c_str(),
			static_cast<int>(reported.size()), wide.data(), needed);

		for (wchar_t& letter : wide) {
			if (letter == L'/') letter = L'\\';
		}

		return wide;
	}

	// A new pane opens where the focused one is, the way a tmux split
	// inherits the current path rather than starting back at home.
	//
	// It is laid out before it is started so its shell draws its first
	// prompt at the width it will keep, rather than at one it never had.
	bool TerminalWindow::startPane(Pane& pane, std::string& out_error) {
		ShellCommand shell;
		shell.command_line = tabCommandLine();
		shell.working_directory = directory_hint_;

		pane.screen().setTmuxHandler(this);
		pane.screen().setPalette(&renderer_.palette());
		pane.session().wakeWith(window_, kMessagePtyData);
		if (!record_path_.empty()) pane.session().recordTo(record_path_);
		if (!pane.start(shell, out_error)) return false;

		pane.screen().setScrollbackLimit(config_.scrollback_lines);
		pane.screen().setHistoryDiskLimit(historyDiskLimit(config_));

		// The startup panel belongs to the session, not to every pane in
		// it: a split wants a prompt, not the system information again.
		::SetEnvironmentVariableW(L"WBSH_INIT_COMMAND", nullptr);
		return true;
	}

	void TerminalWindow::splitFocused(SplitAxis axis) {
		directory_hint_ = nativeDirectory(focused().screen().workingDirectory());

		auto added = std::make_unique<Pane>();
		Pane* fresh = added.get();
		panes().splitFocused(axis, std::move(added));
		layoutPanes();

		std::string error;
		if (!startPane(*fresh, error)) {
			panes().close(panes().focused());
			layoutPanes();
		}

		commitGridSizes();
		syncTitle();
		::InvalidateRect(window_, nullptr, FALSE);
	}

	void TerminalWindow::stopEveryPane() {
		for (PaneNode* leaf : everyLeaf()) leaf->pane()->session().stop();
	}

	void TerminalWindow::applyScrollbackLimit() {
		for (PaneNode* leaf : everyLeaf()) {
			leaf->pane()->screen().setScrollbackLimit(config_.scrollback_lines);
			leaf->pane()->screen().setHistoryDiskLimit(historyDiskLimit(config_));
		}
	}


	// Typing `tmux` is how pane mode starts, so until then the prefix key
	// belongs to the shell: Ctrl-B is a line-editing key right up to the
	// moment it is not. The pty hears about the row the status bar takes
	// on the resize timer, because this runs inside the parse of the very
	// bytes that asked for it.
	void TerminalWindow::tmuxAttach() {
		if (tmux_mode_) return;

		tmux_mode_ = true;
		layoutPanes();
		scheduleGridCommit();
		::InvalidateRect(window_, nullptr, FALSE);
	}

	// The bar is there for the machine's readings whenever it is turned on,
	// and for the pane list once `tmux` has been typed, whichever asked.
	float TerminalWindow::statusHeight() const {
		if (!config_.statusbar.enabled && !tmuxBarShown()) return 0.0f;

		return renderer_.metrics().height;
	}

	bool TerminalWindow::tmuxBarShown() const {
		return tmux_mode_ && config_.panes.status;
	}

	static std::string lastPathSegment(const std::string& path) {
		const std::size_t cut = path.find_last_of("/\\");
		if (cut == std::string::npos) return path;

		return path.substr(cut + 1);
	}

	static std::string paneName(const Pane& pane) {
		const std::string name = lastPathSegment(pane.screen().workingDirectory());
		return name.empty() ? "wbsh" : name;
	}

	// tmux's own shape: the session on the left, then every window with the
	// active one starred. Panes stand in for windows; there is one session.
	// Before that, who and where, the way a prompt would say it.
	static std::vector<StatusSegment> defaultStatusLeft(const StatusContext& context) {
		if (!context.tmux) return { { "", context.user + "@" + context.host, kTintGreen } };

		std::string text = "[wbsh]";

		for (std::size_t i = 0; i < context.panes.size(); ++i) {
			text += " " + std::to_string(i) + ":" + context.panes[i];
			text += i == context.focused_pane ? "*" : " ";
		}

		if (context.zoomed) text += " Z";
		return { { "", text } };
	}

	StatusContext TerminalWindow::statusContext() const {
		StatusContext context;
		context.sample    = monitor_.latest();
		context.user      = userName();
		context.host      = hostName();
		context.clock     = shown_clock_;
		context.directory = focused().screen().workingDirectory();
		context.tmux      = tmuxBarShown();
		context.zoomed    = panes().zoomed();

		const std::vector<PaneNode*> leaves = panes().leaves();
		for (std::size_t i = 0; i < leaves.size(); ++i) {
			context.panes.push_back(paneName(*leaves[i]->pane()));
			if (leaves[i] == panes().focused()) context.focused_pane = i;
		}

		context.tabs       = tabNames();
		context.active_tab = tabs_.activeIndex();
		return context;
	}

	std::vector<StatusSegment> TerminalWindow::statusLeft() {
		const StatusContext context = statusContext();
		std::vector<StatusSegment> segments = defaultStatusLeft(context);
		script_.statusSegments(ScriptEvent::StatusLeft, context, segments);
		return segments;
	}

	// A broken script says so where it would have drawn: the first line of
	// the error, in red, ahead of everything else.
	void TerminalWindow::appendScriptError(std::vector<StatusSegment>& segments) const {
		const std::string& error = script_.lastError();
		if (error.empty()) return;

		segments.push_back({ "lua", error.substr(0, error.find('\n')), kTintRed });
	}

	static void appendStatusValue(std::vector<StatusSegment>& segments, const std::string& value) {
		if (!value.empty()) segments.push_back({ "", value });
	}

	// A util's segments sit to the left of the machine's readings and the
	// clock, which is where tmux's own status-right additions go. The host
	// is named here only in pane mode; otherwise the left end already has it.
	std::vector<StatusSegment> TerminalWindow::statusRight() {
		const StatusContext context = statusContext();

		std::vector<StatusSegment> segments;
		appendStatusValue(segments, utilSegmentText());
		segments.insert(segments.end(), shown_system_.begin(), shown_system_.end());
		if (context.tmux) appendStatusValue(segments, "\"" + context.host + "\"");
		if (config_.statusbar.clock) appendStatusValue(segments, context.clock);

		script_.statusSegments(ScriptEvent::StatusRight, context, segments);
		appendScriptError(segments);
		return segments;
	}

	static std::string clockText() {
		static const char* const kMonths[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
			"Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };

		SYSTEMTIME now{};
		::GetLocalTime(&now);

		char text[32] = {};
		std::snprintf(text, sizeof(text), "%02u:%02u %02u-%s-%02u",
			now.wHour, now.wMinute, now.wDay,
			kMonths[(now.wMonth - 1) % 12], now.wYear % 100);
		return text;
	}

	// The clock only moves once a minute, so the window is only repainted
	// for it once a minute rather than on every blink.
	bool TerminalWindow::statusClockChanged() {
		if (statusHeight() == 0.0f || !config_.statusbar.clock) return false;

		const std::string now = clockText();
		if (now == shown_clock_) return false;

		shown_clock_ = now;
		return true;
	}

	// The readings are only worth taking while there is a bar to show them
	// in; the first one is taken at once so the bar never opens empty.
	void TerminalWindow::armSystemTimer() {
		if (!config_.statusbar.enabled) {
			::KillTimer(window_, kTimerSystem);
			shown_system_.clear();
			return;
		}

		const int interval = std::max(config_.statusbar.refresh_ms, kSystemRefreshFloorMs);
		::SetTimer(window_, kTimerSystem, static_cast<UINT>(interval), nullptr);
		refreshSystemInfo();
	}

	// The key is seen by the hook before any registered hotkey: the
	// listener's would open a window without this one's --config or
	// --shell, and Explorer's, when the installer's shortcut carries the
	// key, would only bring this window to the front. The newest window's
	// hook is called first, so with several open exactly one of them
	// answers; a reload that leaves the key alone leaves that order alone.
	// Should the hook be refused, RegisterHotKey is asked instead, which
	// serves while nothing else holds the same key. A drop-down leaves the
	// key alone: it is there for hours without being in use.
	void TerminalWindow::armNewWindowHotkey() {
		if (drop_down_) return;

		KeyPress key;
		const bool wanted = parseKeyBinding(config_.keyboard.new_window, key);
		if (wanted && new_window_hook_.watches(key)) return;

		disarmNewWindowHotkey();
		if (!wanted || new_window_hook_.start(key, window_, kHotkeyNewWindow)) return;

		::RegisterHotKey(window_, kHotkeyNewWindow, hotkeyModifiers(key), key.virtual_key);
	}

	void TerminalWindow::disarmNewWindowHotkey() {
		new_window_hook_.stop();
		::UnregisterHotKey(window_, kHotkeyNewWindow);
	}

	void TerminalWindow::refreshSystemInfo() {
		monitor_.sample();

		const std::vector<StatusSegment> now = systemInfoSegments(monitor_.latest(),
			config_.statusbar);
		if (now == shown_system_) return;

		shown_system_ = now;
		if (!anyPaneHoldingPaint()) ::InvalidateRect(window_, nullptr, FALSE);
	}


	// DWMWA_WINDOW_CORNER_PREFERENCE and DWMWCP_ROUNDSMALL. Windows 11
	// rounds the corners from this; Windows 10 rejects it and stays square,
	// which is why nothing here depends on the call having worked.
	static const DWORD kCornerPreference = 33;
	static const DWORD kRoundSmall = 3;
	static const int   kCornerRadius = 9;

	// Windows 11 rounds the corners itself: antialiased, shadowed, and
	// nothing to maintain. Windows 10 refuses the attribute, and the
	// only rounded silhouette to be had there is one cut out of the
	// window. That edge is hard, but at this radius it reads as a
	// rounded corner rather than as a staircase.
	//
	// A window that fills the screen is square on both, as every other one is.
	void TerminalWindow::applyCornerRegion() {
		if (dwm_rounds_corners_ || !customFrame()) return;
		if (::IsIconic(window_) != 0) return;

		if (::IsZoomed(window_) != 0 || full_screen_) {
			::SetWindowRgn(window_, nullptr, FALSE);
			return;
		}

		RECT window{};
		::GetWindowRect(window_, &window);

		const int width = window.right - window.left;
		const int height = window.bottom - window.top;
		if (width <= 0 || height <= 0) return;

		const HRGN region = ::CreateRoundRectRgn(0, 0, width + 1, height + 1,
			kCornerRadius * 2, kCornerRadius * 2);
		::SetWindowRgn(window_, region, FALSE);
	}

	bool TerminalWindow::customFrame() const {
		return config_.titlebar.custom && !drop_down_;
	}

	float TerminalWindow::titleHeight() const {
		if (!customFrame() || full_screen_) return 0.0f;

		return static_cast<float>(config_.titlebar.height);
	}

	int TerminalWindow::resizeBorder() const {
		return ::GetSystemMetrics(SM_CXSIZEFRAME) + ::GetSystemMetrics(SM_CXPADDEDBORDER);
	}

	// Keeping the proposed rectangle whole is what takes the caption and the
	// border away. Maximised, Windows deliberately oversizes the window by
	// the frame, so that much has to be given back or the grid spills off
	// every edge of the screen.
	LRESULT TerminalWindow::onCalcSize(WPARAM wparam, LPARAM lparam) {
		if (wparam == FALSE) return ::DefWindowProcW(window_, WM_NCCALCSIZE, wparam, lparam);
		if (::IsZoomed(window_) == 0) return 0;

		auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lparam);
		const int grip = resizeBorder();
		params->rgrc[0].left   += grip;
		params->rgrc[0].top    += grip;
		params->rgrc[0].right  -= grip;
		params->rgrc[0].bottom -= grip;
		return 0;
	}

	// Nothing is left to grab once the frame is gone, so the edges are
	// handed back by hand. Maximised there is nothing to resize.
	LRESULT TerminalWindow::frameEdgeAt(int x, int y, const RECT& client) const {
		if (::IsZoomed(window_) != 0 || full_screen_) return HTNOWHERE;

		const int grip = resizeBorder();
		const bool left = x < grip;
		const bool right = x >= client.right - grip;
		const bool top = y < grip;
		const bool bottom = y >= client.bottom - grip;

		if (top && left) return HTTOPLEFT;
		if (top && right) return HTTOPRIGHT;
		if (bottom && left) return HTBOTTOMLEFT;
		if (bottom && right) return HTBOTTOMRIGHT;
		if (top) return HTTOP;
		if (bottom) return HTBOTTOM;
		if (left) return HTLEFT;
		if (right) return HTRIGHT;

		return HTNOWHERE;
	}

	// A light or a tab answers HTCLIENT so the ordinary mouse messages reach
	// it; the rest of the bar answers HTCAPTION, which is what hands dragging,
	// double-click-to-zoom and Aero Snap back to Windows for free.
	LRESULT TerminalWindow::onHitTest(LPARAM lparam) {
		POINT where = { GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam) };
		::ScreenToClient(window_, &where);

		RECT client{};
		::GetClientRect(window_, &client);

		const LRESULT edge = frameEdgeAt(where.x, where.y, client);
		if (edge != HTNOWHERE) return edge;

		const D2D1_POINT_2F point = dipsOf(where);
		if (title_bar_.buttonAt(point.x, point.y) != TitleButton::None) return HTCLIENT;
		if (tab_strip_.hitAt(point.x, point.y).part != TabPart::None) return HTCLIENT;
		if (title_bar_.holdsPoint(point.x, point.y)) return HTCAPTION;

		return HTCLIENT;
	}

	void TerminalWindow::runTitleButton(TitleButton which) {
		switch (which) {
		case TitleButton::Close:
			::PostMessageW(window_, WM_CLOSE, 0, 0);
			return;
		case TitleButton::Minimize:
			::ShowWindow(window_, SW_MINIMIZE);
			return;
		case TitleButton::Zoom:
			::ShowWindow(window_, ::IsZoomed(window_) != 0 ? SW_RESTORE : SW_MAXIMIZE);
			return;
		default:
			return;
		}
	}

	bool TerminalWindow::titleBarTakesPress(LPARAM lparam) {
		const D2D1_POINT_2F point = mouseDips(lparam);
		const TitleButton which = title_bar_.buttonAt(point.x, point.y);
		if (which == TitleButton::None) return false;

		title_bar_.setPressed(which);
		::SetCapture(window_);
		::InvalidateRect(window_, nullptr, FALSE);
		return true;
	}

	// Acting on release, and only when the pointer is still on the light it
	// went down on, is what lets a press be taken back by sliding off it.
	bool TerminalWindow::titleBarTakesRelease(LPARAM lparam) {
		const TitleButton pressed = title_bar_.pressed();
		if (pressed == TitleButton::None) return false;

		title_bar_.setPressed(TitleButton::None);
		if (::GetCapture() == window_) ::ReleaseCapture();
		::InvalidateRect(window_, nullptr, FALSE);

		const D2D1_POINT_2F point = mouseDips(lparam);
		if (title_bar_.buttonAt(point.x, point.y) == pressed) runTitleButton(pressed);

		return true;
	}

	void TerminalWindow::armMouseLeave() {
		TRACKMOUSEEVENT track{};
		track.cbSize = sizeof(track);
		track.dwFlags = TME_LEAVE;
		track.hwndTrack = window_;
		::TrackMouseEvent(&track);
	}

	void TerminalWindow::trackTitleHover(LPARAM lparam) {
		const D2D1_POINT_2F point = mouseDips(lparam);
		const TitleButton which = title_bar_.buttonAt(point.x, point.y);
		if (!title_bar_.setHovered(which)) return;

		if (which != TitleButton::None) armMouseLeave();
		::InvalidateRect(window_, nullptr, FALSE);
	}

	void TerminalWindow::clearTitleHover() {
		if (!title_bar_.setHovered(TitleButton::None)) return;

		::InvalidateRect(window_, nullptr, FALSE);
	}

	void TerminalWindow::trackScrollbarHover(LPARAM lparam) {
		const D2D1_POINT_2F point = mouseDips(lparam);
		const float x = point.x;
		const float y = point.y;

		PaneNode* leaf = panes().leafAt(x, y);
		if (leaf != nullptr && !scrollbarHolds(scrollbarOf(*leaf), x, y)) leaf = nullptr;
		if (leaf == scrollbar_hover_) return;

		scrollbar_hover_ = leaf;
		if (leaf != nullptr) armMouseLeave();
		::InvalidateRect(window_, nullptr, FALSE);
	}

	void TerminalWindow::clearScrollbarHover() {
		if (scrollbar_hover_ == nullptr) return;

		scrollbar_hover_ = nullptr;
		::InvalidateRect(window_, nullptr, FALSE);
	}

	void TerminalWindow::clearHovers() {
		clearTitleHover();
		clearScrollbarHover();
		clearTabHover();
		refreshLinkHover();
	}

	void TerminalWindow::setWindowActive(bool active) {
		title_bar_.setActive(active);
		::InvalidateRect(window_, nullptr, FALSE);
	}

	// The taskbar keeps the whole path; the caption shows the leaf, the way
	// a Mac window is named for the folder rather than the route to it.
	std::wstring TerminalWindow::captionText() const {
		if (title_scripted_) return shown_title_;

		const std::size_t cut = shown_title_.find_last_of(L"/\\");
		if (cut == std::wstring::npos || cut + 1 >= shown_title_.size()) return shown_title_;

		return shown_title_.substr(cut + 1);
	}

	void TerminalWindow::layoutPanes() {
		if (!target_) return;

		const D2D1_SIZE_F size = target_->GetSize();
		const CellMetrics& cell = renderer_.metrics();

		TitleBarMetrics caption;
		caption.height   = titleHeight();
		caption.on_right = config_.titlebar.on_right;
		title_bar_.applyMetrics(caption);
		title_bar_.setBounds(D2D1::RectF(0.0f, 0.0f, size.width, titleHeight()));
		layoutTabStrip(size);

		status_bounds_ = D2D1::RectF(0.0f, size.height - statusHeight(),
			size.width, size.height);

		PaneMetrics metrics;
		metrics.client      = D2D1::RectF(0.0f, titleHeight() + tabBandHeight(), size.width,
			status_bounds_.top);
		metrics.cell_width  = cell.width;
		metrics.cell_height = cell.height;
		metrics.padding     = renderer_.padding();
		metrics.divider     = static_cast<float>(config_.panes.divider);

		for (std::size_t index = 0; index < tabs_.count(); ++index) {
			tabs_.at(index).panes.layout(metrics);
		}
	}

	// Resizing a pseudoconsole makes its child repaint everything it shows,
	// so a drag lets the pointer settle before any pty hears a new size.
	void TerminalWindow::scheduleGridCommit() {
		::SetTimer(window_, kTimerResize, kResizeSettleMs, nullptr);
	}

	void TerminalWindow::commitGridSizes() {
		::KillTimer(window_, kTimerResize);
		if (::IsIconic(window_) != 0) return;

		for (PaneNode* leaf : everyLeaf()) leaf->pane()->commitGridSize();
	}


	// Which key carries a pane command is decided by the character it
	// produces, not its virtual key, so | and - stay where the keycaps say
	// they are on a layout that is not American.
	static bool mayCarryCharacter(unsigned int key) {
		if (key >= '0' && key <= 'Z') return true;

		return key >= VK_OEM_1 && key <= VK_OEM_102;
	}

	static bool arrowDirection(unsigned int key, PaneDirection& out_direction) {
		switch (key) {
		case VK_LEFT:  out_direction = PaneDirection::Left;  return true;
		case VK_RIGHT: out_direction = PaneDirection::Right; return true;
		case VK_UP:    out_direction = PaneDirection::Up;    return true;
		case VK_DOWN:  out_direction = PaneDirection::Down;  return true;
		default:       return false;
		}
	}

	void TerminalWindow::focusNeighbour(PaneDirection direction) {
		PaneNode* leaf = panes().neighbour(direction);
		if (leaf == nullptr) return;

		panes().focusOn(leaf);
		syncTitle();
		::InvalidateRect(window_, nullptr, FALSE);
	}

	void TerminalWindow::focusNextPane() {
		const std::vector<PaneNode*> leaves = panes().leaves();
		if (leaves.size() < 2) return;

		auto at = std::find(leaves.begin(), leaves.end(), panes().focused());
		if (at == leaves.end()) return;

		++at;
		panes().focusOn(at == leaves.end() ? leaves.front() : *at);
		syncTitle();
		::InvalidateRect(window_, nullptr, FALSE);
	}

	void TerminalWindow::toggleZoom() {
		panes().toggleZoom();
		layoutPanes();
		commitGridSizes();
		::InvalidateRect(window_, nullptr, FALSE);
	}

	void TerminalWindow::runPaneCommand(char32_t character) {
		switch (character) {
		case L'|':
		case L'%':
			splitFocused(SplitAxis::Columns);
			return;
		case L'"':
		case L'-':
			splitFocused(SplitAxis::Rows);
			return;
		case L'x': closeFocused(); return;
		case L'z': toggleZoom(); return;
		case L'[': copyMode(); return;
		case L'o': focusNextPane(); return;
		case L'h': focusNeighbour(PaneDirection::Left); return;
		case L'j': focusNeighbour(PaneDirection::Down); return;
		case L'k': focusNeighbour(PaneDirection::Up); return;
		case L'l': focusNeighbour(PaneDirection::Right); return;
		default:
			runTabCommand(character);
			return;
		}
	}

	// tmux's shape: a prefix key, then one key that means a pane command.
	// The prefix twice over sends it on, so the shell can still see it.
	bool TerminalWindow::paneKeyTaken(const KeyPress& press) {
		if (!tmux_mode_) return false;

		if (!prefix_pending_) {
			if (!sameKey(press, prefix_)) return false;

			prefix_pending_ = true;
			swallow_next_char_ = true;
			return true;
		}

		if (isModifierKey(press.virtual_key)) return true;

		if (sameKey(press, prefix_)) {
			prefix_pending_ = false;
			return false;
		}

		PaneDirection direction = PaneDirection::Left;
		if (arrowDirection(press.virtual_key, direction)) {
			prefix_pending_ = false;
			focusNeighbour(direction);
			return true;
		}

		prefix_pending_ = mayCarryCharacter(press.virtual_key);
		return true;
	}

	bool TerminalWindow::paneCharacterTaken(char32_t character) {
		if (!tmux_mode_ || !prefix_pending_) return false;

		prefix_pending_ = false;
		runPaneCommand(character);
		return true;
	}

	PaneCanvas TerminalWindow::canvasFor(const PaneNode& leaf) const {
		PaneCanvas canvas;
		canvas.target  = target_.Get();
		canvas.bounds  = leaf.bounds();
		canvas.screen  = &leaf.pane()->screen();
		canvas.view    = &leaf.pane()->view();
		canvas.focused = &leaf == panes().focused();
		return canvas;
	}

	void TerminalWindow::paintSearch(const PaneCanvas& canvas) {
		const int top = canvas.view->topRow(*canvas.screen);
		renderer_.drawSearchHits(canvas, search_.hitsInView(*canvas.screen, top));
		renderer_.drawSearchBox(canvas, search_);
	}

	void TerminalWindow::paintPanes() {
		const std::vector<PaneNode*> leaves = panes().leaves();

		for (PaneNode* leaf : leaves) {
			if (leaf->bounds().right <= leaf->bounds().left) continue;

			const PaneCanvas canvas = canvasFor(*leaf);
			renderer_.draw(canvas);
			renderer_.drawCommandMarks(canvas);
			if (leaf->pane() == hovered_link_.pane) {
				renderer_.drawLinkUnderline(canvas, hovered_link_.first, hovered_link_.last);
			}

			renderer_.drawPicker(canvas, leaf->pane()->picker());
			if (canvas.focused && search_.active()) paintSearch(canvas);
			if (canvas.focused) renderer_.drawCopyMode(canvas, copy_mode_);
			renderer_.drawScrollbar(canvas, scrollbarOf(*leaf), scrollbarLit(*leaf));
			leaf->pane()->screen().clearDirty();
		}

		for (const PaneDivider& divider : panes().dividers()) {
			renderer_.drawDivider(target_.Get(), divider.bounds);
		}

		if (config_.panes.focus_border && leaves.size() > 1) {
			renderer_.drawFocusBorder(target_.Get(), panes().focused()->bounds());
		}

		paintStatusBar();
		paintCaption();
		paintTabStrip();
	}

	void TerminalWindow::paintStatusBar() {
		if (statusHeight() <= 0.0f) return;

		StatusBarCanvas bar;
		bar.target = target_.Get();
		bar.bounds = status_bounds_;
		bar.left   = statusLeft();
		bar.right  = statusRight();
		bar.tmux   = tmuxBarShown();
		renderer_.drawStatusBar(bar);
	}

	// With tabs in the caption each one names its own session, so the
	// centred title would only repeat the shown tab's.
	void TerminalWindow::paintCaption() {
		if (!customFrame() || full_screen_) return;

		TitleBarCanvas caption;
		caption.target = target_.Get();
		caption.bar    = &title_bar_;
		caption.title  = tabStripShown() ? std::wstring() : captionText();
		caption.zoomed = ::IsZoomed(window_) != 0;
		renderer_.drawTitleBar(caption);
	}

	D2D1_POINT_2F TerminalWindow::dipsOf(POINT pixels) const {
		return D2D1::Point2F(pixelsToDips(pixels.x, dpi_), pixelsToDips(pixels.y, dpi_));
	}

	// Mouse messages carry client pixels; the layout, the cells and the
	// title bar are all measured in the target's DIPs.
	D2D1_POINT_2F TerminalWindow::mouseDips(LPARAM lparam) const {
		const POINT pixels = { GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam) };
		return dipsOf(pixels);
	}

	PaneNode* TerminalWindow::leafFromMouse(LPARAM lparam) const {
		const D2D1_POINT_2F point = mouseDips(lparam);
		return panes().leafAt(point.x, point.y);
	}

	GridPoint TerminalWindow::cellAtDips(const PaneNode& leaf, D2D1_POINT_2F mouse) const {
		const CellMetrics& cell = renderer_.metrics();
		const Screen& screen = leaf.pane()->screen();
		const float x = mouse.x - leaf.bounds().left - renderer_.padding();
		const float y = mouse.y - leaf.bounds().top - renderer_.padding();

		GridPoint point;
		point.column = std::min(std::max(static_cast<int>(x / cell.width), 0),
			screen.columns() - 1);
		point.row = std::min(std::max(static_cast<int>(y / cell.height), 0), screen.rows() - 1);
		return point;
	}

	GridPoint TerminalWindow::pointInLeaf(const PaneNode& leaf, LPARAM lparam) const {
		return textPointAt(leaf, mouseDips(lparam));
	}

	GridPoint TerminalWindow::textPointAt(const PaneNode& leaf, D2D1_POINT_2F mouse) const {
		GridPoint point = cellAtDips(leaf, mouse);
		point.row += leaf.pane()->view().topRow(leaf.pane()->screen());
		return point;
	}

	bool TerminalWindow::beginDividerDrag(LPARAM lparam) {
		const D2D1_POINT_2F point = mouseDips(lparam);
		PaneNode* branch = panes().dividerAt(point.x, point.y, kDividerSlop);
		if (branch == nullptr) return false;

		dragging_ = branch;
		::SetCapture(window_);
		return true;
	}

	void TerminalWindow::continueDividerDrag(LPARAM lparam) {
		const D2D1_POINT_2F point = mouseDips(lparam);
		panes().dragDivider(dragging_, point.x, point.y);
		layoutPanes();
		::InvalidateRect(window_, nullptr, FALSE);
	}

	ScrollbarShape TerminalWindow::scrollbarOf(const PaneNode& leaf) const {
		ScrollbarFrame frame;
		frame.bounds      = leaf.bounds();
		frame.padding     = renderer_.padding();
		frame.cell_height = renderer_.metrics().height;

		return scrollbarShape(frame, leaf.pane()->screen(), leaf.pane()->view());
	}

	bool TerminalWindow::scrollbarLit(const PaneNode& leaf) const {
		return &leaf == scrolling_ || &leaf == scrollbar_hover_;
	}

	// Pressing the thumb picks it up where it is; pressing the track
	// brings the thumb under the pointer first, then the drag goes on
	// from there as if it had been picked up in the middle.
	bool TerminalWindow::beginScrollbarDrag(LPARAM lparam) {
		const D2D1_POINT_2F point = mouseDips(lparam);
		const float x = point.x;
		const float y = point.y;

		PaneNode* leaf = panes().leafAt(x, y);
		if (leaf == nullptr) return false;

		const ScrollbarShape shape = scrollbarOf(*leaf);
		if (!scrollbarHolds(shape, x, y)) return false;

		scrolling_   = leaf;
		scroll_grab_ = thumbHolds(shape, x, y) ? y - shape.thumb.top : thumbHeight(shape) * 0.5f;
		::SetCapture(window_);
		continueScrollbarDrag(lparam);
		return true;
	}

	void TerminalWindow::continueScrollbarDrag(LPARAM lparam) {
		Pane& pane = *scrolling_->pane();
		const ScrollbarShape shape = scrollbarOf(*scrolling_);
		const float thumb_top = mouseDips(lparam).y - scroll_grab_;

		pane.view().scrollToRow(rowForThumbTop(shape, thumb_top, pane.screen()), pane.screen());
		::InvalidateRect(window_, nullptr, FALSE);
	}

	void TerminalWindow::endScrollbarDrag() {
		if (scrolling_ == nullptr) return;

		scrolling_ = nullptr;
		::InvalidateRect(window_, nullptr, FALSE);
	}

	bool TerminalWindow::pointerOverScrollbar(float x, float y) const {
		if (scrolling_ != nullptr) return true;

		const PaneNode* leaf = panes().leafAt(x, y);
		return leaf != nullptr && scrollbarHolds(scrollbarOf(*leaf), x, y);
	}

	PaneNode* TerminalWindow::textLeafAt(D2D1_POINT_2F point) const {
		if (pointerOverScrollbar(point.x, point.y)) return nullptr;
		if (panes().dividerAt(point.x, point.y, kDividerSlop) != nullptr) return nullptr;

		return panes().leafAt(point.x, point.y);
	}

	PaneNode* TerminalWindow::reportingLeafAt(D2D1_POINT_2F point) const {
		PaneNode* leaf = textLeafAt(point);
		if (leaf == nullptr || !mouseReportsTo(*leaf->pane())) return nullptr;
		return leaf;
	}

	// The window class asks for an I-beam; over a divider it has to become
	// a sizing cursor or there is nothing telling the hands it can move.
	bool TerminalWindow::onSetCursor() {
		POINT where{};
		if (::GetCursorPos(&where) == 0 || ::ScreenToClient(window_, &where) == 0) return false;

		const D2D1_POINT_2F point = dipsOf(where);
		if (title_bar_.holdsPoint(point.x, point.y) || tab_strip_.holdsPoint(point.x, point.y)
			|| point.y >= status_bounds_.top
			|| pointerOverScrollbar(point.x, point.y) || reportingLeafAt(point) != nullptr) {
			::SetCursor(::LoadCursorW(nullptr, IDC_ARROW));
			return true;
		}

		if (hovered_link_.pane != nullptr) {
			::SetCursor(::LoadCursorW(nullptr, IDC_HAND));
			return true;
		}

		const PaneNode* branch = dragging_ != nullptr
			? dragging_
			: panes().dividerAt(point.x, point.y, kDividerSlop);
		if (branch == nullptr) return false;

		::SetCursor(::LoadCursorW(nullptr,
			branch->axis() == SplitAxis::Columns ? IDC_SIZEWE : IDC_SIZENS));
		return true;
	}

	bool TerminalWindow::create(const WindowStart& start, const Config& config,
			const std::wstring& config_path, std::string& out_error) {
		command_line_ = start.command_line;
		drop_down_    = start.drop_down;
		config_       = config;
		config_path_  = config_path;
		loadScript();
		if (!profileKnown(start.tab.profile)) {
			out_error = "no profile named " + start.tab.profile + " in the settings";
			return false;
		}

		if (!renderer_.create(config_, out_error)) {
			Config fallback = config_;
			fallback.font.family = L"Consolas";
			if (!renderer_.create(fallback, out_error)) return false;
			config_ = fallback;
		}

		if (!registerClass(out_error)) return false;
		if (!createWindow(out_error)) return false;
		if (!createTarget(out_error)) return false;

		parseKeyBinding(config_.panes.prefix, prefix_);
		loadUtils();
		if (config_.startup_fetch) announceStartupFetch();

		if (!openFirstTabs(start, out_error)) return false;
		followTabTheme();

		applyWindowSettings();

		::SetTimer(window_, kTimerBlink, kBlinkMs, nullptr);
		::SetTimer(window_, kTimerConfig, kConfigPollMs, nullptr);
		armSystemTimer();
		armScriptTimer();
		armNewWindowHotkey();
		showFirstTime();
		return true;
	}

	void TerminalWindow::showFirstTime() {
		if (drop_down_) {
			drop_down_key_.follow(window_, config_.dropdown.key);
			showDropDown();
			return;
		}

		::ShowWindow(window_, open_maximized_ ? SW_SHOWMAXIMIZED : SW_SHOW);
		::UpdateWindow(window_);
	}

	// Opacity needs a layered window; setting it at 1.0 too would cost a
	// redirection surface for nothing.
	void TerminalWindow::applyWindowSettings() {
		const LONG_PTR style = ::GetWindowLongPtrW(window_, GWL_EXSTYLE);
		if (config_.window.opacity >= 0.999f) {
			::SetWindowLongPtrW(window_, GWL_EXSTYLE, style & ~WS_EX_LAYERED);
			return;
		}

		::SetWindowLongPtrW(window_, GWL_EXSTYLE, style | WS_EX_LAYERED);
		const float clamped = config_.window.opacity < 0.2f ? 0.2f : config_.window.opacity;
		::SetLayeredWindowAttributes(window_, 0, static_cast<BYTE>(clamped * 255.0f), LWA_ALPHA);
	}

	void TerminalWindow::followFontSmoothing() {
		if (renderer_.followSystemSmoothing()) ::InvalidateRect(window_, nullptr, FALSE);
	}

	void TerminalWindow::reloadConfigIfChanged() {
		if (config_path_.empty()) return;

		const unsigned long long stamp = scriptedSettingsStamp(config_path_, config_.theme_name);
		if (stamp == config_stamp_) return;
		config_stamp_ = stamp;

		Config reloaded;
		std::string error;
		if (!loadConfig(config_path_, reloaded, error)) return;
		script_.load(scriptPath(config_path_), config_path_, reloaded);

		const bool font_changed = reloaded.font.family != config_.font.family
			|| reloaded.font.size != config_.font.size
			|| reloaded.font.line_height != config_.font.line_height;

		config_ = reloaded;
		if (font_changed && !renderer_.create(config_, error)) return;

		readEveryTabTheme();
		applyLook();
		applyFrameAppearance();
		parseKeyBinding(config_.panes.prefix, prefix_);
		applyScrollbackLimit();
		applyWindowSettings();
		armSystemTimer();
		armScriptTimer();
		armNewWindowHotkey();
		onResize();
		::InvalidateRect(window_, nullptr, FALSE);
	}

	void TerminalWindow::onTimer(WPARAM timer) {
		if (timer == kTimerConfig) {
			reloadConfigIfChanged();
			if (drop_down_) drop_down_key_.follow(window_, config_.dropdown.key);
			return;
		}

		if (timer == kTimerResize) {
			commitGridSizes();
			::InvalidateRect(window_, nullptr, FALSE);
			return;
		}

		if (timer == kTimerSync) {
			disarmSyncGrace();
			::InvalidateRect(window_, nullptr, FALSE);
			return;
		}

		if (timer == kTimerSystem) {
			refreshSystemInfo();
			return;
		}

		if (timer == kTimerScript) {
			onScriptTick();
			return;
		}

		if (timer == kTimerSelect) {
			onSelectTick();
			return;
		}

		if (timer == kTimerSearch) {
			continueSearch();
			return;
		}

		onBlinkTick();
	}

	// The blink and the clock keep time while a frame is mid-update; only
	// their paint waits, and the grace timer brings it soon enough.
	void TerminalWindow::onBlinkTick() {
		syncTaskbarProgress();
		const bool clock_changed = statusClockChanged();
		const bool cursor_changed = advanceCursorBlink();
		const bool text_changed = advanceTextBlink();
		if (!clock_changed && !cursor_changed && !text_changed && !tabNamesChanged()) return;

		if (!anyPaneHoldingPaint()) ::InvalidateRect(window_, nullptr, FALSE);
	}

	bool TerminalWindow::advanceCursorBlink() {
		if (!config_.cursor.blink) {
			cursor_phase_ = true;
			return false;
		}

		cursor_phase_ = !cursor_phase_;
		renderer_.setCursorVisible(cursor_phase_);
		return true;
	}

	bool animationsAllowed() {
		BOOL allowed = TRUE;
		::SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &allowed, 0);
		return allowed != FALSE;
	}

	// Text that blinks is steady when Windows is told not to animate.
	// With none in sight there is nothing to repaint for.
	bool TerminalWindow::advanceTextBlink() {
		bool in_sight = false;
		for (const PaneNode* leaf : panes().leaves()) {
			if (leaf->pane()->view().showsBlinkingText(leaf->pane()->screen())) in_sight = true;
		}

		const bool shown = !in_sight || !renderer_.blinkingTextShown() || !animationsAllowed();
		if (shown == renderer_.blinkingTextShown()) return false;

		renderer_.setBlinkingTextShown(shown);
		return true;
	}

	// Typing shows a solid cursor for a whole period before it blinks
	// again, rather than one that may vanish on the very next tick. It
	// puts that tick off, so text that blinks must not wait hidden for it.
	// Returns whether something hidden came back, and so needs painting.
	bool TerminalWindow::showCursorSolid() {
		const bool was_hidden = !cursor_phase_ || !renderer_.blinkingTextShown();

		cursor_phase_ = true;
		renderer_.setCursorVisible(true);
		renderer_.setBlinkingTextShown(true);
		::SetTimer(window_, kTimerBlink, kBlinkMs, nullptr);
		return was_hidden;
	}

	// Every pane is asked, with no early exit, so each one notices when
	// its frame began and its limit runs from there.
	bool TerminalWindow::anyPaneHoldingPaint() {
		const unsigned long long now = ::GetTickCount64();
		bool holding = false;
		for (PaneNode* leaf : panes().leaves()) {
			if (leaf->pane()->holdsPaint(now)) holding = true;
		}

		return holding;
	}

	// A program that asked for synchronized output gets its frame painted
	// whole: nothing is drawn until it says the update is over. Should it
	// forget to, the grace timer paints anyway, so a stray sequence can
	// never freeze the window. The timer is armed once and left to run:
	// re-arming it on every read would let a program that never closes
	// its frame keep pushing the paint away. A pane whose frame has drawn
	// nothing since the last paint holds no one back, and neither does
	// one whose frame has stayed open past its limit.
	void TerminalWindow::repaintAfterOutput() {
		if (!anyPaneHoldingPaint()) {
			disarmSyncGrace();
			::InvalidateRect(window_, nullptr, FALSE);
			return;
		}

		if (sync_grace_armed_) return;

		sync_grace_armed_ = true;
		::SetTimer(window_, kTimerSync, kSyncGraceMs, nullptr);
	}

	void TerminalWindow::disarmSyncGrace() {
		if (!sync_grace_armed_) return;

		sync_grace_armed_ = false;
		::KillTimer(window_, kTimerSync);
	}

	bool TerminalWindow::registerClass(std::string& out_error) {
		WNDCLASSEXW description{};
		description.cbSize        = sizeof(description);
		description.style         = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
		description.lpfnWndProc   = &TerminalWindow::windowProc;
		description.hInstance     = ::GetModuleHandleW(nullptr);
		description.hCursor       = ::LoadCursorW(nullptr, IDC_IBEAM);
		description.hIcon         = ::LoadIconW(description.hInstance, MAKEINTRESOURCEW(1));
		description.hIconSm       = description.hIcon;
		description.lpszClassName = drop_down_ ? kDropDownWindowClass : kTerminalWindowClass;

		if (::RegisterClassExW(&description) == 0
			&& ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
			out_error = "RegisterClassEx failed";
			return false;
		}

		return true;
	}

	bool TerminalWindow::createWindow(std::string& out_error) {
		if (drop_down_) window_ = createDropDownWindow();
		else createFramedWindow();

		if (window_ == nullptr) {
			out_error = "CreateWindowEx failed";
			return false;
		}

		applyFrameAppearance();
		if (!drop_down_) restorePlace();
		::DragAcceptFiles(window_, TRUE);
		return true;
	}

	void TerminalWindow::createFramedWindow() {
		const CellMetrics& cell = renderer_.metrics();
		const float pad = 2.0f * static_cast<float>(config_.window.padding);
		RECT client_dips = { 0, 0,
			static_cast<LONG>(cell.width * static_cast<float>(config_.window.columns) + pad),
			static_cast<LONG>(cell.height * static_cast<float>(config_.window.rows) + pad) };

		// A custom frame puts the caption inside the client area, so the
		// window has to be that much taller to leave the grid its rows.
		client_dips.bottom += static_cast<LONG>(statusHeight() + tabBandHeight());
		if (customFrame()) client_dips.bottom += static_cast<LONG>(titleHeight());

		window_ = ::CreateWindowExW(0, kTerminalWindowClass, L"wbsh", WS_OVERLAPPEDWINDOW,
			CW_USEDEFAULT, CW_USEDEFAULT, client_dips.right, client_dips.bottom,
			nullptr, nullptr, ::GetModuleHandleW(nullptr), this);
		if (window_ != nullptr) sizeWindowForDpi(client_dips);
	}

	// The grid's size is worked out in DIPs; the window is sized in the
	// pixels of the monitor it was placed on, which is known only now.
	void TerminalWindow::sizeWindowForDpi(const RECT& client_dips) {
		const UINT dpi = ::GetDpiForWindow(window_);
		const int scale = dpi != 0 ? static_cast<int>(dpi) : USER_DEFAULT_SCREEN_DPI;
		RECT wanted = { 0, 0,
			::MulDiv(client_dips.right, scale, USER_DEFAULT_SCREEN_DPI),
			::MulDiv(client_dips.bottom, scale, USER_DEFAULT_SCREEN_DPI) };
		if (!customFrame()) {
			::AdjustWindowRectExForDpi(&wanted, WS_OVERLAPPEDWINDOW, FALSE, 0,
				static_cast<UINT>(scale));
		}

		::SetWindowPos(window_, nullptr, 0, 0, wanted.right - wanted.left,
			wanted.bottom - wanted.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
	}

	// The border DWM still draws around a custom frame is the one seam
	// left, so it takes the theme's own background and disappears into
	// it. The shadow needs a sliver of frame extended back under the
	// client area, or a window with no caption casts none.
	void TerminalWindow::applyFrameAppearance() {
		const BOOL dark = TRUE;
		::DwmSetWindowAttribute(window_, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));

		const std::uint32_t chrome = config_.palette.background;
		const COLORREF frame = RGB((chrome >> 16) & 0xFF, (chrome >> 8) & 0xFF, chrome & 0xFF);
		::DwmSetWindowAttribute(window_, DWMWA_CAPTION_COLOR, &frame, sizeof(frame));
		::DwmSetWindowAttribute(window_, DWMWA_BORDER_COLOR, &frame, sizeof(frame));

		const DWORD corners = kRoundSmall;
		dwm_rounds_corners_ = SUCCEEDED(::DwmSetWindowAttribute(window_, kCornerPreference,
			&corners, sizeof(corners)));

		if (!customFrame()) return;

		// The sliver of frame that buys a shadow is drawn by DWM in its own
		// colour, and the attribute that would recolour it is Windows 11's
		// too. On Windows 10 that leaves an accent-coloured hairline across
		// the top of a window that has no caption to justify it, so there
		// the frame stays where it is and the cut-out corners stand alone.
		const MARGINS shadow = { 0, 0, dwm_rounds_corners_ ? 1 : 0, 0 };
		::DwmExtendFrameIntoClientArea(window_, &shadow);
		::SetWindowPos(window_, nullptr, 0, 0, 0, 0,
			SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
	}

	bool TerminalWindow::createTarget(std::string& out_error) {
		RECT client{};
		::GetClientRect(window_, &client);

		const D2D1_SIZE_U pixels = D2D1::SizeU(
			static_cast<UINT32>(client.right - client.left),
			static_cast<UINT32>(client.bottom - client.top));

		const HRESULT hr = renderer_.factory()->CreateHwndRenderTarget(
			D2D1::RenderTargetProperties(),
			D2D1::HwndRenderTargetProperties(window_, pixels),
			target_.ReleaseAndGetAddressOf());
		if (FAILED(hr)) {
			out_error = "CreateHwndRenderTarget failed";
			return false;
		}

		applyWindowDpi(::GetDpiForWindow(window_));
		return true;
	}

	// Left to itself the target takes the primary monitor's DPI from when
	// the process started, not the one of the monitor the window is on.
	void TerminalWindow::applyWindowDpi(UINT dpi) {
		dpi_ = dpi != 0 ? dpi : USER_DEFAULT_SCREEN_DPI;
		if (target_) target_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
	}

	LRESULT CALLBACK TerminalWindow::windowProc(HWND window, UINT message, WPARAM wparam,
			LPARAM lparam) {
		if (message == WM_NCCREATE) {
			auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
			::SetWindowLongPtrW(window, GWLP_USERDATA,
				reinterpret_cast<LONG_PTR>(create->lpCreateParams));
			auto* self = static_cast<TerminalWindow*>(create->lpCreateParams);
			self->window_ = window;
		}

		auto* self = reinterpret_cast<TerminalWindow*>(::GetWindowLongPtrW(window, GWLP_USERDATA));
		if (self == nullptr) return ::DefWindowProcW(window, message, wparam, lparam);

		return self->handleMessage(message, wparam, lparam);
	}

	// The right button left to Windows comes back as WM_CONTEXTMENU, which
	// is how the menu opens when no program took the mouse.
	bool TerminalWindow::onMouseMessage(UINT message, WPARAM wparam, LPARAM lparam) {
		switch (message) {
		case WM_MOUSEMOVE:
			onMouseMove(wparam, lparam);
			return true;
		case WM_MOUSEWHEEL:
			onMouseWheel(wparam, lparam);
			return true;
		case WM_MOUSEHWHEEL:
			onMouseTilt(wparam, lparam);
			return true;
		case WM_LBUTTONDBLCLK:
			if (tabStripTakesDoubleClick(lparam)) return true;
			[[fallthrough]];
		case WM_LBUTTONDOWN:
			if (!reportMousePress(MouseButton::kLeft, lparam)) onMouseDown(lparam);
			return true;
		case WM_LBUTTONUP:
			if (!reportMouseRelease(MouseButton::kLeft, lparam)) onMouseUp(lparam);
			return true;
		case WM_MBUTTONDOWN:
		case WM_MBUTTONDBLCLK:
			if (tabStripTakesMiddle(lparam)) return true;
			if (!reportMousePress(MouseButton::kMiddle, lparam)) onMiddleClick(lparam);
			return true;
		case WM_MBUTTONUP:
			reportMouseRelease(MouseButton::kMiddle, lparam);
			return true;
		case WM_RBUTTONDOWN:
		case WM_RBUTTONDBLCLK:
			return reportMousePress(MouseButton::kRight, lparam);
		case WM_RBUTTONUP:
			return reportMouseRelease(MouseButton::kRight, lparam);
		default:
			return false;
		}
	}

	bool TerminalWindow::onKeyMessage(UINT message, WPARAM wparam, LPARAM lparam) {
		switch (message) {
		case WM_CHAR:
		case WM_SYSCHAR:
			onText(static_cast<wchar_t>(wparam));
			return true;
		case WM_KEYDOWN:
		case WM_SYSKEYDOWN:
			return onKeyDown(wparam, lparam);
		case WM_KEYUP:
		case WM_SYSKEYUP:
			return onKeyUp(wparam, lparam);
		default:
			return false;
		}
	}

	// Whatever a message did to the focus, the programs that asked to hear
	// about it are told once it has been handled.
	static bool modifierMessage(UINT message, WPARAM wparam) {
		if (message == WM_SETFOCUS || message == WM_KILLFOCUS) return true;

		const bool key = message == WM_KEYDOWN || message == WM_KEYUP
			|| message == WM_SYSKEYDOWN || message == WM_SYSKEYUP;
		return key && isModifierKey(static_cast<unsigned int>(wparam));
	}

	LRESULT TerminalWindow::handleMessage(UINT message, WPARAM wparam, LPARAM lparam) {
		noteFocusMessage(message);
		const LRESULT result = routeMessage(message, wparam, lparam);
		if (message == WM_DESTROY || message == WM_NCDESTROY) return result;

		syncFocusReports();
		followSearchedPane();
		followCopyMode();
		followTabRename();
		if (modifierMessage(message, wparam)) refreshLinkHover();
		return result;
	}

	LRESULT TerminalWindow::routeMessage(UINT message, WPARAM wparam, LPARAM lparam) {
		LRESULT answer = 0;
		const bool automation = message == WM_GETOBJECT
			&& accessibility_.answerGetObject(this, wparam, lparam, answer);
		if (automation) return answer;

		const bool mouse = message >= WM_MOUSEFIRST && message <= WM_MOUSELAST;
		if (mouse && onMouseMessage(message, wparam, lparam)) return 0;

		const bool key = message >= WM_KEYFIRST && message <= WM_KEYLAST;
		if (key && onKeyMessage(message, wparam, lparam)) return 0;
		if (closeMessageTaken(message, wparam) || hotkeyMessageTaken(message, wparam)) return 0;

		if (handoffMessageTaken(message, lparam, answer)) return answer;

		switch (message) {
		case WM_PAINT:       onPaint(); return 0;
		case WM_SIZE:
			if (wparam != SIZE_MINIMIZED) onResize();
			return 0;
		case WM_IME_STARTCOMPOSITION:
		case WM_IME_COMPOSITION:
			positionImeWindow();
			break;
		case WM_DPICHANGED:  onDpiChanged(wparam, lparam); return 0;
		case WM_DISPLAYCHANGE:
			followDisplayChange();
			break;
		case WM_EXITSIZEMOVE: commitGridSizes(); return 0;
		case WM_SETCURSOR:
			if (LOWORD(lparam) == HTCLIENT && onSetCursor()) return TRUE;
			break;
		case WM_NCCALCSIZE:
			if (customFrame()) return onCalcSize(wparam, lparam);
			break;
		case WM_NCHITTEST:
			if (customFrame()) return onHitTest(lparam);
			break;
		case WM_NCMOUSEMOVE:
		case WM_MOUSELEAVE:
			clearHovers();
			break;
		case WM_ACTIVATE:
			setWindowActive(LOWORD(wparam) != WA_INACTIVE);
			if (LOWORD(wparam) == WA_INACTIVE) dropDownLostFocus();
			break;
		case WM_CAPTURECHANGED: onCaptureLost(); return 0;
		case WM_CONTEXTMENU: onContextMenu(lparam); return 0;
		case WM_DROPFILES:   onDropFiles(wparam); return 0;
		case WM_ERASEBKGND:  return 1;
		case WM_SETTINGCHANGE: followFontSmoothing(); break;
		case WM_TIMER:       onTimer(wparam); return 0;
		case kMessagePtyData: onPtyData(); return 0;
		case kMessageNotice:  onNoticeMessage(lparam); return 0;
		case kMessageReload:  config_stamp_ = 0; reloadConfigIfChanged(); return 0;
		case WM_DESTROY:     onDestroy(); return 0;
		default:
			break;
		}

		return ::DefWindowProcW(window_, message, wparam, lparam);
	}

	void TerminalWindow::onDestroy() {
		accessibility_.disconnect(window_);
		disarmNewWindowHotkey();
		drop_down_key_.release();
		notifier_.hide();
		if (!session_ending_) rememberWindow();
		stopEveryPane();
		::PostQuitMessage(0);
	}

	// Two clicks in the same cell inside the double-click time select a
	// word, three select the line; Windows only tells us about the second.
	int TerminalWindow::clickCountAt(GridPoint point) {
		const DWORD now = ::GetTickCount();
		const bool same_place = point.row == last_click_.row && point.column == last_click_.column;
		const bool in_time = now - last_click_time_ <= ::GetDoubleClickTime();

		click_count_ = (same_place && in_time) ? click_count_ + 1 : 1;
		last_click_ = point;
		last_click_time_ = now;
		return click_count_;
	}

	void TerminalWindow::onMouseDown(LPARAM lparam) {
		endTabRename(true);
		if (titleBarTakesPress(lparam)) return;
		if (tabStripTakesPress(lparam)) return;
		if (beginDividerDrag(lparam)) return;
		if (beginScrollbarDrag(lparam)) return;

		PaneNode* leaf = leafFromMouse(lparam);
		if (leaf == nullptr) return;

		panes().focusOn(leaf);

		const GridPoint point = pointInLeaf(*leaf, lparam);
		if (openLinkAt(*leaf, point)) return;

		pressForSelection(*leaf, point);
	}

	void TerminalWindow::onMouseMove(WPARAM wparam, LPARAM lparam) {
		trackTitleHover(lparam);
		trackScrollbarHover(lparam);
		trackTabHover(lparam);
		refreshLinkHover();

		if (tabStripTakesMotion(wparam, lparam)) return;
		if (reportMouseMotion(wparam, lparam)) return;
		if ((wparam & MK_LBUTTON) == 0) return;
		if (title_bar_.pressed() != TitleButton::None) return;

		if (dragging_ != nullptr) {
			continueDividerDrag(lparam);
			return;
		}

		if (scrolling_ != nullptr) {
			continueScrollbarDrag(lparam);
			return;
		}

		dragSelection();
	}

	void TerminalWindow::onMouseUp(LPARAM lparam) {
		if (titleBarTakesRelease(lparam)) return;
		if (tabStripTakesRelease(lparam)) return;

		const bool was_dragging = dragging_ != nullptr || scrolling_ != nullptr;
		if (::GetCapture() == window_) ::ReleaseCapture();

		if (!was_dragging) releaseSelection();
	}

	// Releasing the capture raises this, and so does losing it to
	// something else mid-drag; either way the drag has to end here or
	// the divider keeps following the pointer and no pty is resized.
	void TerminalWindow::onCaptureLost() {
		forgetMouseReporting();
		disarmSelectTimer();
		endScrollbarDrag();
		endTabDrag();
		if (dragging_ == nullptr) return;

		dragging_ = nullptr;
		commitGridSizes();
		::InvalidateRect(window_, nullptr, FALSE);
	}

	// The Mouse control panel's "lines to scroll"; its "one screen" choice
	// arrives as WHEEL_PAGESCROLL.
	static int wheelLinesPerNotch(int page_lines) {
		UINT lines = kWheelLines;
		if (!::SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0)) return kWheelLines;
		if (lines == WHEEL_PAGESCROLL) return page_lines;
		return static_cast<int>(std::min<UINT>(lines, kMaxWheelLines));
	}

	// The wheel turns the pane under the pointer, not the focused one:
	// reading a pane while another works is the reason for splitting.
	void TerminalWindow::onMouseWheel(WPARAM wparam, LPARAM lparam) {
		POINT where = { GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam) };
		::ScreenToClient(window_, &where);

		const D2D1_POINT_2F point = dipsOf(where);
		if (tabStripTakesWheel(point, GET_WHEEL_DELTA_WPARAM(wparam))) return;

		PaneNode* leaf = panes().leafAt(point.x, point.y);
		Pane& pane = leaf != nullptr ? *leaf->pane() : focused();
		if (&pane != wheel_pane_) wheel_.reset();
		wheel_pane_ = &pane;

		const int delta = GET_WHEEL_DELTA_WPARAM(wparam);
		if (leaf != nullptr && reportWheel(*leaf, point, delta, false)) return;

		const int lines = wheel_.linesFor(delta, wheelLinesPerNotch(pane.screen().rows()));
		if (lines == 0) return;
		if (alternateScrollTakes(pane, lines)) return;

		pane.view().scrollBy(lines, pane.screen());
		settleHistory(pane);
		refreshLinkHover();
		::InvalidateRect(window_, nullptr, FALSE);
	}

	// Ctrl+PageUp / Ctrl+PageDown walk the prompts the shell marked, which
	// is how a long scrollback becomes navigable rather than a wall.
	bool TerminalWindow::jumpToCommand(bool backwards) {
		const int row = focused().view().neighbouringCommandRow(focused().screen(), backwards);
		if (row < 0) return false;

		focused().view().scrollToRow(row, focused().screen());
		return true;
	}

	void TerminalWindow::copyLastCommandOutput() {
		const std::vector<CommandBlock>& blocks = focused().screen().commandBlocks();
		for (auto block = blocks.rbegin(); block != blocks.rend(); ++block) {
			if (!block->finished || block->output_row < 0) continue;

			focused().view().selectBlockOutput(*block, focused().screen());
			copySelection();
			::InvalidateRect(window_, nullptr, FALSE);
			return;
		}
	}

	void TerminalWindow::copySelection() {
		const std::string text = focused().view().selectedText(focused().screen());
		if (text.empty()) return;

		const int needed = ::MultiByteToWideChar(CP_UTF8, 0, text.c_str(),
			static_cast<int>(text.size()), nullptr, 0);
		if (needed <= 0 || !::OpenClipboard(window_)) return;

		::EmptyClipboard();
		const HGLOBAL block = ::GlobalAlloc(GMEM_MOVEABLE,
			(static_cast<std::size_t>(needed) + 1) * sizeof(wchar_t));
		if (block != nullptr) {
			auto* wide = static_cast<wchar_t*>(::GlobalLock(block));
			::MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
				wide, needed);
			wide[needed] = L'\0';
			::GlobalUnlock(block);
			::SetClipboardData(CF_UNICODETEXT, block);
		}

		::CloseClipboard();
	}

	// Scrolling and copying belong to the window, not the shell, so these
	// are taken before the key encoder ever sees them.
	bool TerminalWindow::handleViewShortcut(const KeyPress& press) {
		const int page = std::max(1, focused().screen().rows() - 1);
		if (controlCCopies(press)) return true;
		if (isCopyModeShortcut(press)) {
			copyMode();
			return true;
		}

		if (press.control && !press.shift && press.virtual_key == VK_PRIOR) {
			if (!jumpToCommand(true)) return true;
		} else if (press.control && !press.shift && press.virtual_key == VK_NEXT) {
			if (!jumpToCommand(false)) return true;
		} else if (press.shift && !press.control && press.virtual_key == VK_PRIOR) {
			focused().view().scrollBy(page, focused().screen());
		} else if (press.shift && !press.control && press.virtual_key == VK_NEXT) {
			focused().view().scrollBy(-page, focused().screen());
		} else if (press.shift && press.control && press.virtual_key == VK_UP) {
			focused().view().scrollBy(1, focused().screen());
		} else if (press.shift && press.control && press.virtual_key == VK_DOWN) {
			focused().view().scrollBy(-1, focused().screen());
		} else if (press.control && !press.alt
				&& (press.virtual_key == VK_OEM_PLUS || press.virtual_key == VK_ADD
					|| press.virtual_key == VK_OEM_MINUS || press.virtual_key == VK_SUBTRACT
					|| press.virtual_key == '0')) {
			stepFontSize(press.virtual_key);
			return true;
		} else if (press.control && press.shift && !press.alt && press.virtual_key == 'C') {
			copySelection();
			return true;
		} else if (press.control && press.shift && !press.alt && press.virtual_key == 'O') {
			copyCommandOutput();
			return true;
		} else if (press.control && !press.alt && press.virtual_key == VK_INSERT) {
			copySelection();
			return true;
		} else {
			return false;
		}

		::InvalidateRect(window_, nullptr, FALSE);
		return true;
	}

	// The menu is where customising lives for anyone who does not want to
	// open a config file; every choice is written back to that file so it
	// still applies tomorrow.
	// A caption of our own drops the system menu that comes with a real
	// one, and Move, Size and the keyboard ways to close go with it. Alt+Space
	// is deliberately left alone: readline binds it, and a terminal that
	// swallowed it would be taking a key its shell was already using.
	void TerminalWindow::showSystemMenu(int screen_x, int screen_y) {
		HMENU menu = ::GetSystemMenu(window_, FALSE);
		if (menu == nullptr) return;

		const bool zoomed = ::IsZoomed(window_) != 0;
		const UINT when_zoomed = zoomed ? MF_ENABLED : (MF_DISABLED | MF_GRAYED);
		const UINT when_normal = zoomed ? (MF_DISABLED | MF_GRAYED) : MF_ENABLED;

		::EnableMenuItem(menu, SC_RESTORE, MF_BYCOMMAND | when_zoomed);
		::EnableMenuItem(menu, SC_MOVE, MF_BYCOMMAND | when_normal);
		::EnableMenuItem(menu, SC_SIZE, MF_BYCOMMAND | when_normal);
		::EnableMenuItem(menu, SC_MAXIMIZE, MF_BYCOMMAND | when_normal);
		::EnableMenuItem(menu, SC_MINIMIZE, MF_BYCOMMAND | MF_ENABLED);
		::EnableMenuItem(menu, SC_CLOSE, MF_BYCOMMAND | MF_ENABLED);

		const int command = ::TrackPopupMenu(menu,
			TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY, screen_x, screen_y, 0,
			window_, nullptr);
		if (command == 0) return;

		::PostMessageW(window_, WM_SYSCOMMAND, static_cast<WPARAM>(command), 0);
	}

	bool TerminalWindow::pointIsOnCaption(int screen_x, int screen_y) const {
		if (!customFrame()) return false;

		POINT where = { screen_x, screen_y };
		if (::ScreenToClient(window_, &where) == 0) return false;

		const D2D1_POINT_2F point = dipsOf(where);
		return title_bar_.holdsPoint(point.x, point.y);
	}

	void TerminalWindow::onContextMenu(LPARAM lparam) {
		POINT where = { GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam) };
		if (tabMenuTaken(where.x, where.y)) return;

		if (pointIsOnCaption(where.x, where.y)) {
			showSystemMenu(where.x, where.y);
			return;
		}

		if (where.x == -1 && where.y == -1) {
			RECT client{};
			::GetClientRect(window_, &client);
			where.x = client.right / 2;
			where.y = client.bottom / 2;
			::ClientToScreen(window_, &where);
		}

		MenuLists lists;
		lists.themes = availableThemeNames(themesDirectory(config_path_));
		lists.fonts  = menuFontFamilies(config_, installedMonospaceFamilies());
		lists.full_screen = full_screen_;

		POINT client = where;
		::ScreenToClient(window_, &client);
		PaneNode* leaf = leafFromMouse(MAKELPARAM(client.x, client.y));
		if (leaf != nullptr) panes().focusOn(leaf);
		menu_row_ = leaf == nullptr ? -1 : pointInLeaf(*leaf, MAKELPARAM(client.x, client.y)).row;

		const CommandBlock* block = menuBlock();
		HMENU menu = buildTerminalMenu(config_, lists, focused().view().hasSelection(),
			!focused().screen().commandBlocks().empty(), block != nullptr,
			block != nullptr && !block->command.empty() && focused().screen().atPrompt());
		const int command = ::TrackPopupMenu(menu,
			TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY, where.x, where.y, 0, window_, nullptr);
		::DestroyMenu(menu);

		if (command != 0) runMenuChoice(menuChoiceFor(command, lists));
	}

	static bool choiceChangesFont(const MenuChoice& choice) {
		return choice.action == MenuAction::SetFontSize
			|| choice.action == MenuAction::SetFontFamily;
	}

	void TerminalWindow::runMenuChoice(const MenuChoice& choice) {
		if (choice.action == MenuAction::Copy) {
			copySelection();
			return;
		}

		if (choice.action == MenuAction::Paste) {
			pasteFromClipboard();
			return;
		}

		if (choice.action == MenuAction::OpenConfigFile) {
			openConfigFile();
			return;
		}

		if (choice.action == MenuAction::OpenScriptFile) {
			openScriptFile();
			return;
		}

		if (choice.action == MenuAction::CopyMode) {
			copyMode();
			return;
		}

		if (choice.action == MenuAction::ToggleFullScreen) {
			toggleFullScreen();
			return;
		}

		if (choice.action == MenuAction::OpenThemesFolder) {
			openThemesFolder();
			return;
		}

		if (choice.action == MenuAction::CopyLastOutput) {
			copyLastCommandOutput();
			return;
		}

		if (runBlockChoice(choice)) return;

		if (!applyMenuChoice(choice, themesDirectory(config_path_), config_)) return;

		std::string section;
		std::string key;
		std::string value;
		if (!config_path_.empty() && settingForChoice(choice, config_, section, key, value)) {
			updateConfigValue(config_path_, section, key, value);
			config_stamp_ = scriptedSettingsStamp(config_path_, config_.theme_name);
		}

		applyChangedConfig(choiceChangesFont(choice));
	}

	void TerminalWindow::applyChangedConfig(bool font_changed) {
		std::string error;
		if (font_changed && !renderer_.create(config_, error)) return;

		readEveryTabTheme();
		applyLook();
		renderer_.setCursorVisible(true);
		cursor_phase_ = true;
		applyWindowSettings();
		armSystemTimer();
		onResize();
		::InvalidateRect(window_, nullptr, FALSE);
	}

	void TerminalWindow::openThemesFolder() {
		const std::wstring directory = themesDirectory(config_path_);
		if (!ensureThemesDirectory(directory)) return;

		::ShellExecuteW(window_, L"open", directory.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
	}

	void TerminalWindow::openScriptFile() {
		const std::wstring path = scriptPath(config_path_);
		if (path.empty() || !writeExampleScript(path)) return;

		::ShellExecuteW(window_, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
	}

	void TerminalWindow::openConfigFile() {
		if (config_path_.empty()) return;
		if (configStamp(config_path_) == 0) writeDefaultConfig(config_path_);

		::ShellExecuteW(window_, L"open", config_path_.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
	}

	void TerminalWindow::stepFontSize(unsigned int virtual_key) {
		if (virtual_key == '0') {
			applyFontSize(kDefaultFontSize);
			return;
		}

		const bool smaller = virtual_key == VK_OEM_MINUS || virtual_key == VK_SUBTRACT;
		applyFontSize(config_.font.size + (smaller ? -1.0f : 1.0f));
	}

	void TerminalWindow::applyFontSize(float size) {
		const float clamped = std::min(std::max(size, 6.0f), 48.0f);
		if (clamped == config_.font.size) return;

		config_.font.size = clamped;
		if (!config_path_.empty()) {
			updateConfigValue(config_path_, "font", "size",
				std::to_string(static_cast<int>(config_.font.size)));
			config_stamp_ = scriptedSettingsStamp(config_path_, config_.theme_name);
		}

		applyChangedConfig(true);
	}

	void TerminalWindow::onPaint() {
		PAINTSTRUCT paint{};
		::BeginPaint(window_, &paint);

		if (target_) {
			target_->BeginDraw();
			paintPanes();
			if (target_->EndDraw() == D2DERR_RECREATE_TARGET) {
				std::string ignored;
				createTarget(ignored);
			}
		}

		::EndPaint(window_, &paint);
	}

	// A minimised window reports a client area of nothing, and laying
	// panes out into nothing collapses every grid to a single cell --
	// which the commit would then hand to the shells, reflowing them to
	// one column behind a window nobody can see.
	//
	// The paint happens here and now rather than on the next WM_PAINT:
	// between the two the new area would show whatever was there before,
	// which during a drag is a flicker at every edge being pulled.
	void TerminalWindow::onResize() {
		if (!target_) return;

		RECT client{};
		::GetClientRect(window_, &client);
		if (client.right <= client.left || client.bottom <= client.top) return;

		target_->Resize(D2D1::SizeU(
			static_cast<UINT32>(client.right - client.left),
			static_cast<UINT32>(client.bottom - client.top)));

		applyCornerRegion();
		layoutPanes();
		scheduleGridCommit();
		::RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
	}

	void TerminalWindow::onDpiChanged(WPARAM wparam, LPARAM lparam) {
		applyWindowDpi(LOWORD(wparam));
		if (full_screen_) {
			coverMonitor();
			onResize();
			return;
		}

		const RECT* suggested = reinterpret_cast<const RECT*>(lparam);
		::SetWindowPos(window_, nullptr, suggested->left, suggested->top,
			suggested->right - suggested->left, suggested->bottom - suggested->top,
			SWP_NOZORDER | SWP_NOACTIVATE);
	}

	// A tab in the background only repaints the window when its name
	// changed; its grid waits until it is shown.
	void TerminalWindow::onPtyData() {
		if (drainEveryPane()) {
			syncTitle();
			refreshLinkHover();
			countAfterOutput();
			repaintAfterOutput();
			accessibility_.textChanged();
		} else if (tabNamesChanged()) {
			::InvalidateRect(window_, nullptr, FALSE);
		}

		syncTaskbarProgress();
		closeExitedPanes();
	}

	// Every pane is read, shown or not, so a busy tab in the background
	// never stalls its shell. Returns whether the shown tab changed.
	bool TerminalWindow::drainEveryPane() {
		bool shown_changed = false;

		for (std::size_t index = 0; index < tabs_.count(); ++index) {
			for (PaneNode* leaf : tabs_.at(index).panes.leaves()) {
				if (!leaf->pane()->session().drainOutput()) continue;

				leaf->pane()->view().followOutput(leaf->pane()->screen());
				reactToNews(index, *leaf->pane());
				if (index == tabs_.activeIndex()) shown_changed = true;
			}
		}

		return shown_changed;
	}

	// A tab whose last pane ended goes with it, and the window goes with
	// its last tab, still holding it so the session file can name it.
	void TerminalWindow::closeExitedPanes() {
		bool closed = false;

		for (std::size_t index = tabs_.count(); index-- > 0;) {
			bool emptied = false;
			if (!closeExitedPanesIn(tabs_.at(index), emptied)) continue;

			closed = true;
			if (!emptied) continue;

			if (tabs_.count() == 1) {
				::DestroyWindow(window_);
				return;
			}

			discardTab(index);
		}

		if (closed) showActiveTab();
	}

	// Collected first and closed after, because closing a pane destroys
	// the node the loop would otherwise still be standing on.
	bool TerminalWindow::closeExitedPanesIn(Tab& tab, bool& out_emptied) {
		out_emptied = false;

		std::vector<PaneNode*> finished;
		for (PaneNode* leaf : tab.panes.leaves()) {
			if (!leaf->pane()->session().childRunning()) finished.push_back(leaf);
		}

		for (PaneNode* leaf : finished) {
			leaf->pane()->session().drainOutput();

			const Screen* screen = &leaf->pane()->screen();
			if (tab.panes.close(leaf)) {
				renderer_.forgetGrid(screen);
				continue;
			}

			out_emptied = true;
		}

		return !finished.empty();
	}

	void TerminalWindow::syncTitle() {
		const std::string& directory = focused().screen().workingDirectory();
		std::string title = directory.empty()
			? focused().screen().title()
			: directory;
		if (title.empty()) title = "wbsh";

		title_scripted_ = script_.title(title, directory, title);

		const int needed = ::MultiByteToWideChar(CP_UTF8, 0, title.c_str(),
			static_cast<int>(title.size()), nullptr, 0);
		if (needed <= 0) return;

		std::wstring wide(static_cast<std::size_t>(needed), L'\0');
		::MultiByteToWideChar(CP_UTF8, 0, title.c_str(), static_cast<int>(title.size()),
			wide.data(), needed);
		const std::size_t count = panes().leaves().size();
		if (count > 1) wide += L"  [" + std::to_wstring(count) + L" panes]";
		if (wide == shown_title_) return;

		shown_title_ = wide;
		::SetWindowTextW(window_, wide.c_str());
		if (customFrame()) ::InvalidateRect(window_, nullptr, FALSE);
	}

	KeyModes TerminalWindow::currentModes() const {
		KeyModes modes;
		modes.application_cursor = focused().screen().applicationCursorKeys();
		modes.bracketed_paste    = focused().screen().bracketedPaste();
		return modes;
	}

	void TerminalWindow::onText(wchar_t unit) {
		if (swallow_next_char_) {
			swallow_next_char_ = false;
			return;
		}

		if (pending_key_waiting_ || win32InputTakesKeys()) {
			sendWin32Character(unit);
			return;
		}

		char32_t character = 0;
		if (surrogates_.take(unit, character)) onCharacter(character);
	}

	// Alt-held characters arrive as WM_SYSCHAR and go out ESC-prefixed,
	// which is how a terminal spells Meta. A character AltGr produced is
	// the layout's own and goes out as it is.
	void TerminalWindow::onCharacter(char32_t character) {
		const bool shortcut = keyIsDown(VK_MENU) && !altGrIsDown();
		if (tab_rename_.active()) {
			if (!shortcut) typeIntoTabName(std::u32string(1, character));
			return;
		}

		if (boxOpen()) {
			typeIntoBox(character);
			return;
		}

		if (copy_mode_.active()) {
			if (!shortcut) takeCopyStep(copy_mode_.typeCharacter(character,
				focused().screen(), focused().view()));
			return;
		}

		if (paneCharacterTaken(character)) return;

		std::string bytes;
		appendUtf8(bytes, character);

		if (shortcut) bytes.insert(bytes.begin(), '\x1b');
		sendBytes(bytes.data(), bytes.size());
	}

	// The shell is blocked waiting for a line, so every answer ends with a
	// carriage return; an empty one means the user backed out.
	void TerminalWindow::answerPick(const std::string& choice) {
		focused().picker().cancel();

		const std::string reply = choice + "\r";
		focused().session().writeInput(reply.data(), reply.size());
		::InvalidateRect(window_, nullptr, FALSE);
	}

	bool TerminalWindow::pickerTakesKey(BoxKey key) {
		Picker& picker = focused().picker();

		switch (key) {
		case BoxKey::Confirm:  answerPick(picker.chosen()); return true;
		case BoxKey::Dismiss:  answerPick(std::string()); return true;
		case BoxKey::Up:       picker.moveSelection(-1); return true;
		case BoxKey::Down:     picker.moveSelection(1); return true;
		case BoxKey::PageUp:   picker.moveSelection(-10); return true;
		case BoxKey::PageDown: picker.moveSelection(10); return true;
		case BoxKey::Erase:    picker.backspace(); return true;
		case BoxKey::Paste:    pasteFromClipboard(); return true;
		default:               return false;
		}
	}

	// AltGr held, the layout may or may not have a character for the key.
	// Where it has one, that is what the key types -- unless the config
	// says the right Alt is Meta everywhere. Where it has none Windows
	// sends no character at all, so the key would otherwise vanish; it
	// goes out as Alt plus whatever the key says on its own.
	bool TerminalWindow::rightAltTakesKey(const KeyPress& press) {
		if (!altGrIsDown() || !mayCarryCharacter(press.virtual_key)) return false;

		const std::wstring typed = layoutTextFor(press.virtual_key, true);
		const bool acts_as_altgr = config_.keyboard.right_alt == RightAltRole::AltGr;
		if (acts_as_altgr && !typed.empty()) return false;

		const std::wstring plain = layoutTextFor(press.virtual_key, false);
		if (plain.empty()) return false;

		const std::string bytes = "\x1b" + narrowUtf16(plain);
		sendBytes(bytes.data(), bytes.size());
		swallow_next_char_ = !typed.empty();
		return true;
	}

	// What AltGr typed is text, so its Ctrl and Alt are not the program's to
	// see; where it typed nothing it is Alt, as rightAltTakesKey has it.
	KeyPress TerminalWindow::withoutAltGr(const KeyPress& press, bool& out_typed) const {
		out_typed = true;
		if (!press.control || !press.alt) return press;

		const bool right = altGrIsDown();
		const bool meta = right && config_.keyboard.right_alt != RightAltRole::AltGr;
		const std::wstring typed = layoutTextFor(press.virtual_key, true);

		KeyPress bare = press;
		if (!meta && !typed.empty() && typed[0] >= L' ' && typed[0] != L'\x7f') {
			bare.control = false;
			bare.alt     = false;
			return bare;
		}

		if (!right || !mayCarryCharacter(press.virtual_key)) return press;

		out_typed    = false;
		bare.control = false;
		return bare;
	}

	// Enter finds the previous match, Shift+Enter the next. Escape stops
	// a search still running, and closes the box when none is.
	bool TerminalWindow::searchTakesKey(BoxKey key, bool shift) {
		switch (key) {
		case BoxKey::Confirm:
			runSearch(!shift);
			return true;
		case BoxKey::Dismiss:
			if (search_.searching()) search_.cancel();
			else search_.close();
			return true;
		case BoxKey::Erase:
			search_.backspace();
			searchTyped();
			return true;
		case BoxKey::ToggleCase:
			search_.toggleCase();
			searchTyped();
			return true;
		case BoxKey::ToggleRegex:
			search_.toggleRegex();
			searchTyped();
			return true;
		case BoxKey::Paste:
			pasteFromClipboard();
			return true;
		default:
			return false;
		}
	}

	bool TerminalWindow::boxOpen() const {
		return focused().picker().active() || search_.active();
	}

	void TerminalWindow::openSearchBox() {
		prefix_pending_ = false;
		endCopyMode();
		search_.open();
		search_pane_ = nullptr;
		::InvalidateRect(window_, nullptr, FALSE);
	}

	// With a box open no key reaches the shell. The window's own keys, to
	// change tabs, scroll, copy or resize the text, still work around it.
	bool TerminalWindow::boxTakesKey(const KeyPress& press) {
		const BoxKey key = boxKeyFor(press);
		if (key == BoxKey::System) return false;

		swallow_next_char_ = key != BoxKey::Text && alsoProducesCharacter(press);

		const bool used = focused().picker().active()
			? pickerTakesKey(key)
			: searchTakesKey(key, press.shift);
		if (!used && !tabKeyTaken(press)) handleViewShortcut(press);

		::InvalidateRect(window_, nullptr, FALSE);
		return true;
	}

	// Alt and a letter is a shortcut, not that letter.
	void TerminalWindow::typeIntoBox(char32_t character) {
		if (keyIsDown(VK_MENU) && !altGrIsDown()) return;

		if (focused().picker().active()) {
			focused().picker().typeCharacter(character);
		} else {
			search_.typeCharacter(character);
			searchTyped();
		}

		::InvalidateRect(window_, nullptr, FALSE);
	}

	void TerminalWindow::pasteIntoBox(const std::string& text) {
		const std::u32string line = pastedLine(text);
		if (focused().picker().active()) {
			focused().picker().typeText(line);
		} else {
			search_.typeText(line);
			searchTyped();
		}

		::InvalidateRect(window_, nullptr, FALSE);
	}

	void TerminalWindow::runSearch(bool backwards) {
		search_pane_ = &focused();
		search_.start(focused().screen(), focused().view(), backwards);
		continueSearch();
	}

	// The query changed: what the last one found is let go of, and the
	// view stays where it is until there is something to show.
	void TerminalWindow::searchTyped() {
		search_pane_ = &focused();
		focused().view().clearSelection();
		search_.startTyped(focused().screen(), focused().view());
		continueSearch();
	}

	// The count belongs to one pane. The box moves to another when that
	// one is clicked, and to the first as it opens.
	void TerminalWindow::followSearchedPane() {
		if (!search_.active() || panes().focused() == nullptr) return;
		if (search_pane_ == &focused()) return;

		search_pane_ = &focused();
		search_.changeScreen();
		armSearchTimer();
	}

	// Setting a timer again starts its wait over, so output arriving faster
	// than it ticks would keep it from ever ticking.
	void TerminalWindow::armSearchTimer() {
		if (search_timer_armed_) return;

		search_timer_armed_ = true;
		::SetTimer(window_, kTimerSearch, kSearchGapMs, nullptr);
	}

	void TerminalWindow::countAfterOutput() {
		if (!search_.active()) return;

		search_.noteOutput();
		armSearchTimer();
	}

	// The search runs a slice per timer tick. WM_TIMER is the message the
	// queue hands out last, so keys and paints get through between slices.
	void TerminalWindow::continueSearch() {
		if (search_.searching()) searchOn();
		else if (search_.counting()) search_.countOn(focused().screen(), kSearchSlice);

		if (search_.searching() || search_.counting()) {
			armSearchTimer();
		} else {
			::KillTimer(window_, kTimerSearch);
			search_timer_armed_ = false;
			settleHistory(focused());
		}

		::InvalidateRect(window_, nullptr, FALSE);
	}

	void TerminalWindow::searchOn() {
		if (search_pane_ != &focused()) {
			search_.cancel();
			return;
		}

		Pane& pane = focused();
		SearchHit hit;
		const SearchStep result = search_.step(pane.screen(), pane.view(), kSearchSlice, hit);
		if (result == SearchStep::kFound) showSearchHit(pane, hit);
	}

	void TerminalWindow::showSearchHit(Pane& pane, const SearchHit& hit) {
		pane.view().reveal(hit.row, hit.end_row, pane.screen());
		pane.view().beginSelection({ hit.row, hit.column });
		pane.view().extendSelection({ hit.end_row, hit.end_column });
		pane.view().endSelection();
	}

	// A view back at rest has no use for history read from disk.
	void TerminalWindow::settleHistory(Pane& pane) {
		if (pane.view().scrollOffset() <= pane.view().restOffset(pane.screen())) {
			pane.screen().releaseColdHistory();
		}
	}

	bool TerminalWindow::onKeyDown(WPARAM key, LPARAM lparam) {
		flushPendingKey();
		const KeyPress press = currentKeyPress(key, lparam);
		swallow_next_char_ = false;

		if (tab_rename_.active()) {
			const bool taken = tabRenameTakesKey(press);
			swallow_next_char_ = taken && alsoProducesCharacter(press);
			return taken;
		}

		if (isSearchShortcut(press) && !focused().picker().active()) {
			openSearchBox();
			swallow_next_char_ = true;
			return true;
		}

		if (copy_mode_.active()) {
			const bool taken = copyModeTakesKey(press);
			swallow_next_char_ = taken && alsoProducesCharacter(press);
			return taken;
		}

		if (boxOpen()) return boxTakesKey(press);
		if (scriptKeyTaken(press)) return true;
		if (paneKeyTaken(press)) return true;
		if (fullScreenKeyTaken(press)) return true;

		if (tabKeyTaken(press)) {
			swallow_next_char_ = alsoProducesCharacter(press);
			return true;
		}

		if (!kittyTakesKeys() && rightAltTakesKey(press)) return true;

		if (handleViewShortcut(press)) {
			swallow_next_char_ = alsoProducesCharacter(press);
			return true;
		}

		if (isPasteKey(press)) {
			pasteFromClipboard();
			swallow_next_char_ = alsoProducesCharacter(press);
			return true;
		}

		return sendKeyToProgram(press, lparam);
	}

	bool TerminalWindow::sendKeyToProgram(const KeyPress& press, LPARAM lparam) {
		const bool closes_window = press.virtual_key == VK_F4 && press.alt && !press.control;
		if (closes_window && (kittyTakesKeys() || win32InputTakesKeys())) return false;

		if (kittyTakesKeys()) {
			sendKittyKeyDown(press, lparam);
			return true;
		}

		if (win32InputTakesKeys()) return sendWin32KeyDown(press, lparam);

		const std::string bytes = encodeKeyPress(press, currentModes());
		if (bytes.empty()) return false;

		sendBytes(bytes.data(), bytes.size());
		swallow_next_char_ = alsoProducesCharacter(press);
		return true;
	}

	static bool clipboardHoldsImage() {
		return ::IsClipboardFormatAvailable(CF_DIB) != 0;
	}

	// A picture is the program's to fetch, not the terminal's to type.
	// Claude Code on Windows reads the clipboard itself when it sees Alt+V,
	// Windows Terminal having kept Ctrl+V for its own paste; so with no
	// text to paste and a picture waiting, a paste is spelled as that key.
	void TerminalWindow::pasteFromClipboard() {
		const std::string text = clipboardText();
		if (tab_rename_.active()) {
			typeIntoTabName(pastedLine(text));
			return;
		}

		if (boxOpen()) {
			pasteIntoBox(text);
			return;
		}

		if (text.empty()) {
			if (clipboardHoldsImage()) sendBytes(kImagePasteKey.data(), kImagePasteKey.size());
			return;
		}

		const std::string bytes = encodePaste(text, currentModes());
		sendBytes(bytes.data(), bytes.size());
	}

	static std::vector<std::string> droppedPaths(HDROP drop) {
		std::vector<std::string> paths;
		const UINT count = ::DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);

		for (UINT i = 0; i < count; ++i) {
			const UINT length = ::DragQueryFileW(drop, i, nullptr, 0);
			std::wstring path(static_cast<std::size_t>(length) + 1, L'\0');
			::DragQueryFileW(drop, i, path.data(), length + 1);
			path.resize(length);
			paths.push_back(narrowUtf16(path));
		}

		return paths;
	}

	void TerminalWindow::onDropFiles(WPARAM wparam) {
		auto* drop = reinterpret_cast<HDROP>(wparam);
		POINT where{};
		::DragQueryPoint(drop, &where);
		const std::vector<std::string> paths = droppedPaths(drop);
		::DragFinish(drop);

		PaneNode* leaf = leafFromMouse(MAKELPARAM(where.x, where.y));
		if (leaf != nullptr) panes().focusOn(leaf);

		const std::string bytes = encodePaste(joinDroppedPaths(paths), currentModes());
		sendBytes(bytes.data(), bytes.size());
	}

	// Painting when nothing here changed would cost the shell's answer a
	// whole refresh of the screen: its frame waits for the one before it.
	void TerminalWindow::sendBytes(const char* data, std::size_t length) {
		if (length == 0) return;

		endCopyMode();
		const bool view_changed = focused().view().returnToTyping(focused().screen());
		focused().screen().releaseColdHistory();
		const bool cursor_changed = showCursorSolid();
		if (view_changed || cursor_changed) ::InvalidateRect(window_, nullptr, FALSE);

		focused().session().writeInput(data, length);
	}

	int TerminalWindow::runMessageLoop() {
		MSG message{};
		while (::GetMessageW(&message, nullptr, 0, 0) > 0) {
			::TranslateMessage(&message);
			::DispatchMessageW(&message);
		}

		return static_cast<int>(message.wParam);
	}

	void TerminalWindow::loadScript() {
		script_.load(scriptPath(config_path_), config_path_, config_);
		config_stamp_ = scriptedSettingsStamp(config_path_, config_.theme_name);
		script_started_ = ::GetTickCount64();
		palette_scripted_ = false;
	}

	// The frame clock only runs while a script is listening for it; a
	// terminal with no animation must not wake thirty times a second.
	void TerminalWindow::armScriptTimer() {
		if (script_.handles(ScriptEvent::Tick)) {
			::SetTimer(window_, kTimerScript, kScriptTickMs, nullptr);
			return;
		}

		::KillTimer(window_, kTimerScript);
		showBasePalette();
	}

	void TerminalWindow::showBasePalette() {
		if (!palette_scripted_) return;

		palette_scripted_ = false;
		applyLook();
		::InvalidateRect(window_, nullptr, FALSE);
	}

	// A frame that answers nothing hands the theme back; one that answers
	// the same colours as last time costs no repaint. The title is asked
	// for again each frame so a title handler can animate too. A failing handler
	// stops the clock rather than logging the same error thirty times a
	// second; the status bar shows it either way.
	void TerminalWindow::onScriptTick() {
		const double seconds =
			static_cast<double>(::GetTickCount64() - script_started_) / 1000.0;

		Palette frame;
		const bool painted = script_.tick(seconds, basePalette(), frame);
		syncTitle();
		if (!painted) {
			if (!script_.lastError().empty()) ::KillTimer(window_, kTimerScript);
			showBasePalette();
			return;
		}

		if (palette_scripted_ && samePalette(frame, shown_palette_)) return;

		shown_palette_ = frame;
		palette_scripted_ = true;

		Config shown = config_;
		shown.palette = frame;
		renderer_.applyConfig(shown);
		if (!anyPaneHoldingPaint()) ::InvalidateRect(window_, nullptr, FALSE);
	}

	// wbsh runs WBSH_INIT_COMMAND once its interactive session is up, which
	// is the only way to get output into a console conhost owns: ask the
	// shell to print it rather than drawing over its screen.
	void TerminalWindow::announceStartupFetch() const {
		wchar_t path[MAX_PATH] = {};
		const DWORD length = ::GetModuleFileNameW(nullptr, path, MAX_PATH);
		if (length == 0) return;

		std::wstring command = L"\"" + std::wstring(path, length) + L"\" --fetch";
		if (!config_path_.empty()) command += L" --config \"" + config_path_ + L"\"";
		::SetEnvironmentVariableW(L"WBSH_INIT_COMMAND", command.c_str());
	}

	// A binding runs before the terminal's own shortcuts and before the
	// shell hears the key, so a script can take any of them over.
	bool TerminalWindow::scriptKeyTaken(const KeyPress& press) {
		binding_repeats_ = press.repeat;
		const bool taken = script_.runBinding(press, *this);
		binding_repeats_ = false;
		if (!taken) return false;

		swallow_next_char_ = alsoProducesCharacter(press);
		::InvalidateRect(window_, nullptr, FALSE);
		return true;
	}

	void TerminalWindow::newWindow() {
		openAnotherWindow();
	}

	void TerminalWindow::copySelected() {
		copySelection();
	}

	void TerminalWindow::pasteClipboard() {
		pasteFromClipboard();
	}

	void TerminalWindow::copyLastOutput() {
		copyLastCommandOutput();
	}

	// The command the menu was opened on, looked up again by its row:
	// output that arrived while the menu was open may have moved the list.
	const CommandBlock* TerminalWindow::menuBlock() const {
		if (menu_row_ < 0) return nullptr;

		const CommandBlock* block = focused().screen().blockAt(menu_row_);
		return block != nullptr && block->output_row >= 0 ? block : nullptr;
	}

	bool TerminalWindow::runBlockChoice(const MenuChoice& choice) {
		const bool for_block = choice.action == MenuAction::CopyBlockOutput
			|| choice.action == MenuAction::SelectBlockOutput
			|| choice.action == MenuAction::RerunBlock;
		if (!for_block) return false;

		const CommandBlock* block = menuBlock();
		if (block == nullptr) return true;

		const CommandBlock copy = *block;
		if (choice.action == MenuAction::CopyBlockOutput) copyBlockOutput(copy);
		if (choice.action == MenuAction::SelectBlockOutput) selectBlock(copy);
		if (choice.action == MenuAction::RerunBlock) rerunBlock(copy);
		return true;
	}

	void TerminalWindow::sendText(const std::string& text) {
		sendBytes(text.data(), text.size());
	}

	void TerminalWindow::scrollLines(int lines) {
		focused().view().scrollBy(lines, focused().screen());
	}

	void TerminalWindow::fontSizeStep(int delta) {
		applyFontSize(config_.font.size + static_cast<float>(delta));
	}

	void TerminalWindow::fontSizeReset() {
		applyFontSize(kDefaultFontSize);
	}

	bool TerminalWindow::setTheme(const std::string& name) {
		Palette palette;
		if (!findTheme(themesDirectory(config_path_), name, palette)) return false;

		MenuChoice choice;
		choice.action = MenuAction::SetTheme;
		choice.text   = name;
		runMenuChoice(choice);
		return true;
	}

	void TerminalWindow::openSearch() {
		openSearchBox();
	}

	void TerminalWindow::jumpCommand(bool backwards) {
		jumpToCommand(backwards);
	}

	void TerminalWindow::splitPane(SplitAxis axis) {
		splitFocused(axis);
	}

	void TerminalWindow::closePane() {
		if (!binding_repeats_) closeFocused();
	}

	void TerminalWindow::zoomPane() {
		toggleZoom();
	}

	void TerminalWindow::movePane(PaneMove move) {
		switch (move) {
		case PaneMove::Left:  focusNeighbour(PaneDirection::Left); return;
		case PaneMove::Right: focusNeighbour(PaneDirection::Right); return;
		case PaneMove::Up:    focusNeighbour(PaneDirection::Up); return;
		case PaneMove::Down:  focusNeighbour(PaneDirection::Down); return;
		case PaneMove::Next:
		default:              focusNextPane(); return;
		}
	}

	// The binding asking for this is still running inside the Lua state a
	// reload would close, so the reload waits for the next message.
	void TerminalWindow::reloadSettings() {
		::PostMessageW(window_, kMessageReload, 0, 0);
	}

	void TerminalWindow::newTab() {
		openNewTab();
	}

	void TerminalWindow::duplicateTab() {
		openDuplicateTab(tabs_.activeIndex());
	}

	void TerminalWindow::closeTab() {
		if (!binding_repeats_) closeTabs(CloseScope::Tab, tabs_.activeIndex());
	}

	void TerminalWindow::cycleTab(int delta) {
		stepTab(delta);
	}

	void TerminalWindow::selectTab(int index) {
		if (index >= 0) activateTab(static_cast<std::size_t>(index));
	}

	void TerminalWindow::moveTab(int delta) {
		shiftTab(delta);
	}

} /* namespace wbshterm */
