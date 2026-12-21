#include "CalcEngine.h"

#include <chrono>
#include <clocale>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <numbers>
#include <string>

using lerpos::calc::AngleUnit;
using lerpos::calc::CalcEngine;
using lerpos::calc::EvalResult;
using lerpos::calc::ProgEvalOptions;
using lerpos::calc::ProgEvalResult;
using lerpos::calc::WordWidth;

namespace {

  int g_failures = 0;

  void check(bool cond, const char* msg) {
    if (!cond) {
      std::cerr << "FAIL: " << msg << "\n";
      ++g_failures;
    }
  }

  void checkExact(const std::expected<EvalResult, std::string>& actual,
                  const std::string& expected, const char* msg) {
    if (!actual) {
      std::cerr << "FAIL: " << msg << " (unexpected error: " << actual.error() << ")\n";
      ++g_failures;
      return;
    }
    if (actual->formatted != expected) {
      std::cerr << "FAIL: " << msg << " (got \"" << actual->formatted << "\", expected \""
                << expected << "\")\n";
      ++g_failures;
    }
  }

  void checkNear(const std::expected<EvalResult, std::string>& actual, double expected,
                 const char* msg, double eps = 1e-9) {
    if (!actual) {
      std::cerr << "FAIL: " << msg << " (unexpected error: " << actual.error() << ")\n";
      ++g_failures;
      return;
    }
    if (!actual->numericValue.has_value()) {
      std::cerr << "FAIL: " << msg << " (non-numeric result: \"" << actual->formatted << "\")\n";
      ++g_failures;
      return;
    }
    if (std::abs(*actual->numericValue - expected) > eps) {
      std::cerr << "FAIL: " << msg << " (got " << *actual->numericValue << " [\""
                << actual->formatted << "\"], expected " << expected << ")\n";
      ++g_failures;
    }
  }

  void checkContains(const std::expected<EvalResult, std::string>& actual,
                     const std::string& substr, const char* msg) {
    if (!actual) {
      std::cerr << "FAIL: " << msg << " (unexpected error: " << actual.error() << ")\n";
      ++g_failures;
      return;
    }
    if (actual->formatted.find(substr) == std::string::npos) {
      std::cerr << "FAIL: " << msg << " (got \"" << actual->formatted << "\", expected to contain \""
                << substr << "\")\n";
      ++g_failures;
    }
  }

  void checkErr(const std::expected<EvalResult, std::string>& actual, const char* msg) {
    if (actual) {
      std::cerr << "FAIL: " << msg << " (expected error, got \"" << actual->formatted << "\")\n";
      ++g_failures;
    }
  }

  void checkEq(const std::string& actual, const std::string& expected, const char* msg) {
    if (actual != expected) {
      std::cerr << "FAIL: " << msg << " (got \"" << actual << "\", expected \"" << expected
                << "\")\n";
      ++g_failures;
    }
  }

  void checkProg(const std::expected<ProgEvalResult, std::string>& actual,
                 std::uint64_t expectedBits, const std::string& expectedFmt, const char* msg) {
    if (!actual) {
      std::cerr << "FAIL: " << msg << " (unexpected error: " << actual.error() << ")\n";
      ++g_failures;
      return;
    }
    if (actual->rawBits != expectedBits || actual->formatted != expectedFmt) {
      std::cerr << "FAIL: " << msg << " (got bits=" << actual->rawBits << " fmt=\""
                << actual->formatted << "\", expected bits=" << expectedBits << " fmt=\""
                << expectedFmt << "\")\n";
      ++g_failures;
    }
  }

  void checkProgErr(const std::expected<ProgEvalResult, std::string>& actual, const char* msg) {
    if (actual) {
      std::cerr << "FAIL: " << msg << " (expected error, got \"" << actual->formatted << "\")\n";
      ++g_failures;
    }
  }

} // namespace

