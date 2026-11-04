#include "Libssh2Worker.h"
#include "SafeRemoval.h"
#include "ProxyTunnel.h"
#include "DirectorySizeCommand.h"
#include "RemoteDirectoryFallback.h"

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QRegularExpression>
#include <QTimer>
#include <QThread>

#include <libssh2.h>
#include <libssh2_sftp.h>

#include <array>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <utility>

#ifdef Q_OS_WIN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace noxshell {

namespace {
constexpr int kConnectTimeoutMs = 8000;
constexpr int kTcpConnectTimeoutMs = 30000;
constexpr int kHandshakeTimeoutMs = 15000;
constexpr int kMetricsTimeoutMs = 3500;

// libssh2 的 keyboard-interactive 回调没有用户数据参数。每个 SSH worker
// 运行在自己的线程中，因此用 thread_local 保存本次认证输入，既能支持
// 多会话并发，也不会让一个主机的凭据进入另一个主机的回调。
thread_local QByteArray g_keyboardInteractiveUser;
thread_local QByteArray g_keyboardInteractivePassword;

LIBSSH2_USERAUTH_KBDINT_RESPONSE_FUNC(keyboardInteractiveResponse)
{
    Q_UNUSED(name);
    Q_UNUSED(name_len);
    Q_UNUSED(instruction);
    Q_UNUSED(instruction_len);
    Q_UNUSED(abstract);

    for (int index = 0; index < num_prompts; ++index) {
        const auto prompt = prompts && prompts[index].text
            ? QByteArray(reinterpret_cast<const char *>(prompts[index].text),
                  static_cast<qsizetype>(prompts[index].length)).toLower()
            : QByteArray{};
        const bool asksForUser = prompts && prompts[index].echo != 0
            && (prompt.contains("user") || prompt.contains("login")
                || prompt.contains(QStringLiteral("用户").toUtf8())
                || prompt.contains(QStringLiteral("账号").toUtf8())
                || prompt.contains(QStringLiteral("账户").toUtf8()));
        const auto &value = asksForUser ? g_keyboardInteractiveUser : g_keyboardInteractivePassword;
        auto *text = static_cast<char *>(std::malloc(static_cast<size_t>(value.size()) + 1));
        if (!text) {
            responses[index].text = nullptr;
            responses[index].length = 0;
            continue;
        }
        if (!value.isEmpty()) std::memcpy(text, value.constData(), static_cast<size_t>(value.size()));
        text[value.size()] = '\0';
        responses[index].text = text;
        responses[index].length = static_cast<unsigned int>(value.size());
    }
}

QString nativePath(const QString &path)
{
    if (path.startsWith(QStringLiteral("~/"))) {
        return QDir::home().filePath(path.mid(2));
    }
    return path;
}

QString checkRegularRemotePath(LIBSSH2_SFTP *sftp, const QByteArray &path,
    LIBSSH2_SFTP_ATTRIBUTES &attributes, bool &exists)
{
    exists = libssh2_sftp_lstat(sftp, path.constData(), &attributes) == 0;
    if (!exists) return libssh2_sftp_last_error(sftp) == LIBSSH2_FX_NO_SUCH_FILE ? QString{}
        : QStringLiteral("无法检查远端文件属性（SFTP %1），未替换原文件").arg(libssh2_sftp_last_error(sftp));
    if (!(attributes.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS) || !LIBSSH2_SFTP_S_ISREG(attributes.permissions))
        return QStringLiteral("目标或临时路径不是可确认的普通文件，不覆盖目录、链接或特殊文件");
    return {};
}

QString preserveReplacementMetadata(LIBSSH2_SFTP *sftp, LIBSSH2_SFTP_HANDLE *temporary, const QByteArray &destination)
{
    LIBSSH2_SFTP_ATTRIBUTES original{}, staged{}; bool exists = false;
    auto failure = checkRegularRemotePath(sftp, destination, original, exists);
    if (!failure.isEmpty() || !exists) return failure;
    constexpr auto required = LIBSSH2_SFTP_ATTR_UIDGID | LIBSSH2_SFTP_ATTR_PERMISSIONS;
    if ((original.flags & required) != required || libssh2_sftp_fstat(temporary, &staged) != 0
        || (staged.flags & required) != required)
        return QStringLiteral("无法完整读取权限及用户/用户组，未替换原文件");
    const bool ownerChanged = staged.uid != original.uid || staged.gid != original.gid;
    if (ownerChanged) {
        LIBSSH2_SFTP_ATTRIBUTES owner{}; owner.flags = LIBSSH2_SFTP_ATTR_UIDGID;
        owner.uid = original.uid; owner.gid = original.gid;
        if (libssh2_sftp_fstat_ex(temporary, &owner, 1) != 0)
            return QStringLiteral("无法保留目标原用户/用户组（SFTP %1），未替换原文件").arg(libssh2_sftp_last_error(sftp));
    }
    // chown may clear setuid/setgid, so restore mode after ownership, before rename.
    if (ownerChanged || (staged.permissions & 07777U) != (original.permissions & 07777U)) {
        LIBSSH2_SFTP_ATTRIBUTES mode{}; mode.flags = LIBSSH2_SFTP_ATTR_PERMISSIONS;
        mode.permissions = original.permissions & 07777U;
        if (libssh2_sftp_fstat_ex(temporary, &mode, 1) != 0)
            return QStringLiteral("无法保留目标原权限（SFTP %1），未替换原文件").arg(libssh2_sftp_last_error(sftp));
    }
    LIBSSH2_SFTP_ATTRIBUTES verified{};
    if (libssh2_sftp_fstat(temporary, &verified) != 0 || (verified.flags & required) != required
        || verified.uid != original.uid || verified.gid != original.gid
        || (verified.permissions & 07777U) != (original.permissions & 07777U))
        return QStringLiteral("目标权限或用户/用户组保留校验失败，未替换原文件");
    return {};
}

QString commitRemoteTemporaryFile(LIBSSH2_SFTP *sftp, const QByteArray &temporary,
    const QByteArray &destination, bool overwrite)
{
    if (!overwrite) {
        if (libssh2_sftp_rename_ex(sftp, temporary.constData(), temporary.size(),
                destination.constData(), destination.size(), 0) == 0) {
            return {};
        }
        return QStringLiteral("提交远端文件失败（SFTP %1）").arg(libssh2_sftp_last_error(sftp));
    }

    // OpenSSH 的 posix-rename 扩展能在目标存在时提供真正的原子替换，
    // 也是旧版 SFTP v3 服务器上最可靠的覆盖方式。
    if (libssh2_sftp_posix_rename_ex(sftp, temporary.constData(), temporary.size(),
            destination.constData(), destination.size()) == 0) {
        return {};
    }
    const auto posixError = libssh2_sftp_last_error(sftp);

    if (libssh2_sftp_rename_ex(sftp, temporary.constData(), temporary.size(),
            destination.constData(), destination.size(), LIBSSH2_SFTP_RENAME_OVERWRITE) == 0) {
        return {};
    }
    const auto overwriteError = libssh2_sftp_last_error(sftp);

    LIBSSH2_SFTP_ATTRIBUTES attributes{};
    const bool destinationExists = libssh2_sftp_lstat(sftp, destination.constData(), &attributes) == 0;
    if (!destinationExists) {
        if (libssh2_sftp_rename_ex(sftp, temporary.constData(), temporary.size(),
                destination.constData(), destination.size(), 0) == 0) {
            return {};
        }
        return QStringLiteral("提交远端文件失败（POSIX SFTP %1，覆盖 SFTP %2，普通 SFTP %3）")
            .arg(posixError).arg(overwriteError).arg(libssh2_sftp_last_error(sftp));
    }

    // 极旧的 SFTP 服务端既没有 posix-rename，也拒绝 RENAME_OVERWRITE。
    // 先保留旧文件，再提交新文件；若提交失败则立刻回滚旧文件。
    const auto backup = temporary + QByteArrayLiteral(".backup");
    libssh2_sftp_unlink_ex(sftp, backup.constData(), backup.size());
    if (libssh2_sftp_rename_ex(sftp, destination.constData(), destination.size(),
            backup.constData(), backup.size(), 0) != 0) {
        return QStringLiteral("提交远端文件失败：服务器不支持覆盖重命名，且无法备份原文件（SFTP %1；POSIX %2，覆盖 %3）")
            .arg(libssh2_sftp_last_error(sftp)).arg(posixError).arg(overwriteError);
    }

    if (libssh2_sftp_rename_ex(sftp, temporary.constData(), temporary.size(),
            destination.constData(), destination.size(), 0) == 0) {
        libssh2_sftp_unlink_ex(sftp, backup.constData(), backup.size());
        return {};
    }

    const auto commitError = libssh2_sftp_last_error(sftp);
    const bool rolledBack = libssh2_sftp_rename_ex(sftp, backup.constData(), backup.size(),
        destination.constData(), destination.size(), 0) == 0;
    return rolledBack
        ? QStringLiteral("提交远端文件失败（SFTP %1），原文件已自动恢复").arg(commitError)
        : QStringLiteral("提交远端文件失败（SFTP %1），且原文件回滚失败（SFTP %2）；备份保留为 %3")
              .arg(commitError).arg(libssh2_sftp_last_error(sftp)).arg(QString::fromUtf8(backup));
}
} // namespace

Libssh2Worker::Libssh2Worker(QObject *parent, int authenticationTimeoutMs, int inputStallTimeoutMs)
    : QObject(parent)
    , m_readTimer(new QTimer(this))
    , m_authenticationTimeoutMs(qMax(1, authenticationTimeoutMs))
    , m_inputStallTimeoutMs(qMax(1, inputStallTimeoutMs))
{
    static const bool initialized = [] { return libssh2_init(0) == 0; }();
    Q_UNUSED(initialized);
    // Keep interactive output cadence predictable while background SSH
    // channels are active. Startup gets an additional eager drain below.
    m_readTimer->setTimerType(Qt::PreciseTimer);
    m_readTimer->setInterval(16);
    connect(m_readTimer, &QTimer::timeout, this, &Libssh2Worker::drainChannel);
    m_sizeTimer = new QTimer(this);
    m_sizeTimer->setInterval(40);
    connect(m_sizeTimer, &QTimer::timeout, this, &Libssh2Worker::advanceDirectorySize);
}

Libssh2Worker::~Libssh2Worker()
{
    cleanup();
}

void Libssh2Worker::cancelConnection()
{
    ++m_connectionGeneration;
}

quint64 Libssh2Worker::connectionGeneration() const
{
    return m_connectionGeneration.load();
}

bool Libssh2Worker::connectionCanceled() const
{
    return m_activeConnectionGeneration != connectionGeneration();
}

int Libssh2Worker::runConnectionOperation(const std::function<int()> &operation, int timeoutMs)
{
    m_connectionFailure.clear();
    QElapsedTimer elapsed;
    elapsed.start();
    for (;;) {
        if (connectionCanceled()) {
            m_connectionFailure = QStringLiteral("连接已取消");
            return LIBSSH2_ERROR_SOCKET_DISCONNECT;
        }
        const int result = operation();
        if (result != LIBSSH2_ERROR_EAGAIN) return result;
        const auto remaining = timeoutMs - elapsed.elapsed();
        if (remaining <= 0) {
            m_connectionFailure = QStringLiteral("等待服务端响应超时（%1 秒），已终止本次连接；尚不能据此判断密码是否正确")
                                      .arg(timeoutMs / 1000.0, 0, 'g', 4);
            return LIBSSH2_ERROR_TIMEOUT;
        }
        // Resume the SAME libssh2 operation after EAGAIN. Switching auth methods
        // on a timeout can consume the previous request's late reply as its own.
        waitForSocket(static_cast<int>(qMin<qint64>(100, remaining)));
    }
}

