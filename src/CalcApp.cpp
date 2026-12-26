// Basic, scientific, and programmer calculator with history sidebar.
#include "CalcBackend.hpp"
#include <lerp/kit/AppEntry.hpp>
#include <lerp/kit/AppSettings.hpp>
#include <lerp/kit/UI.hpp>

#include <QClipboard>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QKeySequence>
#include <QObject>
#include <QPointer>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QString>
#include <QTimer>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <vector>

using namespace lerp::kit;
namespace T = lerp::kit::Tokens;

namespace {

enum class CalcMode { Basic, Scientific, Programmer };

// Domain-specific calculator geometry constants (window & keypad proportions)
constexpr int kBasicWidth = 304;
constexpr int kSciWidth = 692;
constexpr int kProgWidth = 516;
constexpr int kHistoryWidth = 236;
constexpr int kStdHeight = 528;
constexpr int kProgHeightBin = 668;
constexpr int kProgHeightNoBin = 580;
constexpr qreal kStdPadMaxHeight = 352.0;   // 5 rows × 64 dp + 4 × 8 dp gaps
constexpr qreal kStdPadMinHeight = 256.0;
constexpr qreal kProgPadMaxHeight = 352.0;  // 6 rows × 52 dp + 5 × 8 dp gaps
constexpr qreal kProgPadMinHeight = 264.0;
constexpr qreal kStdDisplayMinHeight = 92.0;
constexpr qreal kProgDisplayMinHeight = 68.0;
constexpr qreal kBitCellWidth = 12.0;
constexpr qreal kBitCellHeight = 18.0;

void setItemVisibleInLayout(QQuickItem* item, bool visible) {
  if (!item) return;
  if (auto* flex = qobject_cast<FlexItem*>(item)) {
    flex->setVisibleInLayout(visible);
    return;
  }
  if (auto* btn = qobject_cast<Button*>(item)) {
    btn->setVisibleInLayout(visible);
    return;
  }
  if (auto* lbl = qobject_cast<Label*>(item)) {
    lbl->setVisibleInLayout(visible);
    return;
  }
  if (item->isVisible() == visible) return;
  item->setVisible(visible);
  if (auto* p = qobject_cast<FlexItem*>(item->parentItem())) p->markLayoutDirty();
}

bool isTrailingExprOp(char c) noexcept {
  return c == '+' || c == '-' || c == '*' || c == '/' || c == '^' || c == '%' || c == '(';
}

class CalcApp final : public QObject {
public:
  CalcApp(int argc, char* argv[], bool pluginMode)
      : m_pluginMode(pluginMode) {
    int customW = 0;
    int customH = 0;
    for (int i = 1; i < argc; ++i) {
      if (!argv[i]) continue;
      if (std::strcmp(argv[i], "--scientific") == 0) m_mode = CalcMode::Scientific;
      else if (std::strcmp(argv[i], "--programmer") == 0) m_mode = CalcMode::Programmer;
      else if (std::strcmp(argv[i], "--history") == 0) m_historyOpen = true;
      else if (std::strcmp(argv[i], "--light") == 0) Theme::instance().setDark(false);
      else if (std::strncmp(argv[i], "--size=", 7) == 0) {
        const QString s = QString::fromLatin1(argv[i] + 7);
        const auto parts = s.split(QLatin1Char('x'));
        if (parts.size() == 2) {
          customW = parts[0].toInt();
          customH = parts[1].toInt();
        }
      }
    }

    loadHistoryFromDisk();

    const bool initProg = (m_mode == CalcMode::Programmer);
    const bool initSci = (m_mode == CalcMode::Scientific);
    const bool initHist = (m_historyOpen && !initProg);
    const int defW = (initSci ? kSciWidth : (initProg ? kProgWidth : kBasicWidth)) + (initHist ? kHistoryWidth : 0);
    const int defH = initProg ? (m_progShowBinary ? kProgHeightBin : kProgHeightNoBin) : kStdHeight;
    const int initW = (customW >= 256) ? customW : defW;
    const int initH = (customH >= 420) ? customH : defH;
    m_hasCustomInitSize = (customW >= 256 && customH >= 420);
    m_lastAutoWidth = defW;
    m_lastAutoHeight = defH;

    WindowConfig cfg;
    cfg.title = QStringLiteral("Calculator");
    cfg.appId = QStringLiteral("org.lerp.Calculator");
    cfg.width = initW;
    cfg.height = initH;
    cfg.minWidth = 256;
    cfg.minHeight = 420;
    cfg.headerHeight = Tokens::ControlSize::HeaderTall;
    cfg.windowRadius = Tokens::Radius::WindowCompact;
    cfg.showHeader = false; // Full-height History Sidebar owns left edge from y = 0; HeaderBar sits on right pane.
    cfg.showMinimize = true;
    cfg.showMaximize = true;
    m_win = new Window(cfg);
    if (m_pluginMode) setParent(m_win);

    connect(m_win, &QWindow::widthChanged, this, [this](int) { scheduleResponsiveSync(); });
    connect(m_win, &QWindow::heightChanged, this, [this](int) { scheduleResponsiveSync(); });

    buildUi();

    m_win->addShortcut(QKeySequence(QStringLiteral("Ctrl+1")), [this]() { setMode(CalcMode::Basic); });
    m_win->addShortcut(QKeySequence(QStringLiteral("Ctrl+2")), [this]() { setMode(CalcMode::Scientific); });
    m_win->addShortcut(QKeySequence(QStringLiteral("Ctrl+3")), [this]() { setMode(CalcMode::Programmer); });
    m_win->addShortcut(QKeySequence(QStringLiteral("Ctrl+W")), [this]() { m_win->close(); });
    m_win->addShortcut(QKeySequence(QStringLiteral("Ctrl+Q")), [this]() { m_win->close(); });
    m_win->addShortcut(QKeySequence(QStringLiteral("Ctrl+C")), [this]() { copyResult(); });
    m_win->addShortcut(QKeySequence(QStringLiteral("Ctrl+V")), [this]() { pasteClipboard(); });
    m_win->addShortcut(QKeySequence(QStringLiteral("Ctrl+H")), [this]() {
      if (m_mode == CalcMode::Programmer) {
        m_engine.setProgBase(16);
        syncProgDisplay();
      } else {
        m_historyOpen = !m_historyOpen;
        syncModeLayout();
      }
    });
    m_win->addShortcut(QKeySequence(QStringLiteral("Ctrl+B")), [this]() {
      if (m_mode == CalcMode::Programmer) {
        m_engine.setProgBase(2);
        syncProgDisplay();
      }
    });
    m_win->addShortcut(QKeySequence(QStringLiteral("Ctrl+D")), [this]() {
      if (m_mode == CalcMode::Programmer) {
        m_engine.setProgBase(10);
        syncProgDisplay();
      }
    });
    m_win->addShortcut(QKeySequence(QStringLiteral("Ctrl+O")), [this]() {
      if (m_mode == CalcMode::Programmer) {
        m_engine.setProgBase(8);
        syncProgDisplay();
      }
    });
    m_win->addShortcut(QKeySequence(QStringLiteral("Ctrl+P")), [this]() {
      if (m_mode != CalcMode::Programmer) { m_engine.inputConstant("pi"); syncStdDisplay(); }
    });
    m_win->addShortcut(QKeySequence(QStringLiteral("Ctrl+R")), [this]() {
      if (m_mode != CalcMode::Programmer) { m_engine.inputFunction("sqrt"); syncStdDisplay(); }
    });
    m_win->addShortcut(QKeySequence(QStringLiteral("Ctrl+I")), [this]() {
      if (m_mode != CalcMode::Programmer) {
        applyImmediateUnary([](const std::string& v) { return "1/(" + v + ")"; });
      }
    });
    m_win->addShortcut(QKeySequence(QStringLiteral("Ctrl+Escape")), [this]() {
      m_engine.clearHistory();
      m_histCursor = -1;
      syncStdDisplay();
      m_win->showToast(QStringLiteral("History cleared"), ToastTone::Neutral, 1600);
    });
    m_win->addShortcut(QKeySequence(Qt::Key_F1), [this]() { showShortcuts(); });
    m_win->addShortcut(QKeySequence(QStringLiteral("Ctrl+?")), [this]() { showShortcuts(); });

    m_win->setKeyHandler([this](int key, Qt::KeyboardModifiers mods, const QString& text) -> bool {
      if (m_mode == CalcMode::Programmer) {
        if (!m_engine.handleProgKey(key, mods, text)) return false;
        syncProgDisplay();
        return true;
      }
      // Up/Down history recall on display (NEVER clears history!)
      if (key == Qt::Key_Up || key == Qt::Key_Down) {
        clearPendingYx();
        m_yrootOpenCount = 0;
        const auto& hist = m_engine.history();
        if (hist.empty()) return true;
        if (key == Qt::Key_Up) {
          if (m_histCursor < 0) m_histCursor = static_cast<int>(hist.size()) - 1;
          else if (m_histCursor > 0) --m_histCursor;
          m_engine.recallHistory(static_cast<std::size_t>(m_histCursor));
          syncStdDisplay();
        } else {
          if (m_histCursor >= 0 && m_histCursor + 1 < static_cast<int>(hist.size())) {
            ++m_histCursor;
            m_engine.recallHistory(static_cast<std::size_t>(m_histCursor));
            syncStdDisplay();
          } else if (m_histCursor >= 0) {
            m_histCursor = -1;
            m_engine.clearExpression();
            syncStdDisplay();
          }
        }
        return true;
      }
      m_histCursor = -1;
      if (m_yxPending) {
        if (key == Qt::Key_Escape || key == Qt::Key_Delete) {
          clearPendingYx();
          m_yrootOpenCount = 0;
          m_engine.clearExpression();
          syncStdDisplay();
          return true;
        }
        if (key == Qt::Key_Return || key == Qt::Key_Enter ||
            (text == QStringLiteral("=") && !m_engine.hasOpenParen())) {
          commitPendingYx(true);
          syncStdDisplay();
          return true;
        }
      }
      if (m_yrootOpenCount > 0) {
        if (key == Qt::Key_Escape || key == Qt::Key_Delete) {
          m_yrootOpenCount = 0;
        } else if (key == Qt::Key_Return || key == Qt::Key_Enter) {
          closePendingYrootIfNeeded();
        } else if (text == QStringLiteral(")") && m_yrootOpenCount > 0) {
          --m_yrootOpenCount;
        } else if (text == QStringLiteral("+") || text == QStringLiteral("-") ||
                   text == QStringLiteral("*") || text == QStringLiteral("/") ||
                   text == QStringLiteral("×") || text == QStringLiteral("÷") ||
                   text == QStringLiteral("−")) {
          closePendingYrootIfNeeded();
        }
      }
      if (!m_engine.handleStandardKey(key, mods, text)) return false;
      syncStdDisplay();
      return true;
    });

    syncModeLayout(false);
    syncStdDisplay();
    syncProgDisplay();
    m_win->relayoutIfDirty(true);
  }

