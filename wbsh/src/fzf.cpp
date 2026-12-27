/**
 * @file fzf.cpp
 * @brief `fzf` — interactive fuzzy line picker, in the spirit of
 *        junegunn/fzf. Reads candidate lines from stdin (or, when stdin
 *        is a tty, walks the current directory), lets the user narrow
 *        them with an incremental fuzzy query, and prints the picked
 *        line to stdout.
 */

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  define NOMINMAX
#  include <windows.h>

#  include <io.h>
#  include <shellapi.h>
#  pragma comment(lib, "shell32.lib")
#endif /* _WIN32 */

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "consolekeys.h"
#include "coreutils_internal.h"
#include "commandio.h"
#include "executor.h"
#include "fuzzymatch.h"
#include "fzf_match.h"
#include "fzf_options.h"
#include "numparse.h"
#include "pathconv.h"
#include "termreq.h"
#include "textcells.h"

namespace wbsh {

	namespace fs = std::filesystem;

	static bool stdinIsTty() {
#ifdef _WIN32
		return _isatty(_fileno(cmdIn())) != 0;
#else
		return false;
#endif
	}

	// As fzf's own walker: version-control and dependency trees are not
	// worth offering, and descending into them can take minutes.
	static bool skippedByWalk(const fs::path& name) {
		return name == ".git" || name == "node_modules";
	}

	// `take` gets each entry under `dir` as a forward-slashed relative
	// path, and stops the walk by returning false.
	static void walkTree(const fs::path& dir, const std::function<bool(std::string)>& take) {
		std::error_code ec;
		fs::recursive_directory_iterator it(dir,
			fs::directory_options::skip_permission_denied, ec);
		if (ec) return;

		for (auto cur = it; cur != fs::recursive_directory_iterator(); cur.increment(ec)) {
			if (ec) break;
			if (skippedByWalk(cur->path().filename())) {
				cur.disable_recursion_pending();
				continue;
			}

			std::string rel = pathToUtf8(cur->path().lexically_relative(dir));
			std::replace(rel.begin(), rel.end(), '\\', '/');
			if (!take(std::move(rel))) return;
		}
	}

	// Colours and other control sequences: ESC [ ... letter, ESC ] ... BEL.
	static std::string withoutSequences(const std::string& text) {
		std::string out;
		for (std::size_t i = 0; i < text.size(); ++i) {
			if (text[i] != '\x1b' || i + 1 >= text.size()) {
				out.push_back(text[i]);
				continue;
			}

			const bool command = text[++i] == ']';
			if (!command && text[i] != '[') continue;

			while (++i < text.size()) {
				const char letter = text[i];
				const bool ends = command ? letter == '\a' || letter == '\\'
					: letter >= '@' && letter <= '~';
				if (ends) break;
			}
		}

		return out;
	}

	static std::string cleanedCandidate(std::string line, const FzfOptions& options) {
		if (!options.read_zero && !line.empty() && line.back() == '\r') line.pop_back();

		return options.ansi ? withoutSequences(line) : line;
	}

	static std::vector<std::string> readCandidates(const FzfOptions& options) {
		std::vector<std::string> lines;
		const char terminator = options.read_zero ? '\0' : '\n';
		std::string line;
		bool more = true;
		while (more) {
			line.clear();
			more = appendRecord(cmdIn(), terminator, line);
			if (more || !line.empty()) lines.push_back(cleanedCandidate(line, options));
		}

		return lines;
	}

	static std::vector<std::string> collectCandidates(const FzfOptions& options) {
		if (!stdinIsTty()) return readCandidates(options);

		std::vector<std::string> lines;
		walkTree(fs::current_path(), [&lines](std::string entry) {
			lines.push_back(std::move(entry));
			return !commandInterrupted();
		});
		return lines;
	}

	static bool ranksBefore(const FzfMatch& left, const FzfMatch& right, bool tac) {
		if (left.rank != right.rank) return left.rank < right.rank;

		return tac ? left.index > right.index : left.index < right.index;
	}

	static void sortMatches(std::vector<FzfMatch>& matches, const FzfOptions& options) {
		const bool tac = options.tac;
		if (options.sort) {
			std::sort(matches.begin(), matches.end(), [tac](const auto& left, const auto& right) {
				return ranksBefore(left, right, tac);
			});
			return;
		}

		std::sort(matches.begin(), matches.end(), [tac](const auto& left, const auto& right) {
			return tac ? left.index > right.index : left.index < right.index;
		});
	}

	static void addMatch(FzfQuery& query, const std::vector<std::string>& candidates,
	                     std::size_t index, std::vector<FzfMatch>& matches) {
		FzfMatch match;
		match.index = index;
		if (query.matches(candidates[index], match)) matches.push_back(std::move(match));
	}

	// The first lines of the input stay above the list and are never picked.
	static void moveHeaderLines(std::vector<std::string>& candidates, FzfOptions& options) {
		const std::size_t count = std::min(options.header_lines, candidates.size());
		const auto end = candidates.begin() + static_cast<std::ptrdiff_t>(count);
		options.header.insert(options.header.end(), candidates.begin(), end);
		candidates.erase(candidates.begin(), end);
	}

