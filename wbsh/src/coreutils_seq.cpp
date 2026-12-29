/**
 * @file coreutils_seq.cpp
 * @brief `seq`: decimal numbers are counted as scaled integers, so 0.1 steps
 *        add up exactly; everything else is counted in floating point.
 */

#include "coreutils_internal.h"

#include <algorithm>
#include <cctype>
#include <climits>
#include <cmath>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "asciitext.h"
#include "blockwriter.h"
#include "commandio.h"
#include "executor.h"
#include "numparse.h"
#include "optscan.h"

namespace wbsh::seq_detail {

	static const std::size_t kFlushBytes = 64 * 1024;
	static const int kMaxFraction = 18;

	struct Number {
		std::string text;
		double value = 0;
		/// A decimal literal such as -1.50 or 2e3; not hexadecimal, inf or nan.
		bool decimal = false;
		bool negative = false;
		/// The digits without sign and point; the last `fraction` of them
		/// follow the point.
		std::string digits;
		int fraction = 0;
	};

	struct Request {
		std::string separator = "\n";
		std::string format;
		bool has_format = false;
		bool equal_width = false;
		Number first;
		Number step;
		Number last;
	};

	static const std::vector<OptDef> kSeqOptions = {
		{ 'f', 'f', "format",      OptArg::Required },
		{ 's', 's', "separator",   OptArg::Required },
		{ 'w', 'w', "equal-width", OptArg::None },
	};

	static bool takeExponent(const std::string& text, std::size_t at, int& exponent) {
		if (at == text.size()) return true;
		if (text[at] != 'e' && text[at] != 'E') return false;
		return parseInt(text.substr(at + 1), exponent) && std::abs(exponent) <= INT_MAX / 2;
	}

	static void shiftPoint(Number& number, int exponent) {
		number.fraction -= exponent;
		if (number.fraction >= 0) return;

		number.digits.append(static_cast<std::size_t>(-number.fraction), '0');
		number.fraction = 0;
	}

	// One digit before the point at least: .5 is written 0.5.
	static void padIntegerPart(Number& number) {
		const std::size_t wanted = static_cast<std::size_t>(number.fraction) + 1;
		if (number.digits.size() >= wanted) return;
		number.digits.insert(0, wanted - number.digits.size(), '0');
	}

	static bool readDecimal(Number& number) {
		const std::string& text = number.text;
		std::size_t at = 0;
		if (text[at] == '-' || text[at] == '+') number.negative = text[at++] == '-';

		bool after_point = false;
		for (; at < text.size() && (isDigitChar(text[at]) || (text[at] == '.' && !after_point)); ++at) {
			if (text[at] == '.') {
				after_point = true;
				continue;
			}

			number.digits.push_back(text[at]);
			if (after_point) ++number.fraction;
		}

		int exponent = 0;
		if (number.digits.empty() || !takeExponent(text, at, exponent)) return false;
		if (std::abs(exponent) > kMaxFraction * 2 || number.fraction > kMaxFraction) return false;

		shiftPoint(number, exponent);
		padIntegerPart(number);
		return true;
	}

	static bool readNumber(const std::string& text, Number& number) {
		std::size_t used = 0;
		number.text = text.substr((std::min)(text.find_first_not_of(" \t\n"), text.size()));
		if (!parseDouble(number.text, number.value, &used) || used != number.text.size()) {
			perr("seq", "invalid floating point argument: '" + text + "'");
			return false;
		}

		if (std::isnan(number.value)) {
			perr("seq", "invalid 'not-a-number' argument: '" + text + "'");
			return false;
		}

		number.decimal = readDecimal(number);
		return true;
	}

	static bool readOperands(const std::vector<std::string>& operands, Request& request) {
		if (operands.empty()) {
			perr("seq", "missing operand");
			return false;
		}

		if (operands.size() > 3) {
			perr("seq", "extra operand '" + operands[3] + "'");
			return false;
		}

		const std::string first = operands.size() > 1 ? operands[0] : "1";
		const std::string step = operands.size() > 2 ? operands[1] : "1";
		if (!readNumber(first, request.first) || !readNumber(step, request.step)) return false;
		if (!readNumber(operands.back(), request.last)) return false;
		if (request.step.value != 0) return true;

		perr("seq", "invalid Zero increment value: '" + step + "'");
		return false;
	}