  ~CalcApp() override {
    if (!m_pluginMode) {
      delete m_win;
      m_win = nullptr;
    }
  }

  [[nodiscard]] Window* window() const noexcept { return m_win; }

private:
  enum class KeyTone { Digit, Utility, Fn, Accent };

  struct StyledKey {
    Button* btn = nullptr;
    int baseSize = Tokens::Type::Metric;
    bool isIcon = false;
  };

  void loadHistoryFromDisk() {
    lerp::kit::AppSettings prefs(QStringLiteral("calc"));
    const QJsonArray arr = prefs.getArray(QStringLiteral("entries"));
    std::vector<lerp::calc::HistoryEntry> entries;
    entries.reserve(static_cast<std::size_t>(arr.size()));
    for (const QJsonValue& v : arr) {
      if (!v.isObject()) continue;
      const QJsonObject obj = v.toObject();
      const QString expr = obj.value(QStringLiteral("expression")).toString();
      const QString res = obj.value(QStringLiteral("result")).toString();
      const QString exact = obj.value(QStringLiteral("exact")).toString();
      if (expr.isEmpty() || res.isEmpty()) continue;
      entries.push_back(lerp::calc::HistoryEntry{
          expr.toUtf8().toStdString(),
          res.toUtf8().toStdString(),
          (exact.isEmpty() ? res : exact).toUtf8().toStdString(),
      });
    }
    if (!entries.empty()) {
      m_engine.setHistory(std::move(entries));
    }
    m_savedHistRev = m_engine.historyRevision();
  }

  void saveHistoryToDisk() {
    const std::uint64_t rev = m_engine.historyRevision();
    if (rev == m_savedHistRev) return;

    QJsonArray arr;
    for (const auto& entry : m_engine.history()) {
      QJsonObject obj;
      obj.insert(QStringLiteral("expression"), QString::fromUtf8(entry.expression.data(), static_cast<qsizetype>(entry.expression.size())));
      obj.insert(QStringLiteral("result"), QString::fromUtf8(entry.result.data(), static_cast<qsizetype>(entry.result.size())));
      obj.insert(QStringLiteral("exact"), QString::fromUtf8(entry.exactValue.data(), static_cast<qsizetype>(entry.exactValue.size())));
      arr.append(obj);
    }

    lerp::kit::AppSettings prefs(QStringLiteral("calc"));
    prefs.set(QStringLiteral("entries"), arr);
    if (prefs.flush()) {
      m_savedHistRev = rev;
    }
  }

  ui::Btn makeToolbarOrb(IconId icon, std::function<void()> onClick) {
    return ui::Btn(icon)
        .iconSize(T::ControlSize::ToolbarIcon)
        .variant(ButtonVariant::Ghost)
        .circular(true)
        .controlHeight(T::ControlSize::ToolbarBtn)
        .fixedWidth(T::ControlSize::ToolbarBtn)
        .onClick(std::move(onClick))
        .also([](Button* b) { b->setGlass(GlassStyle::Subtle); });
  }

  static Segmented* makeSegmented(const std::vector<QString>& options, qreal controlHeight,
                                  std::function<void(int)> onChanged) {
    auto* seg = new Segmented();
    seg->setOptions(options);
    seg->setControlHeight(controlHeight);
    seg->setOnChanged(std::move(onChanged));
    return seg;
  }

  ui::Btn makeCalcKey(const QString& label, IconId icon, int fontSize, QFont::Weight weight, KeyTone tone,
                      std::function<void()> onClick) {
    ButtonVariant variant = ButtonVariant::Digit;
    switch (tone) {
      case KeyTone::Accent:  variant = ButtonVariant::Primary; break;
      case KeyTone::Utility: variant = ButtonVariant::Operator; break;
      case KeyTone::Fn:      variant = ButtonVariant::Subtle; break;
      case KeyTone::Digit:   variant = ButtonVariant::Digit; break;
    }
    auto btn = ui::Btn()
        .circular(true)
        .variant(variant)
        .onClick(std::move(onClick))
        .also([](Button* b) { b->setGlass(GlassStyle::Tinted); });
    if (icon != IconId::None) {
      btn.icon(icon).iconSize(fontSize);
    } else {
      btn.text(label).font(fontSize, weight);
    }
    m_styledKeys.push_back(StyledKey{btn.get(), fontSize, icon != IconId::None});
    return btn;
  }

  void scheduleResponsiveSync() {
    if (m_inModeLayout || m_responsivePending) return;
    m_responsivePending = true;
    QPointer<CalcApp> self(this);
    QTimer::singleShot(0, this, [self]() {
      auto* raw = self.data();
      if (!raw) return;
      raw->m_responsivePending = false;
      raw->syncResponsiveFonts();
    });
  }

  void syncResultFontSize(int len) {
    if (!m_resultLbl) return;
    const bool isProg = (m_mode == CalcMode::Programmer);
    const bool showHist = (m_historyOpen && !isProg && m_split && !m_split->isCollapsed());
    const qreal availW = m_win
        ? std::max<qreal>(220.0, static_cast<qreal>(m_win->width()) - (showHist ? kHistoryWidth : 0.0) - Tokens::Space::Md * 2.0)
        : 280.0;
    const qreal availH = m_win ? static_cast<qreal>(m_win->height()) : static_cast<qreal>(kStdHeight);
    const int basePx = std::clamp(static_cast<int>(std::lround(Tokens::Type::DisplayLg *
                                    std::clamp(availH / static_cast<qreal>(kStdHeight), 0.84, 1.22))), 36, 54);
    const qreal estWidth = static_cast<qreal>(std::max(1, len)) * (static_cast<qreal>(basePx) * 0.62);
    int px = basePx;
    if (estWidth > availW - Tokens::Space::Sm) {
      px = std::clamp(static_cast<int>(std::floor((availW - Tokens::Space::Sm) / (std::max(1, len) * 0.62))),
                      Tokens::Type::Title, basePx);
    }
    m_resultLbl->setFontSize(px);
  }

