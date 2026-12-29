/**
 * @file coreutils_sort.cpp
 * @brief sort: GNU key fields (-k / -t), the ordering families
 *        (-n -g -h -M -V -R, -d -i -f -b -r per key), -s / -u / -c / -C /
 *        -m / -o / -z, with GNU's last-resort whole-line comparison.
 */

#include "coreutils_internal.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <list>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "asciitext.h"
#include "blockwriter.h"
#include "commandio.h"
#include "executor.h"
#include "interrupt.h"
#include "optscan.h"

namespace wbsh {

	namespace sort_detail {

		struct Key {
			std::size_t sword = 0;
			std::size_t schar = 0;
			std::size_t eword = SIZE_MAX;
			std::size_t echar = 0;
			bool skip_start_blanks = false;
			bool skip_end_blanks = false;
			bool dictionary = false;
			bool printable = false;
			bool fold = false;
			bool reverse = false;
			bool numeric = false;
			bool general = false;
			bool human = false;
			bool month = false;
			bool version = false;
			bool random = false;
		};

		struct Options {
			Key global;
			std::vector<Key> keys;
			bool stable = false;
			bool unique = false;
			bool check = false;
			bool check_quiet = false;
			char terminator = '\n';
			int tab = -1;
			bool have_output = false;
			std::string output;
			std::vector<std::string> files;
		};

		struct Span {
			const char* begin;
			const char* end;
		};

		enum OptionId {
			kBlanks, kDictionary, kFold, kGeneral, kHuman, kPrintable, kMonth, kNumeric,
			kRandom, kReverse, kVersion, kSortWord, kCheck, kCheckQuiet, kMerge, kKey, kOutput,
			kStable, kTab, kUnique, kZero, kIgnoredValue, kIgnored
		};

		static const char* const kMonths[] = {
			"JAN", "FEB", "MAR", "APR", "MAY", "JUN", "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"
		};

		static const char kHumanUnits[] = "KMGTPEZYRQ";

		static thread_local std::uint64_t random_salt = 0;

	}  // namespace sort_detail

	using sort_detail::Key;
	using sort_detail::Span;
	using SortOptions = sort_detail::Options;

	static bool isSortAlpha(char c) {
		return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
	}

	static bool sortFail(const std::string& message) {
		perr("sort", message);
		return false;
	}

	static const std::vector<OptDef> kSortOptionDefs = {
		{ sort_detail::kBlanks,       'b', "ignore-leading-blanks", OptArg::None     },
		{ sort_detail::kDictionary,   'd', "dictionary-order",      OptArg::None     },
		{ sort_detail::kFold,         'f', "ignore-case",           OptArg::None     },
		{ sort_detail::kGeneral,      'g', "general-numeric-sort",  OptArg::None     },
		{ sort_detail::kHuman,        'h', "human-numeric-sort",    OptArg::None     },
		{ sort_detail::kPrintable,    'i', "ignore-nonprinting",    OptArg::None     },
		{ sort_detail::kMonth,        'M', "month-sort",            OptArg::None     },
		{ sort_detail::kNumeric,      'n', "numeric-sort",          OptArg::None     },
		{ sort_detail::kRandom,       'R', "random-sort",           OptArg::None     },
		{ sort_detail::kReverse,      'r', "reverse",               OptArg::None     },
		{ sort_detail::kVersion,      'V', "version-sort",          OptArg::None     },
		{ sort_detail::kSortWord,     0,   "sort",                  OptArg::Required },
		{ sort_detail::kCheck,        'c', nullptr,                 OptArg::None     },
		{ sort_detail::kCheck,        0,   "check",                 OptArg::Optional },
		{ sort_detail::kCheckQuiet,   'C', nullptr,                 OptArg::None     },
		{ sort_detail::kMerge,        'm', "merge",                 OptArg::None     },
		{ sort_detail::kKey,          'k', "key",                   OptArg::Required },
		{ sort_detail::kOutput,       'o', "output",                OptArg::Required },
		{ sort_detail::kStable,       's', "stable",                OptArg::None     },
		{ sort_detail::kTab,          't', "field-separator",       OptArg::Required },
		{ sort_detail::kUnique,       'u', "unique",                OptArg::None     },
		{ sort_detail::kZero,         'z', "zero-terminated",       OptArg::None     },
		{ sort_detail::kIgnoredValue, 'S', "buffer-size",           OptArg::Required },
		{ sort_detail::kIgnoredValue, 'T', "temporary-directory",   OptArg::Required },
		{ sort_detail::kIgnoredValue, 0,   "parallel",              OptArg::Required },
		{ sort_detail::kIgnoredValue, 0,   "batch-size",            OptArg::Required },
		{ sort_detail::kIgnoredValue, 0,   "random-source",         OptArg::Required },
		{ sort_detail::kIgnoredValue, 0,   "compress-program",      OptArg::Required },
	};

	static bool* sortFlagFor(char letter, Key& key) {
		switch (letter) {
		case 'd':
			return &key.dictionary;
		case 'f':
			return &key.fold;
		case 'i':
			return &key.printable;
		case 'r':
			return &key.reverse;
		case 'g':
			return &key.general;
		case 'h':
			return &key.human;
		case 'M':
			return &key.month;
		case 'n':
			return &key.numeric;
		case 'R':
			return &key.random;
		case 'V':
			return &key.version;
		default:
			return nullptr;
		}
	}

	// One ordering letter, as accepted both globally and after a -k position;
	// `at_end` says whether a `b` belongs to the start or the end position.
	static bool applySortLetter(char letter, Key& key, bool at_end) {
		if (letter == 'b') {
			(at_end ? key.skip_end_blanks : key.skip_start_blanks) = true;
			return true;
		}

		bool* flag = sortFlagFor(letter, key);
		if (flag == nullptr) return false;

		*flag = true;
		return true;
	}

