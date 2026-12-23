#include "MetricCard.h"
#include "AppTheme.h"

#include <QEvent>
#include <QEnterEvent>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QProgressBar>
#include <QResizeEvent>
#include <QVBoxLayout>
#include <QApplication>
#include <QGuiApplication>
#include <QPainter>
#include <QHideEvent>
#include <QScreen>
#include <QTimer>

namespace noxshell::ui {
namespace { constexpr int kSummaryHeight = 44; }

class CircularMetricProgress final : public QWidget {
public:
    explicit CircularMetricProgress(const QColor &accent, QWidget *parent = nullptr)
        : QWidget(parent), m_accent(accent)
    {
        setObjectName(QStringLiteral("metricCircularProgress"));
        setFixedSize(56, 56);
        setAttribute(Qt::WA_OpaquePaintEvent, false);
    }

    void setValue(int value, const QString &text)
    {
        m_value = qBound(0, value, 100);
        m_text = text;
        update();
    }

    void setContent(const QString &title, const QString &text, const QString &detail)
    {
        m_title = title;
        m_text = text;
        m_detail = detail;
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const int diameter = qMin(width(), height()) - 8;
        const QRectF ring((width() - diameter) / 2.0, (height() - diameter) / 2.0,
            diameter, diameter);
        const auto theme = workspaceColors(isApplicationDarkTheme());
        QPen track(theme.line, 5, Qt::SolidLine, Qt::RoundCap);
        painter.setPen(track);
        painter.setBrush(Qt::NoBrush);
        painter.drawArc(ring, 90 * 16, -360 * 16);
        QPen progress(m_accent, 5, Qt::SolidLine, Qt::RoundCap);
        painter.setPen(progress);
        painter.drawArc(ring, 90 * 16, -qRound(360.0 * m_value / 100.0) * 16);
        auto titleFont = painter.font();
        titleFont.setPointSize(width() <= 48 ? 7 : 8);
        titleFont.setWeight(QFont::Medium);
        painter.setFont(titleFont);
        painter.setPen(theme.muted);
        painter.drawText(QRectF(2, height() * 0.14, width() - 4, height() * 0.28), Qt::AlignCenter, m_title);

        auto valueFont = painter.font();
        valueFont.setPointSize(width() <= 48 ? 9 : 11);
        valueFont.setWeight(QFont::DemiBold);
        painter.setFont(valueFont);
        painter.setPen(theme.text);
        painter.drawText(QRectF(2, height() * 0.39, width() - 4, height() * 0.35), Qt::AlignCenter,
            m_text.isEmpty() ? QStringLiteral("--") : m_text);
        auto detailFont = painter.font();
        detailFont.setPointSize(width() <= 48 ? 6 : 7);
        detailFont.setWeight(QFont::Normal);
        painter.setFont(detailFont);
        painter.setPen(theme.muted);
        const auto detail = painter.fontMetrics().elidedText(m_detail, Qt::ElideRight, width() - 4);
        painter.drawText(QRectF(2, height() * 0.70, width() - 4, height() * 0.22), Qt::AlignCenter, detail);
    }

private:
    QColor m_accent;
    int m_value{};
    QString m_title;
    QString m_text;
    QString m_detail;
};

MetricCard::MetricCard(const QString &title, const QColor &accent, QWidget *parent)
    : QFrame(parent)
    , m_accent(accent)
{
    setObjectName(QStringLiteral("metricRow"));
    setFixedHeight(kSummaryHeight);
    setProperty("accent", accent.name());

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    m_summaryRow = new QWidget;
    auto *summaryRow = m_summaryRow;
    summaryRow->setObjectName(QStringLiteral("metricSummaryRow"));
    summaryRow->setFixedHeight(kSummaryHeight);
    auto *valueRow = new QHBoxLayout(summaryRow);
    valueRow->setContentsMargins(12, 7, 12, 9);
    valueRow->setSpacing(4);

    m_title = new QLabel(title);
    m_title->setObjectName(QStringLiteral("metricTitle"));
    m_title->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    m_title->setMinimumWidth(26);
    m_value = new QLabel(QStringLiteral("--"));
    m_value->setObjectName(QStringLiteral("metricValue"));
    m_value->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    m_value->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    m_detail = new QLabel;
    m_detail->setObjectName(QStringLiteral("metricDetail"));
    m_detail->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    m_detail->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_detail->setMinimumWidth(0);
    m_detail->installEventFilter(this);
    valueRow->addWidget(m_title);

    m_progress = new QProgressBar;
    m_progress->setObjectName(QStringLiteral("metricProgress"));
    m_progress->setRange(0, 100);
    m_progress->setTextVisible(false);
    m_progress->setMinimumWidth(0);
    m_progress->setFixedHeight(24);
    m_progress->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_progress->setOrientation(Qt::Horizontal);
    m_progress->setAccessibleName(title);
    applyProgressStyle();

    // Both readings live inside the full-width track after the title. The
    // labels stay above the translucent fill and never compete with its width.
    auto *readings = new QHBoxLayout(m_progress);
    readings->setContentsMargins(6, 0, 6, 0);
    readings->setSpacing(4);
    readings->addWidget(m_detail, 1);
    readings->addWidget(m_value);
    valueRow->addWidget(m_progress, 1, Qt::AlignVCenter);
    m_circularProgress = new CircularMetricProgress(m_accent, summaryRow);
    m_circularProgress->hide();
    auto *circularDetails = new QWidget(summaryRow);
    m_circularDetails = circularDetails;
    auto *circularLayout = new QVBoxLayout(circularDetails);
    circularLayout->setContentsMargins(0, 0, 0, 0);
    circularLayout->setSpacing(2);
    m_circularTitle = new QLabel(title, circularDetails);
    m_circularTitle->setObjectName(QStringLiteral("metricCircularTitle"));
    m_circularTitle->setProperty("metricCircularTitle", true);
    m_circularDetail = new QLabel(circularDetails);
    m_circularDetail->setObjectName(QStringLiteral("metricCircularDetail"));
    m_circularDetail->setWordWrap(true);
    m_circularDetail->setProperty("metricCircularDetail", true);
    circularLayout->addWidget(m_circularTitle);
    circularLayout->addWidget(m_circularDetail);
    circularDetails->hide();
    valueRow->addWidget(m_circularProgress, 0, Qt::AlignVCenter);
    valueRow->addWidget(circularDetails, 1, Qt::AlignVCenter);
    layout->addWidget(summaryRow);

    m_corePanel = new QFrame(this, Qt::ToolTip | Qt::FramelessWindowHint | Qt::WindowDoesNotAcceptFocus);
    m_corePanel->setObjectName(QStringLiteral("metricCorePanel"));
    m_corePanel->setAttribute(Qt::WA_ShowWithoutActivating);
    m_corePanel->setFocusPolicy(Qt::NoFocus);
    m_corePanel->installEventFilter(this);
    m_coreLayout = new QGridLayout(m_corePanel);
    m_coreLayout->setContentsMargins(10, 8, 10, 8);
    m_coreLayout->setHorizontalSpacing(0);
    m_coreLayout->setVerticalSpacing(3);
    m_corePanel->hide();
    m_coreHideTimer = new QTimer(this);
    m_coreHideTimer->setSingleShot(true);
    m_coreHideTimer->setInterval(120);
    connect(m_coreHideTimer, &QTimer::timeout, this, [this] {
        if (!m_cardHovered && !m_corePanelHovered) setCorePanelVisible(false);
    });
}

MetricCard::~MetricCard()
{
    if (qApp) qApp->removeEventFilter(this);
}

void MetricCard::changeEvent(QEvent *event)
{
    QFrame::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange) applyProgressStyle();
}