QString Libssh2Worker::connectionOperationError() const
{
    return m_connectionFailure.isEmpty() ? lastSessionError() : m_connectionFailure;
}

void Libssh2Worker::connectTo(const ServerProfile &profile, quint64 requestGeneration)
{
    cleanup();
    m_activeConnectionGeneration = requestGeneration ? requestGeneration : connectionGeneration();
    if (connectionCanceled()) return;
    m_connectionFailure.clear();
    m_readTimer->setParent(this);
    m_profile = profile;
    m_metricsClock.start();
    m_metricsPolicy = {};
    reportConnectionState(false, QStringLiteral("TCP 连接 %1:%2…").arg(profile.host).arg(profile.port));

    QString socketError;
    const bool proxied = profile.transportProxy.type() != QNetworkProxy::NoProxy;
    if (!connectSocket(proxied ? profile.transportProxy.hostName() : profile.host,
            proxied ? profile.transportProxy.port() : profile.port, kTcpConnectTimeoutMs, socketError)) {
        fail(QStringLiteral("TCP"), socketError);
        return;
    }

    if (proxied && !negotiateProxyTunnel(m_socketDescriptor, profile.transportProxy, profile.host, profile.port,
            kTcpConnectTimeoutMs, [this]{return connectionCanceled();}, socketError)) {
        m_profile.transportProxy.setPassword({});
        fail(QStringLiteral("代理"), socketError); return;
    }
    m_profile.transportProxy.setPassword({});

    m_session = libssh2_session_init();
    if (!m_session) {
        fail(QStringLiteral("SSH 初始化"), QStringLiteral("libssh2_session_init 失败"));
        return;
    }
    libssh2_session_set_blocking(m_session, 0);
    libssh2_session_set_timeout(m_session, kConnectTimeoutMs);
    reportConnectionState(false, QStringLiteral("正在进行 SSH 握手…"));
    const auto handshakeResult = runConnectionOperation([this] {
        return libssh2_session_handshake(m_session, static_cast<libssh2_socket_t>(m_socketDescriptor));
    }, kHandshakeTimeoutMs);
    if (handshakeResult != 0) {
        fail(QStringLiteral("SSH 握手"), connectionOperationError());
        return;
    }

    const char *hostKey = nullptr;
    size_t hostKeyLength = 0;
    int hostKeyType = 0;
    hostKey = libssh2_session_hostkey(m_session, &hostKeyLength, &hostKeyType);
    Q_UNUSED(hostKeyType);
    if (!hostKey || hostKeyLength == 0) {
        fail(QStringLiteral("主机身份"), QStringLiteral("服务端未提供主机公钥"));
        return;
    }
    const auto hash = QCryptographicHash::hash(QByteArray(hostKey, static_cast<qsizetype>(hostKeyLength)), QCryptographicHash::Sha256);
    m_fingerprint = QStringLiteral("SHA256:") + QString::fromLatin1(hash.toBase64(QByteArray::OmitTrailingEquals));

    const auto expected = normalizeFingerprint(profile.expectedFingerprint);
    if (expected.isEmpty()) {
        m_waitingForHostKey = true;
        reportConnectionState(false, QStringLiteral("等待确认主机指纹"));
        emit hostKeyVerificationRequired(m_fingerprint, hostKeyAlgorithm());
        return;
    }
    if (expected != normalizeFingerprint(m_fingerprint)) {
        fail(QStringLiteral("主机指纹"), QStringLiteral("指纹不匹配，连接已阻断。期望 %1，实际 %2").arg(profile.expectedFingerprint, m_fingerprint));
        return;
    }
    continueAuthentication();
}

void Libssh2Worker::approveHostKey(bool approved)
{
    if (!m_waitingForHostKey || !m_session) {
        return;
    }
    m_waitingForHostKey = false;
    if (!approved) {
        fail(QStringLiteral("主机指纹"), QStringLiteral("用户拒绝了未知主机指纹"));
        return;
    }
    continueAuthentication();
}

void Libssh2Worker::continueAuthentication()
{
    reportConnectionState(false, QStringLiteral("正在查询 %1@%2 的认证方式（最多等待 %3 秒）…")
        .arg(m_profile.user, m_profile.host).arg(m_authenticationTimeoutMs / 1000));
    QStringList advertisedMethods;
    if (!advertisedAuthenticationMethods(advertisedMethods)) {
        fail(QStringLiteral("SSH 认证方式协商"), connectionOperationError());
        return;
    }
    QStringList attemptedMethods;
    QStringList methodFailures;
    QString localFailure;
    bool authenticated = libssh2_userauth_authenticated(m_session) != 0;
    int authenticationResult = 0;
    auto attempt = [&](const QString &name, const std::function<int()> &authenticate) {
        attemptedMethods.append(name);
        reportConnectionState(false, QStringLiteral("正在使用 %1 认证 %2@%3…").arg(name, m_profile.user, m_profile.host));
        const int result = authenticate();
        authenticationResult = result;
        authenticated = result == 0;
        if (!authenticated) methodFailures.append(name + QStringLiteral("：") + connectionOperationError());
        return result;
    };
    if (!authenticated) switch (m_profile.authentication) {
    case AuthenticationMethod::Password: {
        if (m_profile.password.isEmpty()) {
            localFailure = QStringLiteral("密码为空，请重新输入或检查系统凭据库");
            break;
        }
        int passwordResult = LIBSSH2_ERROR_AUTHENTICATION_FAILED;
        if (advertisedMethods.contains(QStringLiteral("password"))) {
            passwordResult = attempt(QStringLiteral("password"), [this] { return authenticatePassword(); });
        }
        // A timeout/transport failure is NOT an authentication rejection. Do not
        // send another request on that session or discard the original error.
        if (!authenticated && passwordResult == LIBSSH2_ERROR_AUTHENTICATION_FAILED
            && advertisedMethods.contains(QStringLiteral("keyboard-interactive"))) {
            attempt(QStringLiteral("keyboard-interactive"), [this] { return authenticateKeyboardInteractive(); });
        }
        if (!authenticated && attemptedMethods.isEmpty()) {
            localFailure = QStringLiteral("当前选择的是密码认证，但服务端没有开放 password 或 keyboard-interactive");
        }
        break;
    }
    case AuthenticationMethod::PrivateKey:
        attempt(QStringLiteral("publickey"), [this] { return authenticatePrivateKey(); });
        break;
    case AuthenticationMethod::SshAgent:
        attempt(QStringLiteral("publickey/agent"), [this] { return authenticateAgent(); });
        break;
    }
    if (!authenticated) {
        QString detail = localFailure.isEmpty() ? methodFailures.join(QStringLiteral("；")) : localFailure;
        if (!advertisedMethods.isEmpty()) {
            detail += QStringLiteral("；服务端允许：%1").arg(advertisedMethods.join(QStringLiteral("、")));
        }
        if (!attemptedMethods.isEmpty()) {
            detail += QStringLiteral("；客户端已尝试：%1").arg(attemptedMethods.join(QStringLiteral("、")));
        }
        const bool passwordRejected = m_profile.authentication == AuthenticationMethod::Password
            && authenticationResult == LIBSSH2_ERROR_AUTHENTICATION_FAILED;
        const auto generation = m_activeConnectionGeneration;
        fail(QStringLiteral("SSH 认证"), detail);
        // Notify only after the transport has closed. No implicit retry, and
        // never reinterpret timeout, host-key failure or unsupported auth as a
        // bad password. The user decides whether to supply another credential.
        if (passwordRejected && !connectionCanceled()) emit passwordAuthenticationRejected(generation);
        return;
    }
    m_profile.password.clear();
    m_profile.keyPassphrase.clear();
    m_profile.transportProxy.setPassword({});
    if (!openShell()) {
        fail(QStringLiteral("PTY/Shell"), connectionOperationError());
        return;
    }
    if (connectionCanceled()) {
        cleanup();
        return;
    }
    m_connected = true;
    m_readTimer->start();
    // The server usually sends its login banner and first prompt immediately
    // after the shell opens. Read that small burst before announcing the
    // connection so UI-triggered metrics/SFTP jobs cannot overtake it.
    for (int attempt = 0; attempt < 4 && m_connected; ++attempt) {
        if (drainChannel()) break;
        waitForSocket(15);
    }
    if (!m_connected) return;
    reportConnectionState(true, QStringLiteral("SSH 已连接 · %1 · %2").arg(hostKeyAlgorithm(), m_fingerprint));
    emit promptChanged(QStringLiteral("%1@%2:~$ ").arg(m_profile.user, m_profile.name));
}

int Libssh2Worker::authenticatePassword()
{
    const auto user = m_profile.user.toUtf8();
    const auto password = m_profile.password.toUtf8();
    if (password.isEmpty()) {
        return LIBSSH2_ERROR_AUTHENTICATION_FAILED;
    }
    return runConnectionOperation([&] {
        return libssh2_userauth_password_ex(m_session, user.constData(), static_cast<unsigned int>(user.size()),
            password.constData(), static_cast<unsigned int>(password.size()), nullptr);
    }, m_authenticationTimeoutMs);
}

int Libssh2Worker::authenticateKeyboardInteractive()
{
    const auto user = m_profile.user.toUtf8();
    const auto password = m_profile.password.toUtf8();
    if (password.isEmpty()) return LIBSSH2_ERROR_AUTHENTICATION_FAILED;

    g_keyboardInteractiveUser = user;
    g_keyboardInteractivePassword = password;
    const auto result = runConnectionOperation([&] {
        return libssh2_userauth_keyboard_interactive_ex(m_session,
            user.constData(), static_cast<unsigned int>(user.size()), keyboardInteractiveResponse);
    }, m_authenticationTimeoutMs);
    g_keyboardInteractivePassword.fill('\0');
    g_keyboardInteractivePassword.clear();
    g_keyboardInteractiveUser.clear();
    return result;
}

bool Libssh2Worker::advertisedAuthenticationMethods(QStringList &methods)
{
    methods.clear();
    if (!m_session) return false;
    const auto user = m_profile.user.toUtf8();
    const char *offered = nullptr;
    const int result = runConnectionOperation([&] {
        offered = libssh2_userauth_list(m_session, user.constData(), static_cast<unsigned int>(user.size()));
        if (offered || libssh2_userauth_authenticated(m_session)) return 0;
        const int error = libssh2_session_last_errno(m_session);
        return error != 0 ? error : LIBSSH2_ERROR_PROTO;
    }, m_authenticationTimeoutMs);
    if (result != 0) return false;
    if (offered) {
        methods = QString::fromLatin1(offered).split(QLatin1Char(','), Qt::SkipEmptyParts);
        for (auto &method : methods) method = method.trimmed().toLower();
        methods.removeDuplicates();
    }
    return true;
}

int Libssh2Worker::authenticatePrivateKey()
{
    const auto user = m_profile.user.toUtf8();
    const auto publicKey = nativePath(m_profile.publicKeyPath).toUtf8();
    const auto privateKey = nativePath(m_profile.privateKeyPath).toUtf8();
    const auto passphrase = m_profile.keyPassphrase.toUtf8();
    if (privateKey.isEmpty()) {
        m_connectionFailure = QStringLiteral("未指定私钥文件");
        return LIBSSH2_ERROR_FILE;
    }
    return runConnectionOperation([&] { return libssh2_userauth_publickey_fromfile_ex(
               m_session,
               user.constData(), static_cast<unsigned int>(user.size()),
               publicKey.isEmpty() ? nullptr : publicKey.constData(), privateKey.constData(),
               passphrase.isEmpty() ? nullptr : passphrase.constData()); }, m_authenticationTimeoutMs);
}

