#pragma once

#include "VtTerminalModel.h"
#include "../core/AppSettings.h"
#include <QPixmap>

#include <QPointF>
#include <QRectF>
#include <QStringDecoder>
#include <QWidget>
#include <QTextLayout>
#include <memory>

class QAction;
class QContextMenuEvent;
class QFrame;
class QImage;
class QLabel;
class QLineEdit;
class QMenu;
class QToolButton;
class QTimer;

namespace noxshell::ui {

class SearchMarkerScrollBar;
struct TerminalColors;
#ifdef Q_OS_MACOS
class MacTerminalInput;
#endif

struct TerminalAppearance {
    QString fontFamily;
    int pointSize{12};
    qreal lineSpacing{1.05};
    bool autoEnglishInput{true};

    friend bool operator==(const TerminalAppearance &, const TerminalAppearance &) = default;
};

class TerminalView final : public QWidget {
    Q_OBJECT

public:
    explicit TerminalView(QWidget *parent = nullptr);
    ~TerminalView() override;

    static TerminalAppearance defaultAppearance();
    static void setDefaultAppearance(const TerminalAppearance &appearance);
    static QPixmap readBackgroundImage(const QString &path, QString *error = nullptr);
    void setAppearance(const TerminalAppearance &appearance);
    [[nodiscard]] TerminalAppearance appearance() const { return m_appearance; }
    [[nodiscard]] TerminalColors paletteColors() const;
    void setCustomHighlightsEnabled(bool enabled);
    [[nodiscard]] bool customHighlightsEnabled() const { return m_customHighlightsEnabled; }