  void syncResponsiveFonts() {
    if (!m_win) return;
    const bool isProg = (m_mode == CalcMode::Programmer);
    const bool isSci = (m_mode == CalcMode::Scientific);
    const bool showHist = (m_historyOpen && !isProg && m_split && !m_split->isCollapsed());
    const qreal paneW = std::max<qreal>(220.0, static_cast<qreal>(m_win->width()) - (showHist ? kHistoryWidth : 0.0));
    const qreal availPadsW = std::max<qreal>(200.0, paneW - Tokens::Space::Md * 2.0);
    const qreal bodyH = std::max<qreal>(300.0, static_cast<qreal>(m_win->height())
                                               - Tokens::ControlSize::HeaderTall
                                               - Tokens::Space::Sm * 2.0);

    const qreal gap = Tokens::Space::Sm;
    const int stdCols = isSci ? 10 : 4;
    const qreal stdColW = (availPadsW - static_cast<qreal>(stdCols - 1) * gap) / static_cast<qreal>(stdCols);
    const qreal stdMaxRowH = std::min<qreal>(64.0, std::max<qreal>(40.0, std::floor(stdColW)));
    const qreal stdMaxPadH = 5.0 * stdMaxRowH + 4.0 * gap;
    const qreal stdPadH = std::clamp(std::round(bodyH - kStdDisplayMinHeight - gap),
                                     std::min(kStdPadMinHeight, stdMaxPadH), stdMaxPadH);
    if (m_padsRow) {
      m_padsRow->setFixedHeight(stdPadH);
    }
    if (isSci && m_sciPad) {
      const qreal sciW = std::round(0.6 * availPadsW - 0.4 * gap);
      m_sciPad->setFixedWidth(std::max<qreal>(220.0, sciW));
    }

    const qreal progColW = (availPadsW - 6.0 * gap) / 7.0;
    const qreal progMaxRowH = std::min<qreal>(52.0, std::max<qreal>(36.0, std::floor(progColW)));
    const qreal progMaxPadH = 6.0 * progMaxRowH + 5.0 * gap;
    const qreal progChromeH = kProgDisplayMinHeight + 1.0 + Tokens::ControlSize::Sm * 2.0
                              + (m_progShowBinary ? 80.0 : 0.0) + gap * 5.0;
    const qreal progPadH = std::clamp(std::round(bodyH - progChromeH),
                                      std::min(kProgPadMinHeight, progMaxPadH), progMaxPadH);
    if (m_progPad) {
      m_progPad->setFixedHeight(progPadH);
    }

    const qreal rowH = (stdPadH - 4.0 * Tokens::Space::Sm) / 5.0;
    const qreal keyScale = std::clamp(rowH / 64.0, 0.78, 1.0);
    if (std::abs(keyScale - m_lastFontScale) >= 0.02) {
      m_lastFontScale = keyScale;
      for (const auto& sk : m_styledKeys) {
        const int scaled = std::max(Tokens::Type::Micro, static_cast<int>(std::lround(sk.baseSize * keyScale)));
        if (sk.isIcon) sk.btn->setIconSize(static_cast<qreal>(scaled));
        else sk.btn->setFontSize(scaled);
      }
    }
    if (m_exprLbl) {
      const qreal dispScale = std::clamp(static_cast<qreal>(m_win->height()) / static_cast<qreal>(kStdHeight), 0.90, 1.25);
      m_exprLbl->setFontSize(std::clamp(static_cast<int>(std::lround(Tokens::Type::TitleLg * dispScale)),
                                        Tokens::Type::Title, Tokens::Type::Headline));
    }
    syncResultFontSize(m_lastResultLen);
    m_win->relayoutIfDirty(false);
  }

  void openModeMenu(QQuickItem* anchor) {
    const QPointF pos = anchor
        ? anchor->mapToScene(QPointF(0.0, anchor->height() + Tokens::Space::Xs))
        : QPointF(Tokens::Space::Md, Tokens::ControlSize::HeaderSlim);
    showContextMenu(m_win, pos, {
        {QStringLiteral("Basic"), QStringLiteral("Ctrl+1"), IconId::None, m_mode == CalcMode::Basic, false, true, false,
         [this]() { setMode(CalcMode::Basic); }},
        {QStringLiteral("Scientific"), QStringLiteral("Ctrl+2"), IconId::None, m_mode == CalcMode::Scientific, false, true, false,
         [this]() { setMode(CalcMode::Scientific); }},
        {QStringLiteral("Programmer"), QStringLiteral("Ctrl+3"), IconId::None, m_mode == CalcMode::Programmer, false, true, false,
         [this]() { setMode(CalcMode::Programmer); }},
        MenuItem::makeSeparator(),
        {QStringLiteral("Show History"), QStringLiteral("Ctrl+H"), IconId::PanelLeft, m_historyOpen, false,
         m_mode != CalcMode::Programmer, false,
         [this]() {
           m_historyOpen = !m_historyOpen;
           syncModeLayout();
         }},
        {QStringLiteral("Keyboard Shortcuts"), QStringLiteral("F1"), IconId::Keyboard, false, false, true, false,
         [this]() { showShortcuts(); }},
        {QStringLiteral("About Calculator"), {}, IconId::Calculator, false, false, true, false,
         [this]() { showAbout(); }},
    }, 204.0);
  }

  void copyResult() {
    QString val = (m_mode == CalcMode::Programmer)
        ? m_engine.progFormatted().remove(QLatin1Char(',')).remove(QLatin1Char(' '))
        : QString::fromUtf8(m_engine.displayResult().data(), static_cast<qsizetype>(m_engine.displayResult().size()));
    if (auto* cb = QGuiApplication::clipboard()) {
      cb->setText(val);
      m_win->showToast(QStringLiteral("Copied %1").arg(val), ToastTone::Neutral, 1500);
    }
  }

  void pasteClipboard() {
    auto* cb = QGuiApplication::clipboard();
    if (!cb) return;
    const QString raw = cb->text().trimmed();
    if (raw.isEmpty()) return;
    if (m_mode == CalcMode::Programmer) {
      QString s = raw;
      if (s.startsWith(QStringLiteral("0x"), Qt::CaseInsensitive)) {
        m_engine.setProgBase(16);
        s = s.mid(2);
      } else if (s.startsWith(QStringLiteral("0b"), Qt::CaseInsensitive)) {
        m_engine.setProgBase(2);
        s = s.mid(2);
      } else if (s.startsWith(QStringLiteral("0o"), Qt::CaseInsensitive)) {
        m_engine.setProgBase(8);
        s = s.mid(2);
      }
      for (QChar ch : s) {
        if (ch == QLatin1Char(',') || ch == QLatin1Char('_') || ch.isSpace()) continue;
        m_engine.progInputDigit(QString(ch));
      }
      syncProgDisplay();
      return;
    }

    // Only strip thousands commas if the entire pasted text is a single formatted number (e.g. 1,234,567.89).
    // Preserve commas in expressions like solve(x^2 - 5x + 6 = 0, x) or diff(x^3*sin(x), x)!
    static const QRegularExpression kGroupedNumberRe(
        QStringLiteral(R"(^[+\-\x{2212}]?[0-9]{1,3}(?:,[0-9]{3})+(?:\.[0-9]+)?(?:[eE][+\-]?[0-9]+)?$)"));
    const bool stripCommas = kGroupedNumberRe.match(raw).hasMatch();

    QString cleaned;
    cleaned.reserve(raw.size());
    for (QChar ch : raw) {
      if (ch == QLatin1Char('\r') || ch == QLatin1Char('\n') || ch == QLatin1Char('\t')) continue;
      if (stripCommas && ch == QLatin1Char(',')) continue;
      if (ch == QChar(0x00D7)) cleaned += QLatin1Char('*');
      else if (ch == QChar(0x00F7)) cleaned += QLatin1Char('/');
      else if (ch == QChar(0x2212)) cleaned += QLatin1Char('-');
      else if (ch.isPrint()) cleaned += ch;
    }
    if (!cleaned.isEmpty()) {
      m_engine.inputRaw(cleaned.toUtf8().toStdString());
      syncStdDisplay();
    }
  }

  void showShortcuts() {
    m_win->showShortcutsSheet(QStringLiteral("Calculator"), {
        {QStringLiteral("General & Modes"), {
            {QStringLiteral("Ctrl+1 / 2 / 3"), QStringLiteral("Basic / Scientific / Programmer mode")},
            {QStringLiteral("Ctrl+C / Ctrl+V"), QStringLiteral("Copy result / Paste expression")},
            {QStringLiteral("Up / Down"), QStringLiteral("Recall calculation history")},
            {QStringLiteral("Ctrl+H"), QStringLiteral("Toggle history sidebar (Hex in Programmer)")},
            {QStringLiteral("Ctrl+Escape"), QStringLiteral("Clear history")},
            {QStringLiteral("Ctrl+W / Ctrl+Q"), QStringLiteral("Close Calculator")},
        }},
        {QStringLiteral("Scientific & Programmer"), {
            {QStringLiteral("Ctrl+P / R / I"), QStringLiteral("Insert π / √( / 1/x")},
            {QStringLiteral("Ctrl+B / O / D / H"), QStringLiteral("Binary / Octal / Decimal / Hexadecimal base")},
        }},
    });
  }

  void showAbout() {
    AboutDialogSpec spec;
    spec.icon = IconId::Calculator;
    spec.applicationName = QStringLiteral("Calculator");
    spec.version = QStringLiteral("1.0.0");
    spec.developerName = QStringLiteral("Lerp Desktop");
    spec.summary = QStringLiteral("Arbitrary-precision Basic, Scientific, and Programmer calculator powered by libqalculate.");
    spec.license = QStringLiteral("MIT");
    showAboutDialog(m_win, spec);
  }

  void setMode(CalcMode m) {
    if (m_mode == m) return;
    clearPendingYx();
    m_yrootOpenCount = 0;
    m_mode = m;
    syncModeLayout();
    if (m_mode == CalcMode::Programmer) syncProgDisplay();
    else syncStdDisplay();
  }

  std::string currentMemoryOperand() const {
    if (!m_engine.expression().empty() && !m_engine.justEvaluated()) {
      if (!m_engine.livePreview().empty()) return m_engine.livePreview();
      return safeUnaryOperand();
    }
    if (!m_engine.lastAnswer().empty() && m_engine.justEvaluated() && m_engine.errorText().empty()) {
      return m_engine.lastAnswer();
    }
    const std::string& r = m_engine.displayResult();
    return (r.empty() || r == "Error" || r == "NaN") ? std::string("0") : r;
  }

