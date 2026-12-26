#include "CalcEngine.h"
#include "QalculateBridge.hpp"

#include <algorithm>
#include <bit>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace lerp::calc {

  namespace {

    constexpr std::size_t kMaxExprBytes = 16384;
    constexpr int kMaxNestingDepth = 256;
    constexpr int kLivePreviewTimeoutMs = 150;

    using calc_qalculate::ScopedCNumericLocale;

    bool isAsciiDigit(char c) noexcept {
      return c >= '0' && c <= '9';
    }

    bool isAsciiAlpha(char c) noexcept {
      return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
    }

    bool isBinaryOpChar(char c) noexcept {
      return c == '+' || c == '-' || c == '*' || c == '/' || c == '^';
    }

    bool startsWith(std::string_view s, std::size_t pos, std::string_view prefix) noexcept {
      return pos + prefix.size() <= s.size() && s.substr(pos, prefix.size()) == prefix;
    }

    std::string_view trimAscii(std::string_view s) noexcept {
      while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) {
        s.remove_prefix(1);
      }
      while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) {
        s.remove_suffix(1);
      }
      return s;
    }

    std::string normalizeExpressionAsciiOps(std::string_view input) {
      std::string out;
      out.reserve(input.size());
      for (std::size_t i = 0; i < input.size();) {
        if (startsWith(input, i, "\xC3\x97")) { // ×
          out.push_back('*');
          i += 2;
        } else if (startsWith(input, i, "\xC3\xB7")) { // ÷
          out.push_back('/');
          i += 2;
        } else if (startsWith(input, i, "\xE2\x88\x92")) { // −
          out.push_back('-');
          i += 3;
        } else {
          out.push_back(input[i]);
          ++i;
        }
      }
      return out;
    }

    bool isSimpleNumericChainToken(std::string_view s) noexcept {
      if (s.empty() || s.size() > 32) return false;
      std::size_t i = 0;
      if (s[i] == '-') ++i;
      if (i >= s.size()) return false;
      bool sawDigit = false;
      bool sawDot = false;
      bool sawExp = false;
      for (; i < s.size(); ++i) {
        char c = s[i];
        if (isAsciiDigit(c)) {
          sawDigit = true;
        } else if (c == '.' && !sawDot && !sawExp) {
          sawDot = true;
        } else if ((c == 'e' || c == 'E') && sawDigit && !sawExp) {
          sawExp = true;
          sawDigit = false;
          if (i + 1 < s.size() && (s[i + 1] == '+' || s[i + 1] == '-')) {
            ++i;
          }
        } else {
          return false;
        }
      }
      return sawDigit;
    }

    bool isStandaloneSciExponentEnd(std::string_view expr) noexcept {
      if (expr.size() < 2) return false;
      char last = expr.back();
      if (last != 'e' && last != 'E') return false;
      return isAsciiDigit(expr[expr.size() - 2]);
    }

    bool currentNumericLiteralHasExponent(std::string_view expr) noexcept {
      std::size_t i = expr.size();
      while (i > 0) {
        char c = expr[i - 1];
        if (isAsciiDigit(c) || c == '.') {
          --i;
          continue;
        }
        if ((c == '+' || c == '-') && i >= 2 && (expr[i - 2] == 'e' || expr[i - 2] == 'E')) {
          return true;
        }
        if (c == 'e' || c == 'E') {
          return true;
        }
        break;
      }
      return false;
    }

    bool endsWithImplicitMulLeft(std::string_view expr) noexcept {
      if (expr.empty()) return false;
      unsigned char last = static_cast<unsigned char>(expr.back());
      return isAsciiDigit(static_cast<char>(last)) || last == '.' || last == ')' ||
             last == '!' || last == '%' || isAsciiAlpha(static_cast<char>(last)) ||
             last >= 0x80; // e.g. trailing UTF-8 symbol like π
    }

    void stripTrailingZeros(std::string& s) {
      auto dot = s.find('.');
      if (dot == std::string::npos) {
        return;
      }
      while (!s.empty() && s.back() == '0') {
        s.pop_back();
      }
      if (!s.empty() && s.back() == '.') {
        s.pop_back();
      }
    }

    // Full-Precedence Programmer Integer Expression Parser
    class ProgParser {
    public:
      ProgParser(std::string_view input, const ProgEvalOptions& opts)
          : m_input(input), m_opts(opts) {}

      std::expected<std::uint64_t, std::string> parse() {
        skipSpaces();
        if (m_pos >= m_input.size()) {
          return std::unexpected("Empty expression");
        }
        auto val = parseBitOr();
        if (!val) return val;
        skipSpaces();
        if (m_pos < m_input.size()) {
          if (m_input[m_pos] == ')') {
            return std::unexpected("Mismatched parentheses: unexpected ')'");
          }
          return std::unexpected(std::string("Unexpected token near '") +
                                 std::string(m_input.substr(m_pos)) + "'");
        }
        return CalcEngine::maskToWidth(*val, m_opts.width);
      }

    private:
      void skipSpaces() noexcept {
        while (m_pos < m_input.size() &&
               std::isspace(static_cast<unsigned char>(m_input[m_pos]))) {
          ++m_pos;
        }
      }

      bool matchStr(std::string_view tok) noexcept {
        skipSpaces();
        if (startsWith(m_input, m_pos, tok)) {
          m_pos += tok.size();
          return true;
        }
        return false;
      }

      bool matchKeyword(std::string_view kw) noexcept {
        skipSpaces();
        if (m_pos + kw.size() > m_input.size()) return false;
        for (std::size_t i = 0; i < kw.size(); ++i) {
          if (std::toupper(static_cast<unsigned char>(m_input[m_pos + i])) !=
              std::toupper(static_cast<unsigned char>(kw[i]))) {
            return false;
          }
        }
        // Ensure keyword is not a prefix of a hex digit literal or longer identifier
        if (m_pos + kw.size() < m_input.size()) {
          char next = m_input[m_pos + kw.size()];
          if (isAsciiAlpha(next) || isAsciiDigit(next)) return false;
        }
        m_pos += kw.size();
        return true;
      }

      // Level 1 (lowest): bitwise OR (|, OR, NOR)
      std::expected<std::uint64_t, std::string> parseBitOr() {
        auto lhs = parseBitXor();
        if (!lhs) return lhs;
        while (true) {
          bool isNor = false;
          if (matchStr("|") || matchKeyword("OR")) {
            isNor = false;
          } else if (matchKeyword("NOR")) {
            isNor = true;
          } else {
            break;
          }
          auto rhs = parseBitXor();
          if (!rhs) return rhs;
          std::uint64_t r = isNor ? ~(*lhs | *rhs) : (*lhs | *rhs);
          *lhs = CalcEngine::maskToWidth(r, m_opts.width);
        }
        return lhs;
      }

      // Level 2: bitwise XOR (^, XOR)
      std::expected<std::uint64_t, std::string> parseBitXor() {
        auto lhs = parseBitAnd();
        if (!lhs) return lhs;
        while (matchStr("^") || matchKeyword("XOR")) {
          auto rhs = parseBitAnd();
          if (!rhs) return rhs;
          *lhs = CalcEngine::maskToWidth(*lhs ^ *rhs, m_opts.width);
        }
        return lhs;
      }

      // Level 3: bitwise AND (&, AND)
      std::expected<std::uint64_t, std::string> parseBitAnd() {
        auto lhs = parseShift();
        if (!lhs) return lhs;
        while (matchStr("&") || matchKeyword("AND")) {
          auto rhs = parseShift();
          if (!rhs) return rhs;
          *lhs = CalcEngine::maskToWidth(*lhs & *rhs, m_opts.width);
        }
        return lhs;
      }

      // Level 4: shifts (<<, >>)
      std::expected<std::uint64_t, std::string> parseShift() {
        auto lhs = parseAdd();
        if (!lhs) return lhs;
        const unsigned int bits = static_cast<unsigned int>(m_opts.width);
        while (true) {
          bool isLeft = matchStr("<<");
          bool isRight = !isLeft && matchStr(">>");
          if (!isLeft && !isRight) break;
          auto rhs = parseAdd();
          if (!rhs) return rhs;
          const std::uint64_t shift = *rhs;
          if (isLeft) {
            *lhs = (shift >= bits) ? 0ULL : CalcEngine::maskToWidth(*lhs << shift, m_opts.width);
          } else if (m_opts.isSigned) {
            const std::int64_t s = CalcEngine::signExtend(*lhs, m_opts.width);
            if (shift >= bits) {
              *lhs = (s < 0) ? CalcEngine::maskToWidth(~0ULL, m_opts.width) : 0ULL;
            } else {
              // Well-defined arithmetic right shift via unsigned ops
              const std::uint64_t u = CalcEngine::maskToWidth(*lhs, m_opts.width);
              std::uint64_t shifted = u >> shift;
              if (s < 0 && shift > 0) {
                const std::uint64_t fillMask =
                    CalcEngine::maskToWidth(~0ULL, m_opts.width) ^
                    ((1ULL << (bits - shift)) - 1ULL);
                shifted |= fillMask;
              }
              *lhs = CalcEngine::maskToWidth(shifted, m_opts.width);
            }
          } else {
            *lhs = (shift >= bits) ? 0ULL : CalcEngine::maskToWidth(*lhs >> shift, m_opts.width);
          }
        }
        return lhs;
      }

      // Level 5: additive (+, -)
      std::expected<std::uint64_t, std::string> parseAdd() {
        auto lhs = parseMul();
        if (!lhs) return lhs;
        while (true) {
          bool isPlus = matchStr("+");
          bool isMinus = !isPlus && (matchStr("-") || matchStr("\xE2\x88\x92"));
          if (!isPlus && !isMinus) break;
          auto rhs = parseMul();
          if (!rhs) return rhs;
          const std::uint64_t r = isPlus ? (*lhs + *rhs) : (*lhs - *rhs);
          *lhs = CalcEngine::maskToWidth(r, m_opts.width);
        }
        return lhs;
      }

      // Level 6: multiplicative (*, /, %, mod)
      std::expected<std::uint64_t, std::string> parseMul() {
        auto lhs = parseUnary();
        if (!lhs) return lhs;
        while (true) {
          int opKind = 0; // 1=mul, 2=div, 3=mod
          if (matchStr("*") || matchStr("\xC3\x97")) opKind = 1;
          else if (matchStr("/") || matchStr("\xC3\xB7")) opKind = 2;
          else if (matchStr("%") || matchKeyword("MOD")) opKind = 3;
          else break;

          auto rhs = parseUnary();
          if (!rhs) return rhs;

          if (opKind == 1) {
            *lhs = CalcEngine::maskToWidth((*lhs) * (*rhs), m_opts.width);
          } else {
            if (*rhs == 0ULL) {
              return std::unexpected(opKind == 2 ? "Division by zero" : "Modulo by zero");
            }
            if (m_opts.isSigned) {
              const std::int64_t a = CalcEngine::signExtend(*lhs, m_opts.width);
              const std::int64_t b = CalcEngine::signExtend(*rhs, m_opts.width);
              const std::int64_t minVal = -(static_cast<std::int64_t>(1) << (static_cast<unsigned int>(m_opts.width) - 1));
              if (a == minVal && b == -1) {
                // Two's complement wrap without UB
                *lhs = (opKind == 2) ? CalcEngine::maskToWidth(static_cast<std::uint64_t>(minVal), m_opts.width) : 0ULL;
              } else {
                const std::int64_t res = (opKind == 2) ? (a / b) : (a % b);
                *lhs = CalcEngine::maskToWidth(static_cast<std::uint64_t>(res), m_opts.width);
              }
            } else {
              const std::uint64_t res = (opKind == 2) ? (*lhs / *rhs) : (*lhs % *rhs);
              *lhs = CalcEngine::maskToWidth(res, m_opts.width);
            }
          }
        }
        return lhs;
      }

      // Level 7: unary (+, -, ~, NOT, NEG)
      std::expected<std::uint64_t, std::string> parseUnary() {
        if (++m_depth > kMaxNestingDepth) {
          return std::unexpected("Expression nesting too deep");
        }
        struct DepthGuard {
          int& d;
          ~DepthGuard() { --d; }
        } guard{m_depth};

        if (matchStr("+")) {
          return parseUnary();
        }
        if (matchStr("-") || matchStr("\xE2\x88\x92") || matchKeyword("NEG")) {
          auto v = parseUnary();
          if (!v) return v;
          return CalcEngine::maskToWidth((~(*v)) + 1ULL, m_opts.width);
        }
        if (matchStr("~") || matchKeyword("NOT")) {
          auto v = parseUnary();
          if (!v) return v;
          return CalcEngine::maskToWidth(~(*v), m_opts.width);
        }
        return parsePrimary();
      }

      static int digitValue(char c) noexcept {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
        if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
        return -1;
      }

      // Level 8: primary (parens or integer literal with 0b/0o/0x or inputBase)
      std::expected<std::uint64_t, std::string> parsePrimary() {
        skipSpaces();
        if (m_pos >= m_input.size()) {
          return std::unexpected("Unexpected end of expression");
        }
        if (m_input[m_pos] == '(') {
          ++m_pos;
          auto inner = parseBitOr();
          if (!inner) return inner;
          skipSpaces();
          if (m_pos >= m_input.size() || m_input[m_pos] != ')') {
            return std::unexpected("Mismatched parentheses: missing ')'");
          }
          ++m_pos;
          return inner;
        }

        int base = m_opts.inputBase;
        if (base != 2 && base != 8 && base != 10 && base != 16) {
          base = 10;
        }
        if (m_pos + 2 <= m_input.size() && m_input[m_pos] == '0') {
          char p = m_input[m_pos + 1];
          if (p == 'x' || p == 'X') {
            base = 16;
            m_pos += 2;
          } else if (p == 'b' || p == 'B') {
            base = 2;
            m_pos += 2;
          } else if (p == 'o' || p == 'O') {
            base = 8;
            m_pos += 2;
          }
        }

        std::uint64_t acc = 0;
        bool sawDigit = false;
        while (m_pos < m_input.size()) {
          char c = m_input[m_pos];
          if (c == '_') {
            ++m_pos;
            continue;
          }
          int dv = digitValue(c);
          if (dv < 0 || dv >= base) {
            break;
          }
          sawDigit = true;
          acc = acc * static_cast<std::uint64_t>(base) + static_cast<std::uint64_t>(dv);
          ++m_pos;
        }
        if (!sawDigit) {
          return std::unexpected(std::string("Expected integer literal near '") +
                                 std::string(m_input.substr(m_pos)) + "'");
        }
        return CalcEngine::maskToWidth(acc, m_opts.width);
      }

      std::string_view m_input;
      ProgEvalOptions m_opts;
      std::size_t m_pos = 0;
      int m_depth = 0;
    };

  } // namespace

  CalcEngine::CalcEngine() {
    // Eagerly ensure libqalculate runtime is initialized safely on first engine construction.
    calc_qalculate::ensureInitialized();
  }

  CalcEngine::~CalcEngine() = default;

  std::expected<EvalResult, std::string> CalcEngine::evaluate(std::string_view expr, int timeoutMs) const {
    const std::string_view trimmed = trimAscii(expr);
    if (trimmed.empty()) {
      return std::unexpected("Empty expression");
    }
    if (trimmed.size() > kMaxExprBytes) {
      return std::unexpected("Expression too long");
    }

    // Normalize UTF-8 display operators (×, ÷, −) to ASCII
    std::string normalized = normalizeExpressionAsciiOps(trimmed);

    // Validate nesting depth and unmatched closing parens/brackets before invoking libqalculate
    int parenDepth = 0;
    int bracketDepth = 0;
    for (char c : normalized) {
      if (c == '(') {
        if (++parenDepth > kMaxNestingDepth) {
          return std::unexpected("Expression nesting too deep");
        }
      } else if (c == ')') {
        if (--parenDepth < 0) {
          return std::unexpected("Mismatched parentheses: unexpected ')'");
        }
      } else if (c == '[') {
        if (++bracketDepth > kMaxNestingDepth) {
          return std::unexpected("Expression nesting too deep");
        }
      } else if (c == ']') {
        if (--bracketDepth < 0) {
          return std::unexpected("Mismatched brackets: unexpected ']'");
        }
      }
    }

    // Reject incomplete trailing binary operators so live preview stays clean while typing
    const std::string_view normTrim = trimAscii(normalized);
    if (normTrim.empty()) {
      return std::unexpected("Empty expression");
    }
    if (isBinaryOpChar(normTrim.back())) {
      return std::unexpected("Incomplete expression");
    }

    auto res = calc_qalculate::evaluate(normTrim, m_lastAnswer, m_angleUnit == AngleUnit::Degrees, timeoutMs);
    if (!res) {
      return std::unexpected(std::move(res.error()));
    }

    EvalResult out;
    out.formatted = std::move(res->formatted);
    out.exactValue = std::move(res->exactValue);
    out.numericValue = res->numericValue;
    return out;
  }

  std::string CalcEngine::formatNumber(double value) {
    if (std::isnan(value)) {
      return "NaN";
    }
    if (std::isinf(value)) {
      return value < 0.0 ? "-inf" : "inf";
    }
    if (value == 0.0) {
      return "0";
    }

    ScopedCNumericLocale cLoc;
    const double absVal = std::abs(value);
    char buf[64]{};

    if (absVal >= 1e12 || absVal < 1e-7) {
      std::snprintf(buf, sizeof(buf), "%.11e", value);
      std::string s(buf);
      auto ePos = s.find('e');
      if (ePos == std::string::npos) {
        ePos = s.find('E');
      }
      if (ePos != std::string::npos) {
        std::string mantissa = s.substr(0, ePos);
        std::string exponent = s.substr(ePos);
        stripTrailingZeros(mantissa);
        return mantissa + exponent;
      }
      return s;
    }

    int mag = static_cast<int>(std::floor(std::log10(absVal)));
    int decimals = std::clamp(11 - mag, 0, 18);
    std::snprintf(buf, sizeof(buf), "%.*f", decimals, value);
    std::string s(buf);
    stripTrailingZeros(s);
    if (s == "-0") {
      return "0";
    }
    return s;
  }

  // Programmer Helpers
  std::uint64_t CalcEngine::maskToWidth(std::uint64_t value, WordWidth width) noexcept {
    switch (width) {
      case WordWidth::Bits8:  return value & 0xFFULL;
      case WordWidth::Bits16: return value & 0xFFFFULL;
      case WordWidth::Bits32: return value & 0xFFFFFFFFULL;
      case WordWidth::Bits64: return value;
    }
    return value;
  }

  std::int64_t CalcEngine::signExtend(std::uint64_t value, WordWidth width) noexcept {
    const std::uint64_t masked = maskToWidth(value, width);
    switch (width) {
      case WordWidth::Bits8:  return static_cast<std::int64_t>(static_cast<std::int8_t>(masked));
      case WordWidth::Bits16: return static_cast<std::int64_t>(static_cast<std::int16_t>(masked));
      case WordWidth::Bits32: return static_cast<std::int64_t>(static_cast<std::int32_t>(masked));
      case WordWidth::Bits64: return static_cast<std::int64_t>(masked);
    }
    return static_cast<std::int64_t>(masked);
  }

  std::uint64_t CalcEngine::bswap16(std::uint64_t value) noexcept {
    return static_cast<std::uint64_t>(std::byteswap(static_cast<std::uint16_t>(value & 0xFFFFULL)));
  }

  std::uint64_t CalcEngine::bswap32(std::uint64_t value) noexcept {
    return static_cast<std::uint64_t>(std::byteswap(static_cast<std::uint32_t>(value & 0xFFFFFFFFULL)));
  }

  std::uint64_t CalcEngine::bswap64(std::uint64_t value) noexcept {
    return std::byteswap(value);
  }

  std::uint64_t CalcEngine::bswapForWidth(std::uint64_t value, WordWidth width) noexcept {
    switch (width) {
      case WordWidth::Bits8:  return maskToWidth(value, width);
      case WordWidth::Bits16: return bswap16(value);
      case WordWidth::Bits32: return bswap32(value);
      case WordWidth::Bits64: return bswap64(value);
    }
    return bswap64(value);
  }

  std::uint64_t CalcEngine::wordSwap16ForWidth(std::uint64_t value, WordWidth width) noexcept {
    const std::uint64_t m = maskToWidth(value, width);
    switch (width) {
      case WordWidth::Bits8:
        return m;
      case WordWidth::Bits16:
        return bswap16(m);
      case WordWidth::Bits32: {
        const std::uint64_t lo = m & 0xFFFFULL;
        const std::uint64_t hi = (m >> 16) & 0xFFFFULL;
        return (lo << 16) | hi;
      }
      case WordWidth::Bits64: {
        const std::uint64_t w0 = m & 0xFFFFULL;
        const std::uint64_t w1 = (m >> 16) & 0xFFFFULL;
        const std::uint64_t w2 = (m >> 32) & 0xFFFFULL;
        const std::uint64_t w3 = (m >> 48) & 0xFFFFULL;
        return (w0 << 48) | (w1 << 32) | (w2 << 16) | w3;
      }
    }
    return m;
  }

  std::uint64_t CalcEngine::rotlForWidth(std::uint64_t value, unsigned int shift, WordWidth width) noexcept {
    const unsigned int bits = static_cast<unsigned int>(width);
    const unsigned int s = shift % bits;
    const std::uint64_t m = maskToWidth(value, width);
    if (s == 0) return m;
    return maskToWidth((m << s) | (m >> (bits - s)), width);
  }

  std::uint64_t CalcEngine::rotrForWidth(std::uint64_t value, unsigned int shift, WordWidth width) noexcept {
    const unsigned int bits = static_cast<unsigned int>(width);
    const unsigned int s = shift % bits;
    const std::uint64_t m = maskToWidth(value, width);
    if (s == 0) return m;
    return maskToWidth((m >> s) | (m << (bits - s)), width);
  }

  std::string CalcEngine::formatProgrammer(std::uint64_t value, int base, WordWidth width, bool isSigned) {
    const std::uint64_t masked = maskToWidth(value, width);
    if (base == 10 && isSigned) {
      return std::to_string(signExtend(masked, width));
    }
    if (base == 10) {
      return std::to_string(masked);
    }
    if (masked == 0ULL) {
      return "0";
    }

    static constexpr char kDigits[] = "0123456789ABCDEF";
    const unsigned int radix = (base == 2 || base == 8 || base == 16)
                                   ? static_cast<unsigned int>(base)
                                   : 10U;
    std::string out;
    std::uint64_t tmp = masked;
    while (tmp > 0ULL) {
      out.push_back(kDigits[tmp % radix]);
      tmp /= radix;
    }
    std::reverse(out.begin(), out.end());
    return out;
  }

  std::expected<ProgEvalResult, std::string>
  CalcEngine::evaluateProgrammer(std::string_view expr, const ProgEvalOptions& opts) {
    ProgParser parser(expr, opts);
    auto res = parser.parse();
    if (!res) {
      return std::unexpected(res.error());
    }
    const std::uint64_t masked = maskToWidth(*res, opts.width);
    ProgEvalResult out;
    out.rawBits = masked;
    out.signedValue = signExtend(masked, opts.width);
    out.formatted = formatProgrammer(masked, opts.inputBase, opts.width, opts.isSigned);
    return out;
  }

  // Interactive Calculator State
  void CalcEngine::inputDigit(char d) {
    if (!isAsciiDigit(d)) {
      return;
    }
    if (m_justEvaluated) {
      m_expression.clear();
      m_displayResult = "0";
      m_justEvaluated = false;
      m_errorText.clear();
    }
    m_expression.push_back(d);
    updateLivePreview();
  }

  void CalcEngine::inputDecimal() {
    if (m_justEvaluated) {
      m_expression.clear();
      m_displayResult = "0";
      m_justEvaluated = false;
      m_errorText.clear();
    }
    // Prevent duplicate decimal point or decimal point inside scientific exponent
    std::size_t i = m_expression.size();
    while (i > 0) {
      char c = m_expression[i - 1];
      if (c == '.') {
        return;
      }
      if (c == 'e' || c == 'E') {
        return; // Cannot put a decimal inside an integer exponent
      }
      if ((c == '+' || c == '-') && i >= 2 && (m_expression[i - 2] == 'e' || m_expression[i - 2] == 'E')) {
        return;
      }
      if (!isAsciiDigit(c)) {
        break;
      }
      --i;
    }
    if (m_expression.empty() || !isAsciiDigit(m_expression.back())) {
      m_expression += "0.";
    } else {
      m_expression.push_back('.');
    }
    updateLivePreview();
  }

  void CalcEngine::inputOperator(std::string_view op) {
    std::string normOp;
    if (op == "\xC3\x97") {
      normOp = "*";
    } else if (op == "\xC3\xB7") {
      normOp = "/";
    } else if (op == "\xE2\x88\x92") {
      normOp = "-";
    } else {
      normOp = std::string(op);
    }

    if (normOp.empty()) {
      return;
    }

    if (m_justEvaluated) {
      if (!m_errorText.empty()) {
        m_expression = "0";
      } else if (isSimpleNumericChainToken(m_lastAnswer)) {
        m_expression = m_lastAnswer;
      } else {
        m_expression = "ans";
      }
      m_justEvaluated = false;
      m_errorText.clear();
    }

    // Allow '+' or '-' right after scientific exponent 'e' (e.g. 1e-5, 2e+10)
    if ((normOp == "-" || normOp == "+") && isStandaloneSciExponentEnd(m_expression)) {
      m_expression += normOp;
      updateLivePreview();
      return;
    }

    if (normOp == "%") {
      if (!m_expression.empty() && !isBinaryOpChar(m_expression.back()) &&
          m_expression.back() != '(') {
        m_expression.push_back('%');
        updateLivePreview();
      }
      return;
    }

    if (m_expression.empty()) {
      if (normOp == "-") {
        m_expression = "-";
        updateLivePreview();
      }
      return;
    }

    // Replace trailing binary operator instead of doubling it
    if (normOp.size() == 1 && isBinaryOpChar(normOp[0]) && isBinaryOpChar(m_expression.back())) {
      if (m_expression.size() == 1 && m_expression[0] == '-' && normOp != "-") {
        return;
      }
      // Don't replace exponent sign in "1e-" with '*'/'/'/'^'
      if (m_expression.size() >= 2 &&
          (m_expression[m_expression.size() - 2] == 'e' || m_expression[m_expression.size() - 2] == 'E') &&
          (m_expression.back() == '+' || m_expression.back() == '-')) {
        if (normOp == "+" || normOp == "-") {
          m_expression.back() = normOp[0];
          updateLivePreview();
        }
        return;
      }
      m_expression.back() = normOp[0];
    } else {
      m_expression += normOp;
    }
    updateLivePreview();
  }

  void CalcEngine::inputFunction(std::string_view fn) {
    if (fn.empty()) {
      return;
    }
    if (m_justEvaluated) {
      m_expression.clear();
      m_displayResult = "0";
      m_justEvaluated = false;
      m_errorText.clear();
    }
    m_expression += fn;
    if (fn.back() != '(') {
      m_expression.push_back('(');
    }
    updateLivePreview();
  }

  void CalcEngine::inputConstant(std::string_view c) {
    if (c.empty()) {
      return;
    }
    if (m_justEvaluated) {
      m_expression.clear();
      m_displayResult = "0";
      m_justEvaluated = false;
      m_errorText.clear();
    }
    // Insert explicit '*' when following a number, closing paren, postfix op, or another symbol
    // so "2" + "e" + "+" + "3" becomes "2*e+3" (not scientific notation "2e+3" = 2000!)
    // and "5" + mr(3) becomes "5*3" (not "53"!).
    if (endsWithImplicitMulLeft(m_expression)) {
      m_expression.push_back('*');
    }
    if (!c.empty() && c.front() == '-' && !m_expression.empty() && m_expression.back() != '(') {
      m_expression.push_back('(');
      m_expression += c;
      m_expression.push_back(')');
    } else {
      m_expression += c;
    }
    updateLivePreview();
  }

  void CalcEngine::inputExponent() {
    if (m_justEvaluated) {
      if (!m_errorText.empty()) {
        m_expression = "1";
      } else if (isSimpleNumericChainToken(m_displayResult)) {
        m_expression = m_displayResult;
      } else {
        m_expression = "1";
      }
      m_justEvaluated = false;
      m_errorText.clear();
    }

    if (m_expression.empty() || !isAsciiDigit(m_expression.back())) {
      if (!m_expression.empty() && m_expression.back() == '.') {
        m_expression.push_back('0');
      } else if (m_expression.empty() || isBinaryOpChar(m_expression.back()) ||
                 m_expression.back() == '(' || m_expression.back() == ' ') {
        m_expression.push_back('1');
      } else {
        m_expression += "*1";
      }
    }

    if (currentNumericLiteralHasExponent(m_expression)) {
      return;
    }
    m_expression.push_back('e');
    updateLivePreview();
  }

  void CalcEngine::inputParen(char p) {
    if (p != '(' && p != ')') {
      return;
    }
    if (m_justEvaluated) {
      if (p == '(') {
        m_expression.clear();
        m_displayResult = "0";
        m_justEvaluated = false;
        m_errorText.clear();
      } else {
        return;
      }
    }
    m_expression.push_back(p);
    updateLivePreview();
  }

  void CalcEngine::inputRaw(std::string_view text) {
    if (text.empty()) {
      return;
    }
    if (m_justEvaluated) {
      char first = text[0];
      if (isBinaryOpChar(first) || first == '%' || first == '!') {
        if (!m_errorText.empty()) {
          m_expression = "0";
        } else if (isSimpleNumericChainToken(m_lastAnswer)) {
          m_expression = m_lastAnswer;
        } else {
          m_expression = "ans";
        }
      } else {
        m_expression.clear();
        m_displayResult = "0";
      }
      m_justEvaluated = false;
      m_errorText.clear();
    }
    m_expression += text;
    updateLivePreview();
  }

  void CalcEngine::toggleSign() {
    if (m_justEvaluated) {
      if (m_errorText.empty()) {
        std::string negExpr = "-(" + (m_lastAnswer.empty() ? std::string("0") : m_lastAnswer) + ")";
        auto res = evaluate(negExpr);
        if (res) {
          m_lastAnswer = res->exactValue;
          m_displayResult = res->formatted;
          m_expression = isSimpleNumericChainToken(res->formatted) ? res->formatted : negExpr;
        } else {
          m_expression = "-";
        }
      } else {
        m_expression = "-";
        m_displayResult = "0";
      }
      m_justEvaluated = false;
      m_errorText.clear();
      updateLivePreview();
      return;
    }

    if (m_expression.empty()) {
      m_expression = "-";
      updateLivePreview();
      return;
    }

    // Handle trailing "1e" -> "1e-" / "1e-" -> "1e"
    if (isStandaloneSciExponentEnd(m_expression)) {
      m_expression.push_back('-');
      updateLivePreview();
      return;
    }
    if (m_expression.size() >= 3 && m_expression.back() == '-' &&
        isStandaloneSciExponentEnd(std::string_view(m_expression).substr(0, m_expression.size() - 1))) {
      m_expression.pop_back();
      updateLivePreview();
      return;
    }

    // Handle trailing parenthesized expression or function call: e.g. "(2+3)", "sin(30)", "(-5)"
    if (m_expression.back() == ')') {
      std::size_t open = m_expression.size() - 1;
      int depth = 1;
      while (open > 0 && depth > 0) {
        --open;
        if (m_expression[open] == ')') {
          ++depth;
        } else if (m_expression[open] == '(') {
          --depth;
        }
      }

      if (depth == 0) {
        // Check if this is a simple (-atom) wrapper without a preceding function name
        const bool hasFuncPrefix = (open > 0 && (isAsciiAlpha(m_expression[open - 1]) || isAsciiDigit(m_expression[open - 1])));
        if (!hasFuncPrefix && open + 2 < m_expression.size() && m_expression[open + 1] == '-') {
          // Verify the inner part doesn't split into a binary sum/diff at depth 0
          bool isSingleNegatedAtom = true;
          int innerDepth = 0;
          for (std::size_t j = open + 2; j + 1 < m_expression.size(); ++j) {
            char cj = m_expression[j];
            if (cj == '(') ++innerDepth;
            else if (cj == ')') --innerDepth;
            else if (innerDepth == 0 && (cj == '+' || cj == '-')) {
              // Allow exponent sign like (-1e-5)
              if (j > open + 2 && (m_expression[j - 1] == 'e' || m_expression[j - 1] == 'E')) {
                continue;
              }
              isSingleNegatedAtom = false;
              break;
            }
          }
          if (isSingleNegatedAtom) {
            std::string inner = m_expression.substr(open + 2, m_expression.size() - open - 3);
            m_expression.replace(open, m_expression.size() - open, inner);
            updateLivePreview();
            return;
          }
        }

        // Include any function identifier directly preceding '(' (e.g. sin(30), log10(5))
        std::size_t atomStart = open;
        while (atomStart > 0 &&
               (isAsciiAlpha(m_expression[atomStart - 1]) || isAsciiDigit(m_expression[atomStart - 1]))) {
          --atomStart;
        }

        if (atomStart == 0) {
          m_expression.insert(0, 1, '-');
        } else if (m_expression[atomStart - 1] == '-') {
          if (atomStart == 1 || isBinaryOpChar(m_expression[atomStart - 2]) || m_expression[atomStart - 2] == '(') {
            m_expression.erase(atomStart - 1, 1);
          } else {
            m_expression[atomStart - 1] = '+';
          }
        } else if (m_expression[atomStart - 1] == '+') {
          m_expression[atomStart - 1] = '-';
        } else {
          m_expression.insert(atomStart, "(-");
          m_expression.push_back(')');
        }
        updateLivePreview();
        return;
      }
    }

    // Scan back over trailing numeric literal (including scientific notation like 1e-5 / 2.5E+10) or identifier
    std::size_t start = m_expression.size();
    while (start > 0) {
      char c = m_expression[start - 1];
      if (isAsciiDigit(c) || c == '.' || isAsciiAlpha(c)) {
        --start;
        continue;
      }
      // Keep scanning across scientific exponent sign (+/- preceded by e/E and digit/dot)
      if ((c == '+' || c == '-') && start >= 3 &&
          (m_expression[start - 2] == 'e' || m_expression[start - 2] == 'E') &&
          (isAsciiDigit(m_expression[start - 3]) || m_expression[start - 3] == '.')) {
        start -= 2;
        continue;
      }
      break;
    }

    if (start == m_expression.size()) {
      // Ends with an operator or '('
      if (m_expression.back() == '-') {
        m_expression.pop_back();
      } else {
        m_expression.push_back('-');
      }
      updateLivePreview();
      return;
    }

    if (start == 0) {
      m_expression.insert(0, 1, '-');
    } else if (m_expression[start - 1] == '-') {
      if (start == 1 || isBinaryOpChar(m_expression[start - 2]) || m_expression[start - 2] == '(') {
        m_expression.erase(start - 1, 1);
      } else {
        m_expression[start - 1] = '+';
      }
    } else if (m_expression[start - 1] == '+') {
      m_expression[start - 1] = '-';
    } else {
      m_expression.insert(start, "(-");
      m_expression.push_back(')');
    }
    updateLivePreview();
  }

  void CalcEngine::backspace() {
    if (m_justEvaluated) {
      m_justEvaluated = false;
      m_errorText.clear();
    }
    if (!m_expression.empty()) {
      // Remove one UTF-8 codepoint
      do {
        unsigned char b = static_cast<unsigned char>(m_expression.back());
        m_expression.pop_back();
        if ((b & 0xC0) != 0x80) {
          break;
        }
      } while (!m_expression.empty());
    }
    if (m_expression.empty()) {
      m_displayResult = "0";
      m_livePreview.clear();
      m_errorText.clear();
      return;
    }
    updateLivePreview();
  }

  void CalcEngine::clearEntry() {
    m_expression.clear();
    m_displayResult = "0";
    m_livePreview.clear();
    m_errorText.clear();
    m_justEvaluated = false;
  }

  void CalcEngine::clearExpression() {
    clearEntry();
  }

  void CalcEngine::clear() {
    clearEntry();
  }

  void CalcEngine::clearAll() {
    // Clears current entry & resets ans, NEVER wipes calculation history!
    clearEntry();
    m_lastAnswer = "0";
  }

  void CalcEngine::commitEquals() {
    if (m_expression.empty()) {
      return;
    }
    auto res = evaluate(m_expression);
    if (!res) {
      m_errorText = res.error();
      m_livePreview.clear();
      m_justEvaluated = true;
      return;
    }
    m_lastAnswer = res->exactValue;
    m_displayResult = res->formatted;
    m_livePreview.clear();
    m_errorText.clear();
    m_history.push_back(HistoryEntry{m_expression, res->formatted, res->exactValue});
    if (m_history.size() > 200) {
      m_history.erase(m_history.begin());
    }
    ++m_historyRevision;
    m_justEvaluated = true;
  }

  void CalcEngine::setAngleUnit(AngleUnit unit) {
    m_angleUnit = unit;
    updateLivePreview();
  }

  void CalcEngine::recallHistory(std::size_t index) {
    if (index >= m_history.size()) {
      return;
    }
    m_expression = m_history[index].expression;
    m_displayResult = m_history[index].result;
    m_lastAnswer = m_history[index].exactValue.empty()
                       ? m_history[index].result
                       : m_history[index].exactValue;
    m_errorText.clear();
    m_justEvaluated = false;
    updateLivePreview();
  }

  void CalcEngine::clearHistory() {
    if (!m_history.empty()) {
      m_history.clear();
      ++m_historyRevision;
    }
  }

  void CalcEngine::setHistory(std::vector<HistoryEntry> entries) {
    if (entries.size() > 200) {
      entries.erase(entries.begin(),
                    entries.begin() + static_cast<std::ptrdiff_t>(entries.size() - 200));
    }
    m_history = std::move(entries);
    if (!m_history.empty()) {
      m_lastAnswer = m_history.back().exactValue.empty()
                         ? m_history.back().result
                         : m_history.back().exactValue;
    }
    ++m_historyRevision;
  }

  void CalcEngine::updateLivePreview() {
    m_livePreview.clear();
    m_errorText.clear();
    if (m_expression.empty()) {
      return;
    }
    auto res = evaluate(m_expression, kLivePreviewTimeoutMs);
    if (res) {
      m_livePreview = res->formatted;
      m_displayResult = res->formatted;
    }
  }

} // namespace lerp::calc