	static std::string sortKeyLetters(const Key& key) {
		const bool flags[] = {
			key.skip_start_blanks || key.skip_end_blanks, key.dictionary, key.fold, key.general,
			key.printable && !key.dictionary, key.month, key.human, key.numeric, key.random,
			key.reverse, key.version
		};
		static const char kLetters[] = "bdfgiMhnRrV";

		std::string letters;
		for (std::size_t k = 0; k < sizeof(flags); ++k) {
			if (flags[k]) letters.push_back(kLetters[k]);
		}

		return letters;
	}

	static bool checkSortCompatibility(const Key& key) {
		const int orders = key.numeric + key.general + key.human + key.month + key.version
			+ key.random + (key.dictionary || key.printable);
		if (orders <= 1 && !(key.random && key.fold)) return true;

		return sortFail("options '-" + sortKeyLetters(key) + "' are incompatible");
	}

	static bool hasSpecialOrder(const Key& key) {
		return key.numeric || key.general || key.human || key.month || key.version || key.random;
	}

	static bool hasOrderingOptionsBesidesReverse(const Key& key) {
		return key.skip_start_blanks || key.skip_end_blanks || key.dictionary || key.printable
			|| key.fold || hasSpecialOrder(key);
	}

	static bool hasOrderingOptions(const Key& key) {
		return hasOrderingOptionsBesidesReverse(key) || key.reverse;
	}

	static bool readSortCount(const std::string& spec, std::size_t& i, std::size_t& out) {
		const std::size_t start = i;
		out = 0;
		while (i < spec.size() && isDigitChar(spec[i])) {
			const std::size_t digit = static_cast<std::size_t>(spec[i++] - '0');
			out = out > (SIZE_MAX - digit) / 10 ? SIZE_MAX : out * 10 + digit;
		}

		return i > start;
	}

	static const char* const kBadAfterDot = "invalid number after '.'";

	static bool badKeyCount(const std::string& spec, std::size_t at, const char* reason) {
		return sortFail(std::string(reason) + ": invalid count at start of '"
			+ spec.substr(at) + "'");
	}

	static bool badKeySpec(const std::string& spec, const char* reason) {
		return sortFail(std::string(reason) + ": invalid field specification '" + spec + "'");
	}

	static bool readKeyLetters(const std::string& spec, std::size_t& i, Key& key, bool at_end) {
		while (i < spec.size() && applySortLetter(spec[i], key, at_end)) ++i;
		return true;
	}

	static bool parseKeyStart(const std::string& spec, std::size_t& i, Key& key) {
		if (!readSortCount(spec, i, key.sword)) {
			return badKeyCount(spec, i, "invalid number at field start");
		}

		if (key.sword-- == 0) return badKeySpec(spec, "field number is zero");
		if (i < spec.size() && spec[i] == '.') {
			++i;
			if (!readSortCount(spec, i, key.schar)) return badKeyCount(spec, i, kBadAfterDot);
			if (key.schar-- == 0) return badKeySpec(spec, "character offset is zero");
		}

		return readKeyLetters(spec, i, key, false);
	}

	static bool parseKeyEnd(const std::string& spec, std::size_t& i, Key& key) {
		++i;
		if (!readSortCount(spec, i, key.eword)) {
			return badKeyCount(spec, i, "invalid number after ','");
		}
		if (key.eword-- == 0) return badKeySpec(spec, "field number is zero");

		if (i < spec.size() && spec[i] == '.') {
			++i;
			if (!readSortCount(spec, i, key.echar)) return badKeyCount(spec, i, kBadAfterDot);
		}

		return readKeyLetters(spec, i, key, true);
	}

	static bool parseKeySpec(const std::string& spec, Key& key) {
		std::size_t i = 0;
		if (!parseKeyStart(spec, i, key)) return false;

		if (i < spec.size() && spec[i] == ',' && !parseKeyEnd(spec, i, key)) return false;
		if (i < spec.size()) return badKeySpec(spec, "stray character in field spec");
		return true;
	}

	static bool parseSortTab(const std::string& value, int& tab) {
		if (value.empty()) return sortFail("empty tab");

		const bool is_nul = value == "\\0";
		if (value.size() > 1 && !is_nul) return sortFail("multi-character tab '" + value + "'");

		const int wanted = is_nul ? 0 : static_cast<unsigned char>(value[0]);
		if (tab >= 0 && tab != wanted) return sortFail("incompatible tabs");

		tab = wanted;
		return true;
	}

	static bool applySortWord(const std::string& word, Key& global) {
		static const char* const kWords[] = {
			"general-numeric", "human-numeric", "month", "numeric", "random", "version"
		};
		static const char kLetters[] = "ghMnRV";

		for (std::size_t k = 0; k < sizeof(kWords) / sizeof(kWords[0]); ++k) {
			if (word == kWords[k]) return applySortLetter(kLetters[k], global, false);
		}

		return sortFail("invalid argument '" + word + "' for '--sort'");
	}

	static bool applySortCheck(const OptHit& hit, SortOptions& options) {
		if (!hit.has_value || hit.value == "diagnose-first") {
			options.check = true;
			return true;
		}

		if (hit.value == "quiet" || hit.value == "silent") {
			options.check = true;
			options.check_quiet = true;
			return true;
		}

		return sortFail("invalid argument '" + hit.value + "' for '--check'");
	}

	static bool applySortKeyHit(const OptHit& hit, SortOptions& options) {
		Key key;
		if (!parseKeySpec(hit.value, key)) return false;

		options.keys.push_back(key);
		return true;
	}

	static bool applySortGlobalLetter(const OptHit& hit, SortOptions& options) {
		static const char kLetters[] = "bdfghiMnRrV";

		applySortLetter(kLetters[hit.id - sort_detail::kBlanks], options.global, false);
		if (options.global.skip_start_blanks) options.global.skip_end_blanks = true;
		return true;
	}