int Libssh2Worker::authenticateAgent()
{
    LIBSSH2_AGENT *agent = libssh2_agent_init(m_session);
    if (!agent) return libssh2_session_last_errno(m_session);
    const auto user = m_profile.user.toUtf8();
    int result = libssh2_agent_connect(agent);
    if (result == 0) result = libssh2_agent_list_identities(agent);
    if (result == 0) {
        result = LIBSSH2_ERROR_AUTHENTICATION_FAILED;
        m_connectionFailure = QStringLiteral("SSH Agent 中没有可用的身份");
        struct libssh2_agent_publickey *identity = nullptr;
        struct libssh2_agent_publickey *previous = nullptr;
        while (libssh2_agent_get_identity(agent, &identity, previous) == 0) {
            result = runConnectionOperation([&] { return libssh2_agent_userauth(agent, user.constData(), identity); }, m_authenticationTimeoutMs);
            if (result == 0 || (result != LIBSSH2_ERROR_AUTHENTICATION_FAILED && result != LIBSSH2_ERROR_PUBLICKEY_UNVERIFIED)) break;
            previous = identity;
        }
    }
    libssh2_agent_disconnect(agent);
    libssh2_agent_free(agent);
    return result;
}

bool Libssh2Worker::openShell()
{
    if (runConnectionOperation([this] {
            m_channel = libssh2_channel_open_session(m_session);
            return m_channel ? 0 : libssh2_session_last_errno(m_session);
        }, kHandshakeTimeoutMs) != 0 || !m_channel) return false;
    if (runConnectionOperation([this] {
            return libssh2_channel_request_pty_ex(m_channel, "xterm-256color", 14, nullptr, 0, 120, 36, 0, 0);
        }, kHandshakeTimeoutMs) != 0) return false;
    const QStringList shells{QStringLiteral("bash"),QStringLiteral("zsh"),QStringLiteral("sh"),QStringLiteral("fish")};
    const QByteArray command = shells.contains(m_profile.remoteShell) ? ("exec " + m_profile.remoteShell + " -l").toUtf8() : QByteArray{};
    if (runConnectionOperation([this,&command] { return command.isEmpty() ? libssh2_channel_shell(m_channel)
            : libssh2_channel_exec(m_channel,command.constData()); }, kHandshakeTimeoutMs) != 0) return false;
    return true;
}

void Libssh2Worker::execute(const QString &command)
{
    auto payload = command.toUtf8();
    payload.append('\n');
    sendInput(payload);
}

void Libssh2Worker::sendInput(const QByteArray &data)
{
    if (!m_connected || !m_channel) {
        emit outputReceived(QStringLiteral("会话未连接。\n"));
        return;
    }
    qsizetype offset = 0;
    while (offset < data.size()) {
        // Keep the exact buffer and length across EAGAIN retries. A blocked
        // remote receive window must not leave this worker stuck indefinitely.
        const auto length = static_cast<size_t>(qMin<qsizetype>(32768, data.size() - offset));
        const auto written = runConnectionOperation([&] {
            const auto result = libssh2_channel_write(m_channel, data.constData() + offset, length);
            return result == 0 ? LIBSSH2_ERROR_EAGAIN : static_cast<int>(result);
        }, m_inputStallTimeoutMs);
        if (written < 0) {
            const auto detail = written == LIBSSH2_ERROR_TIMEOUT
                ? QStringLiteral("服务端持续未接收输入，已断开会话；部分内容可能已送达，请重连后核对，不会自动重发")
                : connectionOperationError();
            // Do not reuse a session with an unfinished packet or silently
            // replay a partially delivered command after reconnecting.
            fail(QStringLiteral("终端输入发送"), detail);
            return;
        }
        offset += written;
    }
}

void Libssh2Worker::resizePty(int columns, int rows, int pixelWidth, int pixelHeight)
{
    if (!m_connected || !m_channel) return;
    const int result = runConnectionOperation([&] {
        return libssh2_channel_request_pty_size_ex(m_channel, qMax(2, columns), qMax(2, rows),
            qMax(0, pixelWidth), qMax(0, pixelHeight));
    }, m_inputStallTimeoutMs);
    if (result != 0) {
        fail(QStringLiteral("终端尺寸更新"), result == LIBSSH2_ERROR_TIMEOUT
            ? QStringLiteral("服务端响应超时，已断开会话") : connectionOperationError());
    }
}

void Libssh2Worker::collectMetrics(quint64 requestId)
{
    if (deferDuringSizeChannelSetup([=, this] { collectMetrics(requestId); })) return;
    if (!m_connected || !m_session) {
        emit metricsCollectionFailed(requestId, QStringLiteral("SSH 会话未连接"));
        return;
    }

    // Flush already-arrived interactive output before temporarily borrowing
    // the SSH session for a blocking background channel.
    drainChannel();
    if (!m_connected || !m_session) {
        emit metricsCollectionFailed(requestId, QStringLiteral("SSH 会话已断开"));
        return;
    }
    m_readTimer->stop();
    libssh2_session_set_blocking(m_session, 1);
    libssh2_session_set_timeout(m_session, kMetricsTimeoutMs);

    const auto command = m_metricsPolicy.command(m_metricsClock.elapsed());
    QElapsedTimer collectionTime;
    collectionTime.start();
    LIBSSH2_CHANNEL *metricsChannel = libssh2_channel_open_session(m_session);
    QByteArray output;
    QByteArray errorOutput;
    QString failure;

    if (!metricsChannel) {
        failure = QStringLiteral("无法打开指标采集通道：%1").arg(lastSessionError());
    } else if (libssh2_channel_exec(metricsChannel, command.constData()) != 0) {
        failure = QStringLiteral("无法执行指标采集命令：%1").arg(lastSessionError());
    } else {
        std::array<char, 8192> buffer{};
        auto readStream = [&](int stream, QByteArray &target) {
            for (;;) {
                if (!failure.isEmpty()) break;
                if (connectionCanceled() || collectionTime.elapsed() >= kMetricsTimeoutMs) {
                    failure = QStringLiteral("指标采集已取消或超时");
                    break;
                }
                libssh2_session_set_timeout(m_session, qMax<qint64>(1, kMetricsTimeoutMs - collectionTime.elapsed()));
                const auto received = libssh2_channel_read_ex(metricsChannel, stream, buffer.data(), buffer.size());
                if (received > 0) {
                    if (output.size() + errorOutput.size() + received > 512 * 1024) {
                        failure = QStringLiteral("指标数据超出 512 KiB 安全上限，已停止本次采集");
                        break;
                    }
                    target.append(buffer.data(), static_cast<qsizetype>(received));
                    continue;
                }
                if (received < 0 && received != LIBSSH2_ERROR_EAGAIN) {
                    failure = QStringLiteral("读取指标数据失败：%1").arg(lastSessionError());
                }
                break;
            }
        };
        readStream(0, output);
        readStream(1, errorOutput);
    }

    if (metricsChannel) {
        libssh2_channel_send_eof(metricsChannel);
        libssh2_channel_close(metricsChannel);
        libssh2_channel_free(metricsChannel);
    }
    libssh2_session_set_timeout(m_session, kConnectTimeoutMs);
    libssh2_session_set_blocking(m_session, 0);
    if (m_connected) {
        drainChannel();
        if (m_connected) m_readTimer->start();
    }

    if (!failure.isEmpty()) {
        m_metricsPolicy = {};
        emit metricsCollectionFailed(requestId, failure);
        return;
    }
    if (output.isEmpty()) {
        m_metricsPolicy = {};
        const auto detail = QString::fromUtf8(errorOutput).trimmed();
        emit metricsCollectionFailed(requestId, detail.isEmpty() ? QStringLiteral("远端未返回指标数据") : detail);
        return;
    }
    emit metricsPayloadReceived(requestId, output);
}

bool Libssh2Worker::runRemoteCommand(const QByteArray &command, QByteArray &output,
    QByteArray &errorOutput, QString &failure, const QString &description)
{
    output.clear();
    errorOutput.clear();
    auto *channel = libssh2_channel_open_session(m_session);
    if (!channel) {
        failure = QStringLiteral("无法打开%1通道：%2").arg(description, lastSessionError());
        return false;
    }
    if (libssh2_channel_exec(channel, command.constData()) != 0) {
        failure = QStringLiteral("无法执行%1：%2").arg(description, lastSessionError());
    } else {
        std::array<char, 8192> buffer{};
        auto readStream = [&](int stream, QByteArray &target) {
            for (;;) {
                const auto received = libssh2_channel_read_ex(channel, stream, buffer.data(), buffer.size());
                if (received > 0) {
                    target.append(buffer.data(), static_cast<qsizetype>(received));
                    continue;
                }
                if (received < 0 && received != LIBSSH2_ERROR_EAGAIN) {
                    failure = QStringLiteral("读取%1结果失败：%2").arg(description, lastSessionError());
                }
                break;
            }
        };
        readStream(0, output);
        readStream(1, errorOutput);
    }

    libssh2_channel_send_eof(channel);
    libssh2_channel_close(channel);
    const int exitStatus = libssh2_channel_get_exit_status(channel);
    libssh2_channel_free(channel);
    if (failure.isEmpty() && exitStatus != 0) {
        const auto detail = QString::fromUtf8(errorOutput).trimmed();
        failure = detail.isEmpty()
            ? QStringLiteral("%1退出状态为 %2").arg(description).arg(exitStatus)
            : detail;
    }
    return failure.isEmpty();
}

