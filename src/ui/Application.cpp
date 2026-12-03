#include "Application.h"
#include "MainWindow.h"

#include <QEvent>
#include <QFileOpenEvent>
#include <QScopedValueRollback>

namespace noxshell::ui {
Application::Application(int &argc, char **argv) : QApplication(argc, argv)
{
    setQuitOnLastWindowClosed(false);
    m_connectionLinkTimer.setSingleShot(true);
    connect(&m_connectionLinkTimer, &QTimer::timeout, this, &Application::openNextConnectionLink);
}

void Application::setMainWindow(MainWindow *window)
{
    m_mainWindow = window;
    if (window && !m_connectionLinks.isEmpty()) m_connectionLinkTimer.start(0);
}

void Application::openNextConnectionLink()
{
    if (!m_mainWindow || m_connectionLinks.isEmpty() || m_openingConnectionLink) return;
    if (m_confirmingQuit || activeModalWidget()) {
        m_connectionLinkTimer.start(100);
        return;
    }
    const QScopedValueRollback opening(m_openingConnectionLink, true);
    const auto url = m_connectionLinks.dequeue();
    m_mainWindow->openConnectionLink(url);
    if (m_mainWindow && !m_connectionLinks.isEmpty()) m_connectionLinkTimer.start(0);
}

bool Application::event(QEvent *event)
{
    if (event->type() == QEvent::FileOpen) {
        const auto url = static_cast<QFileOpenEvent *>(event)->url();
        if (url.scheme() == QStringLiteral("noxshell")) {
            if (m_connectionLinks.size() < 16 && !m_connectionLinks.contains(url)
                && url.toEncoded().size() <= 8192) {
                m_connectionLinks.enqueue(url);
                if (m_mainWindow && !m_openingConnectionLink) m_connectionLinkTimer.start(0);
            }
            event->accept();
            return true;
        }
    }
    if (event->type() != QEvent::Quit || !m_mainWindow) return QApplication::event(event);
    // Cocoa's Dock Quit, application menu and Cmd+Q all reach this event.
    // A second request while a confirmation is open must not stack dialogs.
    if (m_confirmingQuit || activeModalWidget()) {
        event->ignore();
        return true;
    }
    const QScopedValueRollback confirming(m_confirmingQuit, true);
    const QPointer<MainWindow> window = m_mainWindow;
    if (!window->confirmApplicationQuit() || !window) {
        event->ignore();
        return true;
    }
    const bool wasVisible = window->isVisible();
    window->setQuitInProgress(true);
    // Ask all windows to close, preserving unsaved-editor cancellation. Qt's
    // default Quit handler excludes parented dialogs from its veto check;
    // remote editors are parented dialogs, so include those explicitly here.
    closeAllWindows();
    bool vetoed = false;
    for (QWidget *widget : topLevelWidgets()) {
        if (widget->isVisible() && widget->windowType() != Qt::Popup
            && widget->windowType() != Qt::ToolTip) {
            vetoed = true;
            break;
        }
    }
    if (window) {
        window->setQuitInProgress(false);
        if (vetoed && wasVisible) window->show();
    }
    if (vetoed) {
        event->ignore();
        return true;
    }
    return QCoreApplication::event(event);
}
} // namespace noxshell::ui
