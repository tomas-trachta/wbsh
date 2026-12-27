/**
 * @file jq_math.cpp
 * @brief The C math library as jq builtins.
 */

#include "jq_natives.h"

#include <cmath>
#include <math.h>

#include "jq_ops.h"

namespace wbsh::jq_detail {

	using OfOne = double (*)(double);
	using OfTwo = double (*)(double, double);

	static Value numberRequired(const Value& value) {
		return typeError(value, "number required");
	}

	template <OfOne Function>
	static Value unary(Host&, Value* args) {
		if (!args[0].is(Kind::Number)) return numberRequired(args[0]);
		return Value::number(Function(args[0].asNumber()));
	}

	template <OfTwo Function>
	static Value binary(Host&, Value* args) {
		if (!args[1].is(Kind::Number)) return numberRequired(args[1]);
		if (!args[2].is(Kind::Number)) return numberRequired(args[2]);
		return Value::number(Function(args[1].asNumber(), args[2].asNumber()));
	}

	static double powerOfTen(double x) {
		return std::pow(10.0, x);
	}

	static double significand(double x) {
		if (x == 0 || !std::isfinite(x)) return x;
		return std::scalbn(x, -std::ilogb(x));
	}

	static double scaleByPower(double x, double exponent) {
		if (std::isnan(exponent)) return exponent;
		if (exponent > 100000) return x * HUGE_VAL;
		if (exponent < -100000) return x * 0.0;
		return std::scalbn(x, static_cast<int>(exponent));
	}

	static int besselOrder(double order) {
		return std::isfinite(order) ? static_cast<int>(order) : 0;
	}

	static double besselFirst(double order, double x) {
		return ::_jn(besselOrder(order), x);
	}

	static double besselSecond(double order, double x) {
		return ::_yn(besselOrder(order), x);
	}

	static Value multiplyAdd(Host&, Value* args) {
		for (int i = 1; i <= 3; ++i) {
			if (!args[i].is(Kind::Number)) return numberRequired(args[i]);
		}

		return Value::number(std::fma(args[1].asNumber(), args[2].asNumber(), args[3].asNumber()));
	}

	static Value pairOf(double first, double second) {
		return Value::array({ Value::number(first), Value::number(second) });
	}

	static Value splitExponent(Host&, Value* args) {
		if (!args[0].is(Kind::Number)) return numberRequired(args[0]);

		const double number = args[0].asNumber();
		if (!std::isfinite(number)) return pairOf(number, 0);

		int exponent = 0;
		const double fraction = std::frexp(number, &exponent);
		return pairOf(fraction, exponent);
	}

	static Value splitFraction(Host&, Value* args) {
		if (!args[0].is(Kind::Number)) return numberRequired(args[0]);

		double whole = 0;
		const double fraction = std::modf(args[0].asNumber(), &whole);
		return pairOf(fraction, whole);
	}

	// Gamma is negative between -1 and 0, between -3 and -2, and so on.
	static Value logGammaWithSign(Host&, Value* args) {
		if (!args[0].is(Kind::Number)) return numberRequired(args[0]);

		const double x = args[0].asNumber();
		const bool negative = x < 0 && std::fmod(std::floor(x), 2.0) != 0;
		return pairOf(std::lgamma(x), negative ? -1 : 1);
	}

	static const NativeTable kMathNatives = {
		{ "acos", 0, unary<std::acos> },
		{ "acosh", 0, unary<std::acosh> },
		{ "asin", 0, unary<std::asin> },
		{ "asinh", 0, unary<std::asinh> },
		{ "atan", 0, unary<std::atan> },
		{ "atanh", 0, unary<std::atanh> },
		{ "cbrt", 0, unary<std::cbrt> },
		{ "ceil", 0, unary<std::ceil> },
		{ "cos", 0, unary<std::cos> },
		{ "cosh", 0, unary<std::cosh> },
		{ "erf", 0, unary<std::erf> },
		{ "erfc", 0, unary<std::erfc> },
		{ "exp", 0, unary<std::exp> },
		{ "exp10", 0, unary<powerOfTen> },
		{ "exp2", 0, unary<std::exp2> },
		{ "expm1", 0, unary<std::expm1> },
		{ "fabs", 0, unary<std::fabs> },
		{ "floor", 0, unary<std::floor> },
		{ "gamma", 0, unary<std::lgamma> },
		{ "j0", 0, unary<::_j0> },
		{ "j1", 0, unary<::_j1> },
		{ "lgamma", 0, unary<std::lgamma> },
		{ "lgamma_r", 0, logGammaWithSign },
		{ "log", 0, unary<std::log> },
		{ "log10", 0, unary<std::log10> },
		{ "log1p", 0, unary<std::log1p> },
		{ "log2", 0, unary<std::log2> },
		{ "logb", 0, unary<std::logb> },
		{ "nearbyint", 0, unary<std::nearbyint> },
		{ "pow10", 0, unary<powerOfTen> },
		{ "rint", 0, unary<std::rint> },
		{ "round", 0, unary<std::round> },
		{ "significand", 0, unary<significand> },
		{ "sin", 0, unary<std::sin> },
		{ "sinh", 0, unary<std::sinh> },
		{ "sqrt", 0, unary<std::sqrt> },
		{ "tan", 0, unary<std::tan> },
		{ "tanh", 0, unary<std::tanh> },
		{ "tgamma", 0, unary<std::tgamma> },
		{ "trunc", 0, unary<std::trunc> },
		{ "y0", 0, unary<::_y0> },
		{ "y1", 0, unary<::_y1> },
		{ "frexp", 0, splitExponent },
		{ "modf", 0, splitFraction },
		{ "atan2", 2, binary<std::atan2> },
		{ "copysign", 2, binary<std::copysign> },
		{ "drem", 2, binary<std::remainder> },
		{ "fdim", 2, binary<std::fdim> },
		{ "fmax", 2, binary<std::fmax> },
		{ "fmin", 2, binary<std::fmin> },
		{ "fmod", 2, binary<std::fmod> },
		{ "hypot", 2, binary<std::hypot> },
		{ "jn", 2, binary<besselFirst> },
		{ "ldexp", 2, binary<scaleByPower> },
		{ "nextafter", 2, binary<std::nextafter> },
		{ "nexttoward", 2, binary<std::nextafter> },
		{ "pow", 2, binary<std::pow> },
		{ "remainder", 2, binary<std::remainder> },
		{ "scalb", 2, binary<scaleByPower> },
		{ "scalbln", 2, binary<scaleByPower> },
		{ "yn", 2, binary<besselSecond> },
		{ "fma", 3, multiplyAdd },
	};

	const NativeTable& mathNatives() {
		return kMathNatives;
	}

}  // namespace wbsh::jq_detail
