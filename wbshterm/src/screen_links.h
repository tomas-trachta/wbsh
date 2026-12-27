#pragma once

/**
 * @file screen_links.h
 * @brief What Ctrl+click follows on screen: an OSC 8 hyperlink, a URL in the
 *        text, or a printed path, and the cells each of them covers.
 *
 * Text in, positions out: nothing here opens anything or looks at a disk,
 * so it can be checked without a window.
 */

#include "file_links.h"
#include "screen.h"
#include "view.h"

#include <cstddef>
#include <string>
#include <vector>

namespace wbshterm {

	/** A URL in a line of cells, from its first cell to its last. */
	struct UrlSpan {
		std::string url;
		std::size_t first = 0;
		std::size_t last  = 0;
	};

	/**
	 * @brief The http, https or ftp URL that covers cell @p at of a line.
	 *
	 * @p cells holds one UTF-8 string per cell, as for findFileLink(). The
	 * full stop, comma or closing bracket of the sentence around a URL is
	 * no part of it; a bracket the URL opened itself is.
	 */
	bool findUrl(const std::vector<std::string>& cells, std::size_t at, UrlSpan& out_span);

	/** A link on screen: a URL to open, or else a path as printed. */
	struct ScreenLink {
		std::string url;
		FileLink    file;
		GridPoint   first;
		GridPoint   last;
	};

	/** An OSC 8 link or a URL in the text, which may wrap over several rows. */
	bool findUrlOnScreen(const Screen& screen, GridPoint point, ScreenLink& out_link);

	/** Something that reads like a path; whether it names a file is not known here. */
	bool findPathOnScreen(const Screen& screen, GridPoint point, ScreenLink& out_link);

	/** Ctrl alone follows links: with Alt it is AltGr, which types characters. */
	bool modifiersFollowLinks(bool control, bool alt);

} /* namespace wbshterm */
