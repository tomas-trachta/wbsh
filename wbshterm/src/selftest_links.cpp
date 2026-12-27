/**
 * @file selftest_links.cpp
 * @brief Self-test checks for what Ctrl+click follows: URLs in the text and
 *        their edges, OSC 8 hyperlinks, printed paths, and the keys held.
 */

#include "selftest_internal.h"

#include "screen_links.h"

#include <string>
#include <vector>

namespace wbshterm {

	namespace test {

		static const char* const kNoLink = "<none>";

		static ScreenLink urlAt(const Screen& screen, GridPoint point) {
			ScreenLink link;
			if (!findUrlOnScreen(screen, point, link)) link.url = kNoLink;
			return link;
		}

		/** The URL under the first cell that spells @p marker in one row of @p text. */
		static std::string urlIn(const std::string& text, const std::string& marker) {
			Screen screen(100, 2);
			const std::string row = firstLine(feedToScreen(screen, text));
			const std::size_t at = row.find(marker);
			if (at == std::string::npos) return "<marker not found>";

			return urlAt(screen, { 0, static_cast<int>(at) }).url;
		}

		static void checkPlainUrlsAreFound(Report& report) {
			const std::string local = urlIn("  > Local: http://localhost:3000/", "localhost");
			report.check("a dev server's URL is a link", local == "http://localhost:3000/", local);

			report.check("https and ftp URLs are links, in capitals too",
				urlIn("HTTPS://Example.com/A", "Example") == "HTTPS://Example.com/A"
					&& urlIn("ftp://host/file.zip", "file") == "ftp://host/file.zip", "");
			report.check("a query, a port and an IPv6 host belong to the URL",
				urlIn("http://[::1]:8080/a?b=c&d=%20#e", "8080")
					== "http://[::1]:8080/a?b=c&d=%20#e", "");
			report.check("a URL after an equals sign is found",
				urlIn("url=http://a.cz/x", "a.cz") == "http://a.cz/x", "");
			report.check("the text before a URL is no link",
				urlIn("url=http://a.cz/x", "url") == kNoLink
					&& urlIn("see http://a.cz", "see") == kNoLink, "");
		}

		static void checkOtherSchemesAreNoLinks(Report& report) {
			report.check("no other scheme is a link",
				urlIn("file:///C:/x.txt", "C:") == kNoLink
					&& urlIn("vnc://x/y", "x/y") == kNoLink
					&& urlIn("xhttp://a.cz", "a.cz") == kNoLink, "");
			report.check("a scheme with no host after it is no link",
				urlIn("http:// and https://", "http") == kNoLink
					&& urlIn("http:///x", "x") == kNoLink, "");
		}

		static void checkUrlEndsBeforePunctuation(Report& report) {
			report.check("the sentence's punctuation is no part of a URL",
				urlIn("see http://a.cz/x.", "a.cz") == "http://a.cz/x"
					&& urlIn("http://a.cz/x, then", "a.cz") == "http://a.cz/x"
					&& urlIn("really http://a.cz/x?!", "a.cz") == "http://a.cz/x", "");
			report.check("brackets and quotes around a URL are not part of it",
				urlIn("(http://a.cz/x)", "a.cz") == "http://a.cz/x"
					&& urlIn("<http://a.cz/x>", "a.cz") == "http://a.cz/x"
					&& urlIn("\"http://a.cz/x\"", "a.cz") == "http://a.cz/x"
					&& urlIn("(see http://a.cz/x).", "a.cz") == "http://a.cz/x", "");
			report.check("a bracket the URL opened stays",
				urlIn("http://a.cz/x_(y)", "a.cz") == "http://a.cz/x_(y)"
					&& urlIn("(http://a.cz/x_(y))", "a.cz") == "http://a.cz/x_(y)", "");
			report.check("the punctuation itself is no link",
				urlIn("http://a.cz/x!", "!") == kNoLink, "");
		}

		static void checkNeighbouringUrls(Report& report) {
			const std::string list = "http://a.cz/1,http://b.cz/2";
			report.check("two URLs in a list are two links",
				urlIn(list, "a.cz") == "http://a.cz/1"
					&& urlIn(list, "b.cz") == "http://b.cz/2", "");

			const std::string markdown = "[http://a.cz](http://b.cz/2)";
			report.check("a Markdown link's text and target are told apart",
				urlIn(markdown, "a.cz") == "http://a.cz"
					&& urlIn(markdown, "b.cz") == "http://b.cz/2", urlIn(markdown, "a.cz"));

			const std::string archive = "http://a.cz/web/http://b.cz/2";
			report.check("a URL inside another one's path is part of it",
				urlIn(archive, "b.cz") == archive, "");
		}

