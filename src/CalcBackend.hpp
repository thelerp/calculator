#pragma once

#include "CalcEngine.h"

#include <QChar>
#include <QString>
#include <Qt>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

class CalcBackend final : public lerpos::calc::CalcEngine {
public:
  using WordWidth = lerpos::calc::WordWidth;

  void setRadians(bool rad) {
    setAngleUnit(rad ? lerpos::calc::AngleUnit::Radians : lerpos::calc::AngleUnit::Degrees);
  }

  [[nodiscard]] bool isRadians() const noexcept {
    return angleUnit() == lerpos::calc::AngleUnit::Radians;
  }

  static bool isPureDecimalNumber(const QString& s) {
    if (s.isEmpty()) return false;
    qsizetype i = 0;
    if (s.at(i) == QLatin1Char('-') || s.at(i) == QChar(0x2212) || s.at(i) == QLatin1Char('+')) {
      ++i;
    }
    if (i >= s.size()) return false;
    bool sawDigit = false;
    bool sawDot = false;
    bool sawExp = false;
    for (; i < s.size(); ++i) {
      const QChar c = s.at(i);
      if (c.isDigit()) {
        sawDigit = true;
      } else if (c == QLatin1Char('.') && !sawDot && !sawExp) {
        sawDot = true;
      } else if ((c == QLatin1Char('e') || c == QLatin1Char('E')) && sawDigit && !sawExp) {
        sawExp = true;
        sawDigit = false;
        if (i + 1 < s.size() && (s.at(i + 1) == QLatin1Char('+') || s.at(i + 1) == QLatin1Char('-'))) {
          ++i;
        }
      } else {
        return false;
      }
    }
    return sawDigit;
  }

  static QString addCommas(const QString& numStr) {
    if (numStr.isEmpty() || !isPureDecimalNumber(numStr)) return numStr;
    QString sign;
    QString s = numStr;
    if (s.startsWith(QLatin1Char('-')) || s.startsWith(QChar(0x2212))) {
      sign = s.left(1);
      s = s.mid(1);
    }
    const qsizetype expIdx = s.indexOf(QLatin1Char('e'));
    const qsizetype expIdxU = s.indexOf(QLatin1Char('E'));
    qsizetype ePos = -1;
    if (expIdx >= 0 && expIdxU >= 0) ePos = std::min(expIdx, expIdxU);
    else ePos = std::max(expIdx, expIdxU);

    QString expPart;
    if (ePos >= 0) {
      expPart = s.mid(ePos);
      s = s.left(ePos);
    }
    const qsizetype dotPos = s.indexOf(QLatin1Char('.'));
    QString intPart = (dotPos >= 0) ? s.left(dotPos) : s;
    QString fracPart = (dotPos >= 0) ? s.mid(dotPos) : QString();

    for (qsizetype i = intPart.size() - 3; i > 0; i -= 3) {
      intPart.insert(i, QLatin1Char(','));
    }
    return sign + intPart + fracPart + expPart;
  }

  static QString formatDisplayNumber(const std::string& raw) {
    if (raw.empty()) return QStringLiteral("0");
    const QString s = QString::fromUtf8(raw.data(), static_cast<qsizetype>(raw.size()));
    if (isPureDecimalNumber(s)) {
      return addCommas(s);
    }
    return s;
  }