  void adjustMemory(bool add) {
    const std::string cur = currentMemoryOperand();
    const std::string expr = "(" + m_memory + ")" + (add ? "+(" : "-(") + cur + ")";
    auto res = m_engine.evaluate(expr);
    if (res) {
      m_memory = res->exactValue;
      m_hasMemory = true;
    }
    syncSciLabels();
  }

  std::string safeUnaryOperand() const {
    std::string val = (!m_engine.expression().empty() && !m_engine.justEvaluated())
        ? m_engine.expression()
        : (!m_engine.lastAnswer().empty() && m_engine.justEvaluated() && m_engine.errorText().empty()
               ? m_engine.lastAnswer()
               : m_engine.displayResult());
    while (!val.empty() && isTrailingExprOp(val.back())) {
      val.pop_back();
    }
    if (val.empty()) {
      val = m_engine.displayResult();
      if (val.empty() || val == "Error" || val == "NaN") val = "0";
    }
    int openParens = 0;
    for (char c : val) {
      if (c == '(') ++openParens;
      else if (c == ')' && openParens > 0) --openParens;
    }
    while (openParens-- > 0) val.push_back(')');
    return val;
  }

  void closePendingYrootIfNeeded() {
    while (m_yrootOpenCount > 0) {
      const auto& expr = m_engine.expression();
      if (!expr.empty() && expr.back() != '/' && expr.back() != '(' && m_engine.hasOpenParen()) {
        m_engine.inputParen(')');
      }
      --m_yrootOpenCount;
    }
  }

  void applyImmediateUnary(const std::function<std::string(const std::string&)>& builder) {
    if (m_yxPending) commitPendingYx(false);
    closePendingYrootIfNeeded();
    const std::string val = safeUnaryOperand();
    m_engine.clearExpression(); // NEVER wipes history!
    m_engine.inputRaw(builder(val));
    m_engine.commitEquals();
    syncStdDisplay();
  }

  void clearPendingYx() {
    m_yxPending = false;
    m_yxExponent.clear();
    if (m_expBtn) m_expBtn->setActive(false);
  }

  void beginPendingYx() {
    closePendingYrootIfNeeded();
    const std::string expVal = safeUnaryOperand();
    m_yxExponent = expVal;
    m_yxPending = true;
    m_engine.clearExpression();
    syncSciLabels();
  }

  void commitPendingYx(bool evaluate) {
    if (!m_yxPending) return;
    const std::string base = (!m_engine.expression().empty() && !m_engine.justEvaluated())
        ? safeUnaryOperand()
        : std::string{};
    const std::string expVal = m_yxExponent;
    clearPendingYx();
    if (base.empty()) {
      m_engine.clearExpression();
      m_engine.inputRaw(expVal);
      if (evaluate) m_engine.commitEquals();
      return;
    }
    m_engine.clearExpression();
    m_engine.inputRaw("(" + base + ")^(" + expVal + ")");
    if (evaluate) m_engine.commitEquals();
  }

