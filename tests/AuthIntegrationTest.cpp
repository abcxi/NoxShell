#include "../src/core/Libssh2Worker.h"

#include <QElapsedTimer>
#include <QDir>
#include <QFileInfo>
#include <QFile>
#include <QTemporaryDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTest>
#include <QTimer>

#include <libssh2.h>

#include <chrono>
#include <thread>
#ifndef Q_OS_WIN
#include <unistd.h>
#endif

namespace {
constexpr auto kSyntheticPassword = "noxshell-integration-test-only";

// Every case starts a fresh local server so a late authentication reply from
// one case cannot accidentally make the next case pass.
class LocalSshServer {
public:
    ~LocalSshServer()
    {
        if (process.state() != QProcess::NotRunning) {
            process.kill();
            process.waitForFinished(3000);
        }
    }

    bool start(const QStringList &arguments)
    {
        process.setProgram(qEnvironmentVariable("NOXSHELL_AUTH_TEST_SERVER"));
        process.setArguments(arguments);
        process.start();
        if (!process.waitForStarted(5000)) return false;
        QElapsedTimer elapsed;
        elapsed.start();
        while (!port && elapsed.elapsed() < 5000) {
            readEvents();
            if (port || process.state() == QProcess::NotRunning) break;
            process.waitForReadyRead(100);
        }
        return port != 0;
    }

    void readEvents()
    {
        // connectTo runs synchronously in this harness, so QProcess has not
        // received event-loop notifications while the SSH exchange was pending.
        process.waitForReadyRead(20);
        pending.append(process.readAllStandardOutput());
        for (;;) {
            const auto newline = pending.indexOf('\n');
            if (newline < 0) break;
            const auto event = QJsonDocument::fromJson(pending.left(newline)).object();
            pending.remove(0, newline + 1);
            events.append(event);
            if (event.value("event") == "listening") port = static_cast<quint16>(event.value("port").toInt());
        }
    }

    QStringList startedMethods()
    {
        readEvents();
        QStringList methods;
        for (const auto &event : events) {
            if (event.value("event") == "method_started") methods.append(event.value("method").toString());
        }
        return methods;
    }

    QByteArray error() { return process.readAllStandardError(); }

    quint16 port{};
    QProcess process;
    QByteArray pending;
    QList<QJsonObject> events;
};

struct ConnectionAttempt {
    bool connected{};
    bool passwordRejected{};
    QStringList messages;
    qint64 elapsedMs{};
    qint64 firstOutputMs{-1};
};

noxshell::ServerProfile fixtureProfile(quint16 port)
{
    noxshell::ServerProfile profile;
    profile.name = QStringLiteral("Local authentication fixture");
    profile.connectionMode = noxshell::ConnectionMode::Ssh;
    profile.authentication = noxshell::AuthenticationMethod::Password;
    profile.host = QStringLiteral("127.0.0.1");
    profile.port = port;
    profile.user = QStringLiteral("fixture-user");
    profile.password = QString::fromLatin1(kSyntheticPassword);
    return profile;
}

void trustLocalFixture(noxshell::Libssh2Worker &worker)
{
    // Trust is limited to this ephemeral loopback fixture, never real servers.
    QObject::connect(&worker, &noxshell::Libssh2Worker::hostKeyVerificationRequired,
        &worker, [&worker](const QString &, const QString &) { worker.approveHostKey(true); });
}

ConnectionAttempt attemptConnection(LocalSshServer &server, int timeoutMs,
    const QString &password = QString::fromLatin1(kSyntheticPassword), int cancelAfterMs = -1)
{
    noxshell::Libssh2Worker worker(nullptr, timeoutMs);
    ConnectionAttempt attempt;
    QObject::connect(&worker, &noxshell::Libssh2Worker::passwordAuthenticationRejected,
        &worker, [&](quint64) { attempt.passwordRejected = true; });
    QElapsedTimer elapsed;
    QObject::connect(&worker, &noxshell::Libssh2Worker::rawOutputReceived,
        &worker, [&](const QByteArray &) {
            if (attempt.firstOutputMs < 0) attempt.firstOutputMs = elapsed.elapsed();
        });
    std::thread cancellation;
    QObject::connect(&worker, &noxshell::Libssh2Worker::connectionChanged,
        &worker, [&](bool connected, const QString &message) {
            attempt.connected = attempt.connected || connected;
            attempt.messages.append(message);
            if (cancelAfterMs >= 0 && !cancellation.joinable()
                && message.startsWith(QStringLiteral("正在查询"))) {
                cancellation = std::thread([&worker, cancelAfterMs] {
                    std::this_thread::sleep_for(std::chrono::milliseconds(cancelAfterMs));
                    worker.cancelConnection();
                });
            }
        });
    // The fixture uses an ephemeral key and listens exclusively on loopback.
    // Approval is confined to this synthetic test; it does not consult known_hosts.
    trustLocalFixture(worker);
    auto profile = fixtureProfile(server.port);
    profile.password = password;
    elapsed.start();
    worker.connectTo(profile);
    attempt.elapsedMs = elapsed.elapsed();
    if (cancellation.joinable()) cancellation.join();
    worker.disconnectFromHost();
    server.readEvents();
    return attempt;
}
} // namespace

