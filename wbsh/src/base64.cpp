/**
 * @file base64.cpp
 * @brief RFC 4648 base64 encoding and decoding.
 */

#include "base64.h"

namespace wbsh {

	static const char kBase64Alphabet[] =
		"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

	static void encodeBase64Tail(char* out, const unsigned char* in, std::size_t size) {
		const unsigned int second = size == 2 ? in[1] : 0U;
		const unsigned int pair = (static_cast<unsigned int>(in[0]) << 8) | second;

		out[0] = kBase64Alphabet[pair >> 10];
		out[1] = kBase64Alphabet[(pair >> 4) & 0x3F];
		out[2] = size == 2 ? kBase64Alphabet[(pair << 2) & 0x3F] : '=';
		out[3] = '=';
	}

	void appendBase64(std::string& out, const unsigned char* data, std::size_t size) {
		const std::size_t written = out.size();
		out.resize(written + ((size + 2) / 3) * 4);
		char* next = out.data() + written;

		const unsigned char* const whole_groups_end = data + size - size % 3;
		for (; data != whole_groups_end; data += 3, next += 4) {
			const unsigned int triple = (static_cast<unsigned int>(data[0]) << 16)
				| (static_cast<unsigned int>(data[1]) << 8) | data[2];
			next[0] = kBase64Alphabet[triple >> 18];
			next[1] = kBase64Alphabet[(triple >> 12) & 0x3F];
			next[2] = kBase64Alphabet[(triple >> 6) & 0x3F];
			next[3] = kBase64Alphabet[triple & 0x3F];
		}

		if (size % 3 != 0) encodeBase64Tail(next, data, size % 3);
	}

	std::string base64Encode(const std::vector<unsigned char>& in) {
		std::string out;
		appendBase64(out, in.data(), in.size());
		return out;
	}

	static void buildBase64DecodeTable(int (&table)[256]) {
		for (int i = 0; i < 256; ++i) table[i] = -1;
		for (int i = 0; i < 64; ++i) table[static_cast<unsigned char>(kBase64Alphabet[i])] = i;
	}

	static bool isBase64Whitespace(char c) {
		return c == '\n' || c == '\r' || c == ' ' || c == '\t';
	}

	std::vector<unsigned char> base64Decode(const std::string& in, bool& ok) {
		ok = true;
		int table[256];
		buildBase64DecodeTable(table);

		std::vector<unsigned char> out;
		out.reserve(in.size() / 4 * 3 + 3);
		unsigned int accumulator = 0;
		int bits = 0;
		for (char c : in) {
			if (isBase64Whitespace(c)) continue;
			if (c == '=') break;

			const int digit = table[static_cast<unsigned char>(c)];
			if (digit < 0) {
				ok = false;
				return out;
			}

			accumulator = (accumulator << 6) | static_cast<unsigned int>(digit);
			bits += 6;
			if (bits >= 8) {
				bits -= 8;
				out.push_back(static_cast<unsigned char>((accumulator >> bits) & 0xFF));
			}
		}

		return out;
	}

}  // namespace wbsh