	static bool applySortHit(const OptHit& hit, SortOptions& options) {
		switch (hit.id) {
		case sort_detail::kSortWord:
			return applySortWord(hit.value, options.global);
		case sort_detail::kCheck:
			return applySortCheck(hit, options);
		case sort_detail::kCheckQuiet:
			options.check = true;
			options.check_quiet = true;
			return true;
		case sort_detail::kKey:
			return applySortKeyHit(hit, options);
		case sort_detail::kOutput:
			options.have_output = true;
			options.output = hit.value;
			return true;
		case sort_detail::kStable:
			options.stable = true;
			return true;
		case sort_detail::kTab:
			return parseSortTab(hit.value, options.tab);
		case sort_detail::kUnique:
			options.unique = true;
			return true;
		case sort_detail::kZero:
			options.terminator = '\0';
			return true;
		case sort_detail::kMerge:
		case sort_detail::kIgnoredValue:
			return true;
		default:
			return applySortGlobalLetter(hit, options);
		}
	}

	// GNU: a key without ordering options of its own inherits the global ones,
	// and global options with no -k make the whole line one such key.
	static void inheritGlobalOptions(SortOptions& options) {
		for (Key& key : options.keys) {
			if (hasOrderingOptions(key)) continue;

			const Key position = key;
			key = options.global;
			key.sword = position.sword;
			key.schar = position.schar;
			key.eword = position.eword;
			key.echar = position.echar;
		}

		if (options.keys.empty() && hasOrderingOptionsBesidesReverse(options.global)) {
			options.keys.push_back(options.global);
		}
	}

	static bool checkAllSortKeys(const SortOptions& options) {
		if (!checkSortCompatibility(options.global)) return false;

		for (const Key& key : options.keys) {
			if (!checkSortCompatibility(key)) return false;
		}

		return true;
	}

	static bool parseSortArgs(const std::vector<std::string>& args, SortOptions& options) {
		OptScanResult scan;
		if (!scanOptions("sort", args, kSortOptionDefs, scan)) return false;

		for (const OptHit& hit : scan.hits) {
			if (!applySortHit(hit, options)) return false;
		}

		if (!checkAllSortKeys(options)) return false;

		inheritGlobalOptions(options);
		options.files = scan.operands;
		if (options.check && options.files.size() > 1) {
			return sortFail("extra operand '" + options.files[1] + "' not allowed with -c");
		}

		if (options.files.empty()) options.files.push_back("-");
		return true;
	}

	static const char* skipSortBlanks(const char* p, const char* lim) {
		while (p < lim && isBlankChar(*p)) ++p;
		return p;
	}

	static const char* skipSortField(const char* p, const char* lim, int tab) {
		if (tab >= 0) {
			while (p < lim && static_cast<unsigned char>(*p) != tab) ++p;
			return p;
		}

		p = skipSortBlanks(p, lim);
		while (p < lim && !isBlankChar(*p)) ++p;
		return p;
	}

	static const char* keyBegin(std::string_view line, const Key& key, int tab) {
		const char* p = line.data();
		const char* lim = p + line.size();
		for (std::size_t word = key.sword; p < lim && word > 0; --word) {
			p = skipSortField(p, lim, tab);
			if (tab >= 0 && p < lim) ++p;
		}

		if (key.skip_start_blanks) p = skipSortBlanks(p, lim);
		return p + (std::min)(key.schar, static_cast<std::size_t>(lim - p));
	}

	static const char* keyLimit(std::string_view line, const Key& key, int tab) {
		const char* p = line.data();
		const char* lim = p + line.size();
		if (key.eword == SIZE_MAX) return lim;

		std::size_t word = key.echar == 0 ? key.eword + 1 : key.eword;
		while (p < lim && word > 0) {
			--word;
			p = skipSortField(p, lim, tab);
			if (tab >= 0 && p < lim && (word > 0 || key.echar != 0)) ++p;
		}

		if (key.echar == 0) return p;
		if (key.skip_end_blanks) p = skipSortBlanks(p, lim);
		return p + (std::min)(key.echar, static_cast<std::size_t>(lim - p));
	}

	static Span keySpan(std::string_view line, const Key& key, int tab) {
		const char* begin = keyBegin(line, key, tab);
		const char* end = keyLimit(line, key, tab);
		return Span{ begin, (std::max)(begin, end) };
	}

	static int compareBytes(Span a, Span b) {
		const std::size_t la = static_cast<std::size_t>(a.end - a.begin);
		const std::size_t lb = static_cast<std::size_t>(b.end - b.begin);
		const int diff = std::memcmp(a.begin, b.begin, (std::min)(la, lb));
		if (diff != 0) return diff < 0 ? -1 : 1;
		return la < lb ? -1 : la > lb ? 1 : 0;
	}

	static bool sortIgnores(const Key& key, unsigned char c) {
		const char ch = static_cast<char>(c);
		if (key.dictionary) return !(isBlankChar(ch) || isSortAlpha(ch) || isDigitChar(ch));
		return key.printable && !(c >= 0x20 && c < 0x7F);
	}

	static unsigned char sortTranslate(const Key& key, unsigned char c) {
		if (key.fold && c >= 'a' && c <= 'z') return static_cast<unsigned char>(c - 'a' + 'A');
		return c;
	}

	static const char* skipSortIgnored(Span span, const Key& key) {
		const char* p = span.begin;
		while (p < span.end && sortIgnores(key, static_cast<unsigned char>(*p))) ++p;
		return p;
	}