  static QString formatDisplayExpr(const std::string& raw) {
    if (raw.empty()) return {};
    const QString src = QString::fromUtf8(raw.data(), static_cast<qsizetype>(raw.size()));
    QString out;
    out.reserve(src.size() + 8);
    qsizetype i = 0;
    while (i < src.size()) {
      const QChar c = src.at(i);
      if (c.isDigit()) {
        const qsizetype start = i;
        while (i < src.size() && (src.at(i).isDigit() || src.at(i) == QLatin1Char('.'))) {
          ++i;
        }
        // Preserve scientific notation exponent sign (e.g. 1e-5, 2.5E+10) without rewriting '-' to '−'
        if (i < src.size() && (src.at(i) == QLatin1Char('e') || src.at(i) == QLatin1Char('E'))) {
          qsizetype expPos = i + 1;
          if (expPos < src.size() && (src.at(expPos) == QLatin1Char('+') || src.at(expPos) == QLatin1Char('-'))) {
            ++expPos;
          }
          if (expPos < src.size() && src.at(expPos).isDigit()) {
            i = expPos;
            while (i < src.size() && src.at(i).isDigit()) {
              ++i;
            }
          }
        }
        out += addCommas(src.mid(start, i - start));
        continue;
      }
      if (c == QLatin1Char('*')) {
        out += QChar(0x00D7); // ×
      } else if (c == QLatin1Char('/')) {
        // Keep '/' intact inside unit ratios like km/h or m/s
        const bool prevAlpha = (i > 0 && src.at(i - 1).isLetter());
        const bool nextAlpha = (i + 1 < src.size() && src.at(i + 1).isLetter());
        out += (prevAlpha && nextAlpha) ? QChar(QLatin1Char('/')) : QChar(0x00F7); // ÷
      } else if (c == QLatin1Char('-')) {
        // Keep '-' intact right after incomplete scientific exponent like "1e-"
        const bool afterSciE = (i >= 2 &&
                                (src.at(i - 1) == QLatin1Char('e') || src.at(i - 1) == QLatin1Char('E')) &&
                                src.at(i - 2).isDigit());
        out += afterSciE ? QChar(QLatin1Char('-')) : QChar(0x2212); // −
      } else {
        out += c;
      }
      ++i;
    }
    return out;
  }

  [[nodiscard]] bool hasOpenParen() const noexcept {
    int depth = 0;
    for (char c : expression()) {
      if (c == '(') ++depth;
      else if (c == ')' && depth > 0) --depth;
    }
    return depth > 0;
  }

  bool handleStandardKey(int key, Qt::KeyboardModifiers mods, const QString& text) {
    if (mods & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)) {
      return false;
    }
    if (key == Qt::Key_Return || key == Qt::Key_Enter) {
      commitEquals();
      return true;
    }
    if (key == Qt::Key_Backspace) {
      backspace();
      return true;
    }
    if (key == Qt::Key_Delete) {
      clearEntry();
      return true;
    }
    if (key == Qt::Key_Escape) {
      clearAll(); // Clears entry + ans, NEVER wipes history
      return true;
    }
    if (text.size() == 1) {
      const QChar qc = text.at(0);
      if (qc == QLatin1Char('=')) {
        // Allow '=' inside equations such as solve(x^2 - 5x + 6 = 0, x)
        if (hasOpenParen()) {
          inputRaw("=");
        } else {
          commitEquals();
        }
        return true;
      }
      if (qc == QChar(0x00D7)) { inputOperator("*"); return true; } // ×
      if (qc == QChar(0x00F7)) { inputOperator("/"); return true; } // ÷
      if (qc == QChar(0x2212)) { inputOperator("-"); return true; } // −
      if (qc == QChar(0x03C0)) { inputConstant("pi"); return true; } // π
      if (qc == QChar(0x221A)) { inputFunction("sqrt"); return true; } // √

      const char ch = qc.toLatin1();
      if (ch >= '0' && ch <= '9') { inputDigit(ch); return true; }
      if (ch == '.') { inputDecimal(); return true; }
      if (ch == '+' || ch == '-' || ch == '*' || ch == '/' || ch == '%' || ch == '^') {
        inputOperator(std::string_view(&ch, 1));
        return true;
      }
      if (ch == '(' || ch == ')') { inputParen(ch); return true; }
      if (ch == '!' || ch == ',' || ch == ' ' || ch == '_' || ch == '[' || ch == ']' ||
          (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z')) {
        inputRaw(std::string_view(&ch, 1));
        return true;
      }
      if (qc == QChar(0x00B0)) { // °
        inputRaw(text.toUtf8().toStdString());
        return true;
      }
    }
    return false;
  }

  // FULL-PRECEDENCE PROGRAMMER ENGINE (8/16/32/64-bit, BIN/OCT/DEC/HEX, Signed/Unsigned)
  [[nodiscard]] int progBase() const noexcept { return m_progBase; }
  void setProgBase(int base) {
    if (base == 2 || base == 8 || base == 10 || base == 16) m_progBase = base;
  }

  [[nodiscard]] WordWidth progWordWidth() const noexcept { return m_progWidth; }
  void setProgWordWidth(WordWidth width) noexcept {
    m_progWidth = width;
    m_progValue = maskToWidth(m_progValue, m_progWidth);
  }