void Libssh2Worker::listDirectory(quint64 requestId, const QString &path)
{
    if (deferDuringSizeChannelSetup([=, this] { listDirectory(requestId, path); })) return;
    if (!m_connected || !m_session) {
        emit directoryListingFailed(requestId, path, QStringLiteral("SSH 会话未连接"));
        return;
    }

    drainChannel();
    if (!m_connected || !m_session) {
        emit directoryListingFailed(requestId, path, QStringLiteral("SSH 会话已断开"));
        return;
    }
    m_readTimer->stop();
    libssh2_session_set_blocking(m_session, 1);
    libssh2_session_set_timeout(m_session, kConnectTimeoutMs);

    LIBSSH2_SFTP *sftp = nullptr;
    LIBSSH2_SFTP_HANDLE *directory = nullptr;
    QString failure;
    RemoteFileEntries entries;
    const auto encodedPath = path.toUtf8();

    if (m_directoryShellFallback) {
        failure = QStringLiteral("已启用 SSH 目录兼容模式");
    } else {
        sftp = libssh2_sftp_init(m_session);
    }
    if (!m_directoryShellFallback && !sftp) {
        failure = QStringLiteral("无法初始化 SFTP：%1").arg(lastSessionError());
    } else if (sftp) {
        directory = libssh2_sftp_opendir(sftp, encodedPath.constData());
        if (!directory) {
            failure = QStringLiteral("无法打开目录 %1（SFTP %2）").arg(path).arg(libssh2_sftp_last_error(sftp));
        }
    }

    if (directory) {
        std::array<char, 4096> nameBuffer{};
        std::array<char, 8192> longEntryBuffer{};
        for (;;) {
            longEntryBuffer.fill('\0');
            LIBSSH2_SFTP_ATTRIBUTES attributes{};
            const auto received = libssh2_sftp_readdir_ex(
                directory,
                nameBuffer.data(), nameBuffer.size(),
                longEntryBuffer.data(), longEntryBuffer.size(),
                &attributes);
            if (received > 0) {
                const auto name = QString::fromUtf8(nameBuffer.data(), static_cast<qsizetype>(received));
                if (name == QStringLiteral(".") || name == QStringLiteral("..")) continue;
                RemoteFileEntry entry;
                entry.name = name;
                entry.path = path == QStringLiteral("/") ? QStringLiteral("/") + name : path + QLatin1Char('/') + name;
                if (attributes.flags & LIBSSH2_SFTP_ATTR_SIZE) entry.size = attributes.filesize;
                if (attributes.flags & LIBSSH2_SFTP_ATTR_UIDGID) {
                    entry.userId = attributes.uid;
                    entry.groupId = attributes.gid;
                    entry.ownerIdsValid = true;
                    entry.owner = QString::number(entry.userId);
                    entry.group = QString::number(entry.groupId);
                }
                if (attributes.flags & LIBSSH2_SFTP_ATTR_ACMODTIME) {
                    entry.modifiedAt = QDateTime::fromSecsSinceEpoch(static_cast<qint64>(attributes.mtime));
                }
                if (attributes.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS) {
                    entry.permissions = attributes.permissions;
                    entry.directory = LIBSSH2_SFTP_S_ISDIR(attributes.permissions);
                    entry.symbolicLink = LIBSSH2_SFTP_S_ISLNK(attributes.permissions);
                }
                const auto longEntry = QString::fromUtf8(longEntryBuffer.data()).trimmed();
                const auto fields = longEntry.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
                if (fields.size() >= 6) {
                    entry.owner = fields.at(2);
                    entry.group = fields.at(3);
                }
                entries.append(std::move(entry));
                continue;
            }
            if (received < 0) failure = QStringLiteral("读取目录失败：%1").arg(lastSessionError());
            break;
        }
    }

    if (directory) libssh2_sftp_closedir(directory);
    if (sftp) libssh2_sftp_shutdown(sftp);

    if (!failure.isEmpty()) {
        const auto sftpFailure = failure;
        QByteArray fallbackOutput;
        QByteArray fallbackError;
        QString fallbackFailure;
        if (runRemoteCommand(detail::fallbackDirectoryListingCommand(path), fallbackOutput,
                fallbackError, fallbackFailure, QStringLiteral("SSH 目录兼容命令"))) {
            RemoteFileEntries fallbackEntries;
            if (detail::parseFallbackDirectoryListing(path, fallbackOutput,
                    fallbackEntries, fallbackFailure)) {
                entries = std::move(fallbackEntries);
                failure.clear();
                m_directoryShellFallback = true;
            }
        }
        if (!fallbackFailure.isEmpty()) {
            failure = QStringLiteral("%1；兼容模式失败：%2").arg(sftpFailure, fallbackFailure);
        }
    }
    libssh2_session_set_timeout(m_session, kConnectTimeoutMs);
    libssh2_session_set_blocking(m_session, 0);
    if (m_connected) {
        drainChannel();
        if (m_connected) m_readTimer->start();
    }

    if (!failure.isEmpty()) {
        emit directoryListingFailed(requestId, path, failure);
        return;
    }
    std::sort(entries.begin(), entries.end(), [](const RemoteFileEntry &left, const RemoteFileEntry &right) {
        if (left.directory != right.directory) return left.directory;
        return QString::localeAwareCompare(left.name, right.name) < 0;
    });
    emit directoryListed(requestId, path, entries);
}

void Libssh2Worker::setDesiredDirectorySizeRequest(quint64 requestId)
{
    m_desiredSizeRequest.store(requestId, std::memory_order_relaxed);
}

bool Libssh2Worker::deferDuringSizeChannelSetup(std::function<void()> operation)
{
    if (m_sizePhase == SizePhase::Reading && m_sizeRequest != m_desiredSizeRequest.load(std::memory_order_relaxed))
        advanceDirectorySize(); // Deliver cancellation before a blocking SFTP/metrics operation.
    // libssh2's channel-open state belongs to the SESSION, not the channel.
    // Another SFTP/exec open must never consume this pending open's reply.
    // Reading an established size channel does not hold up other operations.
    if (m_sizePhase == SizePhase::Idle || (m_sizePhase == SizePhase::Reading && !m_sizeIsTool)) return false;
    const auto generation = m_activeConnectionGeneration;
    QTimer::singleShot(40, this, [this, generation, operation = std::move(operation)] {
        if (m_connected && m_activeConnectionGeneration == generation && !connectionCanceled()) operation();
    });
    return true;
}

void Libssh2Worker::calculateDirectorySize(quint64 requestId, const QString &path)
{
    if (requestId != m_desiredSizeRequest.load(std::memory_order_relaxed)) return;
    m_pendingSizeRequest = requestId;
    m_pendingSizePath = path;
    m_pendingToolCommand.clear();
    m_sizeTimer->start();
    advanceDirectorySize();
}

void Libssh2Worker::runServerTool(quint64 requestId, const QByteArray &command)
{
    if (requestId != m_desiredSizeRequest.load(std::memory_order_relaxed)) {
        emit serverToolFinished(requestId, {}, QStringLiteral("已取消"));
        return;
    }
    m_pendingSizeRequest = requestId;
    m_pendingSizePath.clear();
    m_pendingToolCommand = command;
    m_sizeTimer->start();
    advanceDirectorySize();
}

void Libssh2Worker::advanceDirectorySize()
{
    if (m_sizePhase == SizePhase::Idle) {
        if (!m_pendingSizeRequest || m_pendingSizeRequest != m_desiredSizeRequest.load(std::memory_order_relaxed)) {
            if (m_pendingSizeRequest && !m_pendingToolCommand.isEmpty())
                emit serverToolFinished(m_pendingSizeRequest, {}, QStringLiteral("已取消"));
            m_pendingToolCommand.clear();
            m_pendingSizeRequest = 0;
            m_sizeTimer->stop();
            return;
        }
        m_sizeRequest = std::exchange(m_pendingSizeRequest, 0);
        m_sizePath = std::exchange(m_pendingSizePath, {});
        m_sizeIsTool = !m_pendingToolCommand.isEmpty();
        m_sizeIsAgentCommand=m_pendingToolCommand.startsWith("# NOXSHELL_AGENT_COMMAND_V1\n");
        m_sizeCommand = m_sizeIsTool ? std::exchange(m_pendingToolCommand, {}) : detail::directorySizeCommand(m_sizePath);
        m_sizeOutput.clear();
        m_sizeError.clear();
        m_sizeFailure.clear();
        m_sizeBytes = 0;
        m_sizeStopSent = false;
        m_sizeClock.start();
        if (!m_connected || !m_session || m_sizeCommand.isEmpty()) {
            m_sizeFailure = QStringLiteral("会话未连接或目录路径无效");
            finishDirectorySize();
            return;
        }
        m_sizePhase = SizePhase::Opening;
    }
    if (!m_session || !m_connected) return; // cleanup owns all channels on disconnect.
    // A stuck OPEN/EXEC/CLOSE cannot be abandoned while libssh2 owns the
    // session-level operation. Fail the unresponsive transport, never hang.
    if (m_sizeIsTool && m_sizeClock.elapsed() > (m_sizeIsAgentCommand?45000:18000)) {
        const auto request = std::exchange(m_sizeRequest, 0);
        emit serverToolFinished(request, {}, QStringLiteral("管理通道失去响应，已断开连接以释放资源"));
        fail(QStringLiteral("管理通道超时"), QStringLiteral("服务器超过 18 秒未完成通道操作"));
        return;
    }
    if (m_sizePhase == SizePhase::Opening) {
        m_sizeChannel = libssh2_channel_open_session(m_session);
        if (!m_sizeChannel) {
            if (libssh2_session_last_errno(m_session) == LIBSSH2_ERROR_EAGAIN) return;
            m_sizeFailure = QStringLiteral("无法打开目录统计通道：%1").arg(lastSessionError());
            finishDirectorySize();
            return;
        }
        m_sizePhase = m_sizeRequest == m_desiredSizeRequest.load(std::memory_order_relaxed)
            ? SizePhase::Starting : SizePhase::Closing;
    }
    if (m_sizePhase == SizePhase::Starting) {
        // Keep this exact command buffer alive across nonblocking retries.
        const int result = libssh2_channel_exec(m_sizeChannel, m_sizeCommand.constData());
        if (result == LIBSSH2_ERROR_EAGAIN) return;
        if (result != 0) {
            m_sizeFailure = QStringLiteral("服务器不支持目录统计命令：%1").arg(lastSessionError());
            m_sizePhase = SizePhase::Closing;
        } else m_sizePhase = SizePhase::Reading;
    }
    if (m_sizePhase == SizePhase::Reading) {
        if (m_sizeClock.elapsed() > (m_sizeIsAgentCommand ? 35000 : m_sizeIsTool ? 14000 : 65000) && m_sizeFailure.isEmpty())
            m_sizeFailure = QStringLiteral("任务超时，已停止");
        if (!m_sizeStopSent && (m_sizeRequest != m_desiredSizeRequest.load(std::memory_order_relaxed)
                || !m_sizeFailure.isEmpty())) m_sizePhase = SizePhase::SendingEof;
    }
    if (m_sizePhase == SizePhase::SendingEof) {
        const int result = libssh2_channel_send_eof(m_sizeChannel);
        if (result == LIBSSH2_ERROR_EAGAIN) return;
        m_sizeStopSent = true;
        m_sizePhase = result == 0 ? SizePhase::Reading : SizePhase::Closing;
    }
    if (m_sizePhase == SizePhase::Reading) {
        std::array<char, 4096> buffer{};
        for (int stream = 0; stream < 2; ++stream) {
            auto &target = stream == 0 ? m_sizeOutput : m_sizeError;
            const auto count = libssh2_channel_read_ex(m_sizeChannel, stream, buffer.data(), buffer.size());
            if (count > 0) {
                if (target.size() + count <= (m_sizeIsTool ? 262144 : 32768)) target.append(buffer.data(), count);
                else m_sizeFailure = QStringLiteral("任务输出超出安全上限，已停止");
            } else if (count < 0 && count != LIBSSH2_ERROR_EAGAIN) {
                m_sizeFailure = QStringLiteral("读取统计结果失败：%1").arg(lastSessionError());
                m_sizePhase = SizePhase::Closing;
            }
        }
        if (libssh2_channel_eof(m_sizeChannel)) {
            const int status = libssh2_channel_get_exit_status(m_sizeChannel);
            if (m_sizeFailure.isEmpty() && (status != 0 || !m_sizeError.isEmpty())) {
                m_sizeFailure = status == 124 || status == 137
                    ? QStringLiteral("计算超过 60 秒，已停止")
                    : QStringLiteral("任务失败（权限不足、依赖缺失或命令不支持）：%1")
                        .arg(QString::fromUtf8(m_sizeError.left(512)).trimmed());
            }
            if (!m_sizeIsTool && m_sizeFailure.isEmpty() && !detail::parseDirectorySize(m_sizeOutput, m_sizeBytes))
                m_sizeFailure = QStringLiteral("服务器返回了无效的目录大小");
            m_sizePhase = SizePhase::Closing;
        }
    }
    if (m_sizePhase == SizePhase::Closing) {
        if (libssh2_channel_close(m_sizeChannel) == LIBSSH2_ERROR_EAGAIN) return;
        m_sizePhase = SizePhase::Freeing;
    }
    if (m_sizePhase == SizePhase::Freeing) {
        if (libssh2_channel_free(m_sizeChannel) == LIBSSH2_ERROR_EAGAIN) return;
        m_sizeChannel = nullptr;
        finishDirectorySize();
    }
}

void Libssh2Worker::finishDirectorySize()
{
    const auto request = m_sizeRequest;
    m_sizeRequest = 0;
    m_sizePhase = SizePhase::Idle;
    if (m_sizeIsTool) {
        m_sizeIsTool = false;
        emit serverToolFinished(request, m_sizeOutput,
            request == m_desiredSizeRequest.load(std::memory_order_relaxed) ? m_sizeFailure : QStringLiteral("已取消"));
        return;
    }
    // Obsolete jobs never publish a value into a newer directory view.
    if (request == m_desiredSizeRequest.load(std::memory_order_relaxed))
        emit directorySizeCalculated(request, m_sizePath, m_sizeBytes, m_sizeFailure);
}

