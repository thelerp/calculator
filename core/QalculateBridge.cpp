// Isolated libqalculate translation unit to avoid GCC C++23 <math.h> `using std::lerp;`
// colliding with `namespace lerp`.
#include "QalculateBridge.hpp"

#include <libqalculate/qalculate.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace calc_qalculate {

  namespace {

    constexpr int kDefaultPrecision = 20;

    std::string toLowerAscii(std::string_view s) {
      std::string out;
      out.reserve(s.size());
      for (char c : s) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
      }
      return out;
    }

    // Process-wide thread-safe libqalculate runtime (libqalculate permits one Calculator per process).
    class QalculateRuntime {
    public:
      static QalculateRuntime& instance() {
        static QalculateRuntime rt;
        return rt;
      }

      std::mutex& mutex() noexcept { return m_mutex; }
      Calculator* calc() noexcept { return m_calc; }
      KnownVariable* ansVar() noexcept { return m_ansVar; }

    private:
      QalculateRuntime() {
        ScopedCNumericLocale cLoc;
        if (CALCULATOR != nullptr) {
          m_calc = CALCULATOR;
          m_owned = false;
        } else {
          m_calc = new Calculator(/*ignore_locale=*/true);
          m_owned = true;
        }
        m_calc->useDecimalPoint(false);
        m_calc->setPrecision(kDefaultPrecision);
        m_calc->setExchangeRatesWarningEnabled(false);
        m_calc->loadGlobalDefinitions();
        m_calc->loadLocalDefinitions();

        if (Variable* existing = m_calc->getVariable("ans");
            existing != nullptr && existing->isKnown()) {
          m_ansVar = static_cast<KnownVariable*>(existing);
        } else {
          m_ansVar = new KnownVariable("", "ans", m_zero, "Last Answer", false, true, true);
          m_calc->addVariable(m_ansVar, true, false);
        }
      }

      ~QalculateRuntime() {
        if (m_owned && m_calc != nullptr) {
          m_calc->terminateThreads();
          delete m_calc;
          m_calc = nullptr;
        }
      }

      std::mutex m_mutex;
      Calculator* m_calc = nullptr;
      KnownVariable* m_ansVar = nullptr;
      bool m_owned = false;
    };

    bool isTrigFunction(const MathFunction* fn, const Calculator* calc) noexcept {
      if (!fn || !calc) return false;
      return fn == calc->f_sin || fn == calc->f_cos || fn == calc->f_tan ||
             fn == calc->f_asin || fn == calc->f_acos || fn == calc->f_atan ||
             fn == calc->f_atan2 || fn == calc->f_sinc;
    }

    bool containsTrigFunction(const MathStructure& ms, const Calculator* calc) {
      if (ms.isFunction() && isTrigFunction(ms.function(), calc)) {
        return true;
      }
      for (std::size_t i = 0; i < ms.size(); ++i) {
        if (containsTrigFunction(ms[i], calc)) {
          return true;
        }
      }
      return false;
    }

    bool isPureUnitSubtree(const MathStructure& ms) {
      if (ms.isUnit()) return true;
      if (ms.isPower() && ms.size() >= 1 && isPureUnitSubtree(ms[0])) return true;
      if (ms.isMultiplication() && ms.size() > 0) {
        for (std::size_t i = 0; i < ms.size(); ++i) {
          if (!isPureUnitSubtree(ms[i])) return false;
        }
        return true;
      }
      return false;
    }

    bool containsUnevaluatedScalar(const MathStructure& ms) {
      if (ms.isVector() || ms.isComparison() || ms.isDateTime() || isPureUnitSubtree(ms)) {
        return false;
      }
      if (ms.isFunction() || ms.isVariable()) {
        return true;
      }
      if (ms.isPower() && ms.size() >= 1 && !isPureUnitSubtree(ms[0])) {
        return true;
      }
      for (std::size_t i = 0; i < ms.size(); ++i) {
        if (containsUnevaluatedScalar(ms[i])) {
          return true;
        }
      }
      return false;
    }

    bool containsUnevaluatedErrorFunction(const MathStructure& ms, const Calculator* calc) {
      if (ms.isFunction() && !ms.containsUnknowns()) {
        const MathFunction* fn = ms.function();
        if (fn == calc->f_factorial || fn == calc->f_rem || fn == calc->f_mod ||
            fn == calc->f_tan || fn == calc->f_ln || fn == calc->f_logn) {
          return true;
        }
      }
      for (std::size_t i = 0; i < ms.size(); ++i) {
        if (containsUnevaluatedErrorFunction(ms[i], calc)) {
          return true;
        }
      }
      return false;
    }

    bool containsInfiniteNumber(const MathStructure& ms) {
      if (ms.isNumber() && ms.number().isInfinite()) {
        return true;
      }
      if (ms.isVariable()) {
        const Variable* v = ms.variable();
        if (v != nullptr && (v->id() == VARIABLE_ID_PLUS_INFINITY || v->id() == VARIABLE_ID_MINUS_INFINITY)) {
          return true;
        }
      }
      for (std::size_t i = 0; i < ms.size(); ++i) {
        if (containsInfiniteNumber(ms[i])) {
          return true;
        }
      }
      return false;
    }

    EvaluationOptions makeEvalOptions(bool degrees) {
      EvaluationOptions eo;
      eo.approximation = APPROXIMATION_TRY_EXACT;
      eo.sync_units = true;
      eo.sync_nonlinear_unit_relations = true;
      eo.keep_prefixes = false;
      eo.allow_complex = true;
      eo.allow_infinite = false;
      eo.auto_post_conversion = POST_CONVERSION_OPTIMAL;
      eo.mixed_units_conversion = MIXED_UNITS_CONVERSION_NONE;
      eo.structuring = STRUCTURING_SIMPLIFY;
      eo.parse_options.angle_unit = degrees ? ANGLE_UNIT_DEGREES : ANGLE_UNIT_RADIANS;
      eo.parse_options.parsing_mode = PARSING_MODE_ADAPTIVE;
      eo.parse_options.limit_implicit_multiplication = false;
      eo.parse_options.comma_as_separator = false;
      eo.parse_options.dot_as_separator = false;
      return eo;
    }

    PrintOptions makePrintOptions() {
      PrintOptions po;
      po.min_exp = EXP_PRECISION;
      po.base = BASE_DECIMAL;
      po.number_fraction_format = FRACTION_DECIMAL;
      po.indicate_infinite_series = false;
      po.show_ending_zeroes = false;
      po.abbreviate_names = true;
#if defined(QALCULATE_MAJOR_VERSION) && QALCULATE_MAJOR_VERSION >= 5
      po.use_unicode_signs = UNICODE_SIGNS_OFF;
#else
      po.use_unicode_signs = false;
#endif
      po.multiplication_sign = MULTIPLICATION_SIGN_ASTERISK;
      po.division_sign = DIVISION_SIGN_SLASH;
      po.spacious = true;
#if defined(QALCULATE_MAJOR_VERSION) && QALCULATE_MAJOR_VERSION >= 5
      po.exp_display = EXP_LOWERCASE_E;
#else
      po.lower_case_e = true;
#endif
      po.digit_grouping = DIGIT_GROUPING_NONE;
      po.decimalpoint_sign = ".";
      po.comma_sign = ",";
      po.interval_display = INTERVAL_DISPLAY_MIDPOINT;
      return po;
    }

    std::string drainFatalMessages(Calculator* calc) {
      std::string fatal;
      while (CalculatorMessage* msg = calc->message()) {
        const MessageType t = msg->type();
        const std::string text = msg->message();
        if (fatal.empty()) {
          if (t == MESSAGE_ERROR) {
            fatal = text;
          } else if (t == MESSAGE_WARNING) {
            const std::string lower = toLowerAscii(text);
            if (lower.find("division by zero") != std::string::npos ||
                lower.find("misplaced operator") != std::string::npos ||
                lower.find("aborted") != std::string::npos ||
                lower.find("timed out") != std::string::npos ||
                lower.find("undefined") != std::string::npos ||
                lower.find("overflow") != std::string::npos) {
              fatal = text;
            }
          }
        }
        calc->nextMessage();
      }
      return fatal;
    }

    std::optional<double> tryExtractFiniteDouble(const MathStructure& ms, const std::string& formatted) {
      if (ms.isNumber() && ms.number().isReal() && !ms.number().isInfinite()) {
        double v = ms.number().floatValue();
        if (std::isfinite(v)) {
          return (v == 0.0) ? 0.0 : v;
        }
      }
      if (!formatted.empty() && formatted.find(' ') == std::string::npos) {
        double v = 0.0;
        const char* begin = formatted.data();
        const char* end = begin + formatted.size();
        auto [ptr, ec] = std::from_chars(begin, end, v);
        if (ec == std::errc{} && ptr == end && std::isfinite(v)) {
          return (v == 0.0) ? 0.0 : v;
        }
      }
      return std::nullopt;
    }

  } // namespace

  void ensureInitialized() {
    (void)QalculateRuntime::instance();
  }

  std::expected<QalEvalResult, std::string>
  evaluate(std::string_view expr, std::string_view lastAnswer, bool degrees, int timeoutMs) {
    const int safeTimeout = std::max(50, timeoutMs);
    auto& rt = QalculateRuntime::instance();
    std::scoped_lock lock(rt.mutex());
    ScopedCNumericLocale cLoc;

    Calculator* calc = rt.calc();
    calc->useDecimalPoint(false);
    calc->setPrecision(kDefaultPrecision);
    calc->clearMessages();

    if (auto* ansVar = rt.ansVar()) {
      ansVar->set(lastAnswer.empty() ? std::string("0") : std::string(lastAnswer));
    }

    EvaluationOptions eo = makeEvalOptions(degrees);
    PrintOptions po = makePrintOptions();

    std::string mainExpr(expr);
#if defined(QALCULATE_MAJOR_VERSION) && QALCULATE_MAJOR_VERSION >= 5
    std::string toStr;
    if (calc->separateToExpression(mainExpr, toStr, eo)) {
      std::string unitTo = calc->parseToExpression(toStr, eo, po);
      if (!unitTo.empty()) {
        mainExpr += " to ";
        mainExpr += unitTo;
      }
    }
#endif

    MathStructure mExact;
    const bool finished = calc->calculate(&mExact, mainExpr, safeTimeout, eo);
    if (!finished || calc->aborted() || mExact.isAborted()) {
      if (calc->busy()) {
        calc->abort();
      }
      calc->clearBuffers();
      calc->clearMessages();
      return std::unexpected("Calculation timed out");
    }

    if (std::string err = drainFatalMessages(calc); !err.empty()) {
      return std::unexpected(err);
    }
    if (mExact.isUndefined() || containsInfiniteNumber(mExact)) {
      return std::unexpected("Result is undefined");
    }

    MathStructure mDisplay = mExact;
    bool approximatedForDisplay = false;
    if (!mExact.containsUnknowns() && containsUnevaluatedScalar(mExact)) {
      EvaluationOptions eoApprox = eo;
      eoApprox.approximation = APPROXIMATION_APPROXIMATE;
      MathStructure mApprox = mExact;
      calc->clearMessages();
      const bool okApprox = calc->calculate(&mApprox, safeTimeout, eoApprox);
      if (!okApprox || calc->aborted() || mApprox.isAborted()) {
        if (calc->busy()) {
          calc->abort();
        }
        calc->clearBuffers();
        calc->clearMessages();
        return std::unexpected("Calculation timed out");
      }
      if (std::string err = drainFatalMessages(calc); !err.empty()) {
        return std::unexpected(err);
      }
      if (mApprox.isUndefined() || containsInfiniteNumber(mApprox)) {
        return std::unexpected("Result is undefined");
      }
      mDisplay = std::move(mApprox);
      approximatedForDisplay = true;
    }

    if (containsUnevaluatedErrorFunction(mDisplay, calc)) {
      return std::unexpected("Domain error or undefined operation");
    }

    mDisplay.removeDefaultAngleUnit(eo);

    calc->clearMessages();
    std::string formatted = calc->print(mDisplay, safeTimeout, po);
    if (calc->aborted() || formatted == calc->timedOutString()) {
      if (calc->busy()) {
        calc->abort();
      }
      calc->clearBuffers();
      calc->clearMessages();
      return std::unexpected("Formatting timed out");
    }
    if (formatted == "-0") {
      formatted = "0";
    }

    std::string exactStr = formatted;
    if (!containsTrigFunction(mExact, calc) && po.base == BASE_DECIMAL) {
      PrintOptions poExact = makePrintOptions();
      poExact.number_fraction_format = FRACTION_DECIMAL_EXACT;
      poExact.min_exp = 250;
      poExact.spacious = false;
      std::string candidate = calc->print(mExact, std::min(safeTimeout, 300), poExact);
      if (!calc->aborted() && !candidate.empty() && candidate != calc->timedOutString() &&
          candidate.size() <= 4096) {
        exactStr = std::move(candidate);
      }
    } else if (approximatedForDisplay && exactStr.empty()) {
      exactStr = formatted;
    }

    QalEvalResult out;
    out.formatted = std::move(formatted);
    out.exactValue = std::move(exactStr);
    out.numericValue = tryExtractFiniteDouble(mDisplay, out.formatted);
    return out;
  }

} // namespace calc_qalculate