	static int printPicks(const std::vector<std::string>& picks, const FzfOptions& options) {
		const char terminator = options.print_zero ? '\0' : '\n';
		std::string out;
		if (options.print_query) out += options.query + terminator;
		for (const std::string& pick : picks) out += pick + terminator;

		std::fwrite(out.data(), 1, out.size(), cmdOut());
		return picks.empty() ? 1 : 0;
	}

	static std::vector<std::string> filtered(const std::vector<std::string>& candidates,
	                                         const FzfOptions& options) {
		FzfQuery query(options.query, options.search);
		std::vector<FzfMatch> matches;
		for (std::size_t i = 0; i < candidates.size() && !commandInterrupted(); ++i) {
			addMatch(query, candidates, i, matches);
		}

		sortMatches(matches, options);
		std::vector<std::string> picks;
		for (const FzfMatch& match : matches) picks.push_back(candidates[match.index]);
		return picks;
	}

	static int filterCandidates(FzfOptions& options) {
		std::vector<std::string> candidates = collectCandidates(options);
		moveHeaderLines(candidates, options);
		return printPicks(filtered(candidates, options), options);
	}

	// The directory walk runs beside the picker, which shows and filters
	// what has been found so far.
	struct CandidateFeed {
		std::mutex lock;
		std::vector<std::string> pending;
		std::atomic<bool> done{ false };
		std::atomic<bool> stop{ false };
		std::thread worker;
	};

	static bool feedEntry(CandidateFeed& feed, std::string entry) {
		if (feed.stop.load()) return false;

		std::lock_guard<std::mutex> guard(feed.lock);
		feed.pending.push_back(std::move(entry));
		return true;
	}

	static void startTreeWalk(CandidateFeed& feed, const fs::path& dir) {
		feed.worker = std::thread([&feed, dir] {
			walkTree(dir, [&feed](std::string entry) { return feedEntry(feed, std::move(entry)); });
			feed.done.store(true);
		});
	}

	static void stopTreeWalk(CandidateFeed& feed) {
		feed.stop.store(true);
		if (feed.worker.joinable()) feed.worker.join();
	}

	static std::vector<std::string> takeFedEntries(CandidateFeed& feed) {
		std::vector<std::string> fresh;
		std::lock_guard<std::mutex> guard(feed.lock);
		fresh.swap(feed.pending);
		return fresh;
	}

#ifdef _WIN32

	static const std::size_t kMaxRows = 15;
	static const std::size_t kDefaultColumns = 80;
	static const DWORD kFeedPollMs = 100;
	static const char* const kSelectedStyle = "\x1b[7m";
	static const char* const kResetStyle = "\x1b[0m";

	// State for one interactive picker session. Owns the CONIN$/CONOUT$
	// handles opened directly against the console device (not the
	// process's stdin/stdout) so the picker still works when piped, e.g.
	// `ls | fzf | xargs cat` — exactly how a real terminal fzf behaves.
	// `headless` replays keys and keeps the output instead (`__fzf`).
	struct FzfSession {
		HANDLE h_in  = INVALID_HANDLE_VALUE;
		HANDLE h_out = INVALID_HANDLE_VALUE;
		DWORD saved_in_mode  = 0;
		DWORD saved_out_mode = 0;
		std::size_t max_rows = kMaxRows;
		std::size_t columns = kDefaultColumns;

		FzfOptions options;
		std::string query;
		std::vector<std::string> candidates;
		CandidateFeed* feed = nullptr;
		bool loading = false;

		// `matches` holds candidates[0, scored) that match `scored_query`.
		std::string scored_query;
		FzfQuery search;
		std::size_t scored = 0;
		std::vector<FzfMatch> matches;

		std::size_t selected = 0;
		std::size_t top = 0;
		std::size_t drawn_lines = 0;
		std::vector<std::size_t> chosen;    // marked with Tab, in this order

		bool headless = false;
		std::deque<KEY_EVENT_RECORD> replay;
		std::string captured;
	};

	// The list's rows on a screen of `screen` rows, below the prompt, the
	// numbers and the header.
	static std::size_t fzfListRows(const FzfOptions& options, std::size_t screen) {
		const std::size_t above = 2 + options.header.size();
		const std::size_t most = screen > above + 1 ? screen - above - 1 : 1;
		const FzfHeight& height = options.height;
		if (height.amount == 0) return std::min(kMaxRows, most);

		std::size_t total = height.percent ? screen * height.amount / 100 : height.amount;
		if (height.less_than_screen) total = screen > total ? screen - total : 0;
		return std::clamp<std::size_t>(total > above ? total - above : 1, 1, most);
	}

	static void fzfMeasureConsole(FzfSession& session) {
		CONSOLE_SCREEN_BUFFER_INFO info{};
		if (!::GetConsoleScreenBufferInfo(session.h_out, &info)) return;

		const int width = info.srWindow.Right - info.srWindow.Left + 1;
		const int height = info.srWindow.Bottom - info.srWindow.Top + 1;
		if (width > 0) session.columns = static_cast<std::size_t>(width);
		if (height > 0) {
			session.max_rows = fzfListRows(session.options, static_cast<std::size_t>(height));
		}
	}