void Libssh2Worker::resolveHomeDirectory(quint64 requestId)
{
    if (deferDuringSizeChannelSetup([=, this] { resolveHomeDirectory(requestId); })) return;
    if (!m_connected || !m_session) {
        emit homeDirectoryResolutionFailed(requestId, QStringLiteral("SSH 会话未连接"));
        return;
    }
    drainChannel();
    if (!m_connected || !m_session) {
        emit homeDirectoryResolutionFailed(requestId, QStringLiteral("SSH 会话已断开"));
        return;
    }
    m_readTimer->stop();
    libssh2_session_set_blocking(m_session, 1);
    libssh2_session_set_timeout(m_session, kConnectTimeoutMs);

    LIBSSH2_SFTP *sftp = nullptr;
    QString path;
    QString failure;
    if (m_directoryShellFallback) {
        failure = QStringLiteral("已启用 SSH 目录兼容模式");
    } else {
        sftp = libssh2_sftp_init(m_session);
    }
    if (!m_directoryShellFallback && !sftp) {
        failure = QStringLiteral("无法初始化 SFTP：%1").arg(lastSessionError());
    } else if (sftp) {
        std::array<char, 4096> buffer{};
        const auto length = libssh2_sftp_realpath(sftp, ".", buffer.data(), buffer.size());
        if (length > 0) path = QString::fromUtf8(buffer.data(), static_cast<qsizetype>(length));
        else failure = QStringLiteral("无法获取远端主目录（SFTP %1）").arg(libssh2_sftp_last_error(sftp));
    }
    if (sftp) libssh2_sftp_shutdown(sftp);

    if (!failure.isEmpty()) {
        const auto sftpFailure = failure;
        QByteArray fallbackOutput;
        QByteArray fallbackError;
        QString fallbackFailure;
        if (runRemoteCommand(detail::fallbackHomeDirectoryCommand(), fallbackOutput,
                fallbackError, fallbackFailure, QStringLiteral("SSH 主目录兼容命令"))) {
            const auto fallbackPath = QString::fromUtf8(fallbackOutput).trimmed();
            if (fallbackPath.startsWith(QLatin1Char('/'))) {
                path = QDir::cleanPath(fallbackPath);
                failure.clear();
                m_directoryShellFallback = true;
            } else {
                fallbackFailure = QStringLiteral("服务端返回了无效的主目录");
            }
        }
        if (!fallbackFailure.isEmpty()) {
            failure = QStringLiteral("%1；兼容模式失败：%2").arg(sftpFailure, fallbackFailure);
        }
    }
    libssh2_session_set_timeout(m_session, kConnectTimeoutMs);
    libssh2_session_set_blocking(m_session, 0);
    if (m_connected) {
        drainChannel();
        if (m_connected) m_readTimer->start();
    }

    if (failure.isEmpty() && path.startsWith(QLatin1Char('/'))) emit homeDirectoryResolved(requestId, QDir::cleanPath(path));
    else emit homeDirectoryResolutionFailed(requestId,
        failure.isEmpty() ? QStringLiteral("服务端返回了无效的主目录") : failure);
}

bool Libssh2Worker::beginSftpOperation(quint64 requestId, RemoteFileOperation operation, const QString &path, LIBSSH2_SFTP *&sftp)
{
    sftp = nullptr;
    if (!m_connected || !m_session) {
        emit fileOperationFailed(requestId, operation, path, QStringLiteral("SSH 会话未连接"));
        return false;
    }
    m_readTimer->stop();
    libssh2_session_set_blocking(m_session, 1);
    libssh2_session_set_timeout(m_session, kConnectTimeoutMs);
    sftp = libssh2_sftp_init(m_session);
    if (sftp) return true;

    const auto failure = QStringLiteral("无法初始化 SFTP：%1").arg(lastSessionError());
    libssh2_session_set_blocking(m_session, 0);
    if (m_connected) m_readTimer->start();
    emit fileOperationFailed(requestId, operation, path, failure);
    return false;
}

void Libssh2Worker::endSftpOperation(LIBSSH2_SFTP *sftp)
{
    if (sftp) libssh2_sftp_shutdown(sftp);
    if (!m_session) return;
    libssh2_session_set_timeout(m_session, kConnectTimeoutMs);
    libssh2_session_set_blocking(m_session, 0);
    if (m_connected) m_readTimer->start();
}

void Libssh2Worker::uploadFile(quint64 requestId, const QString &localPath, const QString &remotePath, quint64 bytesPerSecond)
{
    if (deferDuringSizeChannelSetup([=, this] { uploadFile(requestId, localPath, remotePath, bytesPerSecond); })) return;
    QFile local(localPath);
    if (!local.open(QIODevice::ReadOnly)) {
        emit fileOperationFailed(requestId, RemoteFileOperation::Upload, remotePath,
            QStringLiteral("无法读取本地文件：%1").arg(local.errorString()));
        return;
    }

    LIBSSH2_SFTP *sftp = nullptr;
    if (!beginSftpOperation(requestId, RemoteFileOperation::Upload, remotePath, sftp)) return;
    m_cancelTransferId.store(0, std::memory_order_relaxed);
    const auto temporaryPath = remotePath + QStringLiteral(".noxshell.part");
    const auto temporaryBytes = temporaryPath.toUtf8();
    const auto destinationBytes = remotePath.toUtf8();
    LIBSSH2_SFTP_ATTRIBUTES original{}, temporaryAttributes{}; bool exists = false;
    QString failure = checkRegularRemotePath(sftp, destinationBytes, original, exists);
    if (failure.isEmpty()) failure = checkRegularRemotePath(sftp, temporaryBytes, temporaryAttributes, exists);
    const auto total = static_cast<quint64>(local.size());
    quint64 completed = 0;
    LIBSSH2_SFTP_ATTRIBUTES partialAttributes{};
    bool truncatePartial = false;
    if (libssh2_sftp_stat_ex(sftp, temporaryBytes.constData(), temporaryBytes.size(), LIBSSH2_SFTP_STAT, &partialAttributes) == 0
        && (partialAttributes.flags & LIBSSH2_SFTP_ATTR_SIZE)) {
        const auto partialSize = static_cast<quint64>(partialAttributes.filesize);
        if (partialSize <= total) completed = partialSize;
        else truncatePartial = true;
    }
    if (!local.seek(static_cast<qint64>(completed))) {
        failure = QStringLiteral("无法定位本地续传位置");
        completed = 0;
    }
    auto *remote = failure.isEmpty()
        ? libssh2_sftp_open_ex(sftp, temporaryBytes.constData(), temporaryBytes.size(),
              LIBSSH2_FXF_WRITE | LIBSSH2_FXF_CREAT | (truncatePartial ? LIBSSH2_FXF_TRUNC : 0), 0644, LIBSSH2_SFTP_OPENFILE)
        : nullptr;
    if (remote) libssh2_sftp_seek64(remote, completed);
    QElapsedTimer progressTimer;
    progressTimer.start();
    QElapsedTimer rateTimer;
    rateTimer.start();
    const auto rateStart = completed;

    if (!remote) {
        if (failure.isEmpty()) failure = QStringLiteral("无法创建远端临时文件（SFTP %1）").arg(libssh2_sftp_last_error(sftp));
    } else {
        QByteArray buffer(64 * 1024, Qt::Uninitialized);
        while (!local.atEnd() && failure.isEmpty()) {
            if (connectionCanceled() || m_cancelTransferId.load(std::memory_order_relaxed) == requestId) {
                failure = QStringLiteral("__CANCELED__");
                break;
            }
            const auto read = local.read(buffer.data(), buffer.size());
            if (read < 0) {
                failure = QStringLiteral("读取本地文件失败：%1").arg(local.errorString());
                break;
            }
            qsizetype offset = 0;
            while (offset < read) {
                if (connectionCanceled() || m_cancelTransferId.load(std::memory_order_relaxed) == requestId) {
                    failure = QStringLiteral("__CANCELED__");
                    break;
                }
                const auto written = libssh2_sftp_write(remote, buffer.constData() + offset, static_cast<size_t>(read - offset));
                if (written <= 0) {
                    failure = QStringLiteral("写入远端文件失败（SFTP %1）").arg(libssh2_sftp_last_error(sftp));
                    break;
                }
                offset += written;
                completed += static_cast<quint64>(written);
                if (bytesPerSecond > 0) {
                    const auto expectedMs = static_cast<qint64>((completed - rateStart) * 1000 / bytesPerSecond);
                    const auto waitMs = expectedMs - rateTimer.elapsed();
                    if (waitMs > 0) QThread::msleep(static_cast<unsigned long>(qMin<qint64>(waitMs, 100)));
                }
                if (progressTimer.elapsed() >= 100 || completed == total) {
                    emit fileOperationProgress(requestId, RemoteFileOperation::Upload, remotePath, completed, total);
                    progressTimer.restart();
                }
            }
        }
    }
    if (remote) {
        if (failure.isEmpty()) failure = preserveReplacementMetadata(sftp, remote, destinationBytes);
        if (failure.isEmpty() && libssh2_sftp_fsync(remote) != 0
            && libssh2_sftp_last_error(sftp) != LIBSSH2_FX_OP_UNSUPPORTED) {
            failure = QStringLiteral("同步远端文件失败（SFTP %1）").arg(libssh2_sftp_last_error(sftp));
        }
        libssh2_sftp_close(remote);
    }
    if (failure.isEmpty()) failure = commitRemoteTemporaryFile(sftp, temporaryBytes, destinationBytes, true);
    endSftpOperation(sftp);

    if (failure == QStringLiteral("__CANCELED__")) emit fileOperationFailed(requestId, RemoteFileOperation::Upload, remotePath, QStringLiteral("已取消，可再次上传以续传"));
    else if (!failure.isEmpty()) emit fileOperationFailed(requestId, RemoteFileOperation::Upload, remotePath, failure);
    else emit fileOperationFinished(requestId, RemoteFileOperation::Upload, remotePath);
}

