#include "SshSession.h"
#include "SafeRemoval.h"
#include "AppSettings.h"
#include <QStandardPaths>

#include "Libssh2Worker.h"
#include "CredentialStore.h"
#include "ServerRepository.h"
#include "ServerTools.h"
#include "LocalAgentProcess.h"

#include <QDateTime>
#include <QDir>
#include <QMetaObject>
#include <QPointer>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QTimer>
#include <QUuid>

#include <algorithm>
#include <functional>
#include <utility>

namespace noxshell {

namespace {
QString trustKey(const ServerProfile &profile)
{
    return QStringLiteral("%1:%2").arg(profile.host).arg(profile.port);
}
} // namespace

SshSession::SshSession(ServerRepository *repository, CredentialStore *credentialStore, QObject *parent)
    : QObject(parent)
    , m_repository(repository)
    , m_credentialStore(credentialStore)
    , m_worker(new Libssh2Worker)
{
    auto *idleTimer = new QTimer(this);
    idleTimer->setInterval(30000);
    connect(idleTimer, &QTimer::timeout, this, [this]{
        if(!m_connected || m_demo || property("codingAgentSession").toBool() || m_activeTransferTaskId
            || !m_lastTerminalInput.isValid()) return;
        if(m_lastTerminalInput.elapsed() >= qint64(m_idleMinutes)*60000) {
            disconnectFromHost();
            emit outputReceived(QStringLiteral("\n连接因长时间没有键盘输入而断开。\n"));
        }
    });
    idleTimer->start();
    connect(this,&SshSession::rawOutputReceived,this,&SshSession::logOutput);
    connect(AppSettings::instance(),&AppSettings::changed,this,[this](const QString &key){
        if((key.isEmpty() || key=="terminal/sessionLog") && !AppSettings::value("terminal/sessionLog").toBool())m_sessionLog.close();
    });
    qRegisterMetaType<ServerProfile>();
    qRegisterMetaType<MetricSample>();
    qRegisterMetaType<RemoteFileEntries>();
    qRegisterMetaType<RemoteFileOperation>();
    qRegisterMetaType<PermissionScope>();
    qRegisterMetaType<FileTransferTask>();
    m_worker->moveToThread(&m_workerThread);
    connect(&m_workerThread, &QThread::finished, m_worker, &QObject::deleteLater);
    connect(this, &SshSession::connectRequested, m_worker, &Libssh2Worker::connectTo, Qt::QueuedConnection);
    connect(this, &SshSession::disconnectRequested, m_worker, &Libssh2Worker::disconnectFromHost, Qt::QueuedConnection);
    connect(this, &SshSession::executeRequested, m_worker, &Libssh2Worker::execute, Qt::QueuedConnection);
    connect(this, &SshSession::inputRequested, m_worker, &Libssh2Worker::sendInput, Qt::QueuedConnection);
    connect(this, &SshSession::terminalResizeRequested, m_worker, &Libssh2Worker::resizePty, Qt::QueuedConnection);
    connect(this, &SshSession::collectMetricsRequested, m_worker, &Libssh2Worker::collectMetrics, Qt::QueuedConnection);
    connect(this, &SshSession::homeDirectoryRequested, m_worker, &Libssh2Worker::resolveHomeDirectory, Qt::QueuedConnection);
    connect(this, &SshSession::listDirectoryRequested, m_worker, &Libssh2Worker::listDirectory, Qt::QueuedConnection);
    connect(this, &SshSession::directorySizeRequested, m_worker, &Libssh2Worker::calculateDirectorySize, Qt::QueuedConnection);
    connect(this, &SshSession::serverToolRequested, m_worker, &Libssh2Worker::runServerTool, Qt::QueuedConnection);
    connect(m_worker, &Libssh2Worker::serverToolFinished, this, &SshSession::handleServerToolFinished);
    connect(m_worker, &Libssh2Worker::directorySizeCalculated, this,
        [this](quint64 requestId, const QString &path, quint64 bytes, const QString &error) {
            if (requestId != m_directorySizeRequest || !m_connected) return;
            m_directorySizeRequest = 0;
            emit directorySizeCalculated(requestId, path, bytes, error);
        });
    connect(this, &SshSession::uploadFileRequested, m_worker, &Libssh2Worker::uploadFile, Qt::QueuedConnection);
    connect(this, &SshSession::downloadFileRequested, m_worker, &Libssh2Worker::downloadFile, Qt::QueuedConnection);
    connect(this, &SshSession::readFileRequested, m_worker, &Libssh2Worker::readFile, Qt::QueuedConnection);
    connect(this, &SshSession::writeFileRequested, m_worker, &Libssh2Worker::writeFile, Qt::QueuedConnection);
    connect(this, &SshSession::createDirectoryRequested, m_worker, &Libssh2Worker::createDirectory, Qt::QueuedConnection);
    connect(this, &SshSession::renamePathRequested, m_worker, &Libssh2Worker::renamePath, Qt::QueuedConnection);
    connect(this, &SshSession::removePathRequested, m_worker, &Libssh2Worker::removePath, Qt::QueuedConnection);
    connect(this, &SshSession::changePermissionsRequested, m_worker, &Libssh2Worker::changePermissions, Qt::QueuedConnection);
    connect(this, &SshSession::hostKeyApprovalRequested, m_worker, &Libssh2Worker::approveHostKey, Qt::QueuedConnection);
    connect(m_worker, &Libssh2Worker::connectionChanged, this, &SshSession::handleConnectionChanged);
    connect(m_worker, &Libssh2Worker::passwordAuthenticationRejected, this, &SshSession::handlePasswordRejected);
    connect(m_worker, &Libssh2Worker::outputReceived, this, &SshSession::outputReceived);
    connect(m_worker, &Libssh2Worker::rawOutputReceived, this, &SshSession::rawOutputReceived);
    connect(m_worker, &Libssh2Worker::promptChanged, this, &SshSession::promptChanged);
    connect(m_worker, &Libssh2Worker::metricsPayloadReceived, this,
        [this](quint64 requestId, const QByteArray &payload) {
            if (requestId != m_metricRequestId) return;
            m_metricsInFlight = false;
            LinuxMetricsSnapshot snapshot;
            QString error;
            if (!LinuxMetricsParser::parse(payload, snapshot, &error)) {
                m_metricsRetryMs = qMin(30000, m_metricsRetryMs * 2);
                m_metricsCooldown.start();
                emit metricsCollectionFailed(error);
                return;
            }
            m_metricsRetryMs = 1000;
            if (m_previousMetrics) LinuxMetricsParser::retainSlowMetrics(snapshot, *m_previousMetrics);
            const auto sample = LinuxMetricsParser::calculate(snapshot, m_previousMetrics ? &*m_previousMetrics : nullptr);
            m_previousMetrics = std::move(snapshot);
            m_lastMetricSample = sample;
            emit metricSampleReceived(sample);
        });
    connect(m_worker, &Libssh2Worker::metricsCollectionFailed, this,
        [this](quint64 requestId, const QString &message) {
            if (requestId != m_metricRequestId) return;
            m_metricsInFlight = false;
            m_metricsRetryMs = qMin(30000, m_metricsRetryMs * 2);
            m_metricsCooldown.start();
            emit metricsCollectionFailed(message);
        });
    connect(m_worker, &Libssh2Worker::homeDirectoryResolved, this,
        [this](quint64 requestId, const QString &path) {
            if (static_cast<quint32>(requestId >> 32) != m_directoryGeneration) return;
            m_resolvedHomePath = QDir::cleanPath(path);
            emit homeDirectoryResolved(path);
        });
    connect(m_worker, &Libssh2Worker::homeDirectoryResolutionFailed, this,
        [this](quint64 requestId, const QString &message) {
            if (static_cast<quint32>(requestId >> 32) != m_directoryGeneration) return;
            emit homeDirectoryResolutionFailed(message);
        });
    connect(m_worker, &Libssh2Worker::directoryListed, this,
        [this](quint64 requestId, const QString &path, const RemoteFileEntries &entries) {
            if (static_cast<quint32>(requestId >> 32) != m_directoryGeneration) return;
            if (m_pendingDirectories.value(path) != requestId) return;
            m_pendingDirectories.remove(path);
            emit directoryListed(path, entries);
        });
    connect(m_worker, &Libssh2Worker::directoryListingFailed, this,
        [this](quint64 requestId, const QString &path, const QString &message) {
            if (static_cast<quint32>(requestId >> 32) != m_directoryGeneration) return;
            if (m_pendingDirectories.value(path) != requestId) return;
            m_pendingDirectories.remove(path);
            emit directoryListingFailed(path, message);
        });
    connect(m_worker, &Libssh2Worker::fileOperationProgress, this,
        [this](quint64 requestId, RemoteFileOperation operation, const QString &path, quint64 completed, quint64 total) {
            if (static_cast<quint32>(requestId >> 32) != m_directoryGeneration) return;
            const auto index = transferIndex(requestId);
            if (index >= 0) {
                auto &task = m_transferQueue[index];
                task.completed = completed;
                task.total = total;
                publishTransferTask(task);
            }
            emit fileOperationProgress(operation, path, completed, total);
        });
    connect(m_worker, &Libssh2Worker::fileOperationFinished, this,
        [this](quint64 requestId, RemoteFileOperation operation, const QString &path) {
            if (static_cast<quint32>(requestId >> 32) != m_directoryGeneration) return;
            emit fileOperationFinished(operation, path);
            if (requestId == m_activeTransferTaskId) finishActiveTransfer(TransferState::Completed);
        });
    connect(m_worker, &Libssh2Worker::fileOperationFailed, this,
        [this](quint64 requestId, RemoteFileOperation operation, const QString &path, const QString &message) {
            if (static_cast<quint32>(requestId >> 32) != m_directoryGeneration) return;
            emit fileOperationFailed(operation, path, message);
            if (requestId == m_activeTransferTaskId) {
                finishActiveTransfer(message.startsWith(QStringLiteral("已取消")) ? TransferState::Canceled : TransferState::Failed, message);
            }
        });
    connect(m_worker, &Libssh2Worker::remoteFileRead, this, [this](quint64 requestId, const QString &path, const QByteArray &data) {
        if (static_cast<quint32>(requestId >> 32) == m_directoryGeneration) emit remoteFileRead(requestId, path, data);
    });
    connect(m_worker, &Libssh2Worker::remoteFileReadFailed, this, [this](quint64 requestId, const QString &path, const QString &message) {
        if (static_cast<quint32>(requestId >> 32) == m_directoryGeneration) emit remoteFileReadFailed(requestId, path, message);
    });
    connect(m_worker, &Libssh2Worker::remoteFileWritten, this, [this](quint64 requestId, const QString &path) {
        if (static_cast<quint32>(requestId >> 32) == m_directoryGeneration) emit remoteFileWritten(requestId, path);
    });
    connect(m_worker, &Libssh2Worker::remoteFileWriteFailed, this, [this](quint64 requestId, const QString &path, const QString &message) {
        if (static_cast<quint32>(requestId >> 32) == m_directoryGeneration) emit remoteFileWriteFailed(requestId, path, message);
    });
    connect(m_worker, &Libssh2Worker::hostKeyVerificationRequired, this,
        [this](const QString &fingerprint, const QString &algorithm) {
            m_pendingFingerprint = fingerprint;
            m_pendingAlgorithm = algorithm;
            emit hostKeyVerificationRequired(trustKey(m_profile), fingerprint, algorithm);
        });
    m_workerThread.setObjectName(QStringLiteral("ssh-libssh2-worker"));
    m_workerThread.start();
}

SshSession::~SshSession()
{
    if (m_localActive) m_localActive->store(false);
    if (m_localTool) m_localTool->store(false);
    if (m_localProcess) { QObject::disconnect(m_localProcess, nullptr, this, nullptr); m_localProcess->stop(); }
    if (m_workerThread.isRunning()) {
        if (m_activeTransferTaskId) m_worker->cancelTransfer(m_activeTransferTaskId);
        m_worker->cancelConnection();
        QMetaObject::invokeMethod(m_worker, "disconnectFromHost", Qt::BlockingQueuedConnection);
        m_workerThread.quit();
        m_workerThread.wait(3000);
    }
}

void SshSession::connectTo(const ServerProfile &profile)
{
    connectToImpl(profile, false);
}

void SshSession::connectWithPassword(const QString &password, bool remember)
{
    if (!m_waitingForPassword || m_connecting || m_loadingCredentials) return;
    auto profile = m_profile;
    if (profile.authentication == AuthenticationMethod::Password) {
        if (password.isEmpty()) return;
        profile.password = password;
    } else {
        profile.keyPassphrase = password; // Empty is valid for an unencrypted key.
    }
    connectToImpl(profile, true, remember);
}

void SshSession::connectToImpl(const ServerProfile &profile, bool suppliedSecret, bool remember)
{
    // A credential provider/callback may reenter. Do not duplicate its read.
    if (m_loadingCredentials) return;
    disconnectFromHost();
    const auto attempt = m_connectionAttempt;
    const QPointer<SshSession> lifetime(this);
    m_transportGeneration = m_worker->connectionGeneration();
    m_profile = profile;
    // Public/session metadata must not retain copies of connection credentials.
    m_profile.password.clear();
    m_profile.keyPassphrase.clear();
    m_profile.transportProxy.setPassword({});
    m_demo = profile.connectionMode == ConnectionMode::Demo;
    m_terminalFullScreen = false;
    m_lastTerminalInput.invalidate();
    m_idleMinutes=qBound(15,AppSettings::value("terminal/idleMinutes").toInt(),720);
    m_connected = false;
    m_connecting = true;
    m_metricsInFlight = false;
    ++m_metricRequestId;
    ++m_directoryGeneration;
    m_directoryRequestSerial = 0;
    m_demoMetricTick = 0;
    m_demoInputBuffer.clear();
    m_demoFileOverrides.clear();
    m_demoFileContents.clear();
    m_transferQueue.clear();
    emit transferQueueReset();
    m_activeTransferTaskId = 0;
    m_previousMetrics.reset();
    m_pendingFingerprint.clear();
    m_pendingAlgorithm.clear();
    if (!isLocal()) restoreTransferQueue();

    if (isLocal()) { connectLocal(); return; }

    if (m_demo) {
        connectDemo();
        return;
    }

    auto request = profile;
    request.transportProxy = AppSettings::proxyFor(profile.host, profile.port);
    request.remoteShell = AppSettings::value("terminal/shell").toString();
    const auto proxyRef = AppSettings::value("proxy/credentialRef").toString();
    if (request.transportProxy.type()!=QNetworkProxy::NoProxy && AppSettings::value("proxy/mode")=="manual"
        && !proxyRef.isEmpty() && m_credentialStore) {
        const auto secret=m_credentialStore->load(proxyRef);
        if(!m_credentialStore->lastError().isEmpty()){m_connecting=false;emit connectionChanged(false,QStringLiteral("代理密码无法读取"));return;}
        request.transportProxy.setPassword(secret.password);
    }
    if (request.expectedFingerprint.isEmpty()) {
        request.expectedFingerprint = m_repository ? m_repository->knownHostFingerprint(request.host, request.port) : QString{};
    }
    const bool needsStoredSecret = (request.authentication == AuthenticationMethod::Password && request.password.isEmpty())
        || (request.authentication == AuthenticationMethod::PrivateKey && request.keyPassphrase.isEmpty());
    if (!suppliedSecret && needsStoredSecret && m_credentialStore && !request.credentialRef.isEmpty()) {
        m_loadingCredentials = true;
        emit connectionChanged(false, QStringLiteral("正在读取已保存的连接密码…"));
        if (!lifetime || attempt != m_connectionAttempt) return;
        const auto secret = m_credentialStore->load(request.credentialRef);
        // Closing/canceling a tab invalidates a credential provider's result.
        if (!lifetime || attempt != m_connectionAttempt) return;
        m_loadingCredentials = false;
        if (!m_credentialStore->lastError().isEmpty()) {
            m_connecting = false;
            m_waitingForPassword = true;
            emit connectionChanged(false, QStringLiteral("已存密码不可读取，请输入此服务器的 SSH 密码"));
            if (lifetime && attempt == m_connectionAttempt) emit passwordRequired(
                m_credentialStore->lastError() + QStringLiteral("\n请输入服务器凭据。无需 Mac 密码。"));
            return;
        }
        if (request.password.isEmpty()) request.password = secret.password;
        if (request.keyPassphrase.isEmpty()) request.keyPassphrase = secret.keyPassphrase;
    }
    if (request.authentication == AuthenticationMethod::Password && request.password.isEmpty()) {
        m_connecting = false;
        m_waitingForPassword = true;
        emit connectionChanged(false, QStringLiteral("请输入此服务器的 SSH 密码"));
        if (lifetime && attempt == m_connectionAttempt) emit passwordRequired(QStringLiteral("请输入服务器的 SSH 密码。无需 Mac 密码。"));
        return;
    }
    if (suppliedSecret && remember) m_credentialToRemember = CredentialSecret{request.password, request.keyPassphrase};
    emit connectionChanged(false, QStringLiteral("正在连接 %1:%2…").arg(request.host).arg(request.port));
    if (!lifetime || attempt != m_connectionAttempt) return;
    emit connectRequested(request, m_transportGeneration);
}

void SshSession::handleConnectionChanged(bool connected, const QString &message, quint64 generation)
{
    if (isLocal()) return;
    if (generation != m_transportGeneration) return;
    m_connected = connected;
    m_connecting = !connected && (message.startsWith(QStringLiteral("正在"))
        || message.startsWith(QStringLiteral("TCP 连接")) || message.startsWith(QStringLiteral("等待确认")));
    const QPointer<SshSession> lifetime(this);
    if (connected) {m_lastTerminalInput.start();rememberSuccessfulCredential();}
    else if (!m_connecting) m_credentialToRemember.reset();
    if (lifetime && generation == m_transportGeneration) emit connectionChanged(connected, message);
}

void SshSession::logOutput(const QByteArray &bytes)
{
    if(m_demo || !m_connected || !AppSettings::value("terminal/sessionLog").toBool())return;
    if(!m_sessionLog.isOpen()) {
        const auto directory=QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)).filePath("session-logs");
        if(!QDir().mkpath(directory))return;
        QFile::setPermissions(directory,QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner);
        m_sessionLog.setFileName(QDir(directory).filePath(QDateTime::currentDateTimeUtc().toString("yyyyMMdd-HHmmss-")
            +QUuid::createUuid().toString(QUuid::WithoutBraces)+".log"));
        if(!m_sessionLog.open(QIODevice::WriteOnly|QIODevice::NewOnly))return;
        m_sessionLog.setPermissions(QFile::ReadOwner|QFile::WriteOwner);
    }
    // Bound a session log; a new file continues the stream once the limit is reached.
    if(m_sessionLog.size()>=50*1024*1024){m_sessionLog.close();logOutput(bytes);return;}
    m_sessionLog.write(bytes);
}