	static int compareFiltered(Span a, Span b, const Key& key) {
		for (;;) {
			a.begin = skipSortIgnored(a, key);
			b.begin = skipSortIgnored(b, key);
			if (a.begin >= a.end || b.begin >= b.end) break;

			const int ca = sortTranslate(key, static_cast<unsigned char>(*a.begin++));
			const int cb = sortTranslate(key, static_cast<unsigned char>(*b.begin++));
			if (ca != cb) return ca < cb ? -1 : 1;
		}

		return (a.begin < a.end) - (b.begin < b.end);
	}

	// The digits stay where they are in the line: a numeric key sort parses
	// two numbers per comparison, and copying them cost an allocation each.
	struct SortNumber {
		bool negative = false;
		Span whole{ nullptr, nullptr };
		Span fraction{ nullptr, nullptr };
		const char* end = nullptr;
	};

	static std::size_t spanSize(Span span) {
		return static_cast<std::size_t>(span.end - span.begin);
	}

	static SortNumber parseSortNumber(Span span) {
		SortNumber number;
		const char* p = skipSortBlanks(span.begin, span.end);
		if (p < span.end && *p == '-') {
			number.negative = true;
			++p;
		}

		while (p < span.end && *p == '0') ++p;
		number.whole.begin = p;
		while (p < span.end && isDigitChar(*p)) ++p;
		number.whole.end = p;
		number.fraction = { p, p };
		if (p < span.end && *p == '.') {
			number.fraction.begin = ++p;
			while (p < span.end && isDigitChar(*p)) ++p;
			number.fraction.end = p;
		}

		Span& fraction = number.fraction;
		while (fraction.end > fraction.begin && fraction.end[-1] == '0') --fraction.end;
		if (spanSize(number.whole) == 0 && spanSize(fraction) == 0) number.negative = false;
		number.end = p;
		return number;
	}

	// As std::string::compare: byte by byte, then the shorter first.
	static int compareDigits(Span a, Span b) {
		const std::size_t common = (std::min)(spanSize(a), spanSize(b));
		const int diff = common == 0 ? 0 : std::memcmp(a.begin, b.begin, common);
		if (diff != 0) return diff < 0 ? -1 : 1;
		if (spanSize(a) == spanSize(b)) return 0;
		return spanSize(a) < spanSize(b) ? -1 : 1;
	}

	static int compareMagnitude(const SortNumber& a, const SortNumber& b) {
		const std::size_t wa = spanSize(a.whole);
		const std::size_t wb = spanSize(b.whole);
		if (wa != wb) return wa < wb ? -1 : 1;

		const int whole = compareDigits(a.whole, b.whole);
		if (whole != 0) return whole;
		return compareDigits(a.fraction, b.fraction);
	}

	static int compareSortNumbers(const SortNumber& a, const SortNumber& b) {
		if (a.negative != b.negative) return a.negative ? -1 : 1;

		const int magnitude = compareMagnitude(a, b);
		return a.negative ? -magnitude : magnitude;
	}

	static int humanUnitOrder(const SortNumber& number, Span span) {
		if (spanSize(number.whole) == 0 && spanSize(number.fraction) == 0) return 0;
		if (number.end >= span.end) return 0;

		const char unit = *number.end == 'k' ? 'K' : *number.end;
		const char* found = std::strchr(sort_detail::kHumanUnits, unit);
		if (unit == '\0' || found == nullptr) return 0;

		const int order = static_cast<int>(found - sort_detail::kHumanUnits) + 1;
		return number.negative ? -order : order;
	}

	static int compareHuman(Span a, Span b) {
		const SortNumber na = parseSortNumber(a);
		const SortNumber nb = parseSortNumber(b);
		const int ua = humanUnitOrder(na, a);
		const int ub = humanUnitOrder(nb, b);
		if (ua != ub) return ua < ub ? -1 : 1;
		return compareSortNumbers(na, nb);
	}

	// Exact while the digits fit a double and the power of ten has no error:
	// one division then rounds as strtold would.
	static bool readPlainDecimal(Span span, double& value) {
		constexpr std::int64_t kMostDigits = 100000000000000;
		const char* p = skipSortBlanks(span.begin, span.end);
		const bool negative = p < span.end && *p == '-';
		if (negative) ++p;

		const char* start = p;
		std::int64_t digits = 0;
		double scale = 1;
		bool fraction = false;
		for (; p < span.end && digits < kMostDigits && scale < 1e15; ++p) {
			if (*p == '.' && !fraction) {
				fraction = true;
				continue;
			}

			if (!isDigitChar(*p)) break;
			digits = digits * 10 + (*p - '0');
			if (fraction) scale *= 10;
		}

		const bool ended = p == span.end || isBlankChar(*p);
		value = static_cast<double>(negative ? -digits : digits) / scale;
		return ended && p > start && isDigitChar(*start);
	}

	static bool readGeneralNumber(Span span, double& value) {
		if (readPlainDecimal(span, value)) return true;

		const std::string text(span.begin, span.end);
		char* end = nullptr;
		value = std::strtod(text.c_str(), &end);
		return end != text.c_str();
	}

	// The number as an integer in the same order: no number at all first,
	// then NaN, then from minus to plus infinity.
	static std::uint64_t generalOrder(Span span) {
		constexpr std::uint64_t kSignBit = 1ULL << 63;
		double value = 0;
		if (!readGeneralNumber(span, value)) return 0;
		if (value != value) return 1;
		if (value == 0) return kSignBit;

		std::uint64_t bits = 0;
		std::memcpy(&bits, &value, sizeof(bits));
		return (bits & kSignBit) != 0 ? ~bits : bits | kSignBit;
	}

	static int compareOrders(std::uint64_t a, std::uint64_t b) {
		return a < b ? -1 : a > b ? 1 : 0;
	}