void Libssh2Worker::downloadFile(quint64 requestId, const QString &remotePath, const QString &localPath, quint64 bytesPerSecond)
{
    if (deferDuringSizeChannelSetup([=, this] { downloadFile(requestId, remotePath, localPath, bytesPerSecond); })) return;
    m_cancelTransferId.store(0, std::memory_order_relaxed);
    LIBSSH2_SFTP *sftp = nullptr;
    if (!beginSftpOperation(requestId, RemoteFileOperation::Download, remotePath, sftp)) return;
    const auto remoteBytes = remotePath.toUtf8();
    auto *remote = libssh2_sftp_open_ex(sftp, remoteBytes.constData(), remoteBytes.size(),
        LIBSSH2_FXF_READ, 0, LIBSSH2_SFTP_OPENFILE);
    const auto partialPath = localPath + QStringLiteral(".noxshell.part");
    QFile local(partialPath);
    QString failure;
    quint64 total = 0;
    quint64 completed = 0;

    if (!remote) {
        failure = QStringLiteral("无法打开远端文件（SFTP %1）").arg(libssh2_sftp_last_error(sftp));
    } else {
        LIBSSH2_SFTP_ATTRIBUTES attributes{};
        if (libssh2_sftp_fstat(remote, &attributes) == 0 && (attributes.flags & LIBSSH2_SFTP_ATTR_SIZE)) total = attributes.filesize;
        if (!local.open(QIODevice::ReadWrite)) failure = QStringLiteral("无法保存本地临时文件：%1").arg(local.errorString());
        if (failure.isEmpty()) {
            completed = qMin(total, static_cast<quint64>(local.size()));
            if (!local.resize(static_cast<qint64>(completed)) || !local.seek(static_cast<qint64>(completed))) {
                failure = QStringLiteral("无法定位本地续传位置");
            } else {
                libssh2_sftp_seek64(remote, completed);
            }
        }
    }

    QElapsedTimer progressTimer;
    progressTimer.start();
    QElapsedTimer rateTimer;
    rateTimer.start();
    const auto rateStart = completed;
    if (failure.isEmpty()) {
        std::array<char, 64 * 1024> buffer{};
        for (;;) {
            if (connectionCanceled() || m_cancelTransferId.load(std::memory_order_relaxed) == requestId) {
                failure = QStringLiteral("__CANCELED__");
                break;
            }
            const auto received = libssh2_sftp_read(remote, buffer.data(), buffer.size());
            if (received == 0) break;
            if (received < 0) {
                failure = QStringLiteral("读取远端文件失败（SFTP %1）").arg(libssh2_sftp_last_error(sftp));
                break;
            }
            if (local.write(buffer.data(), received) != received) {
                failure = QStringLiteral("写入本地文件失败：%1").arg(local.errorString());
                break;
            }
            completed += static_cast<quint64>(received);
            if (bytesPerSecond > 0) {
                const auto expectedMs = static_cast<qint64>((completed - rateStart) * 1000 / bytesPerSecond);
                const auto waitMs = expectedMs - rateTimer.elapsed();
                if (waitMs > 0) QThread::msleep(static_cast<unsigned long>(qMin<qint64>(waitMs, 100)));
            }
            if (progressTimer.elapsed() >= 100 || (total > 0 && completed == total)) {
                emit fileOperationProgress(requestId, RemoteFileOperation::Download, remotePath, completed, total);
                progressTimer.restart();
            }
        }
    }
    if (remote) libssh2_sftp_close(remote);
    local.close();
    endSftpOperation(sftp);
    if (failure.isEmpty()) {
        QFile partial(partialPath);
        QSaveFile destination(localPath);
        if (!partial.open(QIODevice::ReadOnly) || !destination.open(QIODevice::WriteOnly)) {
            failure = QStringLiteral("无法提交本地文件");
        } else {
            std::array<char, 64 * 1024> buffer{};
            while (!partial.atEnd()) {
                const auto read = partial.read(buffer.data(), buffer.size());
                if (read < 0 || destination.write(buffer.data(), read) != read) {
                    failure = QStringLiteral("提交本地文件失败");
                    break;
                }
            }
            if (failure.isEmpty() && !destination.commit()) failure = QStringLiteral("提交本地文件失败：%1").arg(destination.errorString());
            else if (!failure.isEmpty()) destination.cancelWriting();
        }
        if (failure.isEmpty()) QFile::remove(partialPath);
    }

    if (failure == QStringLiteral("__CANCELED__")) emit fileOperationFailed(requestId, RemoteFileOperation::Download, remotePath, QStringLiteral("已取消，可再次下载以续传"));
    else if (!failure.isEmpty()) emit fileOperationFailed(requestId, RemoteFileOperation::Download, remotePath, failure);
    else emit fileOperationFinished(requestId, RemoteFileOperation::Download, remotePath);
}

void Libssh2Worker::readFile(quint64 requestId, const QString &remotePath, quint64 maxBytes)
{
    if (deferDuringSizeChannelSetup([=, this] { readFile(requestId, remotePath, maxBytes); })) return;
    if (!m_connected || !m_session) {
        emit remoteFileReadFailed(requestId, remotePath, QStringLiteral("SSH 会话未连接"));
        return;
    }
    m_readTimer->stop();
    libssh2_session_set_blocking(m_session, 1);
    libssh2_session_set_timeout(m_session, kConnectTimeoutMs);

    LIBSSH2_SFTP *sftp = libssh2_sftp_init(m_session);
    LIBSSH2_SFTP_HANDLE *remote = nullptr;
    QByteArray data;
    QString failure;
    const auto path = remotePath.toUtf8();
    if (!sftp) {
        failure = QStringLiteral("无法初始化 SFTP：%1").arg(lastSessionError());
    } else {
        remote = libssh2_sftp_open_ex(sftp, path.constData(), path.size(), LIBSSH2_FXF_READ, 0, LIBSSH2_SFTP_OPENFILE);
        if (!remote) failure = QStringLiteral("无法打开远端文件（SFTP %1）").arg(libssh2_sftp_last_error(sftp));
    }
    if (remote) {
        LIBSSH2_SFTP_ATTRIBUTES attributes{};
        if (libssh2_sftp_fstat(remote, &attributes) == 0 && (attributes.flags & LIBSSH2_SFTP_ATTR_SIZE)) {
            if (attributes.filesize > maxBytes) {
                failure = QStringLiteral("文件超过可编辑大小限制（%1 MB）").arg(maxBytes / 1024 / 1024);
            } else {
                data.reserve(static_cast<qsizetype>(attributes.filesize));
            }
        }
        std::array<char, 64 * 1024> buffer{};
        while (failure.isEmpty()) {
            if (connectionCanceled()) {
                failure = QStringLiteral("文件读取已取消");
                break;
            }
            const auto received = libssh2_sftp_read(remote, buffer.data(), buffer.size());
            if (received == 0) break;
            if (received < 0) {
                failure = QStringLiteral("读取远端文件失败（SFTP %1）").arg(libssh2_sftp_last_error(sftp));
                break;
            }
            if (static_cast<quint64>(data.size() + received) > maxBytes) {
                failure = QStringLiteral("文件超过可编辑大小限制（%1 MB）").arg(maxBytes / 1024 / 1024);
                break;
            }
            data.append(buffer.data(), static_cast<qsizetype>(received));
        }
    }
    if (remote) libssh2_sftp_close(remote);
    if (sftp) libssh2_sftp_shutdown(sftp);
    libssh2_session_set_timeout(m_session, kConnectTimeoutMs);
    libssh2_session_set_blocking(m_session, 0);
    if (m_connected) m_readTimer->start();

    if (failure.isEmpty()) emit remoteFileRead(requestId, remotePath, data);
    else emit remoteFileReadFailed(requestId, remotePath, failure);
}

void Libssh2Worker::writeFile(quint64 requestId, const QString &remotePath, const QByteArray &data, bool overwrite)
{
    if (deferDuringSizeChannelSetup([=, this] { writeFile(requestId, remotePath, data, overwrite); })) return;
    if (!m_connected || !m_session) {
        emit remoteFileWriteFailed(requestId, remotePath, QStringLiteral("SSH 会话未连接"));
        return;
    }
    m_readTimer->stop();
    libssh2_session_set_blocking(m_session, 1);
    libssh2_session_set_timeout(m_session, kConnectTimeoutMs);

    LIBSSH2_SFTP *sftp = libssh2_sftp_init(m_session);
    LIBSSH2_SFTP_HANDLE *remote = nullptr;
    QString failure;
    const auto destination = remotePath.toUtf8();
    const auto temporaryPath = remotePath + QStringLiteral(".noxshell-edit.part");
    const auto temporary = temporaryPath.toUtf8();
    LIBSSH2_SFTP_ATTRIBUTES existing{};
    bool destinationExists = false;
    long permissions = 0644;
    if (!sftp) {
        failure = QStringLiteral("无法初始化 SFTP：%1").arg(lastSessionError());
    } else {
        failure = checkRegularRemotePath(sftp, destination, existing, destinationExists);
        if (destinationExists && !overwrite) {
            failure = QStringLiteral("目标名称已存在");
        } else if (destinationExists && (existing.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS)) {
            permissions = static_cast<long>(existing.permissions & 07777);
        }
    }
    if (failure.isEmpty() && sftp) {
        LIBSSH2_SFTP_ATTRIBUTES temporaryAttributes{}; bool exists = false;
        failure = checkRegularRemotePath(sftp, temporary, temporaryAttributes, exists);
    }
    if (failure.isEmpty() && sftp) {
        remote = libssh2_sftp_open_ex(sftp, temporary.constData(), temporary.size(),
            LIBSSH2_FXF_WRITE | LIBSSH2_FXF_CREAT | LIBSSH2_FXF_TRUNC, permissions, LIBSSH2_SFTP_OPENFILE);
        if (!remote) failure = QStringLiteral("无法创建远端临时文件（SFTP %1）").arg(libssh2_sftp_last_error(sftp));
    }
    qsizetype offset = 0;
    while (remote && offset < data.size() && failure.isEmpty()) {
        if (connectionCanceled()) {
            failure = QStringLiteral("文件保存已取消");
            break;
        }
        const auto written = libssh2_sftp_write(remote, data.constData() + offset, static_cast<size_t>(data.size() - offset));
        if (written <= 0) {
            failure = QStringLiteral("写入远端文件失败（SFTP %1）").arg(libssh2_sftp_last_error(sftp));
            break;
        }
        offset += static_cast<qsizetype>(written);
    }
    if (remote) {
        if (failure.isEmpty()) failure = preserveReplacementMetadata(sftp, remote, destination);
        if (failure.isEmpty() && libssh2_sftp_fsync(remote) != 0
            && libssh2_sftp_last_error(sftp) != LIBSSH2_FX_OP_UNSUPPORTED) {
            failure = QStringLiteral("同步远端文件失败（SFTP %1）").arg(libssh2_sftp_last_error(sftp));
        }
        libssh2_sftp_close(remote);
    }
    if (failure.isEmpty()) failure = commitRemoteTemporaryFile(sftp, temporary, destination, overwrite);
    if (!failure.isEmpty() && sftp) libssh2_sftp_unlink_ex(sftp, temporary.constData(), temporary.size());
    if (sftp) libssh2_sftp_shutdown(sftp);
    libssh2_session_set_timeout(m_session, kConnectTimeoutMs);
    libssh2_session_set_blocking(m_session, 0);
    if (m_connected) m_readTimer->start();

    if (failure.isEmpty()) emit remoteFileWritten(requestId, remotePath);
    else emit remoteFileWriteFailed(requestId, remotePath, failure);
}

void Libssh2Worker::cancelTransfer(quint64 requestId)
{
    m_cancelTransferId.store(requestId, std::memory_order_relaxed);
}

void Libssh2Worker::createDirectory(quint64 requestId, const QString &path)
{
    if (deferDuringSizeChannelSetup([=, this] { createDirectory(requestId, path); })) return;
    LIBSSH2_SFTP *sftp = nullptr;
    if (!beginSftpOperation(requestId, RemoteFileOperation::MakeDirectory, path, sftp)) return;
    const auto bytes = path.toUtf8();
    const int result = libssh2_sftp_mkdir_ex(sftp, bytes.constData(), bytes.size(), 0755);
    const auto sftpError = libssh2_sftp_last_error(sftp);
    endSftpOperation(sftp);
    if (result == 0) emit fileOperationFinished(requestId, RemoteFileOperation::MakeDirectory, path);
    else emit fileOperationFailed(requestId, RemoteFileOperation::MakeDirectory, path, QStringLiteral("创建目录失败（SFTP %1）").arg(sftpError));
}

void Libssh2Worker::renamePath(quint64 requestId, const QString &sourcePath, const QString &destinationPath)
{
    if (deferDuringSizeChannelSetup([=, this] { renamePath(requestId, sourcePath, destinationPath); })) return;
    LIBSSH2_SFTP *sftp = nullptr;
    if (!beginSftpOperation(requestId, RemoteFileOperation::Rename, sourcePath, sftp)) return;
    const auto source = sourcePath.toUtf8();
    const auto destination = destinationPath.toUtf8();
    LIBSSH2_SFTP_ATTRIBUTES existing{};
    QString failure;
    if (libssh2_sftp_lstat(sftp, destination.constData(), &existing) == 0) {
        failure = QStringLiteral("目标名称已存在");
    } else if (libssh2_sftp_rename_ex(sftp, source.constData(), source.size(), destination.constData(), destination.size(), 0) != 0) {
        failure = QStringLiteral("重命名失败（SFTP %1）").arg(libssh2_sftp_last_error(sftp));
    }
    endSftpOperation(sftp);
    if (failure.isEmpty()) emit fileOperationFinished(requestId, RemoteFileOperation::Rename, destinationPath);
    else emit fileOperationFailed(requestId, RemoteFileOperation::Rename, sourcePath, failure);
}