void SshSession::handlePasswordRejected(quint64 generation)
{
    if (generation != m_transportGeneration || m_connected || m_connecting || m_loadingCredentials) return;
    m_credentialToRemember.reset();
    m_waitingForPassword = true;
    emit passwordRequired(QStringLiteral("服务器未完成本次密码认证。请核对上方账号和端口后重试；将直接使用本次输入，不读取旧密码，也不会自动重试。"));
}

void SshSession::rememberSuccessfulCredential()
{
    if (!m_credentialToRemember) return;
    const auto secret = std::exchange(m_credentialToRemember, std::nullopt).value();
    // Never overwrite an inaccessible old item. Commit only after authentication
    // and only if the saved host still matches this attempt (no stale edit/delete).
    if (!m_repository || !m_credentialStore) return;
    for (auto saved : m_repository->loadServers()) {
        if (saved.id != m_profile.id) continue;
        if (saved.host != m_profile.host || saved.port != m_profile.port || saved.user != m_profile.user
            || saved.authentication != m_profile.authentication || saved.privateKeyPath != m_profile.privateKeyPath
            || saved.publicKeyPath != m_profile.publicKeyPath
            || saved.credentialRef != m_profile.credentialRef || saved.connectionMode != m_profile.connectionMode) return;
        const auto reference = QStringLiteral("server/%1/%2").arg(saved.id, QUuid::createUuid().toString(QUuid::WithoutBraces));
        if (!m_credentialStore->save(reference, secret)) {
            emit credentialSaveNotice(QStringLiteral("已连接；密码未记住：%1").arg(m_credentialStore->lastError()));
            return;
        }
        if (!m_repository->replaceCredentialReference(saved, reference)) {
            m_credentialStore->remove(reference); // Only the new item created by this attempt.
            emit credentialSaveNotice(QStringLiteral("已连接；密码未记住，主机配置保存失败"));
            return;
        }
        saved.credentialRef = reference;
        m_profile.credentialRef = reference;
        emit credentialReferenceChanged(saved);
        return;
    }
}