	static int sortMonth(Span span) {
		const char* p = skipSortBlanks(span.begin, span.end);
		if (span.end - p < 3) return 0;

		for (int month = 0; month < 12; ++month) {
			bool same = true;
			for (int k = 0; k < 3 && same; ++k) {
				const char c = p[k] >= 'a' && p[k] <= 'z' ? static_cast<char>(p[k] - 'a' + 'A')
					: p[k];
				same = c == sort_detail::kMonths[month][k];
			}

			if (same) return month + 1;
		}

		return 0;
	}

	static const char kVersionTextEnd = 2;

	// '~' sorts before the end of the text, letters after it, the rest last.
	static std::array<char, 256> buildVersionBytes() {
		std::array<char, 256> bytes{};
		int next = kVersionTextEnd + 1;
		for (int c = 0; c < 256; ++c) {
			if (isSortAlpha(static_cast<char>(c))) bytes[c] = static_cast<char>(next++);
		}

		for (int c = 0; c < 256; ++c) {
			if (bytes[c] == 0 && !isDigitChar(static_cast<char>(c))) {
				bytes[c] = static_cast<char>(next++);
			}
		}

		bytes['~'] = kVersionTextEnd - 1;
		return bytes;
	}

	static const char* appendVersionText(std::string& out, const char* p, const char* end) {
		static const std::array<char, 256> bytes = buildVersionBytes();
		for (; p < end && !isDigitChar(*p); ++p) {
			out.push_back(bytes[static_cast<unsigned char>(*p)]);
		}

		out.push_back(kVersionTextEnd);
		return p;
	}

	// How many digits there are, then the digits: the longer number is the
	// larger one once its leading zeros are gone.
	static const char* appendVersionNumber(std::string& out, const char* p, const char* end) {
		constexpr std::size_t kLongCount = 255;
		while (p < end && *p == '0') ++p;

		const char* start = p;
		while (p < end && isDigitChar(*p)) ++p;

		const std::size_t count = static_cast<std::size_t>(p - start);
		out.push_back(static_cast<char>((std::min)(count, kLongCount)));
		if (count >= kLongCount) {
			for (int shift = 56; shift >= 0; shift -= 8) {
				out.push_back(static_cast<char>(static_cast<std::uint64_t>(count) >> shift));
			}
		}

		out.append(start, p);
		return p;
	}

	// Debian's verrevcmp order, as gnulib's filevercmp uses it, turned into
	// bytes that memcmp puts in that order.
	static void appendVersionParts(std::string& out, const char* p, std::size_t length) {
		const char* end = p + length;
		while (p < end) {
			p = appendVersionText(out, p, end);
			p = appendVersionNumber(out, p, end);
		}

		out.push_back(kVersionTextEnd);
	}

	static bool isVersionSuffixChar(char c) {
		return isSortAlpha(c) || isDigitChar(c) || c == '~';
	}

	// Length of `s` without its longest suffix matching (\.[A-Za-z~][A-Za-z0-9~]*)*$.
	static std::size_t versionPrefixLength(const char* s, std::size_t n) {
		std::size_t prefix = 0;
		std::size_t i = 0;
		while (i < n) {
			++i;
			prefix = i;
			while (i + 1 < n && s[i] == '.' && (isSortAlpha(s[i + 1]) || s[i + 1] == '~')) {
				for (i += 2; i < n && isVersionSuffixChar(s[i]); ++i) continue;
			}
		}

		return prefix;
	}

	// Nothing, ".", "..", then the other names with a leading dot.
	static char versionLeadByte(Span span) {
		const std::size_t length = spanSize(span);
		if (length == 0) return 0;
		if (span.begin[0] != '.') return 4;
		if (length == 1) return 1;
		return length == 2 && span.begin[1] == '.' ? 2 : 3;
	}

	static void appendVersionKey(std::string& out, Span span) {
		const char lead = versionLeadByte(span);
		out.push_back(lead);
		if (lead < 3) return;

		appendVersionParts(out, span.begin, versionPrefixLength(span.begin, spanSize(span)));
		appendVersionParts(out, span.begin, spanSize(span));
	}

	static int compareVersion(Span a, Span b) {
		std::string ka;
		std::string kb;
		appendVersionKey(ka, a);
		appendVersionKey(kb, b);
		return compareBytes({ ka.data(), ka.data() + ka.size() },
			{ kb.data(), kb.data() + kb.size() });
	}

	int compareVersions(const std::string& a, const std::string& b) {
		return compareVersion({ a.data(), a.data() + a.size() }, { b.data(), b.data() + b.size() });
	}

	static std::uint64_t randomKeyHash(Span span) {
		std::uint64_t hash = 1469598103934665603ULL ^ sort_detail::random_salt;
		for (const char* p = span.begin; p < span.end; ++p) {
			hash ^= static_cast<unsigned char>(*p);
			hash *= 1099511628211ULL;
		}

		return hash;
	}

	static int compareRandom(Span a, Span b) {
		const std::uint64_t ha = randomKeyHash(a);
		const std::uint64_t hb = randomKeyHash(b);
		if (ha != hb) return ha < hb ? -1 : 1;
		return compareBytes(a, b);
	}

	static int compareKeySpans(Span a, Span b, const Key& key) {
		if (key.numeric) return compareSortNumbers(parseSortNumber(a), parseSortNumber(b));
		if (key.general) return compareOrders(generalOrder(a), generalOrder(b));
		if (key.human) return compareHuman(a, b);
		if (key.month) return sortMonth(a) - sortMonth(b);
		if (key.version) return compareVersion(a, b);
		if (key.random) return compareRandom(a, b);
		if (key.dictionary || key.printable || key.fold) return compareFiltered(a, b, key);
		return compareBytes(a, b);
	}