  void buildUi() {
    // Mode & programmer Segmented controls (no declarative builder yet; embedded via ui::Child).
    m_modeSeg = makeSegmented(
        {QStringLiteral("Basic"), QStringLiteral("Scientific"), QStringLiteral("Programmer")},
        T::ControlSize::Sm,
        [this](int idx) {
          if (idx == 0) setMode(CalcMode::Basic);
          else if (idx == 1) setMode(CalcMode::Scientific);
          else if (idx == 2) setMode(CalcMode::Programmer);
        });
    m_encSeg = makeSegmented(
        {QStringLiteral("ASCII"), QStringLiteral("Unicode")},
        T::ControlSize::Sm,
        [this](int idx) {
          m_engine.setProgUnicode(idx == 1);
          syncProgDisplay();
        });
    m_baseSeg = makeSegmented(
        {QStringLiteral("2"), QStringLiteral("8"), QStringLiteral("10"), QStringLiteral("16")},
        T::ControlSize::Sm,
        [this](int idx) {
          static constexpr std::array<int, 4> kBases = {2, 8, 10, 16};
          if (idx >= 0 && idx < 4) {
            m_engine.setProgBase(kBases[static_cast<std::size_t>(idx)]);
            syncProgDisplay();
          }
        });
    m_widthSeg = makeSegmented(
        {QStringLiteral("64-bit"), QStringLiteral("32-bit"),
         QStringLiteral("16-bit"), QStringLiteral("8-bit")},
        T::ControlSize::Sm,
        [this](int idx) {
          static constexpr std::array<lerp::calc::WordWidth, 4> kWidths = {
              lerp::calc::WordWidth::Bits64,
              lerp::calc::WordWidth::Bits32,
              lerp::calc::WordWidth::Bits16,
              lerp::calc::WordWidth::Bits8,
          };
          if (idx >= 0 && idx < 4) {
            m_engine.setProgWordWidth(kWidths[static_cast<std::size_t>(idx)]);
            syncProgDisplay();
          }
        });
    m_signSeg = makeSegmented(
        {QStringLiteral("Unsigned"), QStringLiteral("Signed")},
        T::ControlSize::Sm,
        [this](int idx) {
          m_engine.setProgSigned(idx == 1);
          syncProgDisplay();
        });

    auto sciKey = [this](const QString& lbl, int fs, std::function<void()> fn) {
      return makeCalcKey(lbl, IconId::None, fs, QFont::Normal, KeyTone::Fn,
                         [this, f = std::move(fn)]() {
                           f();
                           syncStdDisplay();
                         }).grow(1.0);
    };

    constexpr int kKeyDigitType = (T::Type::Headline + T::Type::Display) / 2;
    constexpr int kKeyOpType    = (T::Type::Display + T::Type::DisplayLg) / 2;

    auto digitRow = [this](char a, char b, char c, const QString& opLbl, const char* op) {
      auto digitKey = [this](char d) {
        return makeCalcKey(QString(QChar(d)), IconId::None, kKeyDigitType, QFont::Normal, KeyTone::Digit,
                           [this, d]() {
                             m_engine.inputDigit(d);
                             syncStdDisplay();
                           }).grow(1.0);
      };
      return ui::HStack()
          .spacing(T::Space::Sm)
          .grow(1.0)
          .children(
              digitKey(a),
              digitKey(b),
              digitKey(c),
              makeCalcKey(opLbl, IconId::None, kKeyOpType, QFont::Normal, KeyTone::Accent,
                          [this, op]() {
                            if (m_yxPending) commitPendingYx(false);
                            closePendingYrootIfNeeded();
                            m_engine.inputOperator(op);
                            syncStdDisplay();
                          }).grow(1.0));
    };

    auto progDigit = [this](const QString& tok, int minBase, int fs = T::Type::TitleLg) {
      auto key = makeCalcKey(tok, IconId::None, fs, QFont::Normal, KeyTone::Digit,
                             [this, tok]() {
                               m_engine.progInputDigit(tok);
                               syncProgDisplay();
                             }).grow(1.0);
      m_progDigitKeys.push_back({key.get(), minBase});
      return key;
    };

    auto progOp = [this](const QString& lbl, const QString& op, KeyTone tone, int fs) {
      auto key = makeCalcKey(lbl, IconId::None, fs, QFont::Normal, tone,
                             [this, op]() {
                               m_engine.progPushOp(op);
                               syncProgDisplay();
                             }).grow(1.0);
      m_progOpKeys.push_back({key.get(), op});
      return key;
    };

    auto progUnary = [this](const QString& lbl, const QString& op, int fs = T::Type::Label) {
      return makeCalcKey(lbl, IconId::None, fs, QFont::Normal, KeyTone::Fn,
                         [this, op]() {
                           m_engine.progUnary(op);
                           syncProgDisplay();
                         }).grow(1.0);
    };

    auto padRow = []() {
      return ui::HStack().spacing(T::Space::Sm).grow(1.0);
    };

    // Full-Height Native LerpKit Sidebar for Calculation History
    auto histSidebar =
        ui::Sidebar()
            .ref(m_historySidebar)
            .selectionStyle(SidebarSelectionStyle::Neutral)
            .header(
                ui::VStack()
                    .padding(T::Space::None)
                    .spacing(T::Space::None)
                    .children(
                        ui::HStack()
                            .fixedHeight(T::ControlSize::HeaderTall)
                            .align(FlexAlign::Center)
                            .padding(T::Space::None, T::Space::Md)
                            .spacing(T::Space::Xs)
                            .also([this](FlexItem* h) {
                              h->setGlassGroup(true);
                              m_win->attachDragArea(h);
                            })
                            .children(
                                makeToolbarOrb(IconId::PanelLeft, [this]() {
                                  m_historyOpen = false;
                                  syncModeLayout();
                                }),
                                ui::Text(QStringLiteral("History"))
                                    .font(T::Type::BodySm, QFont::DemiBold)
                                    .color(ColorRole::TextMuted)
                                    .grow(1.0),
                                makeToolbarOrb(IconId::Trash, [this]() {
                                  m_engine.clearHistory();
                                  m_histCursor = -1;
                                  syncHistoryList(true);
                                }).ref(m_histClearBtn)),
                        ui::Divider(false),
                        ui::StatusPage(QStringLiteral("No History"))
                            .ref(m_histEmptyState)
                            .compact(true)
                            .icon(IconId::History, ColorRole::TextMuted)
                            .also([](StatusPage* s) {
                              s->setPadding(T::Space::Hero, T::Space::Sm);
                            })));

    // Native HeaderBar on the right pane
    auto headerBar =
        ui::HeaderBar()
            .ref(m_headerBar)
            .heightPx(T::ControlSize::HeaderTall)
            .attachTo(m_win, /*showControls=*/true)
            .also([](HeaderBar* hb) {
              hb->left()->setGlassGroup(true);
              hb->right()->setGlassGroup(true);
            })
            .left(
                makeToolbarOrb(IconId::PanelLeft, [this]() {
                  m_historyOpen = !m_historyOpen;
                  syncModeLayout();
                }).ref(m_histToggleBtn),
                makeToolbarOrb(IconId::Calculator, [this]() {
                  openModeMenu(m_modeBtn);
                }).ref(m_modeBtn))
            .center(ui::Child(m_modeSeg))
            .right(
                makeToolbarOrb(IconId::MoreHorizontal, [this]() {
                  openModeMenu(m_moreBtn);
                }).ref(m_moreBtn));

    // Scientific 6×5 Left Pad
    auto sciPad =
        ui::VStack()
            .ref(m_sciPad)
            .spacing(T::Space::Sm)
            .children(
                padRow().children(
                    sciKey(QStringLiteral("("), T::Type::Body, [this]() { m_engine.inputParen('('); }),
                    sciKey(QStringLiteral(")"), T::Type::Body, [this]() {
                      if (m_yrootOpenCount > 0) --m_yrootOpenCount;
                      m_engine.inputParen(')');
                    }),
                    sciKey(QStringLiteral("mc"), T::Type::BodySm, [this]() { m_memory = "0"; m_hasMemory = false; syncSciLabels(); }),
                    sciKey(QStringLiteral("m+"), T::Type::BodySm, [this]() { adjustMemory(true); }),
                    sciKey(QStringLiteral("m−"), T::Type::BodySm, [this]() { adjustMemory(false); }),
                    sciKey(QStringLiteral("mr"), T::Type::BodySm, [this]() {
                      if (m_hasMemory) m_engine.inputConstant(m_memory);
                    }).ref(m_mrBtn)),
                padRow().children(
                    sciKey(QStringLiteral("2ⁿᵈ"), T::Type::BodySm, [this]() { m_second = !m_second; syncSciLabels(); }).ref(m_2ndBtn),
                    sciKey(QStringLiteral("x²"), T::Type::Body, [this]() { applyImmediateUnary([](const auto& v) { return "(" + v + ")^2"; }); }),
                    sciKey(QStringLiteral("x³"), T::Type::Body, [this]() { applyImmediateUnary([](const auto& v) { return "(" + v + ")^3"; }); }),
                    sciKey(QStringLiteral("xʸ"), T::Type::Body, [this]() {
                      if (m_yxPending) commitPendingYx(false);
                      closePendingYrootIfNeeded();
                      m_engine.inputOperator("^");
                    }),
                    sciKey(QStringLiteral("eˣ"), T::Type::Body, [this]() {
                      if (m_second) beginPendingYx();
                      else m_engine.inputFunction("exp");
                    }).ref(m_expBtn),
                    sciKey(QStringLiteral("10ˣ"), T::Type::BodySm, [this]() {
                      applyImmediateUnary([this](const auto& v) { return (m_second ? "2^(" : "10^(") + v + ")"; });
                    }).ref(m_10xBtn)),
                padRow().children(
                    sciKey(QStringLiteral("¹/ₓ"), T::Type::Body, [this]() { applyImmediateUnary([](const auto& v) { return "1/(" + v + ")"; }); }),
                    sciKey(QStringLiteral("²√x"), T::Type::BodySm, [this]() { m_engine.inputFunction("sqrt"); }),
                    sciKey(QStringLiteral("³√x"), T::Type::BodySm, [this]() { m_engine.inputFunction("cbrt"); }),
                    sciKey(QStringLiteral("ʸ√x"), T::Type::BodySm, [this]() {
                      if (m_yxPending) commitPendingYx(false);
                      if (m_engine.expression().empty() || m_engine.justEvaluated()) {
                        const std::string base = safeUnaryOperand();
                        m_engine.clearExpression();
                        m_engine.inputRaw("(" + base + ")^(1/");
                      } else {
                        m_engine.inputRaw("^(1/");
                      }
                      ++m_yrootOpenCount;
                    }),
                    sciKey(QStringLiteral("ln"), T::Type::BodySm, [this]() { m_engine.inputFunction(m_second ? "log2" : "ln"); }).ref(m_lnBtn),
                    sciKey(QStringLiteral("log₁₀"), T::Type::Label, [this]() { m_engine.inputFunction("log10"); })),
                padRow().children(
                    sciKey(QStringLiteral("x!"), T::Type::Body, [this]() { m_engine.inputRaw("!"); }),
                    sciKey(QStringLiteral("sin"), T::Type::Label, [this]() { m_engine.inputFunction(m_second ? "asin" : "sin"); }).ref(m_sinBtn),
                    sciKey(QStringLiteral("cos"), T::Type::Label, [this]() { m_engine.inputFunction(m_second ? "acos" : "cos"); }).ref(m_cosBtn),
                    sciKey(QStringLiteral("tan"), T::Type::Label, [this]() { m_engine.inputFunction(m_second ? "atan" : "tan"); }).ref(m_tanBtn),
                    sciKey(QStringLiteral("e"), T::Type::Body, [this]() { m_engine.inputConstant("e"); }),
                    sciKey(QStringLiteral("EE"), T::Type::BodySm, [this]() { m_engine.inputExponent(); })),
                padRow().children(
                    sciKey(QStringLiteral("Rand"), T::Type::Label, [this]() {
                      clearPendingYx();
                      m_yrootOpenCount = 0;
                      const double rv = QRandomGenerator::global()->generateDouble();
                      m_engine.clearExpression(); // NEVER wipes history!
                      m_engine.inputRaw(QString::number(rv, 'f', 8).toStdString());
                      m_engine.commitEquals();
                    }),
                    sciKey(QStringLiteral("sinh"), T::Type::Caption, [this]() { m_engine.inputFunction(m_second ? "asinh" : "sinh"); }).ref(m_sinhBtn),
                    sciKey(QStringLiteral("cosh"), T::Type::Caption, [this]() { m_engine.inputFunction(m_second ? "acosh" : "cosh"); }).ref(m_coshBtn),
                    sciKey(QStringLiteral("tanh"), T::Type::Caption, [this]() { m_engine.inputFunction(m_second ? "atanh" : "tanh"); }).ref(m_tanhBtn),
                    sciKey(QStringLiteral("π"), T::Type::TitleSm, [this]() { m_engine.inputConstant("pi"); }),
                    sciKey(QStringLiteral("Rad"), T::Type::Label, [this]() {
                      m_engine.setRadians(!m_engine.isRadians());
                      syncSciLabels();
                    }).ref(m_radBtn)));

    // Basic 4×5 Circular Keypad
    auto basicPad =
        ui::VStack()
            .spacing(T::Space::Sm)
            .grow(1.0)
            .children(
                padRow().children(
                    makeCalcKey({}, IconId::Delete, kKeyDigitType, QFont::Normal, KeyTone::Utility, [this]() {
                      if (!m_engine.expression().empty() && m_engine.expression().back() == '(' && m_yrootOpenCount > 0) {
                        --m_yrootOpenCount;
                      }
                      m_engine.backspace();
                      syncStdDisplay();
                    }).grow(1.0),
                    makeCalcKey(QStringLiteral("AC"), IconId::None, T::Type::Headline, QFont::Medium, KeyTone::Utility, [this]() {
                      if (m_yxPending) clearPendingYx();
                      m_yrootOpenCount = 0;
                      if (!m_engine.expression().empty() && !m_engine.justEvaluated()) m_engine.clearEntry();
                      else m_engine.clearAll(); // NEVER wipes history!
                      syncStdDisplay();
                    }).ref(m_acBtn).grow(1.0),
                    makeCalcKey(QStringLiteral("%"), IconId::None, kKeyDigitType, QFont::Normal, KeyTone::Utility, [this]() {
                      m_engine.inputOperator("%");
                      syncStdDisplay();
                    }).grow(1.0),
                    makeCalcKey(QStringLiteral("÷"), IconId::None, kKeyOpType, QFont::Normal, KeyTone::Accent, [this]() {
                      if (m_yxPending) commitPendingYx(false);
                      closePendingYrootIfNeeded();
                      m_engine.inputOperator("/");
                      syncStdDisplay();
                    }).grow(1.0)),
                digitRow('7', '8', '9', QStringLiteral("×"), "*"),
                digitRow('4', '5', '6', QStringLiteral("−"), "-"),
                digitRow('1', '2', '3', QStringLiteral("+"), "+"),
                padRow().children(
                    makeCalcKey(QStringLiteral("⁺/₋"), IconId::None, T::Type::Headline, QFont::Normal, KeyTone::Digit, [this]() {
                      m_engine.toggleSign();
                      syncStdDisplay();
                    }).grow(1.0),
                    makeCalcKey(QStringLiteral("0"), IconId::None, kKeyDigitType, QFont::Normal, KeyTone::Digit, [this]() {
                      m_engine.inputDigit('0');
                      syncStdDisplay();
                    }).grow(1.0),
                    makeCalcKey(QStringLiteral("."), IconId::None, kKeyOpType, QFont::Normal, KeyTone::Digit, [this]() {
                      m_engine.inputDecimal();
                      syncStdDisplay();
                    }).grow(1.0),
                    makeCalcKey(QStringLiteral("="), IconId::None, kKeyOpType, QFont::Normal, KeyTone::Accent, [this]() {
                      if (m_yxPending) {
                        commitPendingYx(true);
                      } else {
                        closePendingYrootIfNeeded();
                        m_engine.commitEquals();
                      }
                      syncStdDisplay();
                    }).grow(1.0)));

    // VIEW A: BASIC + SCIENTIFIC
    auto stdView =
        ui::VStack()
            .ref(m_stdView)
            .padding(T::Space::None)
            .spacing(T::Space::Sm)
            .grow(1.0)
            .children(
                ui::VStack()
                    .ref(m_dispCol)
                    .padding(T::Space::Xxs, T::Space::Xs)
                    .spacing(T::Space::Xxs)
                    .minHeight(kStdDisplayMinHeight)
                    .justify(FlexJustify::End)
                    .grow(1.0)
                    .children(
                        ui::HStack()
                            .align(FlexAlign::End)
                            .spacing(T::Space::Xs)
                            .children(
                                ui::Text(QStringLiteral("Deg"))
                                    .ref(m_angleLbl)
                                    .font(T::Type::Label, QFont::Medium)
                                    .color(ColorRole::TextMuted),
                                ui::Text()
                                    .ref(m_exprLbl)
                                    .fontSize(T::Type::TitleLg)
                                    .color(ColorRole::TextMuted)
                                    .align(TextAlign::End)
                                    .wrap(true)
                                    .maxLines(6)
                                    .elide(TextElide::None)
                                    .grow(1.0)),
                        ui::Text(QStringLiteral("0"))
                            .ref(m_resultLbl)
                            .font(T::Type::DisplayLg, QFont::Normal)
                            .color(ColorRole::Text)
                            .align(TextAlign::End)
                            .elide(TextElide::Left)),
                ui::HStack()
                    .ref(m_padsRow)
                    .spacing(T::Space::Sm)
                    .padding(T::Space::None)
                    .fixedHeight(kStdPadMaxHeight)
                    .also([](FlexItem* r) { r->setGlassGroup(true); })
                    .children(sciPad, basicPad));

    // Interactive 64-Bit Binary Grid (2 rows × 8 nibbles × 4 clickable bits)
    auto binGridWrap = ui::VStack().ref(m_binGridWrap).spacing(T::Space::Xs);
    struct RowMeta { int highBit; const char* l; const char* m; const char* r; };
    for (const RowMeta rm : {RowMeta{63, "63", "47", "32"}, RowMeta{31, "31", "15", "0"}}) {
      auto nibRow = ui::HStack().justify(FlexJustify::SpaceBetween);
      for (int n = 0; n < 8; ++n) {
        auto nib = ui::HStack().spacing(T::Space::None);
        for (int b = 0; b < 4; ++b) {
          const int bitPos = rm.highBit - (n * 4 + b);
          nib.child(
              ui::Btn(QStringLiteral("0"))
                  .ref(m_bitBtns[static_cast<std::size_t>(bitPos)])
                  .font(T::Type::Label, QFont::Normal)
                  .variant(ButtonVariant::Ghost)
                  .radius(T::Radius::Xs)
                  .controlHeight(kBitCellHeight)
                  .fixedWidth(kBitCellWidth)
                  .onClick([this, bitPos]() {
                    m_engine.progToggleBit(bitPos);
                    syncProgDisplay();
                  }));
        }
        nibRow.child(nib);
      }
      auto idxRow = ui::HStack()
          .justify(FlexJustify::SpaceBetween)
          .padding(T::Space::None, T::Space::Xxs);
      for (const char* txt : {rm.l, rm.m, rm.r}) {
        idxRow.child(
            ui::Text(QString::fromLatin1(txt))
                .font(T::Type::Micro, QFont::Medium)
                .color(ColorRole::TextMuted));
      }
      binGridWrap.child(
          ui::VStack()
              .spacing(T::Space::Xxs)
              .children(nibRow, idxRow));
    }

    // 7×6 Programmer Pill Keypad
    auto progPad =
        ui::VStack()
            .ref(m_progPad)
            .spacing(T::Space::Sm)
            .fixedHeight(kProgPadMaxHeight)
            .also([](FlexItem* p) { p->setGlassGroup(true); })
            .children(
                padRow().children(
                    makeCalcKey({}, IconId::Delete, T::Type::Title, QFont::Normal, KeyTone::Fn, [this]() { m_engine.progBackspace(); syncProgDisplay(); }).grow(1.0),
                    makeCalcKey(QStringLiteral("("), IconId::None, T::Type::TitleSm, QFont::Normal, KeyTone::Fn, [this]() { m_engine.progOpenParen(); syncProgDisplay(); }).grow(1.0),
                    makeCalcKey(QStringLiteral(")"), IconId::None, T::Type::TitleSm, QFont::Normal, KeyTone::Fn, [this]() { m_engine.progCloseParen(); syncProgDisplay(); }).grow(1.0),
                    progDigit(QStringLiteral("D"), 16),
                    progDigit(QStringLiteral("E"), 16),
                    progDigit(QStringLiteral("F"), 16),
                    makeCalcKey(QStringLiteral("C"), IconId::None, T::Type::Title, QFont::Medium, KeyTone::Utility, [this]() { m_engine.progClear(); syncProgDisplay(); }).grow(1.0)),
                padRow().children(
                    progOp(QStringLiteral("AND"), QStringLiteral("AND"), KeyTone::Fn, T::Type::Label),
                    progOp(QStringLiteral("OR"), QStringLiteral("OR"), KeyTone::Fn, T::Type::Label),
                    progOp(QStringLiteral("XOR"), QStringLiteral("XOR"), KeyTone::Fn, T::Type::Label),
                    progDigit(QStringLiteral("A"), 16),
                    progDigit(QStringLiteral("B"), 16),
                    progDigit(QStringLiteral("C"), 16),
                    progOp(QStringLiteral("÷"), QStringLiteral("/"), KeyTone::Accent, T::Type::Metric)),
                padRow().children(
                    progOp(QStringLiteral("NOR"), QStringLiteral("NOR"), KeyTone::Fn, T::Type::Label),
                    progUnary(QStringLiteral("<<"), QStringLiteral("<<1"), T::Type::BodySm),
                    progUnary(QStringLiteral(">>"), QStringLiteral(">>1"), T::Type::BodySm),
                    progDigit(QStringLiteral("7"), 8),
                    progDigit(QStringLiteral("8"), 10),
                    progDigit(QStringLiteral("9"), 10),
                    progOp(QStringLiteral("×"), QStringLiteral("*"), KeyTone::Accent, T::Type::Metric)),
                padRow().children(
                    progUnary(QStringLiteral("NOT"), QStringLiteral("NOT"), T::Type::Label),
                    progOp(QStringLiteral("X<<Y"), QStringLiteral("<<"), KeyTone::Fn, T::Type::Caption),
                    progOp(QStringLiteral("X>>Y"), QStringLiteral(">>"), KeyTone::Fn, T::Type::Caption),
                    progDigit(QStringLiteral("4"), 8),
                    progDigit(QStringLiteral("5"), 8),
                    progDigit(QStringLiteral("6"), 8),
                    progOp(QStringLiteral("−"), QStringLiteral("-"), KeyTone::Accent, T::Type::Metric)),
                padRow().children(
                    progUnary(QStringLiteral("NEG"), QStringLiteral("NEG"), T::Type::Label),
                    progUnary(QStringLiteral("RoL"), QStringLiteral("RoL"), T::Type::Label),
                    progUnary(QStringLiteral("RoR"), QStringLiteral("RoR"), T::Type::Label),
                    progDigit(QStringLiteral("1"), 2),
                    progDigit(QStringLiteral("2"), 8),
                    progDigit(QStringLiteral("3"), 8),
                    progOp(QStringLiteral("+"), QStringLiteral("+"), KeyTone::Accent, T::Type::Metric)),
                padRow().children(
                    progOp(QStringLiteral("mod"), QStringLiteral("mod"), KeyTone::Fn, T::Type::Label),
                    progUnary(QStringLiteral("flip₈"), QStringLiteral("flip8"), T::Type::Label),
                    progUnary(QStringLiteral("flip₁₆"), QStringLiteral("flip16"), T::Type::Label),
                    progDigit(QStringLiteral("FF"), 16, T::Type::TitleSm),
                    progDigit(QStringLiteral("0"), 2),
                    progDigit(QStringLiteral("00"), 2, T::Type::TitleSm),
                    makeCalcKey(QStringLiteral("="), IconId::None, T::Type::Metric, QFont::Normal, KeyTone::Accent, [this]() {
                      m_engine.progCommitEquals();
                      syncProgDisplay();
                    }).grow(1.0)));

    // VIEW B: PROGRAMMER (Full-Precedence 8/16/32/64-bit + Interactive Binary Grid)
    auto progView =
        ui::VStack()
            .ref(m_progView)
            .padding(T::Space::None)
            .spacing(T::Space::Sm)
            .grow(1.0)
            .children(
                ui::VStack()
                    .padding(T::Space::None)
                    .spacing(T::Space::Xxs)
                    .minHeight(kProgDisplayMinHeight)
                    .justify(FlexJustify::End)
                    .grow(1.0)
                    .children(
                        ui::Text()
                            .ref(m_progExprLbl)
                            .fontSize(T::Type::BodySm)
                            .color(ColorRole::TextMuted)
                            .align(TextAlign::End)
                            .elide(TextElide::Left),
                        ui::HStack()
                            .align(FlexAlign::End)
                            .padding(T::Space::Xxs, T::Space::Xs)
                            .spacing(T::Space::Xs)
                            .children(
                                ui::Text()
                                    .ref(m_progCharLbl)
                                    .fontSize(T::Type::Metric)
                                    .color(ColorRole::Text),
                                ui::Spacer(1.0),
                                ui::Text(QStringLiteral("0"))
                                    .ref(m_progNumLbl)
                                    .font(T::Type::Display, QFont::Normal)
                                    .color(ColorRole::Text)
                                    .align(TextAlign::End)
                                    .elide(TextElide::Left),
                                ui::Text(QStringLiteral("16"))
                                    .ref(m_progSubLbl)
                                    .font(T::Type::BodySm, QFont::Medium)
                                    .color(ColorRole::TextMuted))),
                ui::Divider(false),
                ui::HStack()
                    .align(FlexAlign::Center)
                    .justify(FlexJustify::SpaceBetween)
                    .fixedHeight(T::ControlSize::Sm)
                    .children(
                        ui::Child(m_encSeg),
                        ui::Btn(QStringLiteral("Hide Binary"))
                            .ref(m_binToggleBtn)
                            .font(T::Type::Caption, QFont::Medium)
                            .radius(T::Radius::Pill)
                            .controlHeight(T::ControlSize::Sm)
                            .variant(ButtonVariant::Subtle)
                            .also([](Button* b) {
                              b->setCornerCurve(CornerCurve::Circular);
                              b->setGlass(GlassStyle::Subtle);
                            })
                            .onClick([this]() {
                              m_progShowBinary = !m_progShowBinary;
                              syncModeLayout();
                            }),
                        ui::Child(m_baseSeg)),
                ui::HStack()
                    .align(FlexAlign::Center)
                    .justify(FlexJustify::SpaceBetween)
                    .fixedHeight(T::ControlSize::Sm)
                    .children(
                        ui::Child(m_widthSeg),
                        ui::Child(m_signSeg)),
                binGridWrap,
                progPad);

    // Right Pane: Native HeaderBar + Main Calculator Body
    auto mainPane =
        ui::VStack()
            .bg(ColorRole::WindowBg, T::Radius::None)
            .spacing(T::Space::None)
            .children(
                headerBar,
                ui::VStack()
                    .padding(T::Space::Sm, T::Space::Md)
                    .spacing(T::Space::Sm)
                    .grow(1.0)
                    .children(stdView, progView));

    // Root Full-Height OverlaySplitView: [History Sidebar] | [HeaderBar + Calculator]
    auto split =
        ui::OverlaySplitView()
            .ref(m_split)
            .collapseBreakpoint(320.0)
            .frostedSidebar(true)
            .onCollapsedChanged([this](bool) {
              const bool want = (m_historyOpen && m_mode != CalcMode::Programmer);
              if (m_split && m_split->isSidebarShown() != want) {
                m_split->setShowSidebar(want);
              }
              scheduleResponsiveSync();
            })
            .sidebar(histSidebar, static_cast<qreal>(kHistoryWidth))
            .content(mainPane);
    m_win->contentRoot()->addChild(split.get(), 1.0);
  }