void Libssh2Worker::removePath(quint64 requestId, const QString &path, bool directory)
{
    if (deferDuringSizeChannelSetup([=, this] { removePath(requestId, path, directory); })) return;
    if (m_desiredRemovalRequest.load() != requestId || connectionCanceled()) {
        emit fileOperationFailed(requestId, RemoteFileOperation::Remove, path, QStringLiteral("已取消删除"));
        return;
    }
    LIBSSH2_SFTP *sftp = nullptr;
    if (!beginSftpOperation(requestId, RemoteFileOperation::Remove, path, sftp)) return;
    // Bound each blocking RPC; the whole traversal has a separate 60 s budget.
    libssh2_session_set_timeout(m_session, 2000);
    removal::Backend io;
    io.canceled = [this, requestId] { return connectionCanceled() || m_desiredRemovalRequest.load() != requestId; };
    io.stat = [sftp](const QString &name, removal::Node &node) -> QString {
        LIBSSH2_SFTP_ATTRIBUTES attrs{};
        const auto bytes = name.toUtf8();
        if (libssh2_sftp_lstat(sftp, bytes.constData(), &attrs) != 0 || !(attrs.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS))
            return QStringLiteral("无法检查目标类型：%1（SFTP %2）").arg(name).arg(libssh2_sftp_last_error(sftp));
        node.directory = LIBSSH2_SFTP_S_ISDIR(attrs.permissions);
        node.link = LIBSSH2_SFTP_S_ISLNK(attrs.permissions);
        if (!node.directory && !node.link && !LIBSSH2_SFTP_S_ISREG(attrs.permissions))
            return QStringLiteral("拒绝删除特殊文件：%1").arg(name);
        return {};
    };
    io.list = [sftp, &io](const QString &name, QStringList &names, int cap) -> QString {
        const auto bytes = name.toUtf8();
        auto *handle = libssh2_sftp_opendir(sftp, bytes.constData());
        if (!handle) return QStringLiteral("无法读取待删除目录：%1").arg(name);
        QString error;
        QElapsedTimer scanClock; scanClock.start();
        for (;;) {
            if (io.canceled() || scanClock.elapsed() > 60000) {error = QStringLiteral("已取消删除或目录扫描超时"); break;}
            char buffer[4096]; LIBSSH2_SFTP_ATTRIBUTES attrs{};
            const auto count = libssh2_sftp_readdir(handle, buffer, sizeof(buffer), &attrs);
            if (count == 0) break;
            if (count < 0 || count >= int(sizeof(buffer))) {error = QStringLiteral("读取目录失败或名称过长：%1").arg(name); break;}
            const QByteArray raw(buffer, count);
            const auto child = QString::fromUtf8(raw);
            if (child.toUtf8() != raw) {error = QStringLiteral("文件名并非有效 UTF-8，未开始删除"); break;}
            if (child == "." || child == "..") continue;
            if (names.size() >= cap) {error = QStringLiteral("超过 10000 项删除限制，未开始删除"); break;}
            names.append(child);
        }
        libssh2_sftp_closedir(handle);
        return error;
    };
    io.erase = [sftp](const removal::Node &node) -> QString {
        const auto bytes = node.path.toUtf8();
        const int result = node.directory && !node.link
            ? libssh2_sftp_rmdir_ex(sftp, bytes.constData(), bytes.size())
            : libssh2_sftp_unlink_ex(sftp, bytes.constData(), bytes.size());
        return result == 0 ? QString{} : QStringLiteral("删除失败：%1（SFTP %2）").arg(node.path).arg(libssh2_sftp_last_error(sftp));
    };
    io.progress = [this, requestId, path](quint64 completed, quint64 total) {
        emit fileOperationProgress(requestId, RemoteFileOperation::Remove, path, completed, total);
    };
    const auto error = removal::run(path, directory, io);
    endSftpOperation(sftp);
    if (error.isEmpty()) emit fileOperationFinished(requestId, RemoteFileOperation::Remove, path);
    else emit fileOperationFailed(requestId, RemoteFileOperation::Remove, path, error);
}

void Libssh2Worker::changePermissions(quint64 requestId, const QString &path, quint32 permissions,
    bool recursive, PermissionScope scope)
{
    if (deferDuringSizeChannelSetup([=, this] { changePermissions(requestId, path, permissions, recursive, scope); })) return;
    LIBSSH2_SFTP *sftp = nullptr;
    if (!beginSftpOperation(requestId, RemoteFileOperation::ChangePermissions, path, sftp)) return;

    QString failure;
    qsizetype changedCount = 0;
    std::function<bool(const QString &, bool)> applyToPath;
    applyToPath = [sftp, permissions, recursive, scope, &failure, &changedCount, &applyToPath](
                      const QString &targetPath, bool selectedRoot) -> bool {
        const auto bytes = targetPath.toUtf8();
        LIBSSH2_SFTP_ATTRIBUTES current{};
        if (libssh2_sftp_lstat(sftp, bytes.constData(), &current) != 0
            || !(current.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS)) {
            failure = QStringLiteral("读取权限失败：%1（SFTP %2）")
                          .arg(targetPath)
                          .arg(libssh2_sftp_last_error(sftp));
            return false;
        }

        const bool directory = LIBSSH2_SFTP_S_ISDIR(current.permissions);
        const bool symbolicLink = LIBSSH2_SFTP_S_ISLNK(current.permissions);
        if (symbolicLink) return true;
        const bool shouldApply = !recursive || scope == PermissionScope::FilesAndDirectories
            || (directory && scope == PermissionScope::DirectoriesOnly)
            || (!directory && scope == PermissionScope::FilesOnly);
        if (shouldApply) {
            LIBSSH2_SFTP_ATTRIBUTES updated{};
            updated.flags = LIBSSH2_SFTP_ATTR_PERMISSIONS;
            updated.permissions = (current.permissions & LIBSSH2_SFTP_S_IFMT) | (permissions & 07777U);
            if (libssh2_sftp_setstat(sftp, bytes.constData(), &updated) != 0) {
                failure = QStringLiteral("修改权限失败：%1（SFTP %2）")
                              .arg(targetPath)
                              .arg(libssh2_sftp_last_error(sftp));
                return false;
            }
            ++changedCount;
        }

        if (!recursive || !directory) return true;
        auto *handle = libssh2_sftp_opendir(sftp, bytes.constData());
        if (!handle) {
            failure = QStringLiteral("读取子目录失败：%1（SFTP %2）")
                          .arg(targetPath)
                          .arg(libssh2_sftp_last_error(sftp));
            return false;
        }
        std::array<char, 4096> nameBuffer{};
        bool ok = true;
        for (;;) {
            LIBSSH2_SFTP_ATTRIBUTES childAttributes{};
            const auto length = libssh2_sftp_readdir(handle, nameBuffer.data(), nameBuffer.size(), &childAttributes);
            if (length == 0) break;
            if (length < 0) {
                failure = QStringLiteral("遍历子目录失败：%1（SFTP %2）")
                              .arg(targetPath)
                              .arg(libssh2_sftp_last_error(sftp));
                ok = false;
                break;
            }
            const auto name = QString::fromUtf8(nameBuffer.data(), static_cast<qsizetype>(length));
            if (name == QStringLiteral(".") || name == QStringLiteral("..")) continue;
            const auto childPath = targetPath == QStringLiteral("/") ? QStringLiteral("/") + name
                                                                       : targetPath + QLatin1Char('/') + name;
            if (!applyToPath(childPath, false)) {
                ok = false;
                break;
            }
        }
        libssh2_sftp_closedir(handle);
        Q_UNUSED(selectedRoot);
        return ok;
    };

    const bool success = applyToPath(path, true);
    endSftpOperation(sftp);
    if (success && failure.isEmpty()) {
        emit fileOperationFinished(requestId, RemoteFileOperation::ChangePermissions, path);
    } else {
        emit fileOperationFailed(requestId, RemoteFileOperation::ChangePermissions, path,
            failure.isEmpty() ? QStringLiteral("修改权限失败") : failure);
    }
}

bool Libssh2Worker::drainChannel()
{
    if (!m_channel) return false;
    bool receivedAny = false;
    bool fullyDrained = true;
    std::array<char, 8192> buffer{};
    // Bound each stream independently so continuous stdout cannot starve
    // stderr, queued input, resize or disconnect events. Batch UI signals too.
    constexpr qsizetype maxBytesPerStream = 64 * 1024;
    for (int stream = 0; stream < 2; ++stream) {
        QByteArray batch;
        QString failure;
        while (batch.size() < maxBytesPerStream) {
            const auto received = libssh2_channel_read_ex(m_channel, stream, buffer.data(), buffer.size());
            if (received > 0) {
                receivedAny = true;
                batch.append(buffer.data(), static_cast<qsizetype>(received));
                continue;
            }
            if (received < 0 && received != LIBSSH2_ERROR_EAGAIN) failure = lastSessionError();
            break;
        }
        if (batch.size() >= maxBytesPerStream) fullyDrained = false;
        if (!batch.isEmpty()) emit rawOutputReceived(batch);
        if (!failure.isEmpty()) {
            fail(QStringLiteral("SSH 连接读取"), failure);
            return receivedAny;
        }
    }
    // EOF can arrive while libssh2 still has buffered output. Do not truncate
    // the final output just because this tick reached its byte budget.
    if (fullyDrained && libssh2_channel_eof(m_channel)) {
        reportConnectionState(false, QStringLiteral("远端已关闭 SSH 会话"));
        cleanup();
    }
    return receivedAny;
}

void Libssh2Worker::disconnectFromHost()
{
    const bool wasConnected = m_connected || m_session || m_socketDescriptor >= 0;
    cleanup();
    if (wasConnected) reportConnectionState(false, QStringLiteral("SSH 已断开"));
}

void Libssh2Worker::reportConnectionState(bool connected, const QString &message)
{
    emit connectionChanged(connected, message, m_activeConnectionGeneration);
}

void Libssh2Worker::cleanup()
{
    m_profile.password.clear();
    m_profile.keyPassphrase.clear();
    m_profile.transportProxy.setPassword({});
    m_readTimer->stop();
    m_waitingForHostKey = false;
    m_sizeTimer->stop();
    if (m_sizeIsTool && m_sizeRequest)
        emit serverToolFinished(m_sizeRequest, {}, QStringLiteral("连接已断开，管理任务已取消"));
    m_sizeIsTool = false;
    m_pendingToolCommand.clear();
    m_pendingSizeRequest = m_sizeRequest = 0;
    m_sizePhase = SizePhase::Idle;
    m_connected = false;
    m_directoryShellFallback = false;
    // Never block teardown on a peer that has already timed out.
    if (m_session) libssh2_session_set_blocking(m_session, 0);
    if (m_sizeChannel) {
        libssh2_channel_send_eof(m_sizeChannel);
        libssh2_channel_close(m_sizeChannel);
        libssh2_channel_free(m_sizeChannel);
        m_sizeChannel = nullptr;
    }
    if (m_channel) {
        libssh2_channel_send_eof(m_channel);
        libssh2_channel_close(m_channel);
    }
    if (m_session) {
        libssh2_session_disconnect_ex(m_session, SSH_DISCONNECT_BY_APPLICATION, "Client disconnect", "en");
    }
    // Keep ownership of the descriptor until libssh2 has released its session:
    // session_free may restore socket flags. Closing first could let another
    // worker reuse that descriptor while libssh2 still refers to it.
    if (m_socketDescriptor >= 0) {
#ifdef Q_OS_WIN
        ::shutdown(static_cast<SOCKET>(m_socketDescriptor), SD_BOTH);
#else
        ::shutdown(static_cast<int>(m_socketDescriptor), SHUT_RDWR);
#endif
    }
    if (m_channel) {
        libssh2_channel_free(m_channel);
        m_channel = nullptr;
    }
    if (m_session) {
        libssh2_session_free(m_session);
        m_session = nullptr;
    }
    closeSocket();
}