    void feedData(const QByteArray &data);
    void feedText(const QString &text);
    void clear(bool resetModes = false);
    void clearSelection();
    void suspendGridResize();
    void resumeGridResize();
    [[nodiscard]] QString plainText() const { return m_model.plainText(); }
    [[nodiscard]] QString selectedText() const;
    [[nodiscard]] int historyLineCount() const { return m_model.historyLineCount(); }
    [[nodiscard]] int columns() const { return m_model.columns(); }
    [[nodiscard]] int rows() const { return m_model.rows(); }
    [[nodiscard]] QSizeF cellSize() const { return {m_cellWidth, m_cellHeight}; }
    [[nodiscard]] QPointF contentOrigin() const;
    [[nodiscard]] int searchMatchCount() const { return m_searchMatches.size(); }
    [[nodiscard]] int currentSearchMatch() const { return m_currentSearchMatch; }

public slots:
    void showSearch();
    void hideSearch();
    void findNext();
    void findPrevious();

signals:
    void fullScreenModeChanged(bool enabled);
    void inputGenerated(const QByteArray &data);
    void commandSubmitted(const QString &command);
    void terminalSizeChanged(int columns, int rows, int pixelWidth, int pixelHeight);

protected:
    bool event(QEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void contextMenuEvent(QContextMenuEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void focusInEvent(QFocusEvent *event) override;
    void focusOutEvent(QFocusEvent *event) override;
    void inputMethodEvent(QInputMethodEvent *event) override;
    QVariant inputMethodQuery(Qt::InputMethodQuery query) const override;

private:
    struct SearchMatch {
        int line{};
        int startColumn{};
        int endColumn{};
    };

    struct CommandBlock {
        int startLine{-1};
        int endLine{-1};
        QRectF visibleRect;

        [[nodiscard]] bool isValid() const { return startLine >= 0 && endLine >= startLine; }
    };

    struct ShellInputLine {
        QString command;
        QVector<QPoint> characterCells;
        int firstInputCell{-1};
        int cursorCell{-1};
    };

    void updateGridSize();
    void cancelPreedit();
    void updateInputMethodGeometry();
    [[nodiscard]] QRectF terminalCursorRect() const;
    [[nodiscard]] QPointF layoutPreedit(QTextLayout &layout) const;
    void positionSearchBar();
    void rebuildSearchMatches(bool preserveCurrent, bool revealCurrent);
    void updateSearchCounter();
    void updateSearchMarkers();
    void scrollToCurrentSearchMatch();
    void updateHoveredCommandBlock(const QPointF &position);
    void clearHoveredCommandBlock();
    void positionCommandBlockTools();
    void copyHoveredCommandBlockText();
    void copyHoveredCommandBlockImage();
    [[nodiscard]] CommandBlock commandBlockAt(const QPointF &position);
    [[nodiscard]] QString commandBlockText(const CommandBlock &block) const;
    [[nodiscard]] QImage commandBlockImage(const CommandBlock &block) const;
    [[nodiscard]] int columnForTextOffset(int line, int offset) const;
    void sendPaste(const QString &text);
    void sendInterrupt();
    void copySelection();
    void selectAllText();
    void trackKeyForCommand(QKeyEvent *event);
    void trackTextForCommand(const QString &text);
    void submitTrackedCommand();
    [[nodiscard]] QString commandFromCurrentScreenLine() const;
    [[nodiscard]] ShellInputLine shellInputLine() const;
    bool moveShellCursorTo(const QPointF &position);
    void updateScrollBar(bool followBottom);
    [[nodiscard]] QPoint documentPosition(const QPointF &position, bool allowEndOfLine = false) const;
    [[nodiscard]] bool hasSelection() const;
    [[nodiscard]] bool isSelected(int line, int column) const;
    bool selectUrlAt(const QPoint &position);
    [[nodiscard]] QByteArray mouseReport(int button, const QPointF &position, bool release = false) const;
    [[nodiscard]] bool shouldReportMouse(Qt::KeyboardModifiers modifiers) const;
    [[nodiscard]] QByteArray keySequence(QKeyEvent *event) const;

    void applyPreferences();
    bool m_copyOnSelect{}, m_rightClickPaste{}, m_bracketedPaste{true}, m_warnPaste{}, m_wheelArrows{true};
    bool m_cursorBlink{true}, m_cursorOn{true};
    int m_cursorShape{}, m_imageOpacity{20};
    QString m_paletteName, m_imageFit;
    QColor m_foregroundOverride;
    QPixmap m_backgroundImage;
    QList<QPair<QRegularExpression,QColor>> m_highlightRules;
    bool m_customHighlightsEnabled{true};
    VtTerminalModel m_model;
    QStringDecoder m_decoder{QStringDecoder::Utf8};
    QFont m_font;
    TerminalAppearance m_appearance;
    qreal m_cellWidth{};
    qreal m_cellHeight{};
    qreal m_ascent{};
    bool m_hasFocus{false};
    int m_gridResizeSuspensions{};
    bool m_tabKeyDown{false};
    QString m_preedit;
    QList<QTextLayout::FormatRange> m_preeditFormats;
    int m_preeditCursor{};
    bool m_preeditCursorVisible{true};
    bool m_resettingInputMethod{false};
#ifdef Q_OS_MACOS
    std::unique_ptr<MacTerminalInput> m_macInput;
#endif
    SearchMarkerScrollBar *m_scrollBar{};
    QMenu *m_contextMenu{};
    QAction *m_findAction{};
    QAction *m_copyAction{};
    QAction *m_pasteAction{};
    QAction *m_selectAllAction{};
    QFrame *m_searchBar{};
    QTimer *m_searchRefreshTimer{};
    QTimer *m_hoverRefreshTimer{};
    QLineEdit *m_searchInput{};
    QLabel *m_searchCounter{};
    QToolButton *m_searchPrevious{};
    QToolButton *m_searchNext{};
    QToolButton *m_searchClose{};
    QFrame *m_commandBlockTools{};
    QToolButton *m_copyCommandBlockText{};
    QToolButton *m_copyCommandBlockImage{};
    QVector<SearchMatch> m_searchMatches;
    int m_currentSearchMatch{-1};
    QPoint m_selectionAnchor{-1, -1};
    QPoint m_selectionCursor{-1, -1};
    bool m_selecting{false};
    int m_pressedMouseButton{-1};
    QString m_pendingCommand;
    int m_pendingCommandCursor{};
    bool m_commandTrackingReliable{true};
    QPoint m_pendingClickPosition{-1, -1};
    QVector<int> m_commandPromptLines;
    bool m_commandPromptIndexDirty{true};
    CommandBlock m_hoveredCommandBlock;
    QPointF m_lastMousePosition{-1, -1};
};

} // namespace noxshell::ui