void SshSession::disconnectFromHost()
{
    cancelRemoval();
    m_resolvedHomePath.clear();
    if (m_localTool) m_localTool->store(false);
    if (m_localActive) m_localActive->store(false);
    if (m_localTransfer) m_localTransfer->store(false);
    if (m_localProcess) m_localProcess->stop();
    m_sessionLog.close();
    cancelServerTool();
    if (const auto request = std::exchange(m_serverToolRequest, 0))
        emit serverToolFinished(request, {}, QStringLiteral("连接已切换，任务已取消"));
    cancelDirectorySize();
    m_waitingForPassword = false;
    m_credentialToRemember.reset();
    const bool wasActive = m_connected || m_connecting;
    ++m_connectionAttempt;
    m_transportGeneration = 0;
    m_connecting = false;
    m_loadingCredentials = false;
    m_connected = false;
    m_metricsInFlight = false;
    ++m_metricRequestId;
    m_metricsCooldown.invalidate();
    m_metricsRetryMs = 1000;
    m_lastMetricSample.reset();
    m_pendingDirectories.clear();
    if (m_activeTransferTaskId) m_worker->cancelTransfer(m_activeTransferTaskId);
    for (auto &task : m_transferQueue) {
        if (task.state == TransferState::Queued || task.state == TransferState::Running) {
            task.state = TransferState::Canceled;
            task.message = QStringLiteral("连接已切换");
            publishTransferTask(task);
        }
    }
    m_activeTransferTaskId = 0;
    ++m_directoryGeneration;
    m_directoryRequestSerial = 0;
    if (wasActive) emit connectionChanged(false, QStringLiteral("SSH 已断开"));
    if (m_demo) return;
    if (m_workerThread.isRunning()) {
        m_worker->cancelConnection();
        emit disconnectRequested();
    }
}

void SshSession::execute(const QString &command)
{
    if (isLocal()) { sendInput(command.toUtf8() + '\n'); return; }
    if (!command.isEmpty()) m_lastTerminalInput.start();
    if (m_demo) {
        executeDemo(command);
        return;
    }
    emit executeRequested(command);
}

void SshSession::sendInput(const QByteArray &data)
{
    if (isLocal()) { if (m_connected && m_localProcess) m_localProcess->write(data); return; }
    if (!data.isEmpty()) m_lastTerminalInput.start();
    if (m_demo) {
        for (char byte : data) {
            if (byte == '\r' || byte == '\n') {
                emit rawOutputReceived(QByteArray("\r\n"));
                const auto command = QString::fromUtf8(m_demoInputBuffer);
                m_demoInputBuffer.clear();
                executeDemo(command);
                emit rawOutputReceived(QStringLiteral("%1@%2:/var/www/app# ").arg(m_profile.user, m_profile.name).toUtf8());
            } else if (byte == '\x03') {
                m_demoInputBuffer.clear();
                emit rawOutputReceived(QByteArray("^C\r\n") + QStringLiteral("%1@%2:/var/www/app# ").arg(m_profile.user, m_profile.name).toUtf8());
            } else if (byte == '\x0c') {
                const auto prompt = QStringLiteral("%1@%2:/var/www/app# ").arg(m_profile.user, m_profile.name).toUtf8();
                emit rawOutputReceived(QByteArray("\x1b[2J\x1b[H") + prompt + m_demoInputBuffer);
            } else if (byte == '\x7f' || byte == '\b') {
                if (!m_demoInputBuffer.isEmpty()) {
                    m_demoInputBuffer.chop(1);
                    emit rawOutputReceived(QByteArray("\b \b"));
                }
            } else if (static_cast<unsigned char>(byte) >= 0x20) {
                m_demoInputBuffer.append(byte);
                emit rawOutputReceived(QByteArray(1, byte));
            }
        }
        return;
    }
    emit inputRequested(data);
}

void SshSession::resizeTerminal(int columns, int rows, int pixelWidth, int pixelHeight)
{
    // Geometry often arrives before a transport exists, especially at startup.
    m_terminalColumns = qBound(10, columns, 500);
    m_terminalRows = qBound(2, rows, 500);
    if (isLocal()) { if (m_localProcess) m_localProcess->resize(columns, rows); return; }
    if (!m_demo) emit terminalResizeRequested(columns, rows, pixelWidth, pixelHeight);
}