bool Libssh2Worker::connectSocket(const QString &host, quint16 port, int timeoutMs, QString &error)
{
    closeSocket();
#ifdef Q_OS_WIN
    static const bool winsockReady = [] {
        WSADATA data{};
        return WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    if (!winsockReady) {
        error = QStringLiteral("Windows Socket 初始化失败");
        return false;
    }
#endif

    const auto encodedHost = host.toUtf8();
    const auto encodedPort = QByteArray::number(port);
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    addrinfo *addresses = nullptr;
    const int lookupResult = getaddrinfo(encodedHost.constData(), encodedPort.constData(), &hints, &addresses);
    if (lookupResult != 0) {
#ifdef Q_OS_WIN
        error = QStringLiteral("无法解析主机 %1（错误 %2）").arg(host).arg(lookupResult);
#else
        error = QStringLiteral("无法解析主机 %1：%2").arg(host, QString::fromLocal8Bit(gai_strerror(lookupResult)));
#endif
        return false;
    }

    QElapsedTimer elapsed;
    elapsed.start();
    int lastSocketError = 0;
    for (auto *address = addresses; address; address = address->ai_next) {
        if (connectionCanceled()) break;
        const int remaining = qMax(1, timeoutMs - static_cast<int>(elapsed.elapsed()));
        if (remaining <= 1 && elapsed.elapsed() >= timeoutMs) break;
        // Leave time for another resolved address (e.g. IPv4 if IPv6 is unreachable).
        const int attemptTimeout = address->ai_next ? qMin(remaining, kConnectTimeoutMs) : remaining;
        QElapsedTimer attemptElapsed;
        attemptElapsed.start();
        const auto descriptor = ::socket(address->ai_family, address->ai_socktype, address->ai_protocol);
#ifdef Q_OS_WIN
        if (descriptor == INVALID_SOCKET) {
            lastSocketError = WSAGetLastError();
            continue;
        }
        u_long nonBlocking = 1;
        if (ioctlsocket(descriptor, FIONBIO, &nonBlocking) != 0) {
            lastSocketError = WSAGetLastError();
            closesocket(descriptor);
            continue;
        }
        int result = ::connect(descriptor, address->ai_addr, static_cast<int>(address->ai_addrlen));
        if (result != 0 && WSAGetLastError() != WSAEWOULDBLOCK && WSAGetLastError() != WSAEINPROGRESS) {
            lastSocketError = WSAGetLastError();
            closesocket(descriptor);
            continue;
        }
        int connectionError = 0;
        if (result != 0) {
            for (;;) {
                const int waitMs = static_cast<int>(qMin<qint64>(100, attemptTimeout - attemptElapsed.elapsed()));
                if (connectionCanceled() || waitMs <= 0) { connectionError = WSAETIMEDOUT; break; }
                fd_set writeSet, errorSet;
                FD_ZERO(&writeSet);
                FD_ZERO(&errorSet);
                FD_SET(descriptor, &writeSet);
                FD_SET(descriptor, &errorSet);
                timeval timeout{0, waitMs * 1000};
                result = select(0, nullptr, &writeSet, &errorSet, &timeout);
                if (result == 0 || (result < 0 && WSAGetLastError() == WSAEINTR)) continue;
                int length = sizeof(connectionError);
                if (result < 0 || getsockopt(descriptor, SOL_SOCKET, SO_ERROR,
                        reinterpret_cast<char *>(&connectionError), &length) != 0) connectionError = WSAGetLastError();
                break;
            }
        }
        if (connectionError != 0 || connectionCanceled()) {
            lastSocketError = connectionError;
            closesocket(descriptor);
            continue;
        }
        nonBlocking = 0;
        if (ioctlsocket(descriptor, FIONBIO, &nonBlocking) != 0) {
            lastSocketError = WSAGetLastError();
            closesocket(descriptor);
            continue;
        }
#else
        if (descriptor < 0) {
            lastSocketError = errno;
            continue;
        }
#ifdef Q_OS_MACOS
        int noSigPipe = 1;
        setsockopt(descriptor, SOL_SOCKET, SO_NOSIGPIPE, &noSigPipe, sizeof(noSigPipe));
#endif
        const int originalFlags = fcntl(descriptor, F_GETFL, 0);
        if (originalFlags < 0 || fcntl(descriptor, F_SETFL, originalFlags | O_NONBLOCK) != 0) {
            lastSocketError = errno;
            ::close(descriptor);
            continue;
        }
        int result = ::connect(descriptor, address->ai_addr, address->ai_addrlen);
        if (result != 0 && errno != EINPROGRESS && errno != EWOULDBLOCK) {
            lastSocketError = errno;
            ::close(descriptor);
            continue;
        }
        int connectionError = 0;
        if (result != 0) {
            for (;;) {
                const int waitMs = static_cast<int>(qMin<qint64>(100, attemptTimeout - attemptElapsed.elapsed()));
                if (connectionCanceled() || waitMs <= 0) { connectionError = ETIMEDOUT; break; }
                pollfd socketPoll{descriptor, POLLOUT, 0};
                result = ::poll(&socketPoll, 1, waitMs);
                if (result == 0 || (result < 0 && errno == EINTR)) continue;
                socklen_t length = sizeof(connectionError);
                if (result < 0 || getsockopt(descriptor, SOL_SOCKET, SO_ERROR, &connectionError, &length) != 0) connectionError = errno;
                break;
            }
        }
        if (connectionError != 0 || connectionCanceled()) {
            lastSocketError = connectionError;
            ::close(descriptor);
            continue;
        }
        if (fcntl(descriptor, F_SETFL, originalFlags & ~O_NONBLOCK) != 0) {
            lastSocketError = errno;
            ::close(descriptor);
            continue;
        }
#endif
        // Small interactive packets should not wait for Nagle/delayed ACK.
        // These are best-effort transport hints, not SSH security settings.
        const int enabled = 1;
        setsockopt(descriptor, IPPROTO_TCP, TCP_NODELAY,
            reinterpret_cast<const char *>(&enabled), sizeof(enabled));
        m_socketDescriptor = static_cast<qintptr>(descriptor);
        freeaddrinfo(addresses);
        return true;
    }
    freeaddrinfo(addresses);
    if (connectionCanceled()) {
        error = QStringLiteral("连接已取消");
        return false;
    }
#ifdef Q_OS_WIN
    const bool timedOut = lastSocketError == WSAETIMEDOUT || elapsed.elapsed() >= timeoutMs;
#else
    const bool timedOut = lastSocketError == ETIMEDOUT || elapsed.elapsed() >= timeoutMs;
#endif
    if (timedOut) {
        error = QStringLiteral("连接 %1:%2 超时（%3 秒），尚未进入 SSH 认证。请检查地址、SSH 端口、防火墙及 VPN/代理网络；尚未发送密码")
                    .arg(host).arg(port).arg(timeoutMs / 1000);
        return false;
    }
#ifdef Q_OS_WIN
    error = QStringLiteral("连接 %1:%2 失败（Socket 错误 %3）").arg(host).arg(port).arg(lastSocketError);
#else
    error = QStringLiteral("连接 %1:%2 失败：%3").arg(host).arg(port).arg(QString::fromLocal8Bit(std::strerror(lastSocketError)));
#endif
    return false;
}

bool Libssh2Worker::waitForSocket(int timeoutMs) const
{
    if (m_socketDescriptor < 0 || !m_session) return false;
    int directions = libssh2_session_block_directions(m_session);
    // A zero-length channel write can indicate a full SSH receive window
    // without setting block directions; wait for a window update, not a spin.
    if (directions == 0) directions = LIBSSH2_SESSION_BLOCK_INBOUND;
#ifdef Q_OS_WIN
    const auto descriptor = static_cast<SOCKET>(m_socketDescriptor);
    fd_set readSet;
    fd_set writeSet;
    FD_ZERO(&readSet);
    FD_ZERO(&writeSet);
    if (directions & LIBSSH2_SESSION_BLOCK_INBOUND) FD_SET(descriptor, &readSet);
    if (directions & LIBSSH2_SESSION_BLOCK_OUTBOUND) FD_SET(descriptor, &writeSet);
    timeval timeout{timeoutMs / 1000, (timeoutMs % 1000) * 1000};
    return select(0, &readSet, &writeSet, nullptr, &timeout) > 0;
#else
    short events = 0;
    if (directions & LIBSSH2_SESSION_BLOCK_INBOUND) events |= POLLIN;
    if (directions & LIBSSH2_SESSION_BLOCK_OUTBOUND) events |= POLLOUT;
    pollfd socketPoll{static_cast<int>(m_socketDescriptor), events, 0};
    return ::poll(&socketPoll, 1, timeoutMs) > 0;
#endif
}

void Libssh2Worker::closeSocket()
{
    if (m_socketDescriptor < 0) return;
#ifdef Q_OS_WIN
    closesocket(static_cast<SOCKET>(m_socketDescriptor));
#else
    ::close(static_cast<int>(m_socketDescriptor));
#endif
    m_socketDescriptor = -1;
}

void Libssh2Worker::fail(const QString &stage, const QString &detail)
{
    const auto message = QStringLiteral("%1失败：%2").arg(stage, detail.isEmpty() ? QStringLiteral("未知错误") : detail);
    cleanup();
    reportConnectionState(false, message);
    emit outputReceived(message + QLatin1Char('\n'));
}

QString Libssh2Worker::lastSessionError() const
{
    if (!m_session) return QStringLiteral("会话不可用");
    char *message = nullptr;
    int length = 0;
    const int code = libssh2_session_last_error(m_session, &message, &length, 0);
    if (message && length > 0) return QStringLiteral("%1 (libssh2 %2)").arg(QString::fromUtf8(message, length)).arg(code);
    return QStringLiteral("libssh2 错误 %1").arg(code);
}

QString Libssh2Worker::hostKeyAlgorithm() const
{
    if (!m_session) return QStringLiteral("unknown");
    size_t length = 0;
    int type = 0;
    libssh2_session_hostkey(m_session, &length, &type);
    switch (type) {
    case LIBSSH2_HOSTKEY_TYPE_RSA: return QStringLiteral("RSA");
    case LIBSSH2_HOSTKEY_TYPE_DSS: return QStringLiteral("DSS");
    case LIBSSH2_HOSTKEY_TYPE_ECDSA_256: return QStringLiteral("ECDSA-256");
    case LIBSSH2_HOSTKEY_TYPE_ECDSA_384: return QStringLiteral("ECDSA-384");
    case LIBSSH2_HOSTKEY_TYPE_ECDSA_521: return QStringLiteral("ECDSA-521");
    case LIBSSH2_HOSTKEY_TYPE_ED25519: return QStringLiteral("ED25519");
    default: return QStringLiteral("unknown");
    }
}

QString Libssh2Worker::normalizeFingerprint(const QString &fingerprint)
{
    auto value = fingerprint.trimmed();
    if (!value.startsWith(QStringLiteral("SHA256:"), Qt::CaseInsensitive) && !value.isEmpty()) value.prepend(QStringLiteral("SHA256:"));
    return value;
}

} // namespace noxshell