class AuthIntegrationTest final : public QObject {
    Q_OBJECT

private slots:
    void serverToolsResult_data()
    {
        QTest::addColumn<QString>("mode");
        QTest::newRow("normal") << QStringLiteral("normal");
        QTest::newRow("dependency-missing") << QStringLiteral("error");
        QTest::newRow("output-bounded") << QStringLiteral("oversized");
    }
    void recursiveSftpRemoval_data()
    {
        QTest::addColumn<bool>("cancel");
        QTest::newRow("complete") << false;
        QTest::newRow("cancel-partway") << true;
    }
    void recursiveSftpRemoval()
    {
#ifdef Q_OS_WIN
        QSKIP("POSIX OpenSSH fixture");
#else
        QFETCH(bool, cancel);
        if (!QFileInfo::exists("/usr/libexec/sftp-server") && !QFileInfo::exists("/usr/lib/openssh/sftp-server") && !QFileInfo::exists("/usr/lib/ssh/sftp-server"))
            QSKIP("OpenSSH sftp-server unavailable");
        QTemporaryDir temporary; QVERIFY(temporary.isValid());
        const auto base = QFileInfo(temporary.path()).canonicalFilePath();
        const auto root = base + "/.stage";
        QVERIFY(QDir().mkpath(root + "/nested/empty"));
        QFile outside(base + "/keep"); QVERIFY(outside.open(QIODevice::WriteOnly)); outside.write("keep"); outside.close();
        for (int i = 0; i < 40; ++i) {
            QFile file(root + QString("/nested/.file%1").arg(i)); QVERIFY(file.open(QIODevice::WriteOnly)); file.write("temporary");
        }
        QVERIFY(QFile::link(base, root + "/external-link"));
        QVERIFY(QFile::link(root, base + "/parent-link"));
        LocalSshServer server; QVERIFY2(server.start({"-sftp-root", base}), server.error().constData());
        noxshell::Libssh2Worker worker; trustLocalFixture(worker); worker.connectTo(fixtureProfile(server.port));
        QSignalSpy done(&worker, &noxshell::Libssh2Worker::fileOperationFinished), failed(&worker, &noxshell::Libssh2Worker::fileOperationFailed);
        worker.setDesiredRemovalRequest(1);
        worker.removePath(1, base + "/parent-link/nested", true);
        QCOMPARE(failed.count(), 1); QVERIFY(failed.last().last().toString().contains(QStringLiteral("父路径")));
        QVERIFY(QFileInfo::exists(root + "/nested/.file0")); failed.clear();
        worker.setDesiredRemovalRequest(2); worker.setDesiredRemovalRequest(0);
        worker.removePath(2, root, true); QCOMPARE(failed.count(), 1);
        QVERIFY(QFileInfo::exists(root + "/nested/.file0")); failed.clear();
        connect(&worker, &noxshell::Libssh2Worker::fileOperationProgress, &worker,
            [&](quint64, noxshell::RemoteFileOperation, const QString &, quint64 count, quint64) {
                if (cancel && count >= 32) worker.setDesiredRemovalRequest(0);
            });
        worker.setDesiredRemovalRequest(3); worker.removePath(3, root, true);
        if (cancel) {
            QCOMPARE(done.count(), 0); QCOMPARE(failed.count(), 1);
            QVERIFY(failed.last().last().toString().contains(QStringLiteral("已取消")));
            QVERIFY(QFileInfo::exists(root));
            QVERIFY(QDir(root + "/nested").entryList(QDir::Files | QDir::Hidden).size() < 40);
        } else {QCOMPARE(done.count(), 1); QCOMPARE(failed.count(), 0); QVERIFY(!QFileInfo::exists(root));}
        QVERIFY(outside.open(QIODevice::ReadOnly)); QCOMPARE(outside.readAll(), QByteArray("keep"));
        worker.disconnectFromHost();
#endif
    }