		static void checkUrlsBeyondAscii(Report& report) {
			const std::string czech = "https://a.cz/P\xc5\x99\xc3\xad" "bram";
			const std::string quoted = "\xe2\x80\x9ehttp://a.cz/x\xe2\x80\x9c";
			const std::string chinese = "\xe8\xa7\x81http://a.cz/x\xe6\x9f\xa5";
			const std::string boxed = "\xe2\x94\x82http://a.cz/x\xe2\x94\x82";

			Screen screen(40, 2);
			feedToScreen(screen, czech);
			report.check("Czech letters in a path belong to the URL",
				urlAt(screen, { 0, 8 }).url == czech && urlAt(screen, { 0, 17 }).url == czech, "");

			bool clean = true;
			for (const std::string& text : { quoted, chinese, boxed }) {
				Screen around(40, 2);
				feedToScreen(around, text);
				clean = clean && urlAt(around, { 0, 8 }).url == "http://a.cz/x";
			}

			report.check("quotes, wide characters and table lines around it do not", clean, "");
		}

		static void checkWrappedUrl(Report& report) {
			Screen screen(10, 6);
			feedToScreen(screen, "go http://a.cz/one/two/three now");

			const std::string whole = "http://a.cz/one/two/three";
			const ScreenLink top = urlAt(screen, { 0, 5 });
			const ScreenLink bottom = urlAt(screen, { 2, 3 });
			report.check("a URL that wraps is one link from any of its rows",
				top.url == whole && bottom.url == whole, top.url);
			report.check("and is marked from its first cell to its last",
				top.first.row == 0 && top.first.column == 3 && top.last.row == 2
					&& top.last.column == 7 && bottom.first.column == 3, "");

			Screen apart(12, 6);
			feedToScreen(apart, "http://a.b\r\ncdef");
			report.check("a line of its own does not carry a URL on",
				urlAt(apart, { 0, 0 }).url == "http://a.b"
					&& urlAt(apart, { 1, 0 }).url == kNoLink, "");
		}

		static void checkHyperlinks(Report& report) {
			Screen screen(20, 3);
			feedToScreen(screen, "a \x1b]8;;https://a.cz/\x1b\\the docs\x1b]8;;\x1b\\ b"
				"\r\n\x1b]8;;file:///C:/x.txt\x1b\\note\x1b]8;;\x1b\\");

			const ScreenLink link = urlAt(screen, { 0, 4 });
			report.check("an OSC 8 link is found with all its cells",
				link.url == "https://a.cz/" && link.first.column == 2 && link.last.column == 9, "");
			report.check("one with a scheme that is not allowed is no link",
				urlAt(screen, { 1, 1 }).url == kNoLink, "");
			report.check("a point off the grid is on no link",
				urlAt(screen, { -1, 0 }).url == kNoLink && urlAt(screen, { 0, 20 }).url == kNoLink
					&& urlAt(screen, { 99, 0 }).url == kNoLink, "");
		}

		static void checkPathCells(Report& report) {
			Screen screen(40, 2);
			feedToScreen(screen, "at (src/main.cpp:42:7), http://a.cz");

			ScreenLink link;
			const bool found = findPathOnScreen(screen, { 0, 8 }, link);
			report.check("a path is marked with its line and column, without the brackets",
				found && link.url.empty() && link.file.path == "src/main.cpp"
					&& link.first.column == 4 && link.last.column == 20,
				std::to_string(link.first.column) + "-" + std::to_string(link.last.column));
			report.check("a URL is no path", !findPathOnScreen(screen, { 0, 28 }, link), "");
		}

		static void checkLinkKeys(Report& report) {
			report.check("Ctrl follows links, AltGr (Ctrl and Alt) and Alt do not",
				modifiersFollowLinks(true, false) && !modifiersFollowLinks(true, true)
					&& !modifiersFollowLinks(false, true)
					&& !modifiersFollowLinks(false, false), "");
		}

	} /* namespace test */

	void runLinkChecks(test::Report& report) {
		test::checkPlainUrlsAreFound(report);
		test::checkOtherSchemesAreNoLinks(report);
		test::checkUrlEndsBeforePunctuation(report);
		test::checkNeighbouringUrls(report);
		test::checkUrlsBeyondAscii(report);
		test::checkWrappedUrl(report);
		test::checkHyperlinks(report);
		test::checkPathCells(report);
		test::checkLinkKeys(report);
	}

} /* namespace wbshterm */