int main() {
  CalcEngine c;

  // Exact arbitrary-precision arithmetic (no IEEE-754 double drift/overflow)
  checkExact(c.evaluate("0.1 + 0.2 - 0.3"), "0", "exact decimal 0.1 + 0.2 - 0.3 == 0");
  checkExact(c.evaluate("10000000000000000 + 1 - 10000000000000000"), "1",
             "exact big int 1e16 + 1 - 1e16 == 1");
  checkExact(c.evaluate("10000000000000000 + 1"), "10000000000000001",
             "exact 17-digit integer without double rounding");

  // Large factorials and powers beyond IEEE-754 double range
  {
    auto f100 = c.evaluate("100!");
    check(f100.has_value(), "100! succeeds without overflow");
    if (f100) {
      check(f100->exactValue ==
                "9332621544394415268169923885626670049071596826438162146859296389521759999322991560"
                "8941463976156518286253697920827223758251185210916864000000000000000000000000",
            "100! exact value has all 158 digits");
    }
    auto p2_100 = c.evaluate("2^100");
    check(p2_100.has_value(), "2^100 succeeds");
    if (p2_100) {
      checkEq(p2_100->exactValue, "1267650600228229401496703205376", "2^100 exact value");
    }
    auto bigPow = c.evaluate("(10^308)*10/10");
    check(bigPow.has_value(), "(10^308)*10/10 succeeds without double overflow");
    checkExact(bigPow, "1e308", "(10^308)*10/10 == 1e308");
  }

  // Precedence & basic arithmetic
  checkExact(c.evaluate("2 + 3 * 4"), "14", "precedence 2 + 3 * 4");
  checkExact(c.evaluate("(2 + 3) * 4"), "20", "parens (2 + 3) * 4");
  checkExact(c.evaluate("10 - 3 - 2"), "5", "left-associative subtraction");
  checkExact(c.evaluate("20 / 4 / 2"), "2.5", "left-associative division");
  checkExact(c.evaluate("6 \xC3\x97 7"), "42", "unicode multiply ×");
  checkExact(c.evaluate("21 \xC3\xB7 3"), "7", "unicode divide ÷");
  checkExact(c.evaluate("2^3^2"), "512", "right-associative power 2^3^2");
  checkExact(c.evaluate("-2^2"), "-4", "unary minus vs power -2^2");
  checkExact(c.evaluate("(-2)^2"), "4", "parenthesized negative squared");
  checkExact(c.evaluate("2^-3"), "0.125", "negative exponent 2^-3");
  checkExact(c.evaluate("--5"), "5", "double unary minus");

  // Percent & modulo
  checkExact(c.evaluate("50%"), "0.5", "postfix percent 50%");
  checkExact(c.evaluate("200 + 10%"), "220", "calculator add percent 200 + 10%");
  checkExact(c.evaluate("200 - 10%"), "180", "calculator sub percent 200 - 10%");
  checkExact(c.evaluate("50% + 50%"), "1", "sum of two percents");
  checkExact(c.evaluate("100 * 25%"), "25", "multiply by percent");
  checkExact(c.evaluate("10 % 3"), "1", "binary modulo 10 % 3");

  // Factorial
  checkExact(c.evaluate("0!"), "1", "0!");
  checkExact(c.evaluate("1!"), "1", "1!");
  checkExact(c.evaluate("5!"), "120", "5!");
  checkExact(c.evaluate("2 + 3! * 4"), "26", "factorial precedence");
  checkErr(c.evaluate("(-1)!"), "negative factorial");
  checkErr(c.evaluate("2.5!"), "non-integer factorial");

  // Implicit multiplication & constants
  checkNear(c.evaluate("2pi"), 2.0 * std::numbers::pi, "implicit mul 2pi");
  checkNear(c.evaluate("2\xCF\x80"), 2.0 * std::numbers::pi, "implicit mul 2π");
  checkNear(c.evaluate("2e"), 2.0 * std::numbers::e, "implicit mul 2e");
  checkNear(c.evaluate("2 e + 3"), 2.0 * std::numbers::e + 3.0, "2 e + 3");
  checkExact(c.evaluate("1e3 + 2"), "1002", "scientific notation literal");
  checkExact(c.evaluate("1e3 / 1e3"), "1", "1e3 / 1e3 == 1");
  checkExact(c.evaluate("2(3 + 4)"), "14", "implicit mul 2(3+4)");
  checkExact(c.evaluate("(2+3)(4+5)"), "45", "implicit mul (2+3)(4+5)");
  checkExact(c.evaluate("2sqrt(9)"), "6", "implicit mul 2sqrt(9)");

  // Trig in Degrees (default)
  check(c.angleUnit() == AngleUnit::Degrees, "default angle unit is Degrees");
  checkExact(c.evaluate("sin(30)"), "0.5", "sin(30 deg) == 0.5");
  checkExact(c.evaluate("sin(180)"), "0", "exact sin(180 deg) == 0");
  checkExact(c.evaluate("cos(60)"), "0.5", "cos(60 deg) == 0.5");
  checkExact(c.evaluate("cos(90)"), "0", "exact cos(90 deg) == 0");
  checkExact(c.evaluate("tan(45)"), "1", "tan(45 deg) == 1");
  checkErr(c.evaluate("tan(90)"), "tan(90 deg) asymptote");
  checkExact(c.evaluate("asin(0.5)"), "30", "asin(0.5) deg == 30");
  checkExact(c.evaluate("acos(0.5)"), "60", "acos(0.5) deg == 60");
  checkExact(c.evaluate("atan(1)"), "45", "atan(1) deg == 45");

  // Trig in Radians
  c.setAngleUnit(AngleUnit::Radians);
  checkExact(c.evaluate("sin(pi)"), "0", "exact sin(pi) == 0 in Radians");
  checkExact(c.evaluate("cos(pi/2)"), "0", "exact cos(pi/2) == 0 in Radians");
  checkExact(c.evaluate("sin(pi / 2)"), "1", "sin(pi/2 rad) == 1");
  checkExact(c.evaluate("cos(pi)"), "-1", "cos(pi rad) == -1");
  checkNear(c.evaluate("atan(1)"), std::numbers::pi / 4.0, "atan(1) rad");

  // Complex numbers, units, symbolic algebra, calculus
  checkExact(c.evaluate("sqrt(-1)"), "i", "complex sqrt(-1) == i");
  checkContains(c.evaluate("100 km/h to m/s"), "27.7777777", "unit conversion 100 km/h to m/s");
  checkContains(c.evaluate("100 km/h to m/s"), "m/s", "unit conversion includes m/s");
  checkExact(c.evaluate("5 km + 300 m to m"), "5300 m", "unit addition 5 km + 300 m to m");

  {
    auto solved = c.evaluate("solve(x^2 - 5x + 6 = 0, x)");
    check(solved.has_value(), "solve(x^2 - 5x + 6 = 0, x) succeeds");
    checkContains(solved, "2", "solve contains root 2");
    checkContains(solved, "3", "solve contains root 3");

    auto derived = c.evaluate("diff(x^3*sin(x), x)");
    check(derived.has_value(), "diff(x^3*sin(x), x) succeeds");
    checkContains(derived, "cos(x)", "diff contains cos(x)");
    checkContains(derived, "sin(x)", "diff contains sin(x)");
  }

  c.setAngleUnit(AngleUnit::Degrees);

  // Other math functions
  checkExact(c.evaluate("sqrt(16)"), "4", "sqrt(16)");
  checkExact(c.evaluate("cbrt(27)"), "3", "cbrt(27)");
  checkExact(c.evaluate("ln(e)"), "1", "ln(e)");
  checkExact(c.evaluate("log10(1000)"), "3", "log10(1000)");
  checkExact(c.evaluate("log2(8)"), "3", "log2(8)");
  checkExact(c.evaluate("abs(-42.5)"), "42.5", "abs(-42.5)");
  checkExact(c.evaluate("exp(0)"), "1", "exp(0)");
  checkExact(c.evaluate("floor(3.9)"), "3", "floor(3.9)");
  checkExact(c.evaluate("ceil(3.1)"), "4", "ceil(3.1)");

  // Error & timeout / nesting safety
  checkErr(c.evaluate(""), "empty expression");
  checkErr(c.evaluate("1 / 0"), "division by zero");
  checkErr(c.evaluate("10 % 0"), "modulo by zero");
  checkErr(c.evaluate("ln(0)"), "ln zero");
  checkErr(c.evaluate("1 + 2)"), "unexpected closing paren");
  checkErr(c.evaluate("1 +"), "trailing operator");

  {
    auto t0 = std::chrono::steady_clock::now();
    auto huge = c.evaluate("9^9^9", 500);
    auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                         std::chrono::steady_clock::now() - t0)
                         .count();
    (void)huge; // May either evaluate/overflow cleanly or time out - must NEVER hang!
    check(elapsedMs < 2500, "9^9^9 completes promptly without hanging");

    // Timeout abort & clean recovery test
    auto t1 = std::chrono::steady_clock::now();
    auto timedOut = c.evaluate("10000000!", 150);
    auto abortElapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now() - t1)
                              .count();
    check(!timedOut.has_value(), "10000000! aborts cleanly on timeout");
    check(abortElapsedMs < 2000, "10000000! timeout aborts promptly");
    checkExact(c.evaluate("2 + 2"), "4", "engine recovers cleanly after timeout abort");

    // Deep nesting guard (must not stack overflow)
    std::string deep(400, '(');
    deep += "1";
    deep.append(400, ')');
    checkErr(c.evaluate(deep), "deep nesting rejected cleanly without stack overflow");
  }

  // Comma-decimal LC_NUMERIC locale safety
  {
    const char* prevLocale = std::setlocale(LC_NUMERIC, nullptr);
    std::string savedLoc = prevLocale ? std::string(prevLocale) : std::string("C");
    // Try comma-decimal locales if installed on host, else verify C / default locale
    const char* tested = std::setlocale(LC_NUMERIC, "de_DE.UTF-8");
    if (!tested) tested = std::setlocale(LC_NUMERIC, "fr_FR.UTF-8");
    if (!tested) tested = std::setlocale(LC_NUMERIC, "C");
    (void)tested;

    checkExact(c.evaluate("0.1 + 0.2 - 0.3"), "0", "LC_NUMERIC safety: 0.1 + 0.2 - 0.3 == 0");
    checkExact(c.evaluate("1.5 + 2.5"), "4", "LC_NUMERIC safety: 1.5 + 2.5 == 4");
    auto solvedLoc = c.evaluate("solve(x^2 - 5x + 6 = 0, x)");
    check(solvedLoc.has_value(), "LC_NUMERIC safety: solve with comma argument separator");
    checkEq(CalcEngine::formatNumber(1.25), "1.25", "LC_NUMERIC safety: formatNumber uses '.'");

    std::setlocale(LC_NUMERIC, savedLoc.c_str());
  }

  // Interactive workflow, ans exact precision, e & EE, toggleSign, history preservation
  {
    CalcEngine ic;
    ic.inputDigit('2');
    ic.inputOperator("+");
    checkEq(ic.livePreview(), "", "incomplete expression clears live preview");
    ic.inputDigit('3');
    checkEq(ic.livePreview(), "5", "live preview updates to 5");
    ic.commitEquals();
    checkEq(ic.displayResult(), "5", "commitEquals result");
    check(ic.justEvaluated(), "justEvaluated true after equals");
    checkEq(ic.lastAnswer(), "5", "lastAnswer updated");
    check(ic.history().size() == 1, "history appended");

    // Live preview updates on SECOND expression after first '='
    ic.inputDigit('1');
    ic.inputDigit('0');
    ic.inputOperator("+");
    ic.inputDigit('2');
    ic.inputDigit('0');
    checkEq(ic.livePreview(), "30", "live preview updates after previous '='");
    ic.commitEquals();
    checkEq(ic.displayResult(), "30", "second commitEquals result");
    check(ic.history().size() == 2, "history has 2 entries");

    // Full-precision `ans` chaining: 1/3 -> ans * 3 == 1, 100! -> ans / 99! == 100
    ic.clearExpression();
    ic.inputRaw("1/3");
    ic.commitEquals();
    ic.inputRaw("ans*3");
    ic.commitEquals();
    checkEq(ic.displayResult(), "1", "full-precision ans chaining: (1/3) -> ans*3 == 1");

    ic.clearExpression();
    ic.inputRaw("100!");
    ic.commitEquals();
    ic.inputRaw("ans/99!");
    ic.commitEquals();
    checkEq(ic.displayResult(), "100", "full-precision ans chaining: 100! -> ans/99! == 100");

    // History preservation across clearEntry / clearExpression / clearAll / immediate unary
    const std::size_t histBefore = ic.history().size();
    check(histBefore >= 4, "history accumulated before clear checks");
    ic.clearEntry();
    check(ic.history().size() == histBefore, "clearEntry preserves history");
    ic.clearExpression();
    check(ic.history().size() == histBefore, "clearExpression preserves history");
    ic.clearAll();
    check(ic.history().size() == histBefore, "clearAll preserves history");
    checkEq(ic.displayResult(), "0", "clearAll resets displayResult");
    checkEq(ic.lastAnswer(), "0", "clearAll resets lastAnswer");

    // Simulated immediate unary (x^2) does not wipe history
    ic.inputDigit('5');
    std::string val = ic.expression();
    ic.clearExpression();
    ic.inputRaw("(" + val + ")^2");
    ic.commitEquals();
    checkEq(ic.displayResult(), "25", "immediate unary x^2 == 25");
    check(ic.history().size() == histBefore + 1, "immediate unary preserves and appends history");

    // `2`, `e`, `+`, `3` bug fix: inserts `2*e+3`, NOT `2e+3` (=2000)
    ic.clearExpression();
    ic.inputDigit('2');
    ic.inputConstant("e");
    ic.inputOperator("+");
    ic.inputDigit('3');
    checkEq(ic.expression(), "2*e+3", "clicking e after digit separates with '*'");
    checkNear(ic.evaluate(ic.expression()), 2.0 * std::numbers::e + 3.0, "2*e+3 evaluates correctly");

    // `EE` scientific notation precedence bug fix: 1 EE 3 / 1 EE 3 == 1
    ic.clearExpression();
    ic.inputDigit('1');
    ic.inputExponent();
    ic.inputDigit('3');
    ic.inputOperator("/");
    ic.inputDigit('1');
    ic.inputExponent();
    ic.inputDigit('3');
    checkEq(ic.expression(), "1e3/1e3", "EE inserts proper scientific notation");
    ic.commitEquals();
    checkEq(ic.displayResult(), "1", "1e3 / 1e3 == 1");

    // `mr` concatenation fix via inputConstant
    ic.clearExpression();
    ic.inputDigit('5');
    ic.inputConstant("3");
    checkEq(ic.expression(), "5*3", "inputConstant after digit inserts '*' instead of concatenating");

    // toggleSign edge cases: 1e-5, sin(30), (2+3), 2+sin(30)
    ic.clearExpression();
    ic.inputRaw("1e-5");
    ic.toggleSign();
    checkEq(ic.expression(), "-1e-5", "toggleSign on 1e-5 -> -1e-5");
    ic.toggleSign();
    checkEq(ic.expression(), "1e-5", "toggleSign on -1e-5 -> 1e-5");

    ic.clearExpression();
    ic.inputRaw("sin(30)");
    ic.toggleSign();
    checkEq(ic.expression(), "-sin(30)", "toggleSign on sin(30) -> -sin(30)");
    ic.toggleSign();
    checkEq(ic.expression(), "sin(30)", "toggleSign on -sin(30) -> sin(30)");

    ic.clearExpression();
    ic.inputRaw("(2+3)");
    ic.toggleSign();
    checkEq(ic.expression(), "-(2+3)", "toggleSign on (2+3) -> -(2+3)");
    ic.toggleSign();
    checkEq(ic.expression(), "(2+3)", "toggleSign on -(2+3) -> (2+3)");

    ic.clearExpression();
    ic.inputRaw("2+sin(30)");
    ic.toggleSign();
    checkEq(ic.expression(), "2-sin(30)", "toggleSign on 2+sin(30) -> 2-sin(30)");
    ic.toggleSign();
    checkEq(ic.expression(), "2+sin(30)", "toggleSign on 2-sin(30) -> 2+sin(30)");

    // Monotonic historyRevision continues incrementing past 200 items
    ic.clearHistory();
    check(ic.history().empty(), "clearHistory empties history");
    std::uint64_t prevRev = ic.historyRevision();
    for (int i = 0; i < 205; ++i) {
      ic.clearExpression();
      ic.inputRaw(std::to_string(i) + "+1");
      ic.commitEquals();
      check(ic.historyRevision() > prevRev, "historyRevision strictly monotonic past 200");
      prevRev = ic.historyRevision();
    }
    check(ic.history().size() == 200, "history capped at 200 items");
    checkEq(ic.history().back().result, "205", "newest item kept after 200-item cap");
  }

  // Programmer mode: full operator precedence, bases, widths, signedness, bswap
  {
    ProgEvalOptions dec64{10, WordWidth::Bits64, false};
    checkProg(CalcEngine::evaluateProgrammer("2 + 3 * 4", dec64), 14, "14",
              "prog precedence: 2 + 3 * 4 == 14");
    checkProg(CalcEngine::evaluateProgrammer("(2 + 3) * 4", dec64), 20, "20",
              "prog parens: (2 + 3) * 4 == 20");
    checkProg(CalcEngine::evaluateProgrammer("1 << 2 + 1", dec64), 8, "8",
              "prog precedence: + binds tighter than << (1 << 3 == 8)");
    checkProg(CalcEngine::evaluateProgrammer("0xFF & 0x0F + 1", dec64), 0x10, "16",
              "prog precedence: + binds tighter than & (0xFF & 0x10 == 16)");
    checkProg(CalcEngine::evaluateProgrammer("0b1010 | 0b0101 & 0b0011", dec64), 0b1011, "11",
              "prog precedence: & binds tighter than |, binary 0b prefix");
    checkProg(CalcEngine::evaluateProgrammer("0o77 + 1", dec64), 64, "64",
              "prog octal 0o prefix");
    checkProg(CalcEngine::evaluateProgrammer("0xFF ^ 0x0F", ProgEvalOptions{16, WordWidth::Bits64, false}),
              0xF0, "F0", "prog hex XOR");
    checkProg(CalcEngine::evaluateProgrammer("1011 + 1", ProgEvalOptions{2, WordWidth::Bits8, false}),
              12, "1100", "prog default base-2 input & output");

    // Word widths & signed/unsigned two's complement
    ProgEvalOptions s8{10, WordWidth::Bits8, true};
    ProgEvalOptions u8{10, WordWidth::Bits8, false};
    checkProg(CalcEngine::evaluateProgrammer("0xFF", s8), 0xFF, "-1",
              "8-bit signed 0xFF == -1");
    checkProg(CalcEngine::evaluateProgrammer("0xFF", u8), 0xFF, "255",
              "8-bit unsigned 0xFF == 255");
    checkProg(CalcEngine::evaluateProgrammer("~0", u8), 0xFF, "255",
              "8-bit unsigned ~0 == 255");
    checkProg(CalcEngine::evaluateProgrammer("~0", s8), 0xFF, "-1",
              "8-bit signed ~0 == -1");
    checkProg(CalcEngine::evaluateProgrammer("-8 >> 1", s8), 0xFC, "-4",
              "8-bit signed arithmetic right shift (-8 >> 1 == -4)");
    checkProg(CalcEngine::evaluateProgrammer("0xF8 >> 1", u8), 0x7C, "124",
              "8-bit unsigned logical right shift (0xF8 >> 1 == 0x7C)");
    checkProg(CalcEngine::evaluateProgrammer("-128 / -1", s8), 0x80, "-128",
              "8-bit signed INT8_MIN / -1 wraps safely without UB");
    checkProg(CalcEngine::evaluateProgrammer("0x1234", ProgEvalOptions{16, WordWidth::Bits8, false}),
              0x34, "34", "8-bit width masking");
    checkProg(CalcEngine::evaluateProgrammer("0xFFFF", ProgEvalOptions{10, WordWidth::Bits16, true}),
              0xFFFF, "-1", "16-bit signed 0xFFFF == -1");
    checkProg(CalcEngine::evaluateProgrammer("0xFFFFFFFF", ProgEvalOptions{10, WordWidth::Bits32, true}),
              0xFFFFFFFFULL, "-1", "32-bit signed 0xFFFFFFFF == -1");
    checkProgErr(CalcEngine::evaluateProgrammer("10 / 0", dec64), "prog div by zero");
    checkProgErr(CalcEngine::evaluateProgrammer("10 % 0", dec64), "prog mod by zero");

    // Proper byte-swap helpers: bswap16 / bswap32 / bswap64
    check(CalcEngine::bswap16(0x1234ULL) == 0x3412ULL, "bswap16(0x1234) == 0x3412");
    check(CalcEngine::bswap32(0x12345678ULL) == 0x78563412ULL, "bswap32(0x12345678) == 0x78563412");
    check(CalcEngine::bswap64(0x0102030405060708ULL) == 0x0807060504030201ULL,
          "bswap64(0x0102030405060708) == 0x0807060504030201");
    check(CalcEngine::bswapForWidth(0x12345678ULL, WordWidth::Bits32) == 0x78563412ULL,
          "bswapForWidth 32-bit");
    check(CalcEngine::bswapForWidth(0x1234ULL, WordWidth::Bits16) == 0x3412ULL,
          "bswapForWidth 16-bit");
    check(CalcEngine::wordSwap16ForWidth(0x12345678ULL, WordWidth::Bits32) == 0x56781234ULL,
          "wordSwap16ForWidth 32-bit");
    check(CalcEngine::rotlForWidth(0x80ULL, 1, WordWidth::Bits8) == 0x01ULL,
          "rotlForWidth 8-bit");
    check(CalcEngine::rotrForWidth(0x01ULL, 1, WordWidth::Bits8) == 0x80ULL,
          "rotrForWidth 8-bit");
  }

  if (g_failures == 0) {
    std::cout << "calc_core_test: ALL TESTS PASSED\n";
    return EXIT_SUCCESS;
  }
  std::cerr << "calc_core_test: " << g_failures << " FAILURE(S)\n";
  return EXIT_FAILURE;
}