    void uploadAndSavePreserveTargetMetadata_data()
    {
        QTest::addColumn<bool>("editor"); QTest::addColumn<bool>("denyMetadata"); QTest::addColumn<bool>("differentGroup");
        QTest::newRow("upload-preserves") << false << false << false;
        QTest::newRow("editor-preserves") << true << false << false;
        QTest::newRow("upload-refuses-metadata-loss") << false << true << false;
        QTest::newRow("editor-refuses-metadata-loss") << true << true << false;
        QTest::newRow("upload-preserves-other-group") << false << false << true;
        QTest::newRow("editor-preserves-other-group") << true << false << true;
        QTest::newRow("upload-refuses-other-group-loss") << false << true << true;
    }
    void uploadAndSavePreserveTargetMetadata()
    {
#ifdef Q_OS_WIN
        QSKIP("OpenSSH SFTP POSIX fixture");
#else
        QFETCH(bool, editor); QFETCH(bool, denyMetadata); QFETCH(bool, differentGroup);
        if (!QFileInfo::exists("/usr/libexec/sftp-server") && !QFileInfo::exists("/usr/lib/openssh/sftp-server") && !QFileInfo::exists("/usr/lib/ssh/sftp-server"))
            QSKIP("Local OpenSSH sftp-server executable is unavailable");
        QTemporaryDir directory; QVERIFY(directory.isValid());
        const auto path = directory.filePath("target");
        const QByteArray original("original target"), incoming("new uploaded content");
        QFile target(path); QVERIFY(target.open(QIODevice::WriteOnly)); target.write(original); target.close();
        if (differentGroup) {
            const auto initialGid = QFileInfo(path).groupId();
            QVector<gid_t> groups(qMax(0, ::getgroups(0, nullptr))); bool changed = false;
            if (!groups.isEmpty() && ::getgroups(groups.size(), groups.data()) >= 0)
                for (const auto group : groups) if (group != initialGid && ::chown(QFile::encodeName(path).constData(), uid_t(-1), group) == 0) {changed = true; break;}
            if (!changed) QSKIP("No alternate writable supplementary group for the temporary fixture");
        }
        QVERIFY(target.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner | QFile::ReadGroup | QFile::ExeGroup | QFile::ExeOther));
        const QFileInfo before(path);
        const auto permissions = before.permissions(); const auto uid = before.ownerId(), gid = before.groupId();
        QFile source(directory.filePath("source")); QVERIFY(source.open(QIODevice::WriteOnly)); source.write(incoming); source.close();
        LocalSshServer server;
        QStringList args{"-sftp-root", directory.path()}; if (denyMetadata) args << "-sftp-deny-metadata";
        QVERIFY2(server.start(args), server.error().constData());
        noxshell::Libssh2Worker worker; trustLocalFixture(worker); worker.connectTo(fixtureProfile(server.port));
        QSignalSpy uploaded(&worker, &noxshell::Libssh2Worker::fileOperationFinished), uploadFailed(&worker, &noxshell::Libssh2Worker::fileOperationFailed);
        QSignalSpy saved(&worker, &noxshell::Libssh2Worker::remoteFileWritten), saveFailed(&worker, &noxshell::Libssh2Worker::remoteFileWriteFailed);
        if (editor) worker.writeFile(1, path, incoming, true); else worker.uploadFile(1, source.fileName(), path, 0);
        if (denyMetadata) {
            QTRY_COMPARE(editor ? saveFailed.count() : uploadFailed.count(), 1);
            const auto error = editor ? saveFailed.last().last().toString() : uploadFailed.last().last().toString();
            QVERIFY2(error.contains(QStringLiteral("未替换原文件")), qPrintable(error));
            QCOMPARE(editor ? saved.count() : uploaded.count(), 0);
        } else QTRY_COMPARE(editor ? saved.count() : uploaded.count(), 1);
        QVERIFY(target.open(QIODevice::ReadOnly)); QCOMPARE(target.readAll(), denyMetadata ? original : incoming); target.close();
        const QFileInfo after(path);
        QCOMPARE(after.permissions(), permissions); QCOMPARE(after.ownerId(), uid); QCOMPARE(after.groupId(), gid);
        worker.disconnectFromHost();
#endif
    }

    void serverToolsResult()
    {
        QFETCH(QString, mode);
        LocalSshServer server;
        QVERIFY(server.start({"-directory-size-mode", mode}));
        noxshell::Libssh2Worker worker; trustLocalFixture(worker); worker.connectTo(fixtureProfile(server.port));
        QSignalSpy result(&worker, &noxshell::Libssh2Worker::serverToolFinished);
        worker.setDesiredDirectorySizeRequest(1);
        worker.runServerTool(1, "# NOXSHELL_SERVER_TOOLS_V1");
        QTRY_COMPARE_WITH_TIMEOUT(result.size(), 1, 6000);
        if (mode == "normal") {
            QVERIFY(result.first().at(2).toString().isEmpty());
            QVERIFY(QJsonDocument::fromJson(result.first().at(1).toByteArray()).isObject());
        } else QVERIFY(!result.first().at(2).toString().isEmpty());
        QVERIFY(result.first().at(1).toByteArray().size() <= 262144);
        worker.disconnectFromHost();
    }
    void serverToolsCancellationAndStaleRequestKeepTerminalAlive()
    {
        LocalSshServer server;
        QVERIFY(server.start({"-directory-size-mode", "normal", "-shell-mode", "echo", "-extra-channel-delay-ms", "100"}));
        noxshell::Libssh2Worker worker; trustLocalFixture(worker); worker.connectTo(fixtureProfile(server.port));
        QSignalSpy result(&worker, &noxshell::Libssh2Worker::serverToolFinished);
        QByteArray terminal;
        connect(&worker, &noxshell::Libssh2Worker::rawOutputReceived, &worker, [&](const QByteArray &data) { terminal += data; });
        worker.setDesiredDirectorySizeRequest(1);
        worker.runServerTool(1, "# NOXSHELL_SERVER_TOOLS_V1 TOOL_WAIT");
        QTRY_VERIFY_WITH_TIMEOUT(([&] {
            server.readEvents(); return std::any_of(server.events.cbegin(), server.events.cend(), [](const auto &e) { return e.value("event") == "tool_started"; });
        }()), 3000);
        worker.sendInput("vi-keeps-input\n");
        QTRY_VERIFY_WITH_TIMEOUT(terminal.contains("vi-keeps-input"), 1500);
        worker.setDesiredDirectorySizeRequest(0);
        QTRY_COMPARE_WITH_TIMEOUT(result.size(), 1, 3000);
        QVERIFY(!result.first().at(2).toString().isEmpty());
        worker.sendInput("after-tool-cancel\n");
        QTRY_VERIFY_WITH_TIMEOUT(terminal.contains("after-tool-cancel"), 1500);
        worker.runServerTool(2, "# NOXSHELL_SERVER_TOOLS_V1"); // canceled before dispatch
        QCOMPARE(result.size(), 2);
        worker.setDesiredDirectorySizeRequest(3);
        worker.runServerTool(3, "# NOXSHELL_SERVER_TOOLS_V1");
        QTRY_COMPARE_WITH_TIMEOUT(result.size(), 3, 3000);
        QVERIFY(result.last().at(2).toString().isEmpty());
        QVERIFY(!terminal.contains("198.51.100.2")); // Exec output never leaks to PTY.
        worker.disconnectFromHost();
    }

    void serverToolsUnresponsiveOpenHasHardDeadline()
    {
        LocalSshServer server;
        QVERIFY(server.start({"-directory-size-mode", "normal", "-extra-channel-delay-ms", "30000"}));
        noxshell::Libssh2Worker worker; trustLocalFixture(worker); worker.connectTo(fixtureProfile(server.port));
        QSignalSpy result(&worker, &noxshell::Libssh2Worker::serverToolFinished);
        QSignalSpy states(&worker, &noxshell::Libssh2Worker::connectionChanged);
        worker.setDesiredDirectorySizeRequest(1);
        QElapsedTimer elapsed; elapsed.start();
        worker.runServerTool(1, "# NOXSHELL_SERVER_TOOLS_V1");
        QTRY_COMPARE_WITH_TIMEOUT(result.size(), 1, 21000);
        QVERIFY(elapsed.elapsed() < 20500);
        QVERIFY(!result.first().at(2).toString().isEmpty());
        QVERIFY(!states.isEmpty());
        QCOMPARE(states.last().at(0).toBool(), false);
    }

    void directorySizeResult_data()
    {
        QTest::addColumn<QString>("mode");
        QTest::newRow("complete") << QStringLiteral("normal");
        QTest::newRow("permission-error-is-not-a-size") << QStringLiteral("error");
        QTest::newRow("bounded-output") << QStringLiteral("oversized");
    }

    void directorySizeResult()
    {
        QFETCH(QString, mode);
        LocalSshServer server;
        QVERIFY(server.start({QStringLiteral("-directory-size-mode"), mode}));
        noxshell::Libssh2Worker worker;
        trustLocalFixture(worker);
        worker.connectTo(fixtureProfile(server.port));
        QSignalSpy result(&worker, &noxshell::Libssh2Worker::directorySizeCalculated);
        worker.setDesiredDirectorySizeRequest(1);
        worker.calculateDirectorySize(1, QStringLiteral("/synthetic"));
        QTRY_COMPARE_WITH_TIMEOUT(result.size(), 1, 4000);
        QCOMPARE(result.first().at(0).toULongLong(), quint64(1));
        if (mode == QStringLiteral("normal")) {
            QCOMPARE(result.first().at(2).toULongLong(), quint64(42 * 1024));
            QVERIFY(result.first().at(3).toString().isEmpty());
        } else QVERIFY(!result.first().at(3).toString().isEmpty());
        worker.disconnectFromHost();
    }

    void directorySizeCancellationKeepsTerminalResponsive()
    {
        LocalSshServer server;
        QVERIFY(server.start({QStringLiteral("-directory-size-mode"), QStringLiteral("mixed"),
            QStringLiteral("-shell-mode"), QStringLiteral("echo")}));
        noxshell::Libssh2Worker worker;
        trustLocalFixture(worker);
        worker.connectTo(fixtureProfile(server.port));
        QSignalSpy result(&worker, &noxshell::Libssh2Worker::directorySizeCalculated);
        QByteArray output;
        connect(&worker, &noxshell::Libssh2Worker::rawOutputReceived, &worker,
            [&](const QByteArray &data) { output += data; });
        worker.setDesiredDirectorySizeRequest(1);
        worker.calculateDirectorySize(1, QStringLiteral("/wait"));
        const auto countEvent = [&](const QString &name) {
            server.readEvents();
            return std::count_if(server.events.cbegin(), server.events.cend(), [&](const auto &event) {
                return event.value("event").toString() == name;
            });
        };
        QTRY_COMPARE_WITH_TIMEOUT(countEvent(QStringLiteral("size_started")), 1, 2000);
        worker.sendInput("terminal-remains-usable\n");
        QTRY_VERIFY_WITH_TIMEOUT(output.contains("terminal-remains-usable"), 1000);
        worker.setDesiredDirectorySizeRequest(2);
        worker.calculateDirectorySize(2, QStringLiteral("/fast"));
        QTRY_COMPARE_WITH_TIMEOUT(result.size(), 1, 2000);
        QCOMPARE(result.first().at(0).toULongLong(), quint64(2));
        QVERIFY(result.first().at(3).toString().isEmpty());
        server.readEvents();
        int stopped = -1, nextStarted = -1;
        for (int index = 0; index < server.events.size(); ++index) {
            const auto event = server.events.at(index);
            if (event.value("event") == "size_stopped") stopped = index;
            if (event.value("event") == "size_started" && !event.value("waiting").toBool()) nextStarted = index;
        }
        QVERIFY(stopped >= 0 && nextStarted > stopped);
        worker.setDesiredDirectorySizeRequest(3);
        worker.calculateDirectorySize(3, QStringLiteral("/wait"));
        QTRY_COMPARE_WITH_TIMEOUT(countEvent(QStringLiteral("size_started")), 3, 2000);
        worker.setDesiredDirectorySizeRequest(0);
        QTRY_COMPARE_WITH_TIMEOUT(countEvent(QStringLiteral("size_stopped")), 2, 2000);
        QCOMPARE(result.size(), 1);
        worker.sendInput("terminal-after-cancel\n");
        QTRY_VERIFY_WITH_TIMEOUT(output.contains("terminal-after-cancel"), 1000);
        worker.disconnectFromHost();
    }

    void directorySizeChannelOpenDoesNotConflictWithMetrics()
    {
        LocalSshServer server;
        QVERIFY(server.start({QStringLiteral("-directory-size-mode"), QStringLiteral("normal"),
            QStringLiteral("-metrics-mode"), QStringLiteral("normal"),
            QStringLiteral("-extra-channel-delay-ms"), QStringLiteral("350"),
            QStringLiteral("-shell-mode"), QStringLiteral("echo")}));
        noxshell::Libssh2Worker worker;
        trustLocalFixture(worker);
        worker.connectTo(fixtureProfile(server.port));
        QSignalSpy sizes(&worker, &noxshell::Libssh2Worker::directorySizeCalculated);
        QSignalSpy metrics(&worker, &noxshell::Libssh2Worker::metricsPayloadReceived);
        QByteArray output;
        connect(&worker, &noxshell::Libssh2Worker::rawOutputReceived, &worker,
            [&](const QByteArray &data) { output += data; });
        worker.setDesiredDirectorySizeRequest(8);
        worker.calculateDirectorySize(8, QStringLiteral("/synthetic"));
        worker.collectMetrics(9); // The size channel is still awaiting OPEN_CONFIRMATION.
        worker.sendInput("input-during-channel-open\n");
        QTRY_VERIFY_WITH_TIMEOUT(output.contains("input-during-channel-open"), 1000);
        QTRY_COMPARE_WITH_TIMEOUT(sizes.size(), 1, 4000);
        QTRY_COMPARE_WITH_TIMEOUT(metrics.size(), 1, 4000);
        QCOMPARE(sizes.first().at(2).toULongLong(), quint64(42 * 1024));
        QVERIFY(sizes.first().at(3).toString().isEmpty());
        QVERIFY(metrics.first().at(1).toByteArray().contains("__CPU__"));
        worker.disconnectFromHost();
    }

    void initTestCase()
    {
        const auto server = qEnvironmentVariable("NOXSHELL_AUTH_TEST_SERVER");
        if (server.isEmpty()) QSKIP("Set NOXSHELL_AUTH_TEST_SERVER to the optional local Go SSH fixture executable.");
        QVERIFY2(QFileInfo(server).isExecutable(), qPrintable(QStringLiteral("Fixture is not executable: %1").arg(server)));
    }

    void validCredentials_data()
    {
        QTest::addColumn<QStringList>("arguments");
        QTest::addColumn<QStringList>("expectedMethods");
        QTest::newRow("ordinary-password") << QStringList{"-auth", "password"} << QStringList{"password"};
        QTest::newRow("interactive-password") << QStringList{"-auth", "interactive"} << QStringList{"keyboard-interactive"};
        QTest::newRow("explicit-rejection-allows-interactive-fallback")
            << QStringList{"-auth", "both", "-reject-password"}
            << QStringList{"password", "keyboard-interactive"};
        // This exceeds the original 8-second timeout that triggered the bug.
        QTest::newRow("slow-discovery-over-eight-seconds")
            << QStringList{"-auth", "password", "-none-delay-ms", "9000"}
            << QStringList{"password"};
    }

    void validCredentials()
    {
        QFETCH(QStringList, arguments);
        QFETCH(QStringList, expectedMethods);
        LocalSshServer server;
        QVERIFY2(server.start(arguments), server.error().constData());
        const auto attempt = attemptConnection(server, 30000);
        QVERIFY2(attempt.connected, qPrintable(attempt.messages.join('\n')));
        QCOMPARE(server.startedMethods(), expectedMethods);
    }

    void unicodePasswordIsSentByteForByte_data()
    {
        QTest::addColumn<QString>("method");
        QTest::newRow("ordinary") << QStringLiteral("password");
        QTest::newRow("interactive") << QStringLiteral("interactive");
    }

    void unicodePasswordIsSentByteForByte()
    {
        QFETCH(QString, method);
        LocalSshServer server;
        QVERIFY2(server.start({"-auth", method, "-password-case", "unicode"}), server.error().constData());
        const auto attempt = attemptConnection(server, 5000, QStringLiteral("  SSH。密码é！'\u00a0🔑 $();  "));
        QVERIFY2(attempt.connected, qPrintable(attempt.messages.join('\n')));
        QVERIFY(!attempt.passwordRejected);
    }

    void metricsCollectionIsBoundedAndShellRemainsUsable_data()
    {
        QTest::addColumn<QString>("mode");
        QTest::newRow("normal") << QStringLiteral("normal");
        QTest::newRow("oversized") << QStringLiteral("oversized");
    }

    void connectionStatesRetainTheirAttemptGeneration()
    {
        LocalSshServer server;
        QVERIFY2(server.start({"-auth", "password"}), server.error().constData());
        noxshell::Libssh2Worker worker;
        trustLocalFixture(worker);
        QSignalSpy states(&worker, &noxshell::Libssh2Worker::connectionChanged);
        const auto generation = worker.connectionGeneration();
        worker.connectTo(fixtureProfile(server.port), generation);
        QVERIFY(!states.isEmpty());
        QVERIFY(states.last().at(0).toBool());
        worker.cancelConnection();
        QVERIFY(worker.connectionGeneration() != generation);
        worker.disconnectFromHost();
        QVERIFY(!states.last().at(0).toBool());
        // Even a queued old disconnect must identify its original attempt.
        for (const auto &event : states) QCOMPARE(event.at(2).toULongLong(), generation);
    }

    void metricsCollectionIsBoundedAndShellRemainsUsable()
    {
        QFETCH(QString, mode);
        LocalSshServer server;
        QVERIFY2(server.start({"-auth", "password", "-shell-mode", "echo", "-metrics-mode", mode}), server.error().constData());
        noxshell::Libssh2Worker worker;
        trustLocalFixture(worker);
        QSignalSpy output(&worker, &noxshell::Libssh2Worker::rawOutputReceived);
        QSignalSpy samples(&worker, &noxshell::Libssh2Worker::metricsPayloadReceived);
        QSignalSpy failures(&worker, &noxshell::Libssh2Worker::metricsCollectionFailed);
        worker.connectTo(fixtureProfile(server.port));
        QElapsedTimer elapsed;
        elapsed.start();
        worker.collectMetrics(1);
        QVERIFY2(elapsed.elapsed() < 5000, "Metric collection must be bounded");
        if (mode == QStringLiteral("oversized")) {
            QCOMPARE(samples.size(), 0);
            QCOMPARE(failures.size(), 1);
            QVERIFY(failures.first().at(1).toString().contains(QStringLiteral("512 KiB")));
        } else {
            QCOMPARE(failures.size(), 0);
            QCOMPARE(samples.size(), 1);
            QVERIFY(samples.first().at(1).toByteArray().contains("__DISK__"));
            worker.collectMetrics(2);
            QCOMPARE(samples.size(), 2);
            QVERIFY(!samples.last().at(1).toByteArray().contains("__DISK__"));
            QVERIFY(!samples.last().at(1).toByteArray().contains("__PROC__"));
        }
        output.clear();
        worker.sendInput("interactive-after-metrics\n");
        auto hasEcho = [&] {
            QByteArray bytes;
            for (const auto &event : output) bytes += event.first().toByteArray();
            return bytes.contains("interactive-after-metrics");
        };
        QTRY_VERIFY_WITH_TIMEOUT(hasEcho(), 2000);
    }

    void algorithmCompatibility_data()
    {
        QTest::addColumn<QStringList>("arguments");
        QTest::newRow("ed25519-curve25519-aes128gcm") << QStringList{
            "-host-key", "ed25519", "-kex", "curve25519-sha256", "-cipher", "aes128-gcm@openssh.com"};
        QTest::newRow("ecdsa-p256-aes256ctr") << QStringList{
            "-host-key", "ecdsa", "-kex", "ecdh-sha2-nistp256", "-cipher", "aes256-ctr"};
        QTest::newRow("rsa-sha256-group14-aes128ctr") << QStringList{
            "-host-key", "rsa256", "-kex", "diffie-hellman-group14-sha256", "-cipher", "aes128-ctr"};
        QTest::newRow("rsa-sha512-curve25519-aes256gcm") << QStringList{
            "-host-key", "rsa512", "-kex", "curve25519-sha256", "-cipher", "aes256-gcm@openssh.com"};
    }

    void algorithmCompatibility()
    {
        QFETCH(QStringList, arguments);
        LocalSshServer server;
        QVERIFY2(server.start(arguments), server.error().constData());
        const auto attempt = attemptConnection(server, 5000);
        QVERIFY2(attempt.connected, qPrintable(attempt.messages.join('\n')));
        QVERIFY(attempt.firstOutputMs >= 0);
        qInfo("Local connect: %lld ms; first terminal output: %lld ms", attempt.elapsedMs, attempt.firstOutputMs);
    }

    void hostKeyMismatchNeverSendsCredentials()
    {
        LocalSshServer server;
        QVERIFY2(server.start({}), server.error().constData());
        noxshell::Libssh2Worker worker;
        QSignalSpy changes(&worker, &noxshell::Libssh2Worker::connectionChanged);
        QSignalSpy verification(&worker, &noxshell::Libssh2Worker::hostKeyVerificationRequired);
        auto profile = fixtureProfile(server.port);
        profile.expectedFingerprint = QStringLiteral("SHA256:deliberately-wrong-test-fingerprint");
        worker.connectTo(profile);
        QVERIFY(!changes.isEmpty());
        QVERIFY(!changes.last().at(0).toBool());
        QVERIFY(changes.last().at(1).toString().contains(QStringLiteral("指纹")));
        QCOMPARE(verification.count(), 0);
        QVERIFY(server.startedMethods().isEmpty());
    }

    void reconnectAndEchoWithRekey()
    {
        noxshell::Libssh2Worker worker;
        trustLocalFixture(worker);
        QSignalSpy changes(&worker, &noxshell::Libssh2Worker::connectionChanged);
        QByteArray output;
        QObject::connect(&worker, &noxshell::Libssh2Worker::rawOutputReceived,
            &worker, [&](const QByteArray &chunk) { output.append(chunk); });
        for (int iteration = 0; iteration < 5; ++iteration) {
            LocalSshServer server;
            QVERIFY2(server.start({"-shell-mode", "echo", "-rekey-bytes", "65536"}), server.error().constData());
            worker.connectTo(fixtureProfile(server.port));
            QVERIFY2(changes.last().at(0).toBool(), qPrintable(changes.last().at(1).toString()));
            QTRY_VERIFY_WITH_TIMEOUT(output.contains("fixture-user@localtest:~$ "), 2000);
            output.clear();
            const QByteArray input = QByteArray::number(iteration) + QByteArray(256 * 1024, 'x') + "end-marker\n";
            worker.sendInput(input);
            QTRY_COMPARE_WITH_TIMEOUT(output, input, 5000);
            worker.disconnectFromHost();
            QVERIFY(!changes.last().at(0).toBool());
            output.clear();
        }
    }

    void blockedInput_data()
    {
        QTest::addColumn<bool>("cancel");
        QTest::newRow("bounded-stall-timeout") << false;
        QTest::newRow("cancel-stalled-write") << true;
    }

    void blockedInput()
    {
        QFETCH(bool, cancel);
        LocalSshServer server;
        QVERIFY2(server.start({"-shell-mode", "no-read"}), server.error().constData());
        noxshell::Libssh2Worker worker(nullptr, 5000, cancel ? 8000 : 1000);
        trustLocalFixture(worker);
        QSignalSpy changes(&worker, &noxshell::Libssh2Worker::connectionChanged);
        worker.connectTo(fixtureProfile(server.port));
        QVERIFY(changes.last().at(0).toBool());
        std::thread cancellation;
        if (cancel) {
            cancellation = std::thread([&worker] {
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
                worker.cancelConnection();
            });
        }
        QElapsedTimer elapsed;
        elapsed.start();
        // Larger than the server's receive window; the server never consumes it.
        worker.sendInput(QByteArray(8 * 1024 * 1024, 'x'));
        const auto duration = elapsed.elapsed();
        if (cancellation.joinable()) cancellation.join();
        QVERIFY(!changes.last().at(0).toBool());
        const auto message = changes.last().at(1).toString();
        QVERIFY2(message.contains(cancel ? QStringLiteral("连接已取消") : QStringLiteral("不会自动重发")), qPrintable(message));
        QVERIFY2(duration < (cancel ? 1500 : 3500), qPrintable(QString::number(duration)));
        if (!cancel) QVERIFY(duration >= 900);
        qInfo("Blocked input %s returned in %lld ms", cancel ? "cancellation" : "timeout", duration);
    }

    void outputFloodHasBoundedBatchesAndFairStderr()
    {
        LocalSshServer server;
        QVERIFY2(server.start({"-shell-mode", "flood"}), server.error().constData());
        noxshell::Libssh2Worker worker;
        trustLocalFixture(worker);
        QSignalSpy changes(&worker, &noxshell::Libssh2Worker::connectionChanged);
        qsizetype bytes = 0;
        bool stderrSeen = false;
        QObject::connect(&worker, &noxshell::Libssh2Worker::rawOutputReceived,
            &worker, [&](const QByteArray &chunk) {
                bytes += chunk.size();
                stderrSeen = stderrSeen || chunk.contains("stderr-fairness-marker");
            });
        worker.connectTo(fixtureProfile(server.port));
        QVERIFY(changes.last().at(0).toBool());
        QTest::qWait(100);
        const auto before = bytes;
        bool received = false;
        QVERIFY(QMetaObject::invokeMethod(&worker, "drainChannel", Qt::DirectConnection, Q_RETURN_ARG(bool, received)));
        QVERIFY(received);
        QVERIFY(bytes - before <= 2 * 64 * 1024);
        QTRY_VERIFY_WITH_TIMEOUT(stderrSeen, 1500);
        bool queuedOperationRan = false;
        QTimer::singleShot(0, &worker, [&] {
            worker.resizePty(100, 30, 0, 0);
            worker.disconnectFromHost();
            queuedOperationRan = true;
        });
        QElapsedTimer elapsed;
        elapsed.start();
        QTRY_VERIFY_WITH_TIMEOUT(queuedOperationRan, 1000);
        QVERIFY(elapsed.elapsed() < 1000);
        QVERIFY(!changes.last().at(0).toBool());
    }

    void finalOutputIsNotTruncatedAtEof_data()
    {
        QTest::addColumn<QString>("mode");
        QTest::newRow("channel-eof") << QStringLiteral("burst");
        QTest::newRow("channel-and-tcp-close") << QStringLiteral("burst-close");
    }

    void finalOutputIsNotTruncatedAtEof()
    {
        QFETCH(QString, mode);
        LocalSshServer server;
        QVERIFY2(server.start({"-shell-mode", mode}), server.error().constData());
        noxshell::Libssh2Worker worker;
        trustLocalFixture(worker);
        QSignalSpy changes(&worker, &noxshell::Libssh2Worker::connectionChanged);
        QByteArray output;
        QObject::connect(&worker, &noxshell::Libssh2Worker::rawOutputReceived,
            &worker, [&](const QByteArray &chunk) { output.append(chunk); });
        worker.connectTo(fixtureProfile(server.port));
        QTRY_VERIFY_WITH_TIMEOUT(!changes.last().at(0).toBool(), 5000);
        const bool hasMarkers = output.contains("stderr-tail-marker\n")
            && output.startsWith("fixture-user@localtest:~$ ");
        const bool hasExpectedSize = output.size()
            == 1024 * 1024 + QByteArray("fixture-user@localtest:~$ stderr-tail-marker\n").size();
        output.remove(0, QByteArray("fixture-user@localtest:~$ ").size());
        output.replace("stderr-tail-marker\n", "");
#if LIBSSH2_VERSION_NUM <= 0x010B01
        // A distinct upstream limitation, not fixed by the bounded-read patch:
        // 1.11.1 channel_read returns transport EOF errors before delivering
        // already buffered packets. Preserve this reproducer as an explicit
        // expected failure; an unexpected pass requires removing the exception.
        QEXPECT_FAIL("channel-and-tcp-close", "Known libssh2 <= 1.11.1 limitation: immediate TCP close can hide buffered final output; not fixed", Continue);
#endif
        QVERIFY(hasMarkers && hasExpectedSize && output == QByteArray(1024 * 1024, 'x'));
    }

    void abruptDisconnectIsReportedAndCanReconnect()
    {
        noxshell::Libssh2Worker worker;
        trustLocalFixture(worker);
        QSignalSpy changes(&worker, &noxshell::Libssh2Worker::connectionChanged);
        LocalSshServer droppingServer;
        QVERIFY2(droppingServer.start({"-shell-mode", "reset"}), droppingServer.error().constData());
        worker.connectTo(fixtureProfile(droppingServer.port));
        QVERIFY(changes.last().at(0).toBool());
        QTRY_VERIFY_WITH_TIMEOUT(!changes.last().at(0).toBool(), 2000);
        LocalSshServer healthyServer;
        QVERIFY2(healthyServer.start({}), healthyServer.error().constData());
        worker.connectTo(fixtureProfile(healthyServer.port));
        QVERIFY2(changes.last().at(0).toBool(), qPrintable(changes.last().at(1).toString()));
        worker.disconnectFromHost();
    }

    void discoveryTimeoutDoesNotAttemptAuthentication()
    {
        LocalSshServer server;
        QVERIFY2(server.start({"-auth", "both", "-none-delay-ms", "3000"}), server.error().constData());
        const auto attempt = attemptConnection(server, 1000);
        const auto messages = attempt.messages.join('\n');
        QVERIFY(!attempt.connected);
        QVERIFY2(messages.contains(QStringLiteral("SSH 认证方式协商")), qPrintable(messages));
        QVERIFY2(messages.contains(QStringLiteral("超时")), qPrintable(messages));
        QVERIFY2(!messages.contains(QStringLiteral("正在使用 password 认证")), qPrintable(messages));
        QVERIFY2(!messages.contains(QStringLiteral("正在使用 keyboard-interactive 认证")), qPrintable(messages));
        QVERIFY2(attempt.elapsedMs < 2500, qPrintable(messages));
        QVERIFY(server.startedMethods().isEmpty());
    }

    void passwordTimeoutDoesNotTryInteractiveAuthentication()
    {
        LocalSshServer server;
        QVERIFY2(server.start({"-auth", "both", "-password-delay-ms", "3000"}), server.error().constData());
        const auto attempt = attemptConnection(server, 1000);
        const auto messages = attempt.messages.join('\n');
        QVERIFY(!attempt.connected);
        QVERIFY2(messages.contains(QStringLiteral("超时")), qPrintable(messages));
        QVERIFY2(!messages.contains(QStringLiteral("正在使用 keyboard-interactive 认证")), qPrintable(messages));
        QVERIFY2(attempt.elapsedMs < 2500, qPrintable(messages));
        QCOMPARE(server.startedMethods(), QStringList{"password"});
    }

    void incorrectPasswordIsReportedAsAuthenticationFailure()
    {
        LocalSshServer server;
        QVERIFY2(server.start({"-auth", "password"}), server.error().constData());
        const auto attempt = attemptConnection(server, 5000, QStringLiteral("deliberately-wrong-test-password"));
        const auto messages = attempt.messages.join('\n');
        QVERIFY(!attempt.connected);
        QVERIFY(attempt.passwordRejected);
        QVERIFY2(messages.contains(QStringLiteral("SSH 认证失败")), qPrintable(messages));
        QVERIFY2(messages.contains(QStringLiteral("libssh2 -18")), qPrintable(messages));
        QVERIFY2(!messages.contains(QStringLiteral("超时")), qPrintable(messages));
        QCOMPARE(server.startedMethods(), QStringList{"password"});
    }

    void cancelPendingDiscoveryReturnsPromptly()
    {
        LocalSshServer server;
        QVERIFY2(server.start({"-auth", "both", "-none-delay-ms", "3000"}), server.error().constData());
        const auto attempt = attemptConnection(server, 30000, QString::fromLatin1(kSyntheticPassword), 200);
        const auto messages = attempt.messages.join('\n');
        QVERIFY(!attempt.connected);
        QVERIFY2(messages.contains(QStringLiteral("连接已取消")), qPrintable(messages));
        QVERIFY2(attempt.elapsedMs < 1000, qPrintable(QStringLiteral("Cancellation took %1 ms\n%2").arg(attempt.elapsedMs).arg(messages)));
        QVERIFY2(!messages.contains(QStringLiteral("正在使用 password 认证")), qPrintable(messages));
        QVERIFY2(!messages.contains(QStringLiteral("正在使用 keyboard-interactive 认证")), qPrintable(messages));
        QVERIFY(server.startedMethods().isEmpty());
    }

    void staleConnectionGenerationDoesNotOpenSocket()
    {
        QTcpServer listener;
        QVERIFY(listener.listen(QHostAddress::LocalHost, 0));
        noxshell::Libssh2Worker worker;
        const auto queuedGeneration = worker.connectionGeneration();
        worker.cancelConnection();
        QSignalSpy changes(&worker, &noxshell::Libssh2Worker::connectionChanged);
        noxshell::ServerProfile profile;
        profile.host = QStringLiteral("127.0.0.1");
        profile.port = listener.serverPort();
        profile.user = QStringLiteral("fixture-user");
        profile.password = QString::fromLatin1(kSyntheticPassword);
        worker.connectTo(profile, queuedGeneration);
        QCOMPARE(changes.count(), 0);
        QVERIFY(!listener.waitForNewConnection(150));
        QVERIFY(!listener.hasPendingConnections());
    }
};

QTEST_GUILESS_MAIN(AuthIntegrationTest)
#include "AuthIntegrationTest.moc"