	static int compareKeysFrom(std::string_view a, std::string_view b,
			const SortOptions& options, std::size_t first) {
		for (std::size_t k = first; k < options.keys.size(); ++k) {
			const Key& key = options.keys[k];
			const Span sa = keySpan(a, key, options.tab);
			const Span sb = keySpan(b, key, options.tab);
			const int diff = compareKeySpans(sa, sb, key);
			if (diff != 0) return key.reverse ? -diff : diff;
		}

		return 0;
	}

	// The last-resort comparison of the whole lines.
	static int compareWhole(std::string_view a, std::string_view b, const SortOptions& options) {
		const int diff = a.compare(b);
		return options.global.reverse ? -diff : diff;
	}

	static int compareFromKey(std::string_view a, std::string_view b, const SortOptions& options,
			std::size_t first) {
		if (!options.keys.empty()) {
			const int diff = compareKeysFrom(a, b, options, first);
			if (diff != 0 || options.unique || options.stable) return diff;
		}

		return compareWhole(a, b, options);
	}

	// A number as one integer in the same order, so that most comparisons
	// need not look at the text: how many digits stand before the point,
	// then the first 17 digits. Longer numbers can share a rank and differ.
	struct NumberRank {
		std::int64_t value = 0;
		bool exact = false;
	};

	static NumberRank rankSortNumber(const SortNumber& number) {
		constexpr std::size_t kRankDigits = 17;
		constexpr std::size_t kMostWholeDigits = 63;
		constexpr int kDigitBits = 57;

		const std::size_t whole = spanSize(number.whole);
		const std::size_t fraction = spanSize(number.fraction);
		std::int64_t digits = 0;
		for (std::size_t k = 0; k < kRankDigits; ++k) {
			char digit = '0';
			if (k < whole)                 digit = number.whole.begin[k];
			else if (k - whole < fraction) digit = number.fraction.begin[k - whole];
			digits = digits * 10 + (digit - '0');
		}

		const auto magnitude = static_cast<std::int64_t>((std::min)(whole, kMostWholeDigits));
		const std::int64_t rank = (magnitude << kDigitBits) | digits;
		return { number.negative ? -rank : rank, whole + fraction <= kRankDigits };
	}

	static std::uint64_t unsignedOrder(std::int64_t rank) {
		return static_cast<std::uint64_t>(rank) ^ (1ULL << 63);
	}

	// A line with its first key found once: the sort looks at each line many
	// times, and finding a key far into the line each time was most of the
	// cost of a keyed sort.
	struct SortLine {
		std::string_view text;
		Span key;
		/// Two such lines whose orders are equal have equal keys.
		bool exact;
	};

	/// What is sorted: the order decides, and only among equals the line.
	struct SortItem {
		std::uint64_t order;
		SortLine* line;
	};

	struct ComesBefore {
		bool operator()(const SortItem& a, const SortItem& b) const {
			return a.order != b.order ? a.order < b.order : a.line < b.line;
		}
	};

	static bool isTextKey(const Key& key) {
		return !(key.numeric || key.general || key.human || key.month || key.random);
	}

	static bool isRewrittenKey(const Key& key) {
		return isTextKey(key) && (key.version || key.dictionary || key.printable || key.fold);
	}

	static void appendRewrittenKey(std::string& out, Span span, const Key& key) {
		if (key.version) {
			appendVersionKey(out, span);
			return;
		}

		for (const char* p = span.begin; p < span.end; ++p) {
			const unsigned char byte = static_cast<unsigned char>(*p);
			if (!sortIgnores(key, byte)) out.push_back(static_cast<char>(sortTranslate(key, byte)));
		}
	}

	// The unit decides first; it takes the top bits, and the number's rank
	// gives up its last digits for them.
	static std::uint64_t humanOrder(Span span) {
		constexpr int kUnitBits = 5;
		constexpr int kLowestUnit = -10;
		const SortNumber number = parseSortNumber(span);
		const std::uint64_t unit = static_cast<std::uint64_t>(humanUnitOrder(number, span)
			- kLowestUnit);
		const std::uint64_t rank = unsignedOrder(rankSortNumber(number).value);
		return (unit << (64 - kUnitBits)) | (rank >> kUnitBits);
	}

	static SortItem rankSortLine(SortLine& line, const Key& key) {
		line.exact = key.general || key.month;
		if (key.general) return { generalOrder(line.key), &line };
		if (key.month)   return { static_cast<std::uint64_t>(sortMonth(line.key)), &line };
		if (key.random)  return { randomKeyHash(line.key), &line };
		if (key.human)   return { humanOrder(line.key), &line };

		const NumberRank rank = rankSortNumber(parseSortNumber(line.key));
		line.exact = rank.exact;
		return { unsignedOrder(rank.value), &line };
	}

	static const std::size_t kTextOrderBytes = 7;

	// Seven bytes of the text and how many of them there are, 8 for more.
	static std::uint64_t textOrder(Span span, std::size_t depth) {
		const std::size_t left = spanSize(span) - depth;
		const char* p = span.begin + depth;
		std::uint64_t order = 0;
		if (left > kTextOrderBytes) {
			std::memcpy(&order, p, sizeof(order));
			return (_byteswap_uint64(order) | 0xFF) ^ (0xFF ^ (kTextOrderBytes + 1));
		}

		for (std::size_t k = 0; k < kTextOrderBytes; ++k) {
			order = (order << 8) | (k < left ? static_cast<unsigned char>(p[k]) : 0);
		}

		return (order << 8) | left;
	}

	typedef std::array<std::size_t, 256> ByteCounts;

	static std::array<ByteCounts, 8> countOrderBytes(const std::vector<SortItem>& items) {
		std::array<ByteCounts, 8> counts{};
		for (const SortItem& item : items) {
			for (std::size_t byte = 0; byte < 8; ++byte) {
				++counts[byte][(item.order >> (8 * byte)) & 0xFF];
			}
		}

		return counts;
	}