void SshSession::requestMetrics()
{
    if (isLocal()) {
        if (!m_connected || m_metricsInFlight) return;
        m_metricsInFlight = true;
        const auto state = m_localSnapshot;
        const bool processes = !m_localProcessClock.isValid() || m_localProcessClock.elapsed() >= 5000;
        const bool disks = !m_localDiskClock.isValid() || m_localDiskClock.elapsed() >= 30000;
        if (processes) m_localProcessClock.start();
        if (disks) m_localDiskClock.start();
        postLocal([state, processes, disks](const auto &active) {
            auto result = local::metrics(active, processes, disks);
            if (*state) LinuxMetricsParser::retainSlowMetrics(result.snapshot, **state);
            return result;
        }, [this, state](const auto &result) {
            m_metricsInFlight = false;
            const auto sample = LinuxMetricsParser::calculate(result.snapshot, *state ? &**state : nullptr);
            *state = result.snapshot; m_lastMetricSample = sample; emit metricSampleReceived(sample);
        });
        return;
    }
    if (m_serverToolRequest) return;
    // Background exec uses the interactive worker: never enqueue blocking
    // samples while vi/top is active, or while the user is typing.
    if (m_terminalFullScreen || (m_lastTerminalInput.isValid() && m_lastTerminalInput.elapsed() < 1200)) return;
    if (m_metricsInFlight) return;
    if (m_metricsCooldown.isValid() && m_metricsCooldown.elapsed() < m_metricsRetryMs) return;
    if (!m_connected) {
        emit metricsCollectionFailed(QStringLiteral("SSH 会话未连接"));
        return;
    }

    m_metricsInFlight = true;
    m_metricsCooldown.start();
    const auto requestId = ++m_metricRequestId;
    if (!m_demo) {
        emit collectMetricsRequested(requestId);
        return;
    }

    const int tick = ++m_demoMetricTick;
    QTimer::singleShot(0, this, [this, requestId, tick] {
        if (requestId != m_metricRequestId || !m_demo || !m_connected) return;
        m_metricsInFlight = false;
        MetricSample sample;
        sample.capturedAt = QDateTime::currentDateTime();
        sample.cpuReady = true;
        sample.cpuPercent = 38.0 + (tick * 7 % 13);
        sample.kernelPercent = 7.2 + (tick * 3 % 4);
        sample.cpuCorePercents = {31.0 + tick, 46.0 + tick, 24.0 + tick, 39.0 + tick};
        sample.memoryTotalBytes = 16ULL * 1024 * 1024 * 1024;
        sample.memoryPercent = 66.0 + (tick * 3 % 5);
        sample.memoryUsedBytes = static_cast<quint64>(sample.memoryTotalBytes * sample.memoryPercent / 100.0);
        sample.load1 = 1.02 + static_cast<double>(tick * 9 % 35) / 100.0;
        sample.load5 = 1.08;
        sample.load15 = 0.94;
        sample.uptimeSeconds = 12ULL * 86400 + 7ULL * 3600 + 23ULL * 60;
        sample.cpuCoreCount = 4;
        sample.primaryDisk.fileSystem = QStringLiteral("/dev/vda1");
        sample.primaryDisk.mountPoint = QStringLiteral("/");
        sample.primaryDisk.totalBytes = 200ULL * 1024 * 1024 * 1024;
        sample.primaryDisk.usedBytes = 146ULL * 1024 * 1024 * 1024;
        sample.primaryDisk.availableBytes = 54ULL * 1024 * 1024 * 1024;
        sample.primaryDisk.usagePercent = m_profile.state == ServerState::Warning ? 88 : 73;
        sample.disks = {
            sample.primaryDisk,
            {QStringLiteral("tmpfs"), QStringLiteral("/run"), 2ULL * 1024 * 1024 * 1024,
                72ULL * 1024 * 1024, 1976ULL * 1024 * 1024, 4},
            {QStringLiteral("tmpfs"), QStringLiteral("/dev/shm"), 8ULL * 1024 * 1024 * 1024,
                0, 8ULL * 1024 * 1024 * 1024, 0},
        };
        sample.networkRates = {
            {QStringLiteral("lo"), 2048.0, 2048.0},
            {QStringLiteral("eth0"), 118.0 * 1024.0 + tick * 120.0, 26.0 * 1024.0 + tick * 80.0},
        };
        sample.processes = {
            {1432, QStringLiteral("root"), 23.8, 4.1, 680ULL * 1024 * 1024, QStringLiteral("noxshell-agent")},
            {986, QStringLiteral("mysql"), 12.4, 18.6, 3ULL * 1024 * 1024 * 1024, QStringLiteral("mysqld")},
            {2014, QStringLiteral("www"), 5.7, 2.3, 376ULL * 1024 * 1024, QStringLiteral("nginx")},
            {770, QStringLiteral("root"), 1.2, 0.8, 128ULL * 1024 * 1024, QStringLiteral("sshd")},
        };
        m_lastMetricSample = sample;
        emit metricSampleReceived(sample);
    });
}

void SshSession::listDirectory(const QString &path)
{
    const auto normalized = QDir::cleanPath(path.trimmed().isEmpty() ? QStringLiteral("/") : path.trimmed());
    if (m_pendingDirectories.contains(normalized)) return;
    const auto requestId = (static_cast<quint64>(m_directoryGeneration) << 32) | ++m_directoryRequestSerial;
    if (!m_connected) {
        emit directoryListingFailed(normalized, QStringLiteral("SSH 会话未连接"));
        return;
    }
    m_pendingDirectories.insert(normalized, requestId);
    if (isLocal()) {
        postLocal([normalized](const auto &active) {return local::list(normalized, active);},
            [this, normalized, requestId](const auto &result) {
                if (m_pendingDirectories.value(normalized) != requestId) return;
                m_pendingDirectories.remove(normalized);
                if (result.error.isEmpty()) emit directoryListed(normalized, result.entries);
                else emit directoryListingFailed(normalized, result.error);
            });
        return;
    }
    if (!m_demo) {
        emit listDirectoryRequested(requestId, normalized);
        return;
    }
    QTimer::singleShot(25, this, [this, requestId, normalized] {
        if (static_cast<quint32>(requestId >> 32) != m_directoryGeneration || !m_demo || !m_connected) return;
        m_pendingDirectories.remove(normalized);
        emit directoryListed(normalized, demoEntriesFor(normalized));
    });
}

quint64 SshSession::calculateDirectorySize(const QString &path)
{
    if (isLocal()) {
        if (!m_connected || m_directorySizeRequest) return 0;
        const auto request = m_directorySizeRequest = nextFileRequestId();
        postLocal([path](const auto &active) {return local::directorySize(path, active);}, [this, request, path](const auto &r) {
            if (m_directorySizeRequest != request) return;
            m_directorySizeRequest = 0; emit directorySizeCalculated(request, path, r.bytes, r.error);
        });
        return request;
    }
    if (m_serverToolRequest) {
        const auto request = nextFileRequestId();
        QTimer::singleShot(0, this, [this, request, path] {
            emit directorySizeCalculated(request, path, 0, QStringLiteral("管理任务运行中，请稍后计算目录"));
        });
        return request;
    }
    cancelDirectorySize();
    const auto request = nextFileRequestId();
    m_directorySizeRequest = request;
    m_worker->setDesiredDirectorySizeRequest(request);
    if (!m_connected) {
        QTimer::singleShot(0, this, [this, request, path] {
            if (m_directorySizeRequest != request) return;
            m_directorySizeRequest = 0;
            emit directorySizeCalculated(request, path, 0, QStringLiteral("SSH 会话未连接"));
        });
    } else if (!m_demo) {
        emit directorySizeRequested(request, path);
    } else {
        QTimer::singleShot(120, this, [this, request, path] {
            if (m_directorySizeRequest != request || !m_connected) return;
            m_directorySizeRequest = 0;
            quint64 bytes = 0;
            for (const auto &entry : demoEntriesFor(path)) if (!entry.directory) bytes += entry.size;
            emit directorySizeCalculated(request, path, bytes, {});
        });
    }
    return request;
}

void SshSession::cancelDirectorySize()
{
    m_directorySizeRequest = 0;
    if (!m_serverToolRequest) m_worker->setDesiredDirectorySizeRequest(0);
    emit directorySizeCanceled();
}

