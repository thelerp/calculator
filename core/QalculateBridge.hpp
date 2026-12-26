#pragma once

#include <expected>
#include <locale.h>
#include <optional>
#include <string>
#include <string_view>

namespace calc_qalculate {

  struct QalEvalResult {
    std::string formatted;
    std::string exactValue;
    std::optional<double> numericValue;
  };

  // RAII thread-local C numeric locale guard so numeric formatting/parsing behaves
  // identically regardless of process LC_NUMERIC.
  class ScopedCNumericLocale {
  public:
    ScopedCNumericLocale() noexcept {
      m_cLocale = newlocale(LC_NUMERIC_MASK, "C", static_cast<locale_t>(0));
      if (m_cLocale != static_cast<locale_t>(0)) {
        m_prevLocale = uselocale(m_cLocale);
      }
    }
    ~ScopedCNumericLocale() {
      if (m_prevLocale != static_cast<locale_t>(0)) {
        uselocale(m_prevLocale);
      }
      if (m_cLocale != static_cast<locale_t>(0)) {
        freelocale(m_cLocale);
      }
    }
    ScopedCNumericLocale(const ScopedCNumericLocale&) = delete;
    ScopedCNumericLocale& operator=(const ScopedCNumericLocale&) = delete;

  private:
    locale_t m_cLocale = static_cast<locale_t>(0);
    locale_t m_prevLocale = static_cast<locale_t>(0);
  };

  void ensureInitialized();

  [[nodiscard]] std::expected<QalEvalResult, std::string>
  evaluate(std::string_view expr, std::string_view lastAnswer, bool degrees, int timeoutMs);

} // namespace calc_qalculate