	// The index just past the directive that starts at @p percent, or npos.
	static std::size_t directiveEnd(const std::string& format, std::size_t percent) {
		std::size_t at = format.find_first_not_of("-+#0 '", percent + 1);
		if (at != std::string::npos) at = format.find_first_not_of("0123456789", at);
		if (at != std::string::npos && format[at] == '.') {
			at = format.find_first_not_of("0123456789", at + 1);
		}

		if (at != std::string::npos && format[at] == 'L') ++at;
		if (at >= format.size()) return std::string::npos;
		return std::string("efgaEFGA").find(format[at]) == std::string::npos
			? std::string::npos : at + 1;
	}

	static std::size_t findDirective(const std::string& format, std::size_t from) {
		for (std::size_t at = from; at < format.size(); ++at) {
			if (format[at] != '%') continue;
			if (at + 1 >= format.size() || format[at + 1] != '%') return at;
			++at;
		}

		return std::string::npos;
	}

	static bool formatError(const std::string& format, const std::string& problem) {
		perr("seq", "format '" + format + "' " + problem);
		return false;
	}

	static std::string unknownDirective(const std::string& format, std::size_t percent) {
		std::size_t at = format.find_first_not_of("-+#0 '.123456789", percent + 1);
		if (at == std::string::npos) return "ends in %";
		return std::string("has unknown %") + format[at] + " directive";
	}

	static bool checkFormat(const std::string& format) {
		const std::size_t percent = findDirective(format, 0);
		if (percent == std::string::npos) return formatError(format, "has no % directive");

		const std::size_t end = directiveEnd(format, percent);
		if (end == std::string::npos) return formatError(format, unknownDirective(format, percent));
		if (findDirective(format, end) == std::string::npos) return true;
		return formatError(format, "has too many % directives");
	}

	// The thousands flag and the L size mean nothing to the CRT's double.
	static std::string crtFormat(const std::string& format) {
		const std::size_t percent = findDirective(format, 0);
		const std::size_t end = directiveEnd(format, percent);
		std::string directive;
		for (std::size_t at = percent; at < end; ++at) {
			if (format[at] != '\'' && format[at] != 'L') directive.push_back(format[at]);
		}

		return format.substr(0, percent) + directive + format.substr(end);
	}

	static bool parseSeqArgs(const std::vector<std::string>& args, Request& request) {
		OptScanResult scan;
		if (!scanOptions("seq", args, kSeqOptions, scan, OptOrder::StopAtNumber)) return false;

		request.equal_width = scan.has('w');
		request.has_format = scan.has('f');
		for (const OptHit& hit : scan.hits) {
			if (hit.id == 's') request.separator = hit.value;
			if (hit.id == 'f') request.format = hit.value;
		}

		if (request.has_format && !checkFormat(request.format)) return false;
		if (!readOperands(scan.operands, request)) return false;
		if (!request.has_format || !request.equal_width) return true;

		perr("seq", "format string may not be specified when printing equal width strings");
		return false;
	}

	/// Numbers separated on the way to stdout, written in large pieces.
	class Output {
	public:
		explicit Output(const std::string& separator) : separator_(separator) {}

		/// Where to append the next number; commit() follows.
		std::string& next() {
			if (!empty_) buffer_ += separator_;
			empty_ = false;
			return buffer_;
		}

		bool commit() {
			return buffer_.size() < kFlushBytes || flush();
		}

		bool finish() {
			if (!empty_) buffer_.push_back('\n');
			return flush();
		}

	private:
		bool flush() {
			std::fwrite(buffer_.data(), 1, buffer_.size(), cmdOut());
			std::fflush(cmdOut());
			buffer_.clear();
			return !stdoutFailed();
		}

		const std::string& separator_;
		std::string buffer_;
		bool empty_ = true;
	};

	struct Scaled {
		long long first = 0;
		long long step = 0;
		long long last = 0;
		/// Every value is this many decimal places larger than what it stands for.
		int places = 0;
	};

	static bool scaleNumber(const Number& number, int places, long long& scaled) {
		if (!number.decimal) return false;

		const std::string zeros(static_cast<std::size_t>(places - number.fraction), '0');
		if (!parseLL(number.digits + zeros, scaled) || scaled > LLONG_MAX / 4) return false;
		if (number.negative) scaled = -scaled;
		return true;
	}

	static bool scaleRange(const Request& request, Scaled& range) {
		range.places = (std::max)({ request.first.fraction, request.step.fraction,
			request.last.fraction });
		return scaleNumber(request.first, range.places, range.first)
			&& scaleNumber(request.step, range.places, range.step)
			&& scaleNumber(request.last, range.places, range.last);
	}

	static int shownPlaces(const Request& request) {
		return (std::max)(request.first.fraction, request.step.fraction);
	}