  void syncSciLabels() {
    m_2ndBtn->setActive(m_second);
    m_mrBtn->setActive(m_hasMemory);
    m_expBtn->setActive(m_yxPending);
    m_expBtn->setText(m_second ? QStringLiteral("yˣ") : QStringLiteral("eˣ"));
    m_10xBtn->setText(m_second ? QStringLiteral("2ˣ") : QStringLiteral("10ˣ"));
    m_lnBtn->setText(m_second ? QStringLiteral("log₂") : QStringLiteral("ln"));
    m_sinBtn->setText(m_second ? QStringLiteral("sin⁻¹") : QStringLiteral("sin"));
    m_cosBtn->setText(m_second ? QStringLiteral("cos⁻¹") : QStringLiteral("cos"));
    m_tanBtn->setText(m_second ? QStringLiteral("tan⁻¹") : QStringLiteral("tan"));
    m_sinhBtn->setText(m_second ? QStringLiteral("sinh⁻¹") : QStringLiteral("sinh"));
    m_coshBtn->setText(m_second ? QStringLiteral("cosh⁻¹") : QStringLiteral("cosh"));
    m_tanhBtn->setText(m_second ? QStringLiteral("tanh⁻¹") : QStringLiteral("tanh"));
    m_radBtn->setText(m_engine.isRadians() ? QStringLiteral("Deg") : QStringLiteral("Rad"));
    m_angleLbl->setText(m_engine.isRadians() ? QStringLiteral("Rad") : QStringLiteral("Deg"));
  }