quint64 SshSession::runServerTool(const QJsonObject &options)
{
    // Never queue behind another scan, blocking metric request or transfer.
    if (!m_connected || m_demo || m_serverToolRequest || m_directorySizeRequest
        || m_metricsInFlight || m_activeTransferTaskId || !m_pendingDirectories.isEmpty()) return 0;
    const auto command = detail::serverToolCommand(options);
    if (command.isEmpty()) return 0;
    const auto request = nextFileRequestId();
    m_serverToolRequest = request;
    m_worker->setDesiredDirectorySizeRequest(request);
    if (isLocal()) {
        if (m_profile.os != QStringLiteral("linux")) {
            QTimer::singleShot(0, this, [this, request] {
                handleServerToolFinished(request, {}, QStringLiteral("此管理工具仅支持 Linux；当前本地系统为 %1。可继续使用本地终端、监控和文件管理。").arg(m_profile.os));
            });
            return request;
        }
        const auto cancel = m_localTool = std::make_shared<std::atomic_bool>(true);
        postLocal([command, cancel](const auto &) {return local::command(command, cancel);}, [this, request](const auto &r) {handleServerToolFinished(request, r.data, r.error);});
        return request;
    }
    emit serverToolRequested(request, command);
    return request;
}

quint64 SshSession::runAgentCommand(const QString &command)
{
    if (!m_connected || m_demo || m_serverToolRequest || m_directorySizeRequest
        || m_metricsInFlight || m_activeTransferTaskId || !m_pendingDirectories.isEmpty()
        || command.trimmed().isEmpty() || command.toUtf8().size() > 8192) return 0;
    const auto request = nextFileRequestId();
    m_serverToolRequest = request;
    m_agentCommandRequest = true;
    m_worker->setDesiredDirectorySizeRequest(request);
    QByteArray script = "# NOXSHELL_AGENT_COMMAND_V1\n";
    QFile helper(QStringLiteral(":/tools/agent_command.py"));
    if (!helper.open(QIODevice::ReadOnly)) {m_serverToolRequest=0;m_agentCommandRequest=false;return 0;}
    auto source=helper.readAll(); source.replace("'", "'\\''");
    script += "exec python3 -u -c '" + source + "' '" + command.toUtf8().toBase64() + "'";
    if (isLocal()) {
        const auto cancel = m_localTool = std::make_shared<std::atomic_bool>(true);
        postLocal([script, cancel](const auto &) {return local::command(script, cancel);}, [this, request](const auto &r) {handleServerToolFinished(request, r.data, r.error);});
    }
    else emit serverToolRequested(request, script);
    return request;
}

void SshSession::cancelAgentCommand()
{
    if (!m_agentCommandRequest || !m_serverToolRequest) return;
    if (m_localTool) m_localTool->store(false);
    m_worker->setDesiredDirectorySizeRequest(0);
}

void SshSession::handleServerToolFinished(quint64 request, const QByteArray &output, const QString &error)
{
    if (!request || request != m_serverToolRequest) return;
    m_serverToolRequest = 0;
    m_agentCommandRequest = false;
    emit serverToolFinished(request, output, error);
}

void SshSession::cancelServerTool(quint64 expectedRequest)
{
    if (m_localTool && m_serverToolRequest && (!expectedRequest || expectedRequest == m_serverToolRequest)) m_localTool->store(false);
    if (m_serverToolRequest && (!expectedRequest || expectedRequest == m_serverToolRequest))
        m_worker->setDesiredDirectorySizeRequest(0);
}

void SshSession::requestHomeDirectory()
{
    if (!m_connected) {
        emit homeDirectoryResolutionFailed(QStringLiteral("SSH 会话未连接"));
        return;
    }
    const auto requestId = nextFileRequestId();
    if (isLocal()) {
        const auto home = m_profile.localDirectory.isEmpty() ? QDir::homePath() : m_profile.localDirectory;
        QTimer::singleShot(0, this, [this, requestId, home] {
            if (m_connected && (requestId >> 32) == m_directoryGeneration) emit homeDirectoryResolved(home);
        });
        return;
    }
    if (!m_demo) {
        emit homeDirectoryRequested(requestId);
        return;
    }
    QTimer::singleShot(0, this, [this, requestId] {
        if (static_cast<quint32>(requestId >> 32) != m_directoryGeneration || !m_connected || !m_demo) return;
        emit homeDirectoryResolved(QStringLiteral("/var/www/app"));
    });
}

quint64 SshSession::nextFileRequestId()
{
    return (static_cast<quint64>(m_directoryGeneration) << 32) | ++m_directoryRequestSerial;
}

void SshSession::uploadFile(const QString &localPath, const QString &remotePath)
{
    if (!m_connected) {
        emit fileOperationFailed(RemoteFileOperation::Upload, remotePath, QStringLiteral("SSH 会话未连接"));
    } else {
        if (!QFileInfo(localPath).isFile()) {
            emit fileOperationFailed(RemoteFileOperation::Upload, remotePath, QStringLiteral("本地文件不存在"));
            return;
        }
        enqueueTransfer(RemoteFileOperation::Upload, localPath, remotePath);
    }
}

void SshSession::downloadFile(const QString &remotePath, const QString &localPath)
{
    if (!m_connected) {
        emit fileOperationFailed(RemoteFileOperation::Download, remotePath, QStringLiteral("SSH 会话未连接"));
    } else {
        enqueueTransfer(RemoteFileOperation::Download, localPath, remotePath);
    }
}

quint64 SshSession::readFile(const QString &remotePath, quint64 maxBytes)
{
    const auto requestId = nextFileRequestId();
    if (isLocal() && m_connected) {
        postLocal([remotePath, maxBytes](const auto &) {return local::read(remotePath, maxBytes);}, [this, requestId, remotePath](const auto &r) {
            if (r.error.isEmpty()) emit remoteFileRead(requestId, remotePath, r.data);
            else emit remoteFileReadFailed(requestId, remotePath, r.error);
        });
        return requestId;
    }
    if (!m_connected) {
        emit remoteFileReadFailed(requestId, remotePath, QStringLiteral("SSH 会话未连接"));
        return requestId;
    }
    if (!m_demo) {
        emit readFileRequested(requestId, remotePath, maxBytes);
        return requestId;
    }

    const auto entries = demoEntriesFor(QFileInfo(remotePath).path());
    const auto found = std::find_if(entries.cbegin(), entries.cend(), [&remotePath](const RemoteFileEntry &entry) {
        return entry.path == remotePath && !entry.directory;
    });
    if (found == entries.cend()) {
        emit remoteFileReadFailed(requestId, remotePath, QStringLiteral("远端文件不存在"));
        return requestId;
    }
    const auto data = m_demoFileContents.value(remotePath,
        QStringLiteral("# 玄壳演示文件\n# %1\n").arg(remotePath).toUtf8());
    if (static_cast<quint64>(data.size()) > maxBytes) {
        emit remoteFileReadFailed(requestId, remotePath, QStringLiteral("文件超过可编辑大小限制（%1 MB）").arg(maxBytes / 1024 / 1024));
        return requestId;
    }
    QTimer::singleShot(20, this, [this, requestId, remotePath, data] {
        if (static_cast<quint32>(requestId >> 32) == m_directoryGeneration && m_connected) {
            emit remoteFileRead(requestId, remotePath, data);
        }
    });
    return requestId;
}

quint64 SshSession::writeFile(const QString &remotePath, const QByteArray &data, bool overwrite)
{
    const auto requestId = nextFileRequestId();
    if (isLocal() && m_connected) {
        postLocal([remotePath, data, overwrite](const auto &) {return local::write(remotePath, data, overwrite);}, [this, requestId, remotePath](const auto &r) {
            if (r.error.isEmpty()) emit remoteFileWritten(requestId, remotePath);
            else emit remoteFileWriteFailed(requestId, remotePath, r.error);
        });
        return requestId;
    }
    if (!m_connected) {
        emit remoteFileWriteFailed(requestId, remotePath, QStringLiteral("SSH 会话未连接"));
        return requestId;
    }
    if (!m_demo) {
        emit writeFileRequested(requestId, remotePath, data, overwrite);
        return requestId;
    }

    const auto parent = QFileInfo(remotePath).path();
    auto entries = demoEntriesFor(parent);
    auto existing = std::find_if(entries.begin(), entries.end(), [&remotePath](const RemoteFileEntry &entry) {
        return entry.path == remotePath;
    });
    if (existing != entries.end() && (existing->directory || !overwrite)) {
        emit remoteFileWriteFailed(requestId, remotePath,
            existing->directory ? QStringLiteral("目标是目录") : QStringLiteral("目标名称已存在"));
        return requestId;
    }
    if (existing == entries.end()) {
        RemoteFileEntry entry;
        entry.name = QFileInfo(remotePath).fileName();
        entry.path = remotePath;
        entry.permissions = 0100644;
        entry.owner = m_profile.user.isEmpty() ? QStringLiteral("root") : m_profile.user;
        entry.group = entry.owner;
        entries.append(entry);
        existing = std::prev(entries.end());
    }
    existing->size = static_cast<quint64>(data.size());
    existing->modifiedAt = QDateTime::currentDateTime();
    m_demoFileOverrides.insert(parent, entries);
    m_demoFileContents.insert(remotePath, data);
    QTimer::singleShot(20, this, [this, requestId, remotePath] {
        if (static_cast<quint32>(requestId >> 32) == m_directoryGeneration && m_connected) {
            emit remoteFileWritten(requestId, remotePath);
        }
    });
    return requestId;
}