void MetricCard::applyProgressStyle()
{
    if (!m_progress) return;
    const bool dark = isApplicationDarkTheme();
    QColor fill = m_accent;
    fill.setAlpha(dark ? 75 : 46);
    m_progress->setStyleSheet(QStringLiteral(
        "QProgressBar{border:0;border-radius:4px;background:%1;}"
        "QProgressBar::chunk{border:0;border-radius:4px;background:%2;}"
        "QProgressBar QLabel{background:transparent;}"
        "QProgressBar QLabel#metricValue{font-size:13px;}")
        .arg(workspaceColors(dark).raised.name(), fill.name(QColor::HexArgb)));

    if (!m_corePanel) return;
    for (auto *progress : m_corePanel->findChildren<QProgressBar *>(QStringLiteral("metricCoreProgress"))) {
        progress->setStyleSheet(QStringLiteral(
            "QProgressBar{border:0;border-radius:2px;background:%1;}"
            "QProgressBar::chunk{border-radius:2px;background:%2;}")
                .arg(workspaceColors(dark).raised.name(), m_accent.name()));
    }
}

void MetricCard::setCircular(bool enabled)
{
    if (m_circular == enabled) return;
    m_circular = enabled;
    updateCircularLayout();
}

void MetricCard::setCompact(bool compact)
{
    if (m_compact == compact) return;
    m_compact = compact;
    updateCircularLayout();
}