  [[nodiscard]] bool progSigned() const noexcept { return m_progSigned; }
  void setProgSigned(bool isSigned) noexcept { m_progSigned = isSigned; }

  [[nodiscard]] bool progUnicode() const noexcept { return m_progUnicode; }
  void setProgUnicode(bool unicode) noexcept { m_progUnicode = unicode; }

  [[nodiscard]] bool progHasError() const noexcept { return m_progError; }

  [[nodiscard]] QString progPendingOp() const {
    if (m_progTokens.empty()) return {};
    const auto& last = m_progTokens.back();
    if (last.kind == ProgToken::Kind::Op) return last.op;
    return {};
  }

  [[nodiscard]] bool progBitAt(int bitIndex) const noexcept {
    if (m_progError || bitIndex < 0 || bitIndex >= static_cast<int>(m_progWidth)) return false;
    return ((m_progValue >> static_cast<unsigned int>(bitIndex)) & 1ULL) != 0ULL;
  }

  [[nodiscard]] QString progFormatted() const {
    if (m_progError) return QStringLiteral("Error");
    const std::string raw = formatProgrammer(m_progValue, m_progBase, m_progWidth, m_progSigned);
    const QString s = QString::fromStdString(raw);
    if (m_progBase == 10) return addCommas(s);
    if (m_progBase == 2) {
      QString grouped = s;
      for (qsizetype i = grouped.size() - 4; i > 0; i -= 4) {
        grouped.insert(i, QLatin1Char(' '));
      }
      return grouped;
    }
    return s;
  }

  [[nodiscard]] QString progExpressionDisplay() const {
    if (m_progTokens.empty()) return {};
    QString out;
    for (const auto& tok : m_progTokens) {
      switch (tok.kind) {
        case ProgToken::Kind::Number: {
          const QString num = QString::fromStdString(
              formatProgrammer(tok.value, m_progBase, m_progWidth, m_progSigned));
          out += (m_progBase == 10) ? addCommas(num) : num;
          break;
        }
        case ProgToken::Kind::Op: {
          QString dispOp = tok.op;
          if (dispOp == QLatin1String("*")) dispOp = QString(QChar(0x00D7));
          else if (dispOp == QLatin1String("/")) dispOp = QString(QChar(0x00F7));
          else if (dispOp == QLatin1String("-")) dispOp = QString(QChar(0x2212));
          out += QLatin1Char(' ') + dispOp + QLatin1Char(' ');
          break;
        }
        case ProgToken::Kind::OpenParen:
          out += QLatin1Char('(');
          break;
        case ProgToken::Kind::CloseParen:
          out += QLatin1Char(')');
          break;
      }
    }
    return out.trimmed();
  }

  [[nodiscard]] QString progSubscript() const {
    return QString::number(m_progBase);
  }

  [[nodiscard]] QString progCharPreview() const {
    if (m_progError || m_progValue == 0ULL) return {};
    if (!m_progUnicode) {
      std::uint64_t tmp = maskToWidth(m_progValue, m_progWidth);
      QString out;
      while (tmp > 0ULL && out.size() < 8) {
        const unsigned int byte = static_cast<unsigned int>(tmp & 0xFFu);
        if (byte < 32u || byte > 126u) return {};
        out.prepend(QChar(byte));
        tmp >>= 8;
      }
      return out;
    }
    const std::uint64_t masked = maskToWidth(m_progValue, m_progWidth);
    if (masked >= 0x20u && masked <= 0x10FFFFu) {
      const char32_t cp = static_cast<char32_t>(masked);
      if (cp >= 0xD800u && cp <= 0xDFFFu) return {};
      return QString::fromUcs4(&cp, 1);
    }
    return {};
  }