void SshSession::enqueueTransfer(RemoteFileOperation operation, const QString &localPath, const QString &remotePath)
{
    if (m_transferQueue.size() >= 100) {
        const auto removable = std::find_if(m_transferQueue.begin(), m_transferQueue.end(), [](const FileTransferTask &task) {
            return task.state == TransferState::Completed || task.state == TransferState::Failed || task.state == TransferState::Canceled;
        });
        if (removable != m_transferQueue.end()) m_transferQueue.erase(removable);
    }
    FileTransferTask task;
    task.id = nextFileRequestId();
    task.operation = operation;
    task.localPath = localPath;
    task.remotePath = remotePath;
    task.total = operation == RemoteFileOperation::Upload ? static_cast<quint64>(QFileInfo(localPath).size()) : 0;
    m_transferQueue.append(task);
    publishTransferTask(task);
    startNextTransfer();
}

qsizetype SshSession::transferIndex(quint64 taskId) const
{
    for (qsizetype index = 0; index < m_transferQueue.size(); ++index) {
        if (m_transferQueue.at(index).id == taskId) return index;
    }
    return -1;
}

void SshSession::startNextTransfer()
{
    if (m_activeTransferTaskId || !m_connected) return;
    auto next = std::find_if(m_transferQueue.begin(), m_transferQueue.end(), [](const FileTransferTask &task) {
        return task.state == TransferState::Queued;
    });
    if (next == m_transferQueue.end()) return;
    next->state = TransferState::Running;
    next->message = QStringLiteral("传输中");
    m_activeTransferTaskId = next->id;
    const auto task = *next;
    publishTransferTask(task);

    if (isLocal()) {
        m_localTransfer = std::make_shared<std::atomic_bool>(true);
        const auto canceled = m_localTransfer;
        const auto rate = m_transferRateLimit;
        postLocal([task, canceled, rate](const auto &active) {
            return local::copy(task.operation == RemoteFileOperation::Upload ? task.localPath : task.remotePath,
                task.operation == RemoteFileOperation::Upload ? task.remotePath : task.localPath, active, canceled, rate);
        }, [this, task](const auto &r) {
            if (m_activeTransferTaskId != task.id) return;
            if (r.error.isEmpty()) {
                const auto index = transferIndex(task.id);
                if (index >= 0) {m_transferQueue[index].total = r.bytes; m_transferQueue[index].completed = r.bytes;}
                emit fileOperationProgress(task.operation, task.remotePath, r.bytes, r.bytes);
            }
            if (r.error.isEmpty()) {emit fileOperationFinished(task.operation, task.remotePath); finishActiveTransfer(TransferState::Completed);}
            else {emit fileOperationFailed(task.operation, task.remotePath, r.error); finishActiveTransfer(r.error.startsWith(QStringLiteral("已取消")) ? TransferState::Canceled : TransferState::Failed, r.error);}
        });
        return;
    }
    if (!m_demo) {
        if (task.operation == RemoteFileOperation::Upload) emit uploadFileRequested(task.id, task.localPath, task.remotePath, m_transferRateLimit);
        else emit downloadFileRequested(task.id, task.remotePath, task.localPath, m_transferRateLimit);
        return;
    }

    QTimer::singleShot(25, this, [this, task] {
        const auto index = transferIndex(task.id);
        if (index < 0 || m_transferQueue[index].state != TransferState::Running) return;
        const quint64 total = task.operation == RemoteFileOperation::Upload
            ? static_cast<quint64>(QFileInfo(task.localPath).size())
            : static_cast<quint64>(QStringLiteral("玄壳演示下载\n远端路径：%1\n").arg(task.remotePath).toUtf8().size());
        m_transferQueue[index].completed = total / 2;
        m_transferQueue[index].total = total;
        publishTransferTask(m_transferQueue[index]);
        emit fileOperationProgress(task.operation, task.remotePath, total / 2, total);
    });
    QTimer::singleShot(70, this, [this, task] {
        const auto index = transferIndex(task.id);
        if (index < 0 || m_transferQueue[index].state != TransferState::Running) return;
        QString failure;
        quint64 total = 0;
        if (task.operation == RemoteFileOperation::Upload) {
            QFileInfo source(task.localPath);
            if (!source.isFile()) {
                failure = QStringLiteral("本地文件不存在");
            } else {
                QFile sourceFile(task.localPath);
                if (!sourceFile.open(QIODevice::ReadOnly)) {
                    failure = QStringLiteral("无法读取本地文件");
                }
                const auto parent = QFileInfo(task.remotePath).path();
                auto entries = demoEntriesFor(parent);
                entries.erase(std::remove_if(entries.begin(), entries.end(), [&task](const RemoteFileEntry &entry) {
                    return entry.path == task.remotePath;
                }), entries.end());
                RemoteFileEntry entry;
                entry.name = QFileInfo(task.remotePath).fileName();
                entry.path = task.remotePath;
                entry.size = static_cast<quint64>(source.size());
                entry.modifiedAt = QDateTime::currentDateTime();
                entry.permissions = 0100644;
                entry.owner = m_profile.user.isEmpty() ? QStringLiteral("root") : m_profile.user;
                entry.group = entry.owner;
                total = entry.size;
                entries.append(entry);
                m_demoFileOverrides.insert(parent, entries);
                if (failure.isEmpty()) m_demoFileContents.insert(task.remotePath, sourceFile.readAll());
            }
        } else {
            const auto parent = QFileInfo(task.remotePath).path();
            const auto entries = demoEntriesFor(parent);
            const auto found = std::find_if(entries.cbegin(), entries.cend(), [&task](const RemoteFileEntry &entry) {
                return entry.path == task.remotePath && !entry.directory;
            });
            if (found == entries.cend()) {
                failure = QStringLiteral("远端文件不存在");
            } else {
                QFile output(task.localPath);
                const auto content = m_demoFileContents.value(task.remotePath,
                    QStringLiteral("玄壳演示下载\n远端路径：%1\n").arg(task.remotePath).toUtf8());
                if (!output.open(QIODevice::WriteOnly | QIODevice::Truncate) || output.write(content) != content.size()) {
                    failure = QStringLiteral("无法保存本地文件：%1").arg(output.errorString());
                }
                total = content.size();
            }
        }
        if (!failure.isEmpty()) {
            emit fileOperationFailed(task.operation, task.remotePath, failure);
            finishActiveTransfer(TransferState::Failed, failure);
            return;
        }
        m_transferQueue[index].completed = total;
        m_transferQueue[index].total = total;
        publishTransferTask(m_transferQueue[index]);
        emit fileOperationProgress(task.operation, task.remotePath, total, total);
        emit fileOperationFinished(task.operation, task.remotePath);
        finishActiveTransfer(TransferState::Completed);
    });
}

void SshSession::finishActiveTransfer(TransferState state, const QString &message)
{
    const auto index = transferIndex(m_activeTransferTaskId);
    if (index >= 0) {
        auto &task = m_transferQueue[index];
        task.state = state;
        task.message = message.isEmpty()
            ? (state == TransferState::Completed ? QStringLiteral("已完成") : QStringLiteral("已取消"))
            : message;
        publishTransferTask(task);
    }
    m_activeTransferTaskId = 0;
    QTimer::singleShot(0, this, &SshSession::startNextTransfer);
}