	static void scatterByByte(std::vector<SortItem>& items, std::vector<SortItem>& spare,
			const ByteCounts& counts, std::size_t byte) {
		ByteCounts places{};
		for (std::size_t k = 1; k < places.size(); ++k) places[k] = places[k - 1] + counts[k - 1];

		for (const SortItem& item : items) {
			spare[places[(item.order >> (8 * byte)) & 0xFF]++] = item;
		}

		items.swap(spare);
	}

	// A radix sort, least significant byte first: no comparison to guess
	// wrong, and equal orders stay as they were. Bytes all items share cost
	// nothing.
	static void sortByOrder(std::vector<SortItem>& items) {
		if (items.empty()) return;

		const std::array<ByteCounts, 8> counts = countOrderBytes(items);
		std::vector<SortItem> spare(items.size());
		for (std::size_t byte = 0; byte < counts.size(); ++byte) {
			const std::size_t shared = counts[byte][(items[0].order >> (8 * byte)) & 0xFF];
			if (shared != items.size()) scatterByByte(items, spare, counts[byte], byte);
		}
	}

	/**
	 * Sorts integers made from the lines instead of comparing the lines: most
	 * of them differ in the first bytes, or in the number itself. Lines that
	 * share an integer are then told apart among themselves.
	 */
	class LineSorter {
	public:
		LineSorter(std::vector<SortLine>& lines, const SortOptions& options)
			: lines_(lines), options_(options) {
		}

		std::vector<SortItem> run() {
			findKeys();
			items_.reserve(lines_.size());
			if (options_.keys.empty() || isTextKey(options_.keys[0])) sortByTextKey();
			else                                                      sortByRank();
			if (options_.unique) dropRepeats();
			return std::move(items_);
		}

	private:
		/// Items that are equal in the first @c depth bytes of their keys.
		struct Run {
			std::size_t begin;
			std::size_t end;
			std::size_t depth;
		};

		void findKeys() {
			for (SortLine& line : lines_) {
				const char* begin = line.text.data();
				line.key = options_.keys.empty() ? Span{ begin, begin + line.text.size() }
					: keySpan(line.text, options_.keys[0], options_.tab);
			}

			if (!options_.keys.empty() && isRewrittenKey(options_.keys[0])) rewriteKeys();
		}

		void rewriteKeys() {
			std::vector<std::size_t> ends;
			ends.reserve(lines_.size());
			for (const SortLine& line : lines_) {
				appendRewrittenKey(rewritten_, line.key, options_.keys[0]);
				ends.push_back(rewritten_.size());
			}

			const char* begin = rewritten_.data();
			for (std::size_t k = 0; k < lines_.size(); ++k) {
				const char* end = rewritten_.data() + ends[k];
				lines_[k].key = { begin, end };
				begin = end;
			}
		}

		void sortByTextKey() {
			for (SortLine& line : lines_) items_.push_back({ 0, &line });

			const bool keyed = !options_.keys.empty();
			sortByText({ 0, items_.size(), 0 },
				keyed ? options_.keys[0].reverse : options_.global.reverse, keyed);
		}

		void sortByRank() {
			const Key& key = options_.keys[0];
			for (SortLine& line : lines_) {
				SortItem item = rankSortLine(line, key);
				if (key.reverse) item.order = ~item.order;
				items_.push_back(item);
			}

			sortItems({ 0, items_.size(), 0 });
			for (std::size_t begin = 0; begin < items_.size() && !commandInterrupted();) {
				const std::size_t end = equalRunEnd(begin, items_.size());
				if (end - begin > 1) settleRank({ begin, end, 0 });
				begin = end;
			}
		}

		std::size_t equalRunEnd(std::size_t begin, std::size_t limit) const {
			std::size_t end = begin + 1;
			while (end < limit && items_[end].order == items_[begin].order) ++end;
			return end;
		}

		void settleRank(const Run& run) {
			const auto inexact = [](const SortItem& item) { return !item.line->exact; };
			if (std::none_of(at(run.begin), at(run.end), inexact)) {
				settleTies(run);
				return;
			}

			stableSort(run, [this](const SortLine& a, const SortLine& b) {
				return compareFromKey(a.text, b.text, options_, 0);
			});
		}

		// Seven bytes at a time, and only within the runs still equal.
		// @p keyed: the text is the first key, so equal ones go on to the next.
		void sortByText(const Run& whole, bool reverse, bool keyed) {
			constexpr std::size_t kSmallRun = 12;
			std::vector<Run> pending{ whole };
			while (!pending.empty() && !commandInterrupted()) {
				const Run run = pending.back();
				pending.pop_back();
				if (run.end - run.begin <= kSmallRun) {
					sortSmallRun(run, reverse, keyed);
					continue;
				}

				orderByText(run, reverse);
				splitByText(run, reverse, keyed, pending);
			}
		}

		void sortSmallRun(const Run& run, bool reverse, bool keyed) {
			stableSort(run, [&](const SortLine& a, const SortLine& b) {
				const int diff = compareBytes(a.key, b.key);
				if (diff != 0) return reverse ? -diff : diff;
				return keyed ? compareFromKey(a.text, b.text, options_, 1) : 0;
			});
		}

		void orderByText(const Run& run, bool reverse) {
			bool all_equal = true;
			for (std::size_t k = run.begin; k < run.end; ++k) {
				const std::uint64_t order = textOrder(items_[k].line->key, run.depth);
				items_[k].order = reverse ? ~order : order;
				all_equal = all_equal && items_[k].order == items_[run.begin].order;
			}

			if (!all_equal) sortItems(run);
		}

		void sortItems(const Run& run) {
			constexpr std::size_t kWorthRadix = 2000;
			const std::size_t count = run.end - run.begin;
			if (count == items_.size() && count >= kWorthRadix) sortByOrder(items_);
			else std::sort(at(run.begin), at(run.end), ComesBefore());
		}