  void progInputDigit(const QString& tok) {
    const QString u = tok.trimmed().toUpper();
    if (u.isEmpty()) return;
    if (m_progError || m_progJustEvaluated) {
      m_progError = false;
      m_progJustEvaluated = false;
      m_progTokens.clear();
      m_progValue = 0ULL;
      m_progResetOnDigit = false;
    }
    std::uint64_t cur = m_progResetOnDigit ? 0ULL : maskToWidth(m_progValue, m_progWidth);
    const std::uint64_t base = static_cast<std::uint64_t>(m_progBase);
    const std::uint64_t maxVal = maskToWidth(std::numeric_limits<std::uint64_t>::max(), m_progWidth);

    if (u == QLatin1String("00")) {
      const std::uint64_t base2 = base * base;
      if (cur > maxVal / base2) return;
      cur = cur * base2;
    } else if (u == QLatin1String("FF")) {
      if (m_progBase != 16) return;
      if (cur > (maxVal >> 8)) return;
      cur = (cur << 8) | 0xFFULL;
    } else {
      bool ok = false;
      const unsigned int d = u.toUInt(&ok, 16);
      if (!ok || d >= static_cast<unsigned int>(m_progBase)) return;
      const std::uint64_t digit = static_cast<std::uint64_t>(d);
      if (cur > (maxVal - digit) / base) return;
      cur = cur * base + digit;
    }
    m_progResetOnDigit = false;
    m_progHasCurrentNumber = true;
    m_progValue = maskToWidth(cur, m_progWidth);
  }

  void progBackspace() {
    if (m_progError || m_progResetOnDigit) {
      m_progError = false;
      m_progValue = 0ULL;
      m_progResetOnDigit = false;
    } else {
      m_progValue = maskToWidth(m_progValue, m_progWidth) / static_cast<std::uint64_t>(m_progBase);
    }
  }

  void progClear() {
    m_progError = false;
    m_progValue = 0ULL;
    m_progTokens.clear();
    m_progResetOnDigit = false;
    m_progHasCurrentNumber = false;
    m_progJustEvaluated = false;
  }

  void progToggleBit(int bitIndex) {
    if (bitIndex < 0 || bitIndex >= static_cast<int>(m_progWidth)) return;
    if (m_progError) {
      m_progError = false;
      m_progValue = 0ULL;
    }
    if (m_progJustEvaluated) {
      m_progTokens.clear();
      m_progJustEvaluated = false;
    }
    m_progValue = maskToWidth(m_progValue ^ (1ULL << static_cast<unsigned int>(bitIndex)), m_progWidth);
    m_progResetOnDigit = false;
    m_progHasCurrentNumber = true;
  }

  void progPushOp(const QString& op) {
    if (m_progError) {
      m_progError = false;
      m_progValue = 0ULL;
      m_progTokens.clear();
    }
    if (m_progJustEvaluated) {
      m_progTokens.clear();
      m_progTokens.push_back(ProgToken::makeNumber(maskToWidth(m_progValue, m_progWidth)));
      m_progTokens.push_back(ProgToken::makeOp(op));
      m_progJustEvaluated = false;
      m_progResetOnDigit = true;
      m_progHasCurrentNumber = false;
      return;
    }
    if (!m_progTokens.empty() && m_progTokens.back().kind == ProgToken::Kind::Op && !m_progHasCurrentNumber) {
      m_progTokens.back().op = op;
      return;
    }
    if (m_progTokens.empty() || m_progTokens.back().kind != ProgToken::Kind::CloseParen) {
      m_progTokens.push_back(ProgToken::makeNumber(maskToWidth(m_progValue, m_progWidth)));
    }
    m_progTokens.push_back(ProgToken::makeOp(op));
    m_progResetOnDigit = true;
    m_progHasCurrentNumber = false;
  }

  void progOpenParen() {
    if (m_progError || m_progJustEvaluated) {
      m_progError = false;
      m_progJustEvaluated = false;
      m_progTokens.clear();
      m_progValue = 0ULL;
    }
    if (!m_progTokens.empty() &&
        (m_progTokens.back().kind == ProgToken::Kind::CloseParen ||
         m_progTokens.back().kind == ProgToken::Kind::Number)) {
      m_progTokens.push_back(ProgToken::makeOp(QStringLiteral("*")));
    } else if (m_progHasCurrentNumber && !m_progResetOnDigit) {
      m_progTokens.push_back(ProgToken::makeNumber(maskToWidth(m_progValue, m_progWidth)));
      m_progTokens.push_back(ProgToken::makeOp(QStringLiteral("*")));
    }
    m_progTokens.push_back(ProgToken::makeOpenParen());
    m_progResetOnDigit = true;
    m_progHasCurrentNumber = false;
  }

