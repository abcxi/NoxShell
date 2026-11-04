#include "SshSession.h"
#include "LocalAgentProcess.h"
#include "Libssh2Worker.h"
#include "AppSettings.h"
#include <QDir>
#include <QTimer>

namespace noxshell {
void SshSession::postLocal(std::function<local::Result(const local::Cancellation &)> job,
                           std::function<void(const local::Result &)> done)
{
    const auto active = m_localActive;
    const auto attempt = m_connectionAttempt;
    // The destructor invalidates active before draining/stopping this worker.
    // Work owns only value snapshots; UI callbacks are queued on this context.
    QMetaObject::invokeMethod(m_worker, [this, active, attempt, job = std::move(job), done = std::move(done)] {
        if (!active || !active->load()) return;
        const auto result = job(active);
        QMetaObject::invokeMethod(this, [this, active, attempt, result, done] {
            if (!active->load() || attempt != m_connectionAttempt || !isLocal()) return;
            done(result);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
}

void SshSession::connectLocal()
{
    if (m_localProcess) {
        QObject::disconnect(m_localProcess, nullptr, this, nullptr);
        m_localProcess->stop(); m_localProcess->deleteLater();
    }
    m_localProcess = new LocalAgentProcess(this);
    m_localActive = std::make_shared<std::atomic_bool>(true);
    m_localSnapshot = std::make_shared<std::optional<LinuxMetricsSnapshot>>();
    m_localProcessClock.invalidate(); m_localDiskClock.invalidate();
    const auto active = m_localActive;
    connect(m_localProcess, &LocalAgentProcess::outputReceived, this, [this, active](const QByteArray &bytes) {
        if (active->load()) emit rawOutputReceived(bytes);
    });
    connect(m_localProcess, &LocalAgentProcess::finished, this, [this, active](int code) {
        if (!active->load()) return;
        disconnectFromHost();
        emit connectionChanged(false, QStringLiteral("本地 Shell 已退出（%1），可通过连接重新启动").arg(code));
    });
    const auto selection = AppSettings::value("terminal/shell").toString();
    const auto shell = m_profile.remoteShell.isEmpty() ? local::shell(selection) : m_profile.remoteShell;
    const auto args = m_profile.remoteShell.isEmpty() ? local::shellArguments(selection) : m_profile.localShellArguments;
    if (shell.isEmpty()) {
        m_connecting = false; active->store(false);
        emit connectionChanged(false, QStringLiteral("本机未安装所选 Shell（%1），请选择“系统默认”或先自行安装。未自动回退或安装软件。").arg(selection));
        return;
    }
    const auto directory = m_profile.localDirectory.isEmpty() ? QDir::homePath() : m_profile.localDirectory;
    const auto attempt = m_connectionAttempt;
    auto *process = m_localProcess;
    emit connectionChanged(false, QStringLiteral("正在启动本地 Shell…"));
    // Two event-loop turns let the initial layout and any split-pane grid
    // suspension finish. Never paint the first prompt at the fallback 100x30.
    const auto launch = [this, active, attempt, process, shell, args, directory] {
        if (!active->load() || attempt != m_connectionAttempt || process != m_localProcess || !isLocal()) return;
        process->resize(m_terminalColumns, m_terminalRows);
        if (!process->start(shell, args, directory)) {
            m_connecting = false; active->store(false);
            emit connectionChanged(false, QStringLiteral("本地连接失败：") + process->lastError());
            return;
        }
        m_connected = true; m_connecting = false; m_lastTerminalInput.start();
        emit connectionChanged(true, QStringLiteral("本地连接已就绪 · ") + m_profile.os);
#ifdef Q_OS_WIN
        emit outputReceived(QStringLiteral("Windows 当前使用 PowerShell 管道模式，尚不支持 ConPTY 全屏交互程序。\n"));
#endif
    };
    QTimer::singleShot(0, this, [this, launch] {QTimer::singleShot(0, this, launch);});
}

void SshSession::localMutation(RemoteFileOperation operation, const QString &path, const QString &destination, quint32 mode, bool recursive)
{
    if (!m_connected) { emit fileOperationFailed(operation, path, QStringLiteral("本地连接未连接")); return; }
    postLocal([=](const auto &) { return local::mutate(operation, path, destination, mode, recursive); },
        [=, this](const auto &result) {
            if (result.error.isEmpty()) emit fileOperationFinished(operation, path);
            else emit fileOperationFailed(operation, path, result.error);
        });
}
}