	static bool fzfOpenConsole(FzfSession& session) {
		session.h_in  = ::CreateFileW(L"CONIN$",  GENERIC_READ | GENERIC_WRITE,
			FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
		session.h_out = ::CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE,
			FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
		if (session.h_in == INVALID_HANDLE_VALUE) return false;
		if (session.h_out == INVALID_HANDLE_VALUE) return false;

		::GetConsoleMode(session.h_in, &session.saved_in_mode);
		::GetConsoleMode(session.h_out, &session.saved_out_mode);

		DWORD in_mode = session.saved_in_mode;
		in_mode &= ~(ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT | ENABLE_PROCESSED_INPUT
		           | ENABLE_MOUSE_INPUT | ENABLE_WINDOW_INPUT);
		::SetConsoleMode(session.h_in, in_mode);

		DWORD out_mode = session.saved_out_mode
			| ENABLE_VIRTUAL_TERMINAL_PROCESSING | ENABLE_PROCESSED_OUTPUT;
		::SetConsoleMode(session.h_out, out_mode);
		fzfMeasureConsole(session);
		return true;
	}

	static void fzfCloseConsole(FzfSession& session) {
		if (session.h_in != INVALID_HANDLE_VALUE) {
			::SetConsoleMode(session.h_in, session.saved_in_mode);
		}

		if (session.h_out != INVALID_HANDLE_VALUE) {
			::SetConsoleMode(session.h_out, session.saved_out_mode);
		}

		if (session.h_in  != INVALID_HANDLE_VALUE) ::CloseHandle(session.h_in);
		if (session.h_out != INVALID_HANDLE_VALUE) ::CloseHandle(session.h_out);
	}

	static void fzfEmit(FzfSession& session, const std::string& out) {
		if (session.headless) {
			session.captured += out;
			return;
		}

		DWORD wrote;
		::WriteFile(session.h_out, out.data(), static_cast<DWORD>(out.size()), &wrote, nullptr);
	}

	// True when what is shown changed: new entries, or the walk ended.
	static bool fzfAbsorbFeed(FzfSession& session) {
		if (session.feed == nullptr) return false;

		const bool was_loading = session.loading;
		session.loading = !session.feed->done.load();
		std::vector<std::string> fresh = takeFedEntries(*session.feed);
		for (std::string& entry : fresh) session.candidates.push_back(std::move(entry));

		return !fresh.empty() || was_loading != session.loading;
	}

	static void fzfScrollToSelection(FzfSession& session) {
		if (session.selected < session.top) session.top = session.selected;
		if (session.selected >= session.top + session.max_rows) {
			session.top = session.selected + 1 - session.max_rows;
		}
	}

	static void fzfClampSelection(FzfSession& session) {
		if (session.selected >= session.matches.size()) {
			session.selected = session.matches.empty() ? 0 : session.matches.size() - 1;
		}

		if (session.top > session.selected) session.top = session.selected;
		fzfScrollToSelection(session);
	}

	static void fzfNarrowMatches(FzfSession& session) {
		std::vector<FzfMatch> kept;
		for (const FzfMatch& match : session.matches) {
			addMatch(session.search, session.candidates, match.index, kept);
		}

		session.matches = std::move(kept);
	}

	static void fzfScoreNewCandidates(FzfSession& session) {
		for (std::size_t i = session.scored; i < session.candidates.size(); ++i) {
			addMatch(session.search, session.candidates, i, session.matches);
		}

		session.scored = session.candidates.size();
	}

	static void fzfRefilter(FzfSession& session) {
		const bool same_query = session.query == session.scored_query;
		if (!same_query) {
			FzfQuery next(session.query, session.options.search);
			const bool narrower = next.narrows(session.search);
			session.search = std::move(next);
			if (narrower) {
				fzfNarrowMatches(session);
			} else {
				session.matches.clear();
				session.scored = 0;
			}

			session.selected = 0;
			session.top = 0;
		}

		session.scored_query = session.query;
		fzfScoreNewCandidates(session);
		sortMatches(session.matches, session.options);
		fzfClampSelection(session);
	}

	// The end of a query too long for the line, where the typing happens.
	static std::string fzfQueryTail(const std::string& query, std::size_t cells) {
		const std::size_t total = displayWidth(query, query.size());
		std::size_t start = 0;
		while (start < query.size() && total - displayWidth(query, start) > cells) {
			start = nextClusterEnd(query, start);
		}

		return query.substr(start);
	}

	// Every row stays one cell short of the edge, so none wraps and the
	// next draw can move up over exactly the rows this one wrote.
	static std::size_t fzfTextCells(const FzfSession& session) {
		const std::size_t prefix = 2;
		return session.columns > prefix + 1 ? session.columns - prefix - 1 : 1;
	}

	static bool fzfIsChosen(const FzfSession& session, std::size_t candidate) {
		const auto& chosen = session.chosen;
		return std::find(chosen.begin(), chosen.end(), candidate) != chosen.end();
	}

	static void fzfRenderRow(FzfSession& session, std::size_t row, std::string& out) {
		const FzfMatch& match = session.matches[row];
		const bool is_selected = row == session.selected;
		if (is_selected) out += kSelectedStyle;
		out += is_selected ? '>' : ' ';
		out += fzfIsChosen(session, match.index) ? '*' : ' ';
		out += textWithMatches(session.candidates[match.index], match.positions, fzfTextCells(session));
		out += kResetStyle;
		out += "\r\n";
	}

	static std::string fzfInfoLine(const FzfSession& session) {
		std::string info = "  " + std::to_string(session.matches.size()) + "/"
			+ std::to_string(session.candidates.size());
		if (!session.chosen.empty()) info += " (" + std::to_string(session.chosen.size()) + ")";
		if (session.loading) info += " ...";
		return info;
	}

	static std::string fzfPromptLine(const FzfSession& session) {
		const std::size_t cells = session.columns > 1 ? session.columns - 1 : 1;
		const std::string prompt = textWithMatches(session.options.prompt, {}, cells);
		const std::size_t used = displayWidth(prompt, prompt.size());
		return prompt + fzfQueryTail(session.query, cells > used ? cells - used : 0);
	}

	static void fzfRender(FzfSession& session) {
		std::string out;
		if (session.drawn_lines > 0) out += "\x1b[" + std::to_string(session.drawn_lines) + "A";
		out += "\r\x1b[J";

		out += fzfPromptLine(session) + "\r\n";
		out += fzfInfoLine(session) + "\r\n";
		for (const std::string& line : session.options.header) {
			out += "  " + textWithMatches(line, {}, fzfTextCells(session)) + "\r\n";
		}

		const std::size_t end = std::min(session.top + session.max_rows, session.matches.size());
		for (std::size_t row = session.top; row < end; ++row) fzfRenderRow(session, row, out);

		session.drawn_lines = 2 + session.options.header.size() + end - session.top;
		fzfEmit(session, out);
	}

	static void fzfMoveSelection(FzfSession& session, long delta) {
		if (session.matches.empty()) return;

		const long last = static_cast<long>(session.matches.size()) - 1;
		long next = static_cast<long>(session.selected) + delta;
		if (session.options.cycle && next < 0) next = last;
		else if (session.options.cycle && next > last) next = 0;

		session.selected = static_cast<std::size_t>(std::clamp(next, 0L, last));
		fzfScrollToSelection(session);
	}

	static void fzfToggleChoice(FzfSession& session) {
		if (session.matches.empty()) return;

		const std::size_t candidate = session.matches[session.selected].index;
		const auto found = std::find(session.chosen.begin(), session.chosen.end(), candidate);
		if (found != session.chosen.end()) session.chosen.erase(found);
		else if (session.chosen.size() < session.options.most_chosen) session.chosen.push_back(candidate);
	}

	static void fzfInsertChar(FzfSession& session, const std::string& utf8) {
		session.query += utf8;
	}

	static void fzfBackspace(FzfSession& session) {
		if (session.query.empty()) return;

		session.query.erase(previousClusterStart(session.query, session.query.size()));
	}

	static std::string fzfCharacter(FzfSession& session, WCHAR ch) {
		WCHAR units[2] = { ch, 0 };
		const bool high = ch >= 0xD800 && ch <= 0xDBFF;
		if (!session.headless) return readConsoleCharacter(session.h_in, ch);
		if (!high || session.replay.empty()) return wideToUtf8(std::wstring(units, 1));

		units[1] = session.replay.front().uChar.UnicodeChar;
		session.replay.pop_front();
		return wideToUtf8(std::wstring(units, 2));
	}

	static bool fzfMovesSelection(const KEY_EVENT_RECORD& k, bool ctrl, long& delta,
	                              std::size_t page) {
		const WORD vk = k.wVirtualKeyCode;
		const long rows = static_cast<long>(page);
		if (vk == VK_UP || (ctrl && (vk == 'P' || vk == 'K'))) delta = -1;
		else if (vk == VK_DOWN || vk == VK_TAB || (ctrl && (vk == 'N' || vk == 'J'))) delta = 1;
		else if (vk == VK_PRIOR) delta = -rows;
		else if (vk == VK_NEXT) delta = rows;
		else return false;

		return true;
	}

	// Handles one keystroke. Returns false when the modal loop should end;
	// `accepted` distinguishes Enter (true) from Esc / Ctrl-C / Ctrl-G (false).
	static bool fzfHandleKey(FzfSession& session, const KEY_EVENT_RECORD& k, bool& accepted) {
		const bool ctrl = (k.dwControlKeyState & (LEFT_CTRL_PRESSED | RIGHT_CTRL_PRESSED)) != 0;
		const WORD vk = k.wVirtualKeyCode;

		if (vk == VK_RETURN) { accepted = true; return false; }
		if (vk == VK_ESCAPE
		    || (ctrl && (vk == 'C' || vk == 'G'))) { accepted = false; return false; }

		if (vk == VK_TAB && session.options.multi()) {
			fzfToggleChoice(session);
			fzfMoveSelection(session, (k.dwControlKeyState & SHIFT_PRESSED) != 0 ? -1 : 1);
			return true;
		}

		long delta = 0;
		if (fzfMovesSelection(k, ctrl, delta, session.max_rows)) {
			fzfMoveSelection(session, delta);
			return true;
		}

		if (vk == VK_BACK) { fzfBackspace(session); return true; }
		if (ctrl && vk == 'U') { session.query.clear(); return true; }

		const WCHAR ch = k.uChar.UnicodeChar;
		if (!ctrl && ch >= 0x20) fzfInsertChar(session, fzfCharacter(session, ch));
		return true;
	}

	static bool fzfInputQueued(const FzfSession& session) {
		if (session.headless) return false;

		DWORD count = 0;
		return ::GetNumberOfConsoleInputEvents(session.h_in, &count) && count > 0;
	}

	static bool fzfReadKeyDown(FzfSession& session, KEY_EVENT_RECORD& key) {
		if (session.headless) {
			if (session.replay.empty()) return false;

			key = session.replay.front();
			session.replay.pop_front();
			return true;
		}

		for (;;) {
			INPUT_RECORD record;
			DWORD read = 0;
			if (!::ReadConsoleInputW(session.h_in, &record, 1, &read) || read == 0) return false;
			if (record.EventType != KEY_EVENT || !record.Event.KeyEvent.bKeyDown) continue;

			key = record.Event.KeyEvent;
			return true;
		}
	}

	// Handles the next key and every key already queued behind it -- a
	// fast typist, or a paste -- before the list is drawn again. False
	// once a key ends the picker or the input is gone.
	static bool fzfHandleKeys(FzfSession& session, bool& accepted) {
		KEY_EVENT_RECORD key{};
		if (!fzfReadKeyDown(session, key)) return false;

		bool going = fzfHandleKey(session, key, accepted);
		while (going && fzfInputQueued(session)) {
			INPUT_RECORD record;
			DWORD read = 0;
			if (!::ReadConsoleInputW(session.h_in, &record, 1, &read) || read == 0) return false;
			if (record.EventType != KEY_EVENT || !record.Event.KeyEvent.bKeyDown) continue;

			going = fzfHandleKey(session, record.Event.KeyEvent, accepted);
		}

		return going;
	}

	// While the walk goes on, the wait for a key gives up now and then so
	// that new entries are shown.
	static bool fzfAwaitKey(const FzfSession& session) {
		if (session.headless || !session.loading) return true;

		return ::WaitForSingleObject(session.h_in, kFeedPollMs) == WAIT_OBJECT_0;
	}

	static void fzfRefresh(FzfSession& session) {
		fzfAbsorbFeed(session);
		fzfRefilter(session);
		fzfRender(session);
	}

	static std::vector<std::string> fzfPicks(const FzfSession& session) {
		std::vector<std::string> picks;
		for (const std::size_t candidate : session.chosen) {
			picks.push_back(session.candidates[candidate]);
		}

		if (picks.empty() && !session.matches.empty()) {
			picks.push_back(session.candidates[session.matches[session.selected].index]);
		}

		return picks;
	}

	// False when the user backed out. Enter on an empty list picks nothing.
	static bool fzfRunLoop(FzfSession& session, std::vector<std::string>& picks) {
		bool accepted = false;
		session.loading = session.feed != nullptr;
		fzfRefresh(session);

		bool going = true;
		while (going) {
			if (!fzfAwaitKey(session)) {
				if (fzfAbsorbFeed(session)) {
					fzfRefilter(session);
					fzfRender(session);
				}

				continue;
			}

			going = fzfHandleKeys(session, accepted);
			fzfRefresh(session);
		}

		fzfEmit(session, "\r\n");
		if (accepted) picks = fzfPicks(session);
		return accepted;
	}

	static std::string fzfShellExecError(INT_PTR code) {
		switch (code) {
		case 0:                    return "not enough memory or resources";
		case ERROR_FILE_NOT_FOUND: return "file not found";
		case ERROR_PATH_NOT_FOUND: return "path not found";
		case ERROR_BAD_FORMAT:     return "invalid executable format";
		case SE_ERR_ACCESSDENIED:  return "access denied";
		case SE_ERR_SHARE:         return "sharing violation";
		default:                   return "launch failed (error " + std::to_string(code) + ")";
		}
	}

	// Launches `native` through its file association (the "open" verb,
	// same as double-clicking it in Explorer). If Windows has no
	// association for it, falls back to the classic "Open With" picker
	// (the "openas" verb). `native` may be a relative, forward-slashed
	// path (the default candidate walk emits POSIX-style relatives), so
	// it's resolved to an absolute, backslashed path with an explicit
	// working directory before handing it to ShellExecuteW — a bare
	// relative lpFile is not reliably resolved by the shell otherwise.
	static bool fzfOpenFile(const fs::path& native) {
		std::error_code ec;
		fs::path abs = fs::absolute(native, ec);
		if (ec) abs = native;
		abs.make_preferred();

		const HINSTANCE result = ::ShellExecuteW(nullptr, L"open", abs.c_str(),
			nullptr, abs.parent_path().c_str(), SW_SHOWNORMAL);
		const auto code = reinterpret_cast<INT_PTR>(result);
		if (code > 32) return true;

		if (code == SE_ERR_NOASSOC || code == SE_ERR_ASSOCINCOMPLETE) {
			const HINSTANCE retry = ::ShellExecuteW(nullptr, L"openas", abs.c_str(),
				nullptr, abs.parent_path().c_str(), SW_SHOWNORMAL);
			return reinterpret_cast<INT_PTR>(retry) > 32;
		}

		perr("fzf", fzfShellExecError(code));
		return false;
	}

	// A bare interactive `fzf` (its own stdout still the console, i.e. not
	// piped / captured by `$(...)`) acts on the picked entry instead of
	// just printing it, since as a builtin it runs in-process and can
	// reach into the shell / shell32 directly: a directory gets `cd`'d
	// into, a file gets opened via fzfOpenFile(). Piped/substituted uses
	// (`cd "$(fzf)"`, `fzf | ...`) keep printing the selection so they
	// stay composable. Sets `handled` when it took one of those actions;
	// the caller falls back to printing otherwise.
	static int fzfActOnSelection(Executor& exec, const std::string& selected, bool& handled) {
		handled = false;
		if (_isatty(_fileno(cmdOut())) == 0) return 0;

		std::error_code ec;
		fs::path native = toNative(exec, selected);
		if (fs::is_directory(native, ec)) {
			handled = true;
			std::string err;
			if (!changeDirectory(exec, selected, err)) {
				perr("fzf", err);
				return 1;
			}

			return 0;
		}

		if (fs::is_regular_file(native, ec)) {
			handled = true;
			return fzfOpenFile(native) ? 0 : 1;
		}

		return 0;
	}

	// A terminal that understands OSC 1337 draws the picker itself: the
	// shell hands over the list and waits for the line it chose. Anywhere
	// else this is skipped and the in-console picker runs as before.
	static bool terminalDrawsPicker() {
		const char* flag = std::getenv("WBSHTERM_PICKER");
		return flag != nullptr && *flag != '0';
	}

	// ConPTY forwards only a few kilobytes of OSC output before it starts
	// dropping the rest, so a long list sent item by item loses its tail --
	// and the "end" that opens the overlay with it. The list travels as a
	// file instead; only its path goes through the console.
	static fs::path pickListPath(Executor& exec) {
		const fs::path dir = shellTempDirectory(exec);
		if (dir.empty()) return fs::path();

		const std::wstring name = L"wbsh-pick-"
			+ std::to_wstring(static_cast<unsigned long>(::GetCurrentProcessId())) + L".txt";
		return dir / name;
	}

	static bool writePickList(const fs::path& path, const std::vector<std::string>& candidates) {
		if (path.empty()) return false;

		std::ofstream out(path, std::ios::binary | std::ios::trunc);
		if (!out) return false;

		for (const std::string& candidate : candidates) out << candidate << '\n';

		out.flush();
		return out.good();
	}

	static void appendPickLine(std::string& request, const std::string& verb,
			const std::string& value) {
		request += "\x1b]1337;pick;" + verb;
		if (!value.empty()) request += ";" + percentEncodeRequest(value);

		request += "\a";
	}

	// Writing the list can fail -- a full or read-only temp directory -- and
	// a short list still fits through the console, so the item-by-item form
	// stays as the fallback.
	static void sendPickRequest(const std::vector<std::string>& candidates,
			const fs::path& list_path, bool list_written) {
		std::string request;
		appendPickLine(request, "begin", "fzf");

		if (list_written) {
			appendPickLine(request, "list", pathToUtf8(list_path));
		} else {
			for (const std::string& candidate : candidates) {
				appendPickLine(request, "item", candidate);
			}
		}

		appendPickLine(request, "end", std::string());
		writeTerminalRequest(request);
	}

	// The terminal replies by typing the choice, so this reads a line of key
	// events; an empty one means the user backed out. A character past the
	// BMP comes as two key events, one per surrogate, so the line is put
	// together in UTF-16 first.
	static bool readPickReplyFrom(HANDLE input, std::string& selected) {
		std::wstring line;
		for (;;) {
			INPUT_RECORD record{};
			DWORD read = 0;
			if (!::ReadConsoleInputW(input, &record, 1, &read) || read == 0) return false;
			if (record.EventType != KEY_EVENT || !record.Event.KeyEvent.bKeyDown) continue;

			const wchar_t letter = record.Event.KeyEvent.uChar.UnicodeChar;
			if (letter == L'\r' || letter == L'\n') break;
			if (letter == 0x1B) return false;
			if (letter != 0) line.push_back(letter);
		}

		if (line.empty()) return false;

		selected = wideToUtf8(line);
		return true;
	}

	// Read the console device rather than stdin: in `ls | fzf` stdin is the
	// pipe, and reading that ends the pick before the user has chosen
	// anything -- the terminal answer then lands on the next prompt.
	static bool readPickReply(std::string& selected) {
		const HANDLE input = ::CreateFileW(L"CONIN$", GENERIC_READ | GENERIC_WRITE,
			FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
		if (input == INVALID_HANDLE_VALUE) return false;

		DWORD saved_mode = 0;
		::GetConsoleMode(input, &saved_mode);
		::SetConsoleMode(input, saved_mode & ~(ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT
			| ENABLE_PROCESSED_INPUT | ENABLE_MOUSE_INPUT | ENABLE_WINDOW_INPUT));

		const bool answered = readPickReplyFrom(input, selected);

		::SetConsoleMode(input, saved_mode);
		::CloseHandle(input);
		return answered;
	}

	// One pick is acted on where fzfActOnSelection() does so, else printed.
	static int finishPick(Executor& exec, const std::vector<std::string>& picks,
	                      const FzfOptions& options) {
		bool handled = false;
		int status = 0;
		if (picks.size() == 1 && !options.print_query) {
			status = fzfActOnSelection(exec, picks.front(), handled);
		}

		return handled ? status : printPicks(picks, options);
	}

	static int pickThroughTerminal(Executor& exec, const std::vector<std::string>& candidates,
	                               const FzfOptions& options) {
		const fs::path list_path = pickListPath(exec);
		const bool list_written = writePickList(list_path, candidates);

		sendPickRequest(candidates, list_path, list_written);

		std::string selected;
		const bool answered = readPickReply(selected);

		if (list_written) {
			std::error_code ec;
			fs::remove(list_path, ec);
		}

		return answered ? finishPick(exec, { selected }, options) : 130;
	}

	static int runPicker(Executor& exec, FzfSession& session) {
		if (!fzfOpenConsole(session)) {
			perr("fzf", "not attached to a console");
			fzfCloseConsole(session);
			return 2;
		}

		std::vector<std::string> picks;
		const bool accepted = fzfRunLoop(session, picks);
		fzfCloseConsole(session);
		if (!accepted) return 130;

		session.options.query = session.query;
		return finishPick(exec, picks, session.options);
	}

	static int pickFromTree(Executor& exec, const FzfOptions& options) {
		FzfSession session;
		session.options = options;
		session.query = options.query;

		CandidateFeed feed;
		startTreeWalk(feed, fs::current_path());
		session.feed = &feed;
		const int status = runPicker(exec, session);
		stopTreeWalk(feed);
		return status;
	}

	// `-1` and `-0`: with one match, or none, nobody has to be asked.
	static bool settledWithoutAsking(const std::vector<std::string>& candidates,
	                                 const FzfOptions& options, int& status) {
		if (!options.select_one && !options.exit_zero) return false;

		const std::vector<std::string> picks = filtered(candidates, options);
		const bool settled = (options.select_one && picks.size() == 1)
			|| (options.exit_zero && picks.empty());
		if (settled) status = printPicks(picks, options);
		return settled;
	}

	static int pickFromList(Executor& exec, FzfOptions& options) {
		std::vector<std::string> candidates = collectCandidates(options);
		if (candidates.empty()) return 1;
		if (options.plain() && terminalDrawsPicker()) {
			return pickThroughTerminal(exec, candidates, options);
		}

		moveHeaderLines(candidates, options);
		int status = 0;
		if (settledWithoutAsking(candidates, options, status)) return status;

		FzfSession session;
		session.options = options;
		session.query = options.query;
		session.candidates = std::move(candidates);
		return runPicker(exec, session);
	}

	static bool needsWholeTree(const FzfOptions& options) {
		return options.select_one || options.exit_zero || options.header_lines > 0
			|| (options.plain() && terminalDrawsPicker());
	}

	static int pickInteractively(Executor& exec, FzfOptions& options) {
		return stdinIsTty() && !needsWholeTree(options)
			? pickFromTree(exec, options) : pickFromList(exec, options);
	}

#else

	static int pickInteractively(Executor&, FzfOptions&) {
		perr("fzf", "the interactive picker requires a Windows console");
		return 2;
	}

#endif /* _WIN32 */

	static int printText(const std::string& text) {
		std::fputs(text.c_str(), cmdOut());
		return 0;
	}

	static bool isInstalledProgram(const std::string& path) {
		static const std::string kEnding = ".exe";
		if (path.size() < kEnding.size()) return false;

		const std::string ending = path.substr(path.size() - kEnding.size());
		return std::equal(ending.begin(), ending.end(), kEnding.begin(), [](char left, char right) {
			return std::tolower(static_cast<unsigned char>(left)) == right;
		});
	}

	static int builtin_fzf(Executor& exec, const std::vector<std::string>& args) {
		if (isInstalledProgram(exec.findExecutable("fzf"))) {
			std::vector<std::string> argv = { "fzf" };
			argv.insert(argv.end(), args.begin(), args.end());
			return exec.runExternal(argv, {});
		}

		FzfOptions options;
		if (!parseFzfOptions(exec, args, options)) return 2;

		switch (options.action) {
		case FzfOptions::Action::ShowHelp:      return printText(fzfHelpText());
		case FzfOptions::Action::ShowVersion:   return printText("0.48.0 (built into wbsh)\n");
		case FzfOptions::Action::ShowBashSetup: return printText(fzfBashSetup());
		case FzfOptions::Action::Filter:        return filterCandidates(options);
		case FzfOptions::Action::Pick:
		default:                                return pickInteractively(exec, options);
		}
	}

#ifdef _WIN32

	namespace replay_detail {

		struct ReplayKey {
			const char* name;
			WORD vk;
			WCHAR ch;
		};

		static const ReplayKey kReplayKeys[] = {
			{ "UP", VK_UP, 0 },         { "DOWN", VK_DOWN, 0 },
			{ "PGUP", VK_PRIOR, 0 },    { "PGDN", VK_NEXT, 0 },
			{ "ENTER", VK_RETURN, 0x0D }, { "ESC", VK_ESCAPE, 0x1B },
			{ "BS", VK_BACK, 0x08 },     { "TAB", VK_TAB, 0x09 },
		};

		static KEY_EVENT_RECORD pressOf(WORD vk, WCHAR ch, DWORD modifiers) {
			KEY_EVENT_RECORD key{};
			key.bKeyDown = TRUE;
			key.wRepeatCount = 1;
			key.wVirtualKeyCode = vk;
			key.uChar.UnicodeChar = ch;
			key.dwControlKeyState = modifiers;
			return key;
		}

		static bool namedKey(const std::string& name, KEY_EVENT_RECORD& key) {
			if (name == "BTAB") {
				key = pressOf(VK_TAB, 0x09, SHIFT_PRESSED);
				return true;
			}

			for (const ReplayKey& entry : kReplayKeys) {
				if (name != entry.name) continue;

				key = pressOf(entry.vk, entry.ch, 0);
				return true;
			}

			const bool ctrl_letter = name.size() == 3 && name.compare(0, 2, "C-") == 0
				&& std::isalpha(static_cast<unsigned char>(name[2])) != 0;
			if (!ctrl_letter) return false;

			const auto byte = static_cast<unsigned char>(name[2]);
			const auto letter = static_cast<WORD>(std::toupper(byte));
			key = pressOf(letter, static_cast<WCHAR>(letter - 'A' + 1), LEFT_CTRL_PRESSED);
			return true;
		}

		static void queueToken(const std::string& token, std::deque<KEY_EVENT_RECORD>& queue) {
			KEY_EVENT_RECORD key{};
			const bool named = token.size() > 2 && token.front() == '<' && token.back() == '>'
				&& namedKey(token.substr(1, token.size() - 2), key);
			if (named) {
				queue.push_back(key);
				return;
			}

			for (const wchar_t unit : utf8ToWide(token)) queue.push_back(pressOf(0, unit, 0));
		}

		static std::string spelledOut(const std::string& output) {
			std::string text;
			for (const char letter : output) {
				if (letter == '\x1b') text += "\\e";
				else if (letter == '\r') text += "\\r";
				else if (letter == '\n') text += "\\n\n";
				else text.push_back(letter);
			}

			return text;
		}

		struct ReplayRequest {
			std::string walk_dir;
			bool show_output = false;
			std::size_t first_key = 0;
		};

		static std::size_t positiveCount(const std::string& text, std::size_t fallback) {
			long long value = 0;
			return parseLL(text, value) && value > 0 ? static_cast<std::size_t>(value) : fallback;
		}

		// -c COLUMNS, -r ROWS (list rows), -w DIR and -o come before the keys.
		static ReplayRequest takeOptions(const std::vector<std::string>& args,
		                                 FzfSession& session) {
			ReplayRequest request;
			std::size_t i = 0;
			while (i < args.size()) {
				const std::string& arg = args[i];
				const bool takes_value = arg == "-c" || arg == "-r" || arg == "-w";
				const bool valued = takes_value && i + 1 < args.size();
				if (arg == "--") ++i;
				if (!valued && arg != "-o") break;

				if (arg == "-c") session.columns = positiveCount(args[i + 1], session.columns);
				if (arg == "-r") session.max_rows = positiveCount(args[i + 1], session.max_rows);
				if (arg == "-w") request.walk_dir = args[i + 1];
				if (arg == "-o") request.show_output = true;
				i += valued ? 2 : 1;
			}

			request.first_key = i;
			return request;
		}

	}  // namespace replay_detail

	// `__fzf [-c COLUMNS] [-r ROWS] [-w DIR] [-o] KEY...`: the picker over
	// stdin's lines, or the entries under DIR, with keys typed from the
	// arguments as `__lineedit` takes them (<UP> <DOWN> <PGUP> <PGDN>
	// <ENTER> <ESC> <BS> <TAB> <BTAB> <C-x>, or text), with the options in
	// $FZF_DEFAULT_OPTS. Prints what was picked and with -o what the picker
	// drew; the walk is finished before any key.
	static int builtin_fzf_replay(Executor& exec, const std::vector<std::string>& args) {
		FzfSession session;
		session.headless = true;
		if (!parseFzfOptions(exec, {}, session.options)) return 2;

		session.query = session.options.query;
		const replay_detail::ReplayRequest request = replay_detail::takeOptions(args, session);
		for (std::size_t i = request.first_key; i < args.size(); ++i) {
			replay_detail::queueToken(args[i], session.replay);
		}

		CandidateFeed feed;
		if (request.walk_dir.empty()) {
			session.candidates = readCandidates(session.options);
			moveHeaderLines(session.candidates, session.options);
		} else {
			startTreeWalk(feed, toNative(exec, request.walk_dir));
			feed.worker.join();
			session.feed = &feed;
		}

		std::vector<std::string> picks;
		fzfRunLoop(session, picks);
		stopTreeWalk(feed);
		std::string outcome = picks.empty() ? "abort" : "accept";
		for (const std::string& pick : picks) outcome += " [" + pick + "]";
		std::fprintf(cmdOut(), "%s\n", outcome.c_str());
		if (request.show_output) {
			std::fprintf(cmdOut(), "%s\n", replay_detail::spelledOut(session.captured).c_str());
		}

		return 0;
	}

#endif /* _WIN32 */

	void registerFzfBuiltin(Executor& exec) {
		exec.registerBuiltin("fzf", builtin_fzf);
#ifdef _WIN32
		exec.registerBuiltin("__fzf", builtin_fzf_replay);
#endif /* _WIN32 */
	}

}  // namespace wbsh