  void progCloseParen() {
    if (m_progError || openProgParenCount() <= 0) return;
    // Empty "()" guard
    if (!m_progTokens.empty() && m_progTokens.back().kind == ProgToken::Kind::OpenParen && !m_progHasCurrentNumber) {
      m_progTokens.pop_back();
      m_progResetOnDigit = true;
      return;
    }
    if (m_progHasCurrentNumber && !m_progResetOnDigit) {
      m_progTokens.push_back(ProgToken::makeNumber(maskToWidth(m_progValue, m_progWidth)));
    } else if (!m_progTokens.empty() && m_progTokens.back().kind == ProgToken::Kind::Op) {
      m_progTokens.push_back(ProgToken::makeNumber(maskToWidth(m_progValue, m_progWidth)));
    }
    m_progTokens.push_back(ProgToken::makeCloseParen());
    m_progHasCurrentNumber = false;
    m_progResetOnDigit = true;
  }

  void progCommitEquals() {
    if (m_progError) return;
    if (m_progTokens.empty()) {
      m_progValue = maskToWidth(m_progValue, m_progWidth);
      m_progJustEvaluated = true;
      m_progResetOnDigit = true;
      return;
    }

    std::vector<ProgToken> evalTokens = m_progTokens;
    if (evalTokens.back().kind == ProgToken::Kind::Op ||
        evalTokens.back().kind == ProgToken::Kind::OpenParen) {
      evalTokens.push_back(ProgToken::makeNumber(maskToWidth(m_progValue, m_progWidth)));
    }
    int openParens = 0;
    for (const auto& t : evalTokens) {
      if (t.kind == ProgToken::Kind::OpenParen) ++openParens;
      else if (t.kind == ProgToken::Kind::CloseParen && openParens > 0) --openParens;
    }
    while (openParens-- > 0) {
      evalTokens.push_back(ProgToken::makeCloseParen());
    }

    std::string expr;
    for (const auto& t : evalTokens) {
      switch (t.kind) {
        case ProgToken::Kind::Number:
          expr += "0x" + formatProgrammer(t.value, 16, m_progWidth, false);
          break;
        case ProgToken::Kind::Op:
          expr += ' ';
          expr += t.op.toStdString();
          expr += ' ';
          break;
        case ProgToken::Kind::OpenParen:
          expr += '(';
          break;
        case ProgToken::Kind::CloseParen:
          expr += ')';
          break;
      }
    }

    lerpos::calc::ProgEvalOptions opts;
    opts.inputBase = 16;
    opts.width = m_progWidth;
    opts.isSigned = m_progSigned;
    auto res = evaluateProgrammer(expr, opts);
    if (!res) {
      triggerProgError();
      return;
    }
    m_progValue = res->rawBits;
    m_progTokens.clear();
    m_progJustEvaluated = true;
    m_progResetOnDigit = true;
    m_progHasCurrentNumber = false;
  }

  void progUnary(const QString& op) {
    if (m_progError) {
      m_progError = false;
      m_progValue = 0ULL;
    }
    if (m_progJustEvaluated) {
      m_progTokens.clear();
      m_progJustEvaluated = false;
    }
    const std::uint64_t masked = maskToWidth(m_progValue, m_progWidth);
    if (op == QLatin1String("NOT")) {
      m_progValue = maskToWidth(~masked, m_progWidth);
    } else if (op == QLatin1String("NEG")) {
      m_progValue = maskToWidth((~masked) + 1ULL, m_progWidth);
    } else if (op == QLatin1String("<<1")) {
      m_progValue = maskToWidth(masked << 1, m_progWidth);
    } else if (op == QLatin1String(">>1")) {
      if (m_progSigned) {
        const std::int64_t s = signExtend(masked, m_progWidth);
        std::uint64_t shifted = masked >> 1;
        if (s < 0) {
          shifted |= (1ULL << (static_cast<unsigned int>(m_progWidth) - 1U));
        }
        m_progValue = maskToWidth(shifted, m_progWidth);
      } else {
        m_progValue = maskToWidth(masked >> 1, m_progWidth);
      }
    } else if (op == QLatin1String("RoL")) {
      m_progValue = rotlForWidth(masked, 1, m_progWidth);
    } else if (op == QLatin1String("RoR")) {
      m_progValue = rotrForWidth(masked, 1, m_progWidth);
    } else if (op == QLatin1String("flip8") || op == QLatin1String("bswap")) {
      m_progValue = bswapForWidth(masked, m_progWidth);
    } else if (op == QLatin1String("flip16")) {
      m_progValue = wordSwap16ForWidth(masked, m_progWidth);
    } else if (op == QLatin1String("bswap16")) {
      m_progValue = maskToWidth(bswap16(masked), m_progWidth);
    } else if (op == QLatin1String("bswap32")) {
      m_progValue = maskToWidth(bswap32(masked), m_progWidth);
    } else if (op == QLatin1String("bswap64")) {
      m_progValue = maskToWidth(bswap64(masked), m_progWidth);
    }
    m_progResetOnDigit = false;
    m_progHasCurrentNumber = true;
  }