void MetricCard::updateCircularLayout()
{
    if (!m_summaryRow || !m_title || !m_progress || !m_circularProgress || !m_circularDetails) return;
    const bool circular = m_circular;
    const bool showDetails = false;
    const int circularHeight = m_compact ? 58 : 76;
    m_summaryRow->setFixedHeight(circular ? circularHeight : kSummaryHeight);
    setFixedHeight(circular ? circularHeight : kSummaryHeight);
    m_title->setVisible(!circular);
    m_progress->setVisible(!circular);
    m_circularProgress->setVisible(circular);
    m_circularDetails->setVisible(showDetails);
    const int circularSize = m_compact ? 46 : 56;
    m_circularProgress->setFixedSize(circular ? circularSize : 0, circular ? circularSize : 0);
    m_circularProgress->setToolTip(m_detailText);
    if (circular) {
        m_circularProgress->setContent(m_title->text(), m_value->text(), m_detailText);
        m_circularTitle->setText(m_title->text());
        m_circularDetail->setText(m_detailText);
    }
    if (circular) {
        const auto margins = qobject_cast<QHBoxLayout *>(m_summaryRow->layout());
        if (margins) {
            const int horizontal = m_compact ? 1 : 2;
            margins->setContentsMargins(horizontal, m_compact ? 6 : 7, horizontal, m_compact ? 6 : 9);
        }
    } else if (auto *margins = qobject_cast<QHBoxLayout *>(m_summaryRow->layout())) {
        margins->setContentsMargins(12, 7, 12, 9);
    }
    m_summaryRow->updateGeometry();
    updateGeometry();
}

void MetricCard::setValue(const QString &value, const QString &detail, int progress)
{
    m_value->setText(value);
    m_detailText = detail;
    updateDetailText();
    m_progress->setFormat(detail.isEmpty() ? value : QStringLiteral("%1  %2").arg(value, detail));
    setToolTip(m_progress->format());
    m_progress->setAccessibleDescription(m_progress->format());
    m_progress->setValue(qBound(0, progress, 100));
    if (m_circularProgress) {
        m_circularProgress->setValue(m_progress->value(), value);
        m_circularProgress->setContent(m_title->text(), value, detail);
        m_circularProgress->setToolTip(m_progress->format());
    }
    if (m_circularDetail) m_circularDetail->setText(detail);
}

void MetricCard::setCoreValues(const QVector<double> &values)
{
    constexpr int maximumVisibleCores = 16;
    const int visibleCount = qMin(maximumVisibleCores, values.size());
    const bool structureChanged = visibleCount != m_coreProgressBars.size()
        || (values.size() > maximumVisibleCores) != (m_coreValues.size() > maximumVisibleCores);
    m_coreValues = values;
    if (structureChanged) {
        rebuildCoreRows();
    } else {
        for (int index = 0; index < visibleCount; ++index) {
            const double corePercent = m_coreValues.at(index);
            m_coreProgressBars.at(index)->setValue(qBound(0, qRound(corePercent), 100));
            m_coreValueLabels.at(index)->setText(QStringLiteral("%1%").arg(corePercent, 0, 'f', 0));
        }
    }
    if (m_coreValues.isEmpty()) setCorePanelVisible(false);
}