void SshSession::cancelTransfer(quint64 taskId)
{
    if (isLocal() && taskId == m_activeTransferTaskId && m_localTransfer) {m_localTransfer->store(false); return;}
    const auto index = transferIndex(taskId);
    if (index < 0) return;
    auto &task = m_transferQueue[index];
    if (task.state == TransferState::Queued) {
        task.state = TransferState::Canceled;
        task.message = QStringLiteral("已从队列取消");
        publishTransferTask(task);
        return;
    }
    if (task.state != TransferState::Running) return;
    task.message = QStringLiteral("正在取消…");
    publishTransferTask(task);
    if (m_demo) {
        emit fileOperationFailed(task.operation, task.remotePath, QStringLiteral("已取消，可再次提交以续传"));
        finishActiveTransfer(TransferState::Canceled, QStringLiteral("已取消，可再次提交以续传"));
    } else {
        m_worker->cancelTransfer(taskId);
    }
}

void SshSession::retryTransfer(quint64 taskId)
{
    const auto index = transferIndex(taskId);
    if (index < 0) return;
    auto &task = m_transferQueue[index];
    if (task.state != TransferState::Failed && task.state != TransferState::Canceled) return;
    if (task.operation == RemoteFileOperation::Upload && !QFileInfo(task.localPath).isFile()) {
        task.message = QStringLiteral("无法重试：本地文件不存在");
        publishTransferTask(task);
        return;
    }
    task.state = TransferState::Queued;
    task.message = QStringLiteral("等待重试");
    publishTransferTask(task);
    startNextTransfer();
}

void SshSession::publishTransferTask(const FileTransferTask &task)
{
    if (m_transferPersistenceEnabled && m_repository && !m_profile.id.isEmpty()) {
        m_repository->saveTransferTask(m_profile.id, task);
    }
    emit transferTaskChanged(task);
}

void SshSession::restoreTransferQueue()
{
    if (!m_transferPersistenceEnabled || !m_repository || m_profile.id.isEmpty()) return;
    auto tasks = m_repository->loadTransferTasks(m_profile.id, 100);
    if (tasks.isEmpty()) return;
    m_repository->clearTransferTasks(m_profile.id);
    for (auto &task : tasks) {
        task.id = nextFileRequestId();
        if (task.state == TransferState::Queued || task.state == TransferState::Running) {
            task.state = TransferState::Failed;
            task.message = QStringLiteral("上次退出前未完成，可点击重试并续传");
        }
        m_transferQueue.append(task);
        publishTransferTask(task);
    }
}

void SshSession::createDirectory(const QString &path)
{
    if (isLocal()) {localMutation(RemoteFileOperation::MakeDirectory, path); return;}
    const auto requestId = nextFileRequestId();
    if (!m_connected) {
        emit fileOperationFailed(RemoteFileOperation::MakeDirectory, path, QStringLiteral("SSH 会话未连接"));
    } else if (!m_demo) {
        emit createDirectoryRequested(requestId, path);
    } else {
        const auto parent = QFileInfo(path).path();
        auto entries = demoEntriesFor(parent);
        const bool exists = std::any_of(entries.cbegin(), entries.cend(), [&path](const RemoteFileEntry &entry) { return entry.path == path; });
        if (exists) {
            emit fileOperationFailed(RemoteFileOperation::MakeDirectory, path, QStringLiteral("目标名称已存在"));
            return;
        }
        RemoteFileEntry entry;
        entry.name = QFileInfo(path).fileName();
        entry.path = path;
        entry.directory = true;
        entry.permissions = 0040755;
        entry.modifiedAt = QDateTime::currentDateTime();
        entry.owner = m_profile.user.isEmpty() ? QStringLiteral("root") : m_profile.user;
        entry.group = entry.owner;
        entries.prepend(entry);
        m_demoFileOverrides.insert(parent, entries);
        m_demoFileOverrides.insert(path, {});
        completeDemoOperation(requestId, RemoteFileOperation::MakeDirectory, path);
    }
}

void SshSession::renamePath(const QString &sourcePath, const QString &destinationPath)
{
    if (isLocal()) {localMutation(RemoteFileOperation::Rename, sourcePath, destinationPath); return;}
    const auto requestId = nextFileRequestId();
    if (!m_connected) {
        emit fileOperationFailed(RemoteFileOperation::Rename, sourcePath, QStringLiteral("SSH 会话未连接"));
    } else if (!m_demo) {
        emit renamePathRequested(requestId, sourcePath, destinationPath);
    } else {
        const auto parent = QFileInfo(sourcePath).path();
        auto entries = demoEntriesFor(parent);
        const bool destinationExists = std::any_of(entries.cbegin(), entries.cend(), [&destinationPath](const RemoteFileEntry &entry) {
            return entry.path == destinationPath;
        });
        auto source = std::find_if(entries.begin(), entries.end(), [&sourcePath](const RemoteFileEntry &entry) { return entry.path == sourcePath; });
        if (source == entries.end() || destinationExists) {
            emit fileOperationFailed(RemoteFileOperation::Rename, sourcePath,
                source == entries.end() ? QStringLiteral("源文件不存在") : QStringLiteral("目标名称已存在"));
            return;
        }
        const bool directory = source->directory;
        source->name = QFileInfo(destinationPath).fileName();
        source->path = destinationPath;
        source->modifiedAt = QDateTime::currentDateTime();
        m_demoFileOverrides.insert(parent, entries);
        if (directory) {
            auto children = demoEntriesFor(sourcePath);
            for (auto &child : children) {
                child.path = destinationPath + QLatin1Char('/') + child.name;
            }
            m_demoFileOverrides.remove(sourcePath);
            m_demoFileOverrides.insert(destinationPath, children);
        } else if (m_demoFileContents.contains(sourcePath)) {
            m_demoFileContents.insert(destinationPath, m_demoFileContents.take(sourcePath));
        }
        completeDemoOperation(requestId, RemoteFileOperation::Rename, destinationPath);
    }
}

void SshSession::removePath(const QString &path, bool directory)
{
    if (!removal::allowedPath(path) || (!m_resolvedHomePath.isEmpty() && path == m_resolvedHomePath)) {
        emit fileOperationFailed(RemoteFileOperation::Remove, path, QStringLiteral("拒绝删除：无效路径、系统目录或用户主目录"));
        return;
    }
    if (isLocal()) {
        if (!m_connected) {emit fileOperationFailed(RemoteFileOperation::Remove, path, QStringLiteral("本地连接未连接")); return;}
        const auto cancel = m_localRemoval = std::make_shared<std::atomic_bool>(true);
        const auto attempt = m_connectionAttempt;
        postLocal([=, this](const auto &active) {
            return local::remove(path, directory, active, cancel, [=, this](quint64 done, quint64 total) {
                QMetaObject::invokeMethod(this, [=, this] {
                    if (cancel->load() && m_connected && attempt == m_connectionAttempt)
                        emit fileOperationProgress(RemoteFileOperation::Remove, path, done, total);
                }, Qt::QueuedConnection);
            });
        }, [=, this](const auto &result) {
            if (result.error.isEmpty()) emit fileOperationFinished(RemoteFileOperation::Remove, path);
            else emit fileOperationFailed(RemoteFileOperation::Remove, path, result.error);
        });
        return;
    }
    const auto requestId = nextFileRequestId();
    if (!m_connected) {
        emit fileOperationFailed(RemoteFileOperation::Remove, path, QStringLiteral("SSH 会话未连接"));
    } else if (!m_demo) {
        m_worker->setDesiredRemovalRequest(requestId);
        emit removePathRequested(requestId, path, directory);
    } else {
        removal::Backend io;
        io.canceled = [] { return false; };
        io.stat = [this](const QString &name, removal::Node &node) -> QString {
            for (const auto &entry : demoEntriesFor(QFileInfo(name).path())) if (entry.path == name) {
                node.directory = entry.directory; node.link = entry.symbolicLink; return {};
            }
            return QStringLiteral("目标不存在");
        };
        io.list = [this](const QString &name, QStringList &names, int cap) -> QString {
            const auto entries = demoEntriesFor(name);
            if (entries.size() > cap) return QStringLiteral("超过删除数量限制");
            for (const auto &entry : entries) names.append(entry.name);
            return {};
        };
        io.erase = [this](const removal::Node &node) -> QString {
            const auto parent = QFileInfo(node.path).path();
            auto entries = demoEntriesFor(parent);
            entries.erase(std::remove_if(entries.begin(), entries.end(), [&](const auto &e) {return e.path == node.path;}), entries.end());
            m_demoFileOverrides.insert(parent, entries);
            m_demoFileOverrides.remove(node.path); m_demoFileContents.remove(node.path);
            return {};
        };
        const auto error = removal::run(path, directory, io);
        if (!error.isEmpty()) {emit fileOperationFailed(RemoteFileOperation::Remove, path, error); return;}
        completeDemoOperation(requestId, RemoteFileOperation::Remove, path);
    }
}

