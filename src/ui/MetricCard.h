#pragma once

#include <QFrame>
#include <QVector>

class QEnterEvent;
class QGridLayout;
class QLabel;
class QProgressBar;
class QTimer;
class QHideEvent;

namespace noxshell::ui {

class CircularMetricProgress;

class MetricCard final : public QFrame {
    Q_OBJECT

public:
    explicit MetricCard(const QString &title, const QColor &accent, QWidget *parent = nullptr);
    ~MetricCard() override;

    void setCircular(bool enabled);
    void setCompact(bool compact);
    void setValue(const QString &value, const QString &detail, int progress);
    void setCoreValues(const QVector<double> &values);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void changeEvent(QEvent *event) override;
    void enterEvent(QEnterEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void hideEvent(QHideEvent *event) override;

private:
    void applyProgressStyle();
    void rebuildCoreRows();
    void setCorePanelVisible(bool visible);
    void scheduleCorePanelHide();
    void updateDetailText();
    void updateCircularLayout();
    QLabel *m_title{};
    QLabel *m_value{};
    QLabel *m_detail{};
    QLabel *m_circularTitle{};
    QLabel *m_circularDetail{};
    QString m_detailText;
    QProgressBar *m_progress{};
    CircularMetricProgress *m_circularProgress{};
    QWidget *m_circularDetails{};
    QWidget *m_summaryRow{};
    bool m_circular{false};
    bool m_compact{false};
    QFrame *m_corePanel{};
    QGridLayout *m_coreLayout{};
    QTimer *m_coreHideTimer{};
    bool m_cardHovered{false};
    bool m_corePanelHovered{false};
    QVector<QProgressBar *> m_coreProgressBars;
    QVector<QLabel *> m_coreValueLabels;
    QVector<double> m_coreValues;
    QColor m_accent;
};

} // namespace noxshell::ui