void MetricCard::rebuildCoreRows()
{
    if (!m_coreLayout) return;
    const bool wasVisible = m_corePanel->isVisible();
    while (auto *item = m_coreLayout->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    m_coreProgressBars.clear();
    m_coreValueLabels.clear();
    constexpr int maximumVisibleCores = 16;
    const int count = qMin(maximumVisibleCores, m_coreValues.size());
    for (int index = 0; index < count; ++index) {
        auto *core = new QWidget;
        core->setObjectName(QStringLiteral("metricCoreRow"));
        auto *layout = new QHBoxLayout(core);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(4);
        core->setFixedHeight(14);
        auto *name = new QLabel(QStringLiteral("核心 %1").arg(index + 1));
        name->setObjectName(QStringLiteral("metricCoreName"));
        name->setFixedWidth(38);
        auto *progress = new QProgressBar;
        progress->setObjectName(QStringLiteral("metricCoreProgress"));
        progress->setRange(0, 100);
        progress->setValue(qBound(0, qRound(m_coreValues.at(index)), 100));
        progress->setTextVisible(false);
        progress->setFixedHeight(4);
        auto *value = new QLabel(QStringLiteral("%1%").arg(m_coreValues.at(index), 0, 'f', 0));
        value->setObjectName(QStringLiteral("metricCoreValue"));
        value->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        value->setFixedWidth(28);
        layout->addWidget(name);
        layout->addWidget(progress, 1);
        layout->addWidget(value);
        m_coreLayout->addWidget(core, index, 0);
        core->show();
        m_coreProgressBars.append(progress);
        m_coreValueLabels.append(value);
    }
    if (m_coreValues.size() > maximumVisibleCores) {
        auto *more = new QLabel(QStringLiteral("另有 %1 个核心").arg(m_coreValues.size() - maximumVisibleCores));
        more->setObjectName(QStringLiteral("metricCoreMore"));
        more->setAlignment(Qt::AlignCenter);
        m_coreLayout->addWidget(more, count, 0);
        more->show();
    }
    applyProgressStyle();
    m_coreLayout->invalidate();
    m_coreLayout->activate();
    if (wasVisible) setCorePanelVisible(true);
}

void MetricCard::setCorePanelVisible(bool visible)
{
    if (m_coreHideTimer) m_coreHideTimer->stop();
    visible = visible && !m_coreValues.isEmpty() && isVisible();
    if (!visible) {
        if (qApp) qApp->removeEventFilter(this);
        m_corePanelHovered = false;
        m_corePanel->hide();
        return;
    }
    // A separate, non-activating window never participates in the monitor
    // layout, so opening/closing or refreshing cores cannot change scrollbars.
    const auto anchor = mapToGlobal(QPoint(0, height()));
    auto *targetScreen = QGuiApplication::screenAt(anchor);
    if (!targetScreen) targetScreen = screen();
    const auto available = targetScreen->availableGeometry();
    m_corePanel->setFixedWidth(qMin(qMax(180, width()), available.width()));
    m_corePanel->setFixedHeight(qMin(m_coreLayout->sizeHint().height(), available.height()));
    const int x = qBound(available.left(), anchor.x(), available.right() - m_corePanel->width() + 1);
    int y = anchor.y() + 3;
    if (y + m_corePanel->height() > available.bottom() + 1)
        y = mapToGlobal(QPoint(0, 0)).y() - m_corePanel->height() - 3;
    y = qBound(available.top(), y, available.bottom() - m_corePanel->height() + 1);
    m_corePanel->move(x, y);
    m_corePanel->show();
    m_corePanel->raise();
    qApp->installEventFilter(this);
}

void MetricCard::scheduleCorePanelHide()
{
    if (m_corePanel->isVisible()) m_coreHideTimer->start();
}

void MetricCard::enterEvent(QEnterEvent *event)
{
    QFrame::enterEvent(event);
    m_cardHovered = true;
    setCorePanelVisible(true);
}

void MetricCard::leaveEvent(QEvent *event)
{
    m_cardHovered = false;
    scheduleCorePanelHide();
    QFrame::leaveEvent(event);
}

void MetricCard::updateDetailText()
{
    // The value keeps its natural width; only the inline secondary text elides.
    m_detail->setText(m_detail->fontMetrics().elidedText(m_detailText, Qt::ElideRight,
        qMax(0, m_detail->contentsRect().width())));
    m_detail->setToolTip(m_detailText);
    m_detail->setAccessibleName(m_detailText);
}

bool MetricCard::eventFilter(QObject *watched, QEvent *event)
{
    // The core popover replaces the ordinary delayed tooltip on CPU cards.
    if (watched == this && event->type() == QEvent::ToolTip && !m_coreValues.isEmpty()) return true;
    // Values may gain digits without the card itself resizing. Re-elide after
    // layout assigns the detail label its new width, also after font changes.
    if (watched == m_detail && (event->type() == QEvent::Resize || event->type() == QEvent::FontChange))
        updateDetailText();
    if (watched == m_corePanel) {
        if (event->type() == QEvent::Enter) {
            m_corePanelHovered = true;
            m_coreHideTimer->stop();
        } else if (event->type() == QEvent::Leave) {
            m_corePanelHovered = false;
            scheduleCorePanelHide();
        }
    }
    if (m_corePanel && m_corePanel->isVisible()) {
        const auto type = event->type();
        const auto *widget = qobject_cast<QWidget *>(watched);
        const bool ancestorChanged = widget && (widget == this || widget->isAncestorOf(this))
            && (type == QEvent::Move || type == QEvent::Resize || type == QEvent::Hide);
        if (type == QEvent::Wheel || type == QEvent::ApplicationDeactivate || ancestorChanged
            || (watched == window() && type == QEvent::WindowDeactivate))
            setCorePanelVisible(false);
    }
    return QFrame::eventFilter(watched, event);
}

void MetricCard::hideEvent(QHideEvent *event)
{
    m_cardHovered = false;
    setCorePanelVisible(false);
    QFrame::hideEvent(event);
}

void MetricCard::resizeEvent(QResizeEvent *event)
{
    QFrame::resizeEvent(event);
    updateDetailText();
}

} // namespace noxshell::ui
