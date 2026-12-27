/**
 * @file base64.cpp
 * @brief Decoding base64.
 */

#include "base64.h"

namespace wbshterm {

	static int base64Value(char symbol) {
		if (symbol >= 'A' && symbol <= 'Z') return symbol - 'A';
		if (symbol >= 'a' && symbol <= 'z') return symbol - 'a' + 26;
		if (symbol >= '0' && symbol <= '9') return symbol - '0' + 52;
		if (symbol == '+') return 62;
		if (symbol == '/') return 63;
		return -1;
	}

	std::string decodeBase64(const std::string& text) {
		std::string out;
		unsigned int bits = 0;
		int pending = 0;

		for (const char symbol : text) {
			const int value = base64Value(symbol);
			if (value < 0) continue;

			bits = (bits << 6) | static_cast<unsigned int>(value);
			pending += 6;
			if (pending < 8) continue;

			pending -= 8;
			out.push_back(static_cast<char>((bits >> pending) & 0xFF));
		}

		return out;
	}

} /* namespace wbshterm */
