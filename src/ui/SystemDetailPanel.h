#pragma once

#include "../core/LinuxMetrics.h"
#include "NetworkRateChart.h"

#include <QFrame>
#include <QHash>

class QComboBox;
class QFrame;
class QLabel;
class QTabBar;
class QTreeWidget;
class QWidget;

namespace noxshell::ui {

class SystemDetailPanel final : public QFrame {
    Q_OBJECT

public:
    struct ViewState {
        MetricSample sample;
        QHash<QString, QVector<NetworkRatePoint>> networkHistory;
        QString selectedInterface;
        int processTab{};
    };
    explicit SystemDetailPanel(QWidget *parent = nullptr);

    void setSample(const MetricSample &sample);
    void setCompact(bool compact);
    void reset(const QString &detail);
    [[nodiscard]] ViewState viewState() const;
    void restoreViewState(const ViewState &state);

private:
    void refreshNetwork();
    void refreshProcesses();
    void refreshFileSystems();
    void updateCompactSummary();

    QFrame *m_networkCard{};
    QFrame *m_processCard{};
    QFrame *m_fileSystemCard{};
    QComboBox *m_networkInterface{};
    QLabel *m_uploadRate{};
    QLabel *m_downloadRate{};
    NetworkRateChart *m_networkChart{};
    QTabBar *m_processTabs{};
    QTreeWidget *m_processList{};
    QTreeWidget *m_fileSystemList{};
    QLabel *m_emptyHint{};
    QWidget *m_compactSummary{};
    QLabel *m_compactNetwork{};
    QLabel *m_compactProcess{};
    QLabel *m_compactDisk{};
    bool m_compact{false};
    MetricSample m_sample;
    QHash<QString, QVector<NetworkRatePoint>> m_networkHistory;
};

} // namespace noxshell::ui