	static std::size_t shownWidth(const Number& number, int places) {
		const std::size_t whole = number.digits.size() - static_cast<std::size_t>(number.fraction);
		const std::size_t sign = number.negative ? 1 : 0;
		return sign + whole + (places > 0 ? 1 + static_cast<std::size_t>(places) : 0);
	}

	static std::size_t paddedWidth(const Request& request) {
		if (!request.equal_width) return 0;

		const int places = shownPlaces(request);
		return (std::max)(shownWidth(request.first, places), shownWidth(request.last, places));
	}

	static void appendScaled(std::string& out, long long scaled, const Scaled& range, int places,
			std::size_t width) {
		std::string digits;
		appendDecimal(digits, scaled < 0 ? -scaled : scaled);
		const std::size_t shortest = static_cast<std::size_t>(range.places) + 1;
		if (digits.size() < shortest) digits.insert(0, shortest - digits.size(), '0');

		const std::size_t sign = scaled < 0 ? 1 : 0;
		const std::size_t dropped = static_cast<std::size_t>(range.places - places);
		const std::size_t fraction = static_cast<std::size_t>(places);
		const std::size_t whole = digits.size() - static_cast<std::size_t>(range.places);
		const std::size_t length = sign + digits.size() - dropped + (places > 0 ? 1 : 0);
		if (sign != 0) out.push_back('-');
		if (length < width) out.append(width - length, '0');
		out.append(digits, 0, whole);
		if (places > 0) out.append(1, '.').append(digits, whole, fraction);
	}

	static std::string formatDouble(const std::string& format, double value) {
		const int length = std::snprintf(nullptr, 0, format.c_str(), value);
		if (length <= 0) return {};

		std::string text(static_cast<std::size_t>(length) + 1, '\0');
		std::snprintf(text.data(), text.size(), format.c_str(), value);
		text.pop_back();
		return text;
	}

	// Counting by one in the text itself touches one digit most of the time.
	static void incrementDigits(std::string& digits) {
		std::size_t at = digits.size();
		while (at > 0 && digits[at - 1] == '9') digits[--at] = '0';
		if (at > 0) ++digits[at - 1];
		else        digits.insert(0, 1, '1');
	}

	static void printCounting(long long first, long long last, Output& output) {
		std::string digits = std::to_string(first);
		for (long long at = first; at <= last; ++at) {
			output.next() += digits;
			if (!output.commit()) return;
			incrementDigits(digits);
		}
	}

	static void printScaled(const Request& request, const Scaled& range, Output& output) {
		const int places = shownPlaces(request);
		const std::size_t width = paddedWidth(request);
		const std::string format = request.has_format ? crtFormat(request.format) : std::string();
		const double unit = std::pow(10.0, range.places);
		const bool plain = !request.has_format && range.places == 0 && width == 0;
		if (plain && range.step == 1 && range.first >= 0) {
			printCounting(range.first, range.last, output);
			return;
		}

		for (long long at = range.first; range.step > 0 ? at <= range.last : at >= range.last;
			at += range.step) {
			std::string& out = output.next();
			if (plain)                   appendDecimal(out, at);
			else if (request.has_format) out += formatDouble(format, static_cast<double>(at) / unit);
			else                         appendScaled(out, at, range, places, width);
			if (!output.commit()) return;
		}
	}

	static std::string defaultFormat(const Request& request) {
		if (request.has_format) return crtFormat(request.format);
		if (!request.first.decimal || !request.step.decimal) return "%g";

		const std::string places = std::to_string(shownPlaces(request));
		if (!request.last.decimal) return "%." + places + "f";
		return "%0" + std::to_string(paddedWidth(request)) + "." + places + "f";
	}

	static void printFloating(const Request& request, Output& output) {
		const std::string format = defaultFormat(request);
		const double step = request.step.value;
		double previous = 0;
		for (double index = 0; ; ++index) {
			const double value = request.first.value + index * step;
			const bool past_end = step > 0 ? value > request.last.value
				: value < request.last.value;
			if (past_end || (index > 0 && value == previous)) return;
			output.next() += formatDouble(format, value);
			if (!output.commit()) return;
			previous = value;
		}
	}

	static int builtin_seq(Executor&, const std::vector<std::string>& args) {
		Request request;
		if (!parseSeqArgs(args, request)) return 1;

		Output output(request.separator);
		Scaled range;
		if (scaleRange(request, range)) printScaled(request, range, output);
		else                            printFloating(request, output);
		return output.finish() ? 0 : stdoutFailureStatus();
	}

}  // namespace wbsh::seq_detail

namespace wbsh {

	void registerSeqBuiltin(Executor& exec) {
		exec.registerBuiltin("seq", seq_detail::builtin_seq);
	}

}  // namespace wbsh