void SshSession::cancelRemoval()
{
    if (m_localRemoval) m_localRemoval->store(false);
    if (m_worker) m_worker->setDesiredRemovalRequest(0);
}

void SshSession::changePermissions(const QString &path, quint32 permissions, bool recursive, PermissionScope scope)
{
    if (isLocal()) {localMutation(RemoteFileOperation::ChangePermissions, path, {}, permissions, recursive); return;}
    const auto requestId = nextFileRequestId();
    if (!m_connected) {
        emit fileOperationFailed(RemoteFileOperation::ChangePermissions, path, QStringLiteral("SSH 会话未连接"));
        return;
    }
    if (!m_demo) {
        emit changePermissionsRequested(requestId, path, permissions & 07777U, recursive, scope);
        return;
    }

    bool found = false;
    std::function<void(const QString &, bool)> applyToPath;
    applyToPath = [this, permissions, recursive, scope, &found, &applyToPath](const QString &targetPath, bool selectedRoot) {
        const auto parent = QFileInfo(targetPath).path();
        auto siblings = demoEntriesFor(parent);
        auto target = std::find_if(siblings.begin(), siblings.end(), [&targetPath](const RemoteFileEntry &entry) {
            return entry.path == targetPath;
        });
        if (target == siblings.end()) return;
        found = true;
        const bool directory = target->directory;
        const bool apply = !recursive || scope == PermissionScope::FilesAndDirectories
            || (directory && scope == PermissionScope::DirectoriesOnly)
            || (!directory && scope == PermissionScope::FilesOnly);
        if (apply) {
            target->permissions = (target->permissions & ~07777U) | (permissions & 07777U);
            target->modifiedAt = QDateTime::currentDateTime();
            m_demoFileOverrides.insert(parent, siblings);
        }
        if (!recursive || !directory || target->symbolicLink) return;
        const auto children = demoEntriesFor(targetPath);
        for (const auto &child : children) applyToPath(child.path, false);
        Q_UNUSED(selectedRoot);
    };
    applyToPath(path, true);
    if (!found) {
        emit fileOperationFailed(RemoteFileOperation::ChangePermissions, path, QStringLiteral("目标不存在"));
        return;
    }
    completeDemoOperation(requestId, RemoteFileOperation::ChangePermissions, path);
}

void SshSession::completeDemoOperation(quint64 requestId, RemoteFileOperation operation, const QString &path)
{
    QTimer::singleShot(20, this, [this, requestId, operation, path] {
        if (static_cast<quint32>(requestId >> 32) != m_directoryGeneration || !m_connected || !m_demo) return;
        emit fileOperationFinished(operation, path);
    });
}

void SshSession::approveHostKey(bool approved)
{
    if (approved && !m_pendingFingerprint.isEmpty()) {
        if (m_repository) {
            m_repository->saveKnownHost(m_profile.host, m_profile.port, m_pendingAlgorithm, m_pendingFingerprint);
        }
    }
    emit hostKeyApprovalRequested(approved);
    m_pendingFingerprint.clear();
    m_pendingAlgorithm.clear();
}

void SshSession::connectDemo()
{
    emit connectionChanged(false, QStringLiteral("正在连接演示主机 %1…").arg(m_profile.host));
    const auto attempt = m_connectionAttempt;
    QTimer::singleShot(260, this, [this, attempt] {
        if (!m_demo || attempt != m_connectionAttempt) {
            return;
        }
        m_connected = true;
        m_connecting = false;
        emit outputReceived(QStringLiteral(
            "Last login: %1 from 10.0.8.17\n"
            "当前为本地演示会话；通过新增/编辑主机并选择“真实 SSH”可建立远端连接。\n")
                                .arg(QDateTime::currentDateTime().toString(QStringLiteral("ddd MMM dd HH:mm:ss yyyy"))));
        emit connectionChanged(true, QStringLiteral("演示 SSH 已连接 · 28 ms"));
        emit promptChanged(QStringLiteral("%1@%2:/var/www/app# ").arg(m_profile.user, m_profile.name));
    });
}

void SshSession::executeDemo(const QString &command)
{
    if (!m_connected) {
        emit outputReceived(QStringLiteral("会话未连接。\n"));
        return;
    }
    emit outputReceived(demoResponseFor(command));
}

QString SshSession::demoResponseFor(const QString &command) const
{
    const auto trimmed = command.trimmed();
    if (trimmed.isEmpty()) return {};
    if (trimmed == QStringLiteral("clear")) return QStringLiteral("__CLEAR__");
    if (trimmed == QStringLiteral("pwd")) return QStringLiteral("/var/www/app\n");
    if (trimmed == QStringLiteral("whoami")) return m_profile.user + QLatin1Char('\n');
    if (trimmed == QStringLiteral("uptime")) return QStringLiteral("10:42:03 up 18 days, 2:41, 1 user, load average: 1.26, 1.08, 0.94\n");
    if (trimmed.startsWith(QStringLiteral("df"))) return QStringLiteral("Filesystem Size Used Avail Use% Mounted on\n/dev/vda1 200G 146G 54G 73% /\n");
    if (trimmed.startsWith(QStringLiteral("systemctl status nginx"))) return QStringLiteral("● nginx.service - A high performance web server\n     Active: active (running)\n");
    if (trimmed == QStringLiteral("help")) return QStringLiteral("演示命令：pwd、whoami、uptime、df -h、systemctl status nginx、clear\n");
    return QStringLiteral("bash: %1: 演示会话未实现该命令，可输入 help\n").arg(trimmed);
}

RemoteFileEntries SshSession::demoEntriesFor(const QString &path) const
{
    if (m_demoFileOverrides.contains(path)) return m_demoFileOverrides.value(path);
    auto makeEntry = [this, &path](const QString &name, bool directory, quint64 size, int minutesAgo) {
        RemoteFileEntry entry;
        entry.name = name;
        entry.path = path == QStringLiteral("/") ? QStringLiteral("/") + name : path + QLatin1Char('/') + name;
        entry.directory = directory;
        entry.size = size;
        entry.permissions = directory ? 0040755 : 0100644;
        entry.modifiedAt = QDateTime::currentDateTime().addSecs(-minutesAgo * 60);
        entry.owner = m_profile.user.isEmpty() ? QStringLiteral("root") : m_profile.user;
        entry.group = entry.owner;
        return entry;
    };

    if (path == QStringLiteral("/")) {
        return {makeEntry(QStringLiteral("etc"), true, 0, 90),
            makeEntry(QStringLiteral("home"), true, 0, 70),
            makeEntry(QStringLiteral("var"), true, 0, 32),
            makeEntry(QStringLiteral("README.txt"), false, 2048, 24)};
    }
    if (path == QStringLiteral("/var")) {
        return {makeEntry(QStringLiteral("log"), true, 0, 12),
            makeEntry(QStringLiteral("www"), true, 0, 18),
            makeEntry(QStringLiteral("tmp"), true, 0, 5)};
    }
    if (path == QStringLiteral("/var/www")) {
        return {makeEntry(QStringLiteral("app"), true, 0, 4), makeEntry(QStringLiteral("html"), true, 0, 80)};
    }
    if (path == QStringLiteral("/var/www/app")) {
        return {makeEntry(QStringLiteral("app"), true, 0, 22),
            makeEntry(QStringLiteral("config"), true, 0, 120),
            makeEntry(QStringLiteral("storage"), true, 0, 8),
            makeEntry(QStringLiteral("vendor"), true, 0, 145),
            makeEntry(QStringLiteral(".env.production"), false, 1843, 32),
            makeEntry(QStringLiteral("deploy.sh"), false, 3174, 18),
            makeEntry(QStringLiteral("docker-compose.yml"), false, 2458, 41),
            makeEntry(QStringLiteral("README.md"), false, 6352, 320)};
    }
    // Keep the demonstration tree finite as well (current is an empty leaf).
    if (path.startsWith(QStringLiteral("/var/www/app/")) && path.count('/') == 4) {
        return {makeEntry(QStringLiteral("README.md"), false, 4096, 12),
            makeEntry(QStringLiteral("current"), true, 0, 3)};
    }
    return {};
}

} // namespace noxshell