  bool handleProgKey(int key, Qt::KeyboardModifiers mods, const QString& text) {
    if (mods & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)) {
      return false;
    }
    if (key == Qt::Key_Return || key == Qt::Key_Enter || text == QStringLiteral("=")) {
      progCommitEquals();
      return true;
    }
    if (key == Qt::Key_Backspace) {
      progBackspace();
      return true;
    }
    if (key == Qt::Key_Delete || key == Qt::Key_Escape) {
      progClear();
      return true;
    }
    if (text.size() == 1) {
      const QChar qc = text.at(0);
      if (qc == QChar(0x00D7)) { progPushOp(QStringLiteral("*")); return true; } // ×
      if (qc == QChar(0x00F7)) { progPushOp(QStringLiteral("/")); return true; } // ÷
      if (qc == QChar(0x2212)) { progPushOp(QStringLiteral("-")); return true; } // −
      const QString u = text.toUpper();
      const char ch = u.at(0).toLatin1();
      if ((ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'F')) { progInputDigit(u); return true; }
      if (ch == '+' || ch == '-' || ch == '*' || ch == '/') { progPushOp(u); return true; }
      if (ch == '&') { progPushOp(QStringLiteral("AND")); return true; }
      if (ch == '|') { progPushOp(QStringLiteral("OR")); return true; }
      if (ch == '^') { progPushOp(QStringLiteral("XOR")); return true; }
      if (ch == '~') { progUnary(QStringLiteral("NOT")); return true; }
      if (ch == '%') { progPushOp(QStringLiteral("mod")); return true; }
      if (ch == '<') { progPushOp(QStringLiteral("<<")); return true; }
      if (ch == '>') { progPushOp(QStringLiteral(">>")); return true; }
      if (ch == '(') { progOpenParen(); return true; }
      if (ch == ')') { progCloseParen(); return true; }
    }
    return false;
  }

private:
  struct ProgToken {
    enum class Kind { Number, Op, OpenParen, CloseParen };
    Kind kind = Kind::Number;
    std::uint64_t value = 0;
    QString op;

    static ProgToken makeNumber(std::uint64_t v) { return ProgToken{Kind::Number, v, {}}; }
    static ProgToken makeOp(const QString& o) { return ProgToken{Kind::Op, 0, o}; }
    static ProgToken makeOpenParen() { return ProgToken{Kind::OpenParen, 0, {}}; }
    static ProgToken makeCloseParen() { return ProgToken{Kind::CloseParen, 0, {}}; }
  };

  int openProgParenCount() const noexcept {
    int depth = 0;
    for (const auto& t : m_progTokens) {
      if (t.kind == ProgToken::Kind::OpenParen) ++depth;
      else if (t.kind == ProgToken::Kind::CloseParen && depth > 0) --depth;
    }
    return depth;
  }

  void triggerProgError() {
    m_progError = true;
    m_progValue = 0ULL;
    m_progTokens.clear();
    m_progResetOnDigit = true;
    m_progHasCurrentNumber = false;
    m_progJustEvaluated = false;
  }

  int m_progBase = 16;
  WordWidth m_progWidth = WordWidth::Bits64;
  bool m_progSigned = false;
  bool m_progUnicode = true;
  bool m_progError = false;
  std::uint64_t m_progValue = 0;
  bool m_progResetOnDigit = false;
  bool m_progHasCurrentNumber = false;
  bool m_progJustEvaluated = false;
  std::vector<ProgToken> m_progTokens;
};