		void splitByText(const Run& run, bool reverse, bool keyed, std::vector<Run>& pending) {
			for (std::size_t begin = run.begin; begin < run.end;) {
				const std::size_t end = equalRunEnd(begin, run.end);
				const std::uint64_t order = reverse ? ~items_[begin].order : items_[begin].order;
				const bool more = (order & 0xFF) > kTextOrderBytes;
				const Run equal{ begin, end, run.depth + kTextOrderBytes };
				begin = end;
				if (equal.end - equal.begin == 1) continue;

				if (more)       pending.push_back(equal);
				else if (keyed) settleTies(equal);
			}
		}

		// The first keys are equal; the lines are still in input order.
		void settleTies(const Run& run) {
			if (options_.keys.size() > 1) {
				stableSort(run, [this](const SortLine& a, const SortLine& b) {
					return compareFromKey(a.text, b.text, options_, 1);
				});
				return;
			}

			if (options_.unique || options_.stable) return;

			for (std::size_t k = run.begin; k < run.end; ++k) {
				SortLine& line = *items_[k].line;
				line.key = { line.text.data(), line.text.data() + line.text.size() };
			}

			sortByText({ run.begin, run.end, 0 }, options_.global.reverse, false);
		}

		template <typename Compare>
		void stableSort(const Run& run, Compare compare) {
			std::stable_sort(at(run.begin), at(run.end),
				[&](const SortItem& a, const SortItem& b) {
					return !commandInterrupted() && compare(*a.line, *b.line) < 0;
				});
		}

		void dropRepeats() {
			const auto same = [this](const SortItem& a, const SortItem& b) {
				return compareFromKey(a.line->text, b.line->text, options_, 0) == 0;
			};
			items_.erase(std::unique(items_.begin(), items_.end(), same), items_.end());
		}

		std::vector<SortItem>::iterator at(std::size_t index) {
			return items_.begin() + static_cast<std::ptrdiff_t>(index);
		}

		std::vector<SortLine>& lines_;
		const SortOptions& options_;
		std::vector<SortItem> items_;
		std::string rewritten_;
	};

	/// The input's texts, which the lines point into.
	struct SortInput {
		std::list<std::string> texts;
		std::vector<SortLine> lines;
	};

	static void splitSortLines(const std::string& text, char terminator,
			std::vector<SortLine>& lines) {
		const char* p = text.data();
		const char* end = p + text.size();
		while (p < end) {
			const void* found = std::memchr(p, terminator, static_cast<std::size_t>(end - p));
			const char* stop = found == nullptr ? end : static_cast<const char*>(found);
			const std::string_view line(p, static_cast<std::size_t>(stop - p));
			lines.push_back({ line, Span{ nullptr, nullptr }, false });
			p = stop + 1;
		}
	}

	static bool readSortInput(Executor& exec, const std::string& path, char terminator,
			SortInput& input) {
		FILE* stream = path == "-" ? cmdIn() : fopenNative(exec, path, "rb");
		if (stream == nullptr) {
			return sortFail("cannot read: " + path + ": " + std::strerror(errno));
		}

		input.texts.emplace_back();
		appendStreamText(stream, input.texts.back());
		if (stream != cmdIn()) std::fclose(stream);

		splitSortLines(input.texts.back(), terminator, input.lines);
		return true;
	}

	static int checkSorted(const std::vector<SortLine>& lines, const SortOptions& options) {
		for (std::size_t k = 1; k < lines.size(); ++k) {
			const int diff = compareFromKey(lines[k - 1].text, lines[k].text, options, 0);
			if (diff < 0 || (diff == 0 && !options.unique)) continue;

			if (!options.check_quiet) {
				std::fprintf(cmdErr(), "wbsh: sort: %s:%zu: disorder: ",
					options.files[0].c_str(), k + 1);
				std::fwrite(lines[k].text.data(), 1, lines[k].text.size(), cmdErr());
				std::fputc('\n', cmdErr());
			}

			return 1;
		}

		return 0;
	}

	static void writeSortedLines(FILE* out, const std::vector<SortItem>& items, char terminator) {
		BlockWriter writer(out);
		for (const SortItem& item : items) {
			writer.text().append(item.line->text).push_back(terminator);
			if (!writer.drain()) return;
		}
	}

	static bool writeSortOutput(Executor& exec, const std::vector<SortItem>& items,
			const SortOptions& options) {
		FILE* out = options.have_output ? fopenNative(exec, options.output, "wb") : cmdOut();
		if (out == nullptr) {
			return sortFail("open failed: " + options.output + ": " + std::strerror(errno));
		}

		writeSortedLines(out, items, options.terminator);
		if (out != cmdOut()) std::fclose(out);
		std::fflush(cmdOut());
		return true;
	}

	static void seedRandomSort(const SortOptions& options) {
		for (const Key& key : options.keys) {
			if (!key.random) continue;

			std::random_device device;
			sort_detail::random_salt = (static_cast<std::uint64_t>(device()) << 32) ^ device();
			return;
		}
	}

	static int builtin_sort(Executor& exec, const std::vector<std::string>& args) {
		SortOptions options;
		if (!parseSortArgs(args, options)) return 2;

		SortInput input;
		for (const auto& file : options.files) {
			if (!readSortInput(exec, file, options.terminator, input)) return 2;
		}

		if (options.check) return checkSorted(input.lines, options);

		seedRandomSort(options);
		const std::vector<SortItem> items = LineSorter(input.lines, options).run();
		if (commandInterrupted()) return 2;
		return writeSortOutput(exec, items, options) ? 0 : 2;
	}

	void registerSortBuiltin(Executor& exec) {
		exec.registerBuiltin("sort", builtin_sort);
	}

}  // namespace wbsh
