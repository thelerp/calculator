#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lerpos::calc {

  enum class AngleUnit { Degrees, Radians };

  enum class WordWidth : unsigned int {
    Bits8 = 8,
    Bits16 = 16,
    Bits32 = 32,
    Bits64 = 64,
  };

  struct EvalResult {
    std::string formatted;               // Display-formatted result (arbitrary precision / symbolic / units)
    std::string exactValue;              // Full-precision / exact parseable representation for `ans`
    std::optional<double> numericValue;  // Finite double if result is a real scalar
  };

  struct HistoryEntry {
    std::string expression;
    std::string result;
    std::string exactValue;
  };

  struct ProgEvalOptions {
    int inputBase = 10;                  // 2, 8, 10, 16
    WordWidth width = WordWidth::Bits64;
    bool isSigned = false;               // false = unsigned, true = two's-complement signed
  };

  struct ProgEvalResult {
    std::uint64_t rawBits = 0;           // Masked to word width
    std::int64_t signedValue = 0;        // Sign-extended from word width
    std::string formatted;               // Formatted according to inputBase, width, signedness
  };

  class CalcEngine {
  public:
    CalcEngine();
    ~CalcEngine();
    CalcEngine(const CalcEngine&) = delete;
    CalcEngine& operator=(const CalcEngine&) = delete;
    CalcEngine(CalcEngine&&) noexcept = default;
    CalcEngine& operator=(CalcEngine&&) noexcept = default;

    // Arbitrary-precision, complex, unit-aware, and symbolic expression evaluator backed by libqalculate.
    // Timeout defaults to 1500 ms so pathological inputs never hang.
    std::expected<EvalResult, std::string> evaluate(std::string_view expr, int timeoutMs = 1500) const;

    // Locale-independent double formatter (convenience helper).
    static std::string formatNumber(double value);

    // Programmer mode helpers & full-precedence integer evaluator
    static std::uint64_t maskToWidth(std::uint64_t value, WordWidth width) noexcept;
    static std::int64_t signExtend(std::uint64_t value, WordWidth width) noexcept;
    static std::uint64_t bswap16(std::uint64_t value) noexcept;
    static std::uint64_t bswap32(std::uint64_t value) noexcept;
    static std::uint64_t bswap64(std::uint64_t value) noexcept;
    static std::uint64_t bswapForWidth(std::uint64_t value, WordWidth width) noexcept;
    static std::uint64_t wordSwap16ForWidth(std::uint64_t value, WordWidth width) noexcept;
    static std::uint64_t rotlForWidth(std::uint64_t value, unsigned int shift, WordWidth width) noexcept;
    static std::uint64_t rotrForWidth(std::uint64_t value, unsigned int shift, WordWidth width) noexcept;

    static std::string formatProgrammer(std::uint64_t value, int base,
                                        WordWidth width = WordWidth::Bits64,
                                        bool isSigned = false);

    // Evaluates integer expression with C precedence:
    //   |, NOR  <  ^  <  &  <  <<, >>  <  +, -  <  *, /, %, mod  <  unary (+, -, ~, NOT, NEG)  <  parens
    // Supports 0b/0o/0x prefixes plus opts.inputBase (2/8/10/16), word width masking, and signed/unsigned.
    static std::expected<ProgEvalResult, std::string>
    evaluateProgrammer(std::string_view expr, const ProgEvalOptions& opts = {});

    // Interactive calculator state
    void inputDigit(char d);
    void inputDecimal();
    void inputOperator(std::string_view op); // "+", "-", "*", "/", "^", "%"
    void inputFunction(std::string_view fn); // "sin", "cos", "tan", "sqrt", "ln", "log10", ...
    void inputConstant(std::string_view c);  // "pi", "e", "ans", or numeric token
    void inputExponent();                    // Scientific notation 'e' exponent (EE key)
    void inputParen(char p);                 // '(' or ')'
    void inputRaw(std::string_view text);
    void toggleSign();
    void backspace();

    // Entry/expression clearing - NEVER wipes calculation history.
    void clearEntry();
    void clearExpression();
    void clear();
    void clearAll();

    // Evaluates current expression, appends to history, updates lastAnswer.
    void commitEquals();

    void setAngleUnit(AngleUnit unit);
    AngleUnit angleUnit() const noexcept { return m_angleUnit; }

    const std::string& expression() const noexcept { return m_expression; }
    const std::string& displayResult() const noexcept { return m_displayResult; }
    const std::string& livePreview() const noexcept { return m_livePreview; }
    const std::string& errorText() const noexcept { return m_errorText; }
    const std::string& lastAnswer() const noexcept { return m_lastAnswer; }
    bool justEvaluated() const noexcept { return m_justEvaluated; }

    const std::vector<HistoryEntry>& history() const noexcept { return m_history; }
    std::uint64_t historyRevision() const noexcept { return m_historyRevision; }
    void recallHistory(std::size_t index);
    void clearHistory();
    void setHistory(std::vector<HistoryEntry> entries);

  private:
    void updateLivePreview();

    AngleUnit m_angleUnit = AngleUnit::Degrees;
    std::string m_expression;
    std::string m_displayResult = "0";
    std::string m_livePreview;
    std::string m_errorText;
    std::string m_lastAnswer = "0";
    bool m_justEvaluated = false;
    std::vector<HistoryEntry> m_history;
    std::uint64_t m_historyRevision = 0;
  };

} // namespace lerpos::calc
