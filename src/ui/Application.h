#pragma once

#include <QApplication>
#include <QPointer>
#include <QQueue>
#include <QTimer>
#include <QUrl>

namespace noxshell::ui {
class MainWindow;

class Application final : public QApplication {
public:
    Application(int &argc, char **argv);
    void setMainWindow(MainWindow *window);

protected:
    bool event(QEvent *event) override;

private:
    void openNextConnectionLink();
    QPointer<MainWindow> m_mainWindow;
    QQueue<QUrl> m_connectionLinks;
    QTimer m_connectionLinkTimer;
    bool m_openingConnectionLink{false};
    bool m_confirmingQuit{false};
};
} // namespace noxshell::ui