  void syncHistoryList(bool force = false) {
    const std::uint64_t rev = m_engine.historyRevision();
    if (!force && rev == m_lastHistRev) return;
    m_lastHistRev = rev;

    saveHistoryToDisk();

    const auto& hist = m_engine.history();
    const int n = static_cast<int>(hist.size());
    m_histEmptyState->setVisibleInLayout(n == 0);
    m_histClearBtn->setEnabled(n > 0);
    m_historySidebar->clear();
    if (n > 0) {
      const int maxShown = std::min(n, 200);
      for (int i = 0; i < maxShown; ++i) {
        const std::size_t revIdx = static_cast<std::size_t>(n - 1 - i);
        const auto& entry = hist[revIdx];
        Sidebar::ItemSpec spec;
        spec.id = QString::number(revIdx);
        spec.label = CalcBackend::formatDisplayNumber(entry.result);
        spec.badge = CalcBackend::formatDisplayExpr(entry.expression);
        spec.onClick = [this, revIdx]() {
          clearPendingYx();
          m_yrootOpenCount = 0;
          m_engine.recallHistory(revIdx);
          syncStdDisplay();
        };
        m_historySidebar->addItem(spec);
      }
      m_historySidebar->syncContentGeometry();
    }
  }

  void syncModeLayout(bool animate = true) {
    m_inModeLayout = true;
    const bool isBasic = (m_mode == CalcMode::Basic);
    const bool isProg = (m_mode == CalcMode::Programmer);
    const bool isSci = (m_mode == CalcMode::Scientific);
    const bool showHist = (m_historyOpen && !isProg);

    const bool wasStdVis = m_stdView->isVisible();
    const bool wasProgVis = m_progView->isVisible();
    const bool wasSciVis = m_sciPad->isVisible();

    m_histToggleBtn->setVisibleInLayout(!showHist && !isProg);
    m_modeBtn->setVisibleInLayout(isBasic);
    setItemVisibleInLayout(m_modeSeg, !isBasic);
    m_modeSeg->setSelectedIndex(isBasic ? 0 : (isSci ? 1 : 2));
    m_moreBtn->setVisibleInLayout(!isBasic);

    m_stdView->setVisibleInLayout(!isProg);
    m_progView->setVisibleInLayout(isProg);
    m_sciPad->setVisibleInLayout(isSci);
    m_angleLbl->setVisibleInLayout(isSci);

    if (animate && isProg && wasProgVis) {
      if (m_progShowBinary && !m_binGridWrap->isVisible()) {
        m_binGridWrap->setFixedHeight(0.0);
        m_binGridWrap->relayout(true);
      }
      const qreal binH = m_binGridWrap->implicitHeight() > 1.0
          ? m_binGridWrap->implicitHeight()
          : static_cast<qreal>(kProgHeightBin - kProgHeightNoBin);
      QPointer<CalcApp> self(this);
      QPointer<FlexItem> wrap(m_binGridWrap);
      Motion::revealHeight(m_binGridWrap, m_progShowBinary, m_progShowBinary ? binH : 0.0, 185, [self, wrap]() {
        auto* rawWrap = wrap.data();
        if (self.data() && rawWrap) rawWrap->setFixedHeight(0.0);
      });
    } else {
      Motion::stop(m_binGridWrap, "motion_reveal_h");
      m_binGridWrap->setClip(false);
      m_binGridWrap->setOpacity(1.0);
      m_binGridWrap->setFixedHeight(0.0);
      m_binGridWrap->setVisibleInLayout(m_progShowBinary);
    }
    m_binToggleBtn->setText(m_progShowBinary ? QStringLiteral("Hide Binary") : QStringLiteral("Show Binary"));

    const int bodyW = isSci ? kSciWidth : (isProg ? kProgWidth : kBasicWidth);
    const int targetW = bodyW + (showHist ? kHistoryWidth : 0);
    const int targetH = isProg ? (m_progShowBinary ? kProgHeightBin : kProgHeightNoBin) : kStdHeight;
    const int minBodyW = isSci ? 540 : (isProg ? 420 : 256);
    const int minW = minBodyW + (showHist ? kHistoryWidth : 0);
    const int minH = isProg ? (m_progShowBinary ? 540 : 460) : 436;

    m_win->setMinimumSize(QSize(minW, minH));
    m_win->setMaximumSize(QSize(16777215, 16777215));
    const auto vis = m_win->visibility();
    const bool isMaxOrFull = (vis == QWindow::Maximized || vis == QWindow::FullScreen);
    if (!isMaxOrFull) {
      if (!animate) {
        if (!m_hasCustomInitSize) m_win->resize(targetW, targetH);
      } else {
        const int curW = m_win->width();
        const int curH = m_win->height();
        const bool userStretchedW = (curW > std::max(m_lastAutoWidth, std::max(kSciWidth, kProgWidth) + kHistoryWidth) + 8);
        const bool userStretchedH = (curH > m_lastAutoHeight + 8);
        const int nextW = userStretchedW ? std::max(curW, minW) : targetW;
        const int nextH = userStretchedH ? std::max(curH, targetH) : targetH;
        m_win->resize(nextW, nextH);
      }
    }
    m_lastAutoWidth = targetW;
    m_lastAutoHeight = targetH;

    if (m_split) {
      m_split->setShowSidebar(showHist);
    }

    syncSciLabels();
    syncHistoryList(true);
    syncResponsiveFonts();
    m_win->relayoutIfDirty(true);
    m_inModeLayout = false;

    if (animate) {
      if (isProg && !wasProgVis) {
        Motion::fadeIn(m_progView, 145, 0.992);
      } else if (!isProg && !wasStdVis) {
        Motion::fadeIn(m_stdView, 145, 0.992);
      } else if (isSci && !wasSciVis) {
        Motion::fadeIn(m_sciPad, 145, 0.992);
      }
    }
  }

