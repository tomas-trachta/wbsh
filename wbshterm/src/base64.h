#pragma once

/**
 * @file base64.h
 * @brief Decoding the base64 that escape sequences carry text in.
 */

#include <string>

namespace wbshterm {

	/** Symbols that are not base64 are skipped. */
	std::string decodeBase64(const std::string& text);

} /* namespace wbshterm */