  void syncStdDisplay() {
    const auto& err = m_engine.errorText();
    if (!err.empty()) {
      m_exprLbl->setColorRole(ColorRole::Danger);
      m_exprLbl->setText(QString::fromUtf8(err.data(), static_cast<qsizetype>(err.size())));
    } else if (m_yxPending) {
      m_exprLbl->setColorRole(ColorRole::TextMuted);
      const QString base = m_engine.expression().empty()
          ? QStringLiteral("y")
          : CalcBackend::formatDisplayExpr(m_engine.expression());
      m_exprLbl->setText(QStringLiteral("(%1)^(%2)").arg(base, CalcBackend::formatDisplayExpr(m_yxExponent)));
    } else {
      m_exprLbl->setColorRole(ColorRole::TextMuted);
      m_exprLbl->setText(CalcBackend::formatDisplayExpr(m_engine.expression()));
    }

    // Live preview updates on EVERY expression, not just when displayResult() == "0"
    const std::string& rawRes =
        (!m_engine.livePreview().empty() && !m_engine.justEvaluated() &&
         !m_engine.expression().empty())
            ? m_engine.livePreview()
            : m_engine.displayResult();
    const QString formatted = CalcBackend::formatDisplayNumber(rawRes);
    m_lastResultLen = static_cast<int>(formatted.size());
    syncResultFontSize(m_lastResultLen);
    m_resultLbl->setText(formatted);

    const bool hasInput = m_yxPending || (!m_engine.expression().empty() && !m_engine.justEvaluated());
    m_acBtn->setText(hasInput ? QStringLiteral("C") : QStringLiteral("AC"));
    syncHistoryList();
  }

  void syncProgControlPills() {
    if (m_encSeg) m_encSeg->setSelectedIndex(m_engine.progUnicode() ? 1 : 0);
    if (m_baseSeg) {
      const int b = m_engine.progBase();
      m_baseSeg->setSelectedIndex(b == 2 ? 0 : (b == 8 ? 1 : (b == 10 ? 2 : 3)));
    }
    if (m_widthSeg) {
      switch (m_engine.progWordWidth()) {
        case lerp::calc::WordWidth::Bits64: m_widthSeg->setSelectedIndex(0); break;
        case lerp::calc::WordWidth::Bits32: m_widthSeg->setSelectedIndex(1); break;
        case lerp::calc::WordWidth::Bits16: m_widthSeg->setSelectedIndex(2); break;
        case lerp::calc::WordWidth::Bits8:  m_widthSeg->setSelectedIndex(3); break;
      }
    }
    if (m_signSeg) m_signSeg->setSelectedIndex(m_engine.progSigned() ? 1 : 0);
  }

  void syncProgDisplay() {
    if (m_progExprLbl) m_progExprLbl->setText(m_engine.progExpressionDisplay());
    m_progCharLbl->setText(m_engine.progCharPreview());
    const QString fmt = m_engine.progFormatted();
    m_progNumLbl->setColorRole(m_engine.progHasError() ? ColorRole::Danger : ColorRole::Text);
    const int numFontPx = (fmt.size() > 26)
        ? Tokens::Type::Title
        : (fmt.size() > 14 ? Tokens::Type::Headline : Tokens::Type::Display);
    m_progNumLbl->setFontSize(numFontPx);
    m_progNumLbl->setText(fmt);
    m_progSubLbl->setText(m_engine.progSubscript());
    syncProgControlPills();

    const int activeBits = static_cast<int>(m_engine.progWordWidth());
    for (int i = 0; i < 64; ++i) {
      if (auto* b = m_bitBtns[static_cast<std::size_t>(i)]) {
        const bool inRange = (i < activeBits);
        const bool on = inRange && m_engine.progBitAt(i);
        b->setEnabled(inRange);
        b->setText(on ? QStringLiteral("1") : QStringLiteral("0"));
        b->setFontWeight(on ? QFont::DemiBold : QFont::Normal);
        b->setActive(on);
      }
    }
    const int base = m_engine.progBase();
    for (const auto& [btn, minBase] : m_progDigitKeys) {
      btn->setEnabled(base >= minBase);
    }
    const QString pending = m_engine.progPendingOp();
    for (const auto& [btn, op] : m_progOpKeys) {
      btn->setActive(!pending.isEmpty() && pending == op);
    }
  }

  bool m_pluginMode = false;
  CalcMode m_mode = CalcMode::Basic;
  bool m_historyOpen = false;
  std::uint64_t m_lastHistRev = std::numeric_limits<std::uint64_t>::max();
  std::uint64_t m_savedHistRev = 0;
  int m_histCursor = -1;
  bool m_second = false;
  bool m_hasMemory = false;
  std::string m_memory = "0";
  bool m_yxPending = false;
  std::string m_yxExponent;
  int m_yrootOpenCount = 0;
  bool m_progShowBinary = true;
  bool m_hasCustomInitSize = false;
  bool m_inModeLayout = false;
  bool m_responsivePending = false;
  int m_lastAutoWidth = kBasicWidth;
  int m_lastAutoHeight = kStdHeight;
  int m_lastResultLen = 1;
  qreal m_lastFontScale = 1.0;

  Window* m_win = nullptr;
  CalcBackend m_engine;
  std::vector<StyledKey> m_styledKeys;

  OverlaySplitView* m_split = nullptr;
  Sidebar* m_historySidebar = nullptr;
  Button* m_histClearBtn = nullptr;
  StatusPage* m_histEmptyState = nullptr;

  HeaderBar* m_headerBar = nullptr;
  Segmented* m_modeSeg = nullptr;
  Button* m_histToggleBtn = nullptr;
  Button* m_modeBtn = nullptr;
  Button* m_moreBtn = nullptr;

  FlexItem* m_stdView = nullptr;
  FlexItem* m_dispCol = nullptr;
  FlexItem* m_padsRow = nullptr;
  FlexItem* m_sciPad = nullptr;
  Label* m_angleLbl = nullptr;
  Label* m_exprLbl = nullptr;
  Label* m_resultLbl = nullptr;
  Button* m_acBtn = nullptr;
  Button* m_2ndBtn = nullptr;
  Button* m_mrBtn = nullptr;
  Button* m_expBtn = nullptr;
  Button* m_10xBtn = nullptr;
  Button* m_lnBtn = nullptr;
  Button* m_sinBtn = nullptr;
  Button* m_cosBtn = nullptr;
  Button* m_tanBtn = nullptr;
  Button* m_sinhBtn = nullptr;
  Button* m_coshBtn = nullptr;
  Button* m_tanhBtn = nullptr;
  Button* m_radBtn = nullptr;

  FlexItem* m_progView = nullptr;
  FlexItem* m_progPad = nullptr;
  FlexItem* m_binGridWrap = nullptr;
  Label* m_progExprLbl = nullptr;
  Label* m_progCharLbl = nullptr;
  Label* m_progNumLbl = nullptr;
  Label* m_progSubLbl = nullptr;
  Segmented* m_encSeg = nullptr;
  Button* m_binToggleBtn = nullptr;
  Segmented* m_baseSeg = nullptr;
  Segmented* m_widthSeg = nullptr;
  Segmented* m_signSeg = nullptr;
  std::array<Button*, 64> m_bitBtns{};
  std::vector<std::pair<Button*, int>> m_progDigitKeys;
  std::vector<std::pair<Button*, QString>> m_progOpKeys;
};

} // namespace

LERPKIT_APP_ENTRY("calc", "org.lerp.Calculator", "Calculator", CalcApp)
