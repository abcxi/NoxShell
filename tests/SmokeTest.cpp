#include "../src/core/LinuxMetrics.h"
#include "../src/core/AppLogger.h"
#include "../src/core/CredentialStore.h"
#include "../src/core/DirectorySizeCommand.h"
#include "../src/core/FileTransferTask.h"
#include "../src/core/MetricHistory.h"
#include "../src/core/MetricsCollectionPolicy.h"
#include "../src/core/RdpLauncher.h"
#include "../src/core/RemoteDirectoryFallback.h"
#include "../src/core/SshSession.h"
#include "../src/core/ServerRepository.h"
#include "../src/core/SavedCredentialManager.h"
#include "../src/ui/CredentialManagerPanel.h"
#include "../src/ui/AppTheme.h"
#include "../src/ui/Application.h"
#include "../src/ui/CommandHistoryPanel.h"
#include "../src/ui/CredentialInput.h"
#include "../src/ui/FilePanel.h"
#include "../src/ui/FilePermissionDialog.h"
#include "../src/ui/HostSidebar.h"
#include "../src/ui/MainWindow.h"
#include "../src/ui/MetricCard.h"
#include "../src/ui/NetworkRateChart.h"
#include "../src/ui/RemoteFileEditor.h"
#include "../src/ui/RemotePathEdit.h"
#include "../src/ui/RdpDialog.h"
#include "../src/ui/SearchMarkerScrollBar.h"
#include "../src/ui/ServerDialog.h"
#include "../src/ui/SystemDetailPanel.h"
#include "../src/ui/TerminalPanel.h"
#include "../src/ui/ServerToolsDialog.h"
#include "../src/ui/SoftwareInstallDialog.h"
#include "../src/core/ServerTools.h"
#include "../src/ui/TerminalSettingsDialog.h"
#include "../src/ui/SettingsPage.h"
#include "../src/ui/AgentPanel.h"
#include "../src/core/AppSettings.h"
#include "../src/core/SafeRemoval.h"
#include "../src/core/ProxyTunnel.h"
#include "../src/core/LocalAgentProcess.h"
#include "../src/core/TcpLatencyProbe.h"
#include "../src/core/AgentMcpStdio.h"
#include <QTcpServer>
#include <QTcpSocket>
#include <QTextBrowser>
#include <future>
#include <thread>
#include "../src/ui/TerminalWorkspace.h"
#include "../src/core/LocalHost.h"
#include "../src/ui/TransferQueuePanel.h"
#include "../src/ui/TerminalView.h"
#include "../src/ui/TerminalInputSourceScope.h"
#include "../src/ui/VtTerminalModel.h"

#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QCheckBox>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QFileOpenEvent>
#include <QCryptographicHash>
#include <QCursor>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QEventLoop>
#include <QDoubleSpinBox>
#include <QCompleter>
#include <QKeySequenceEdit>
#include <QSlider>
#include <QShortcut>
#include <QDir>
#include <QDesktopServices>
#include <QFile>
#include <QFontComboBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QHelpEvent>
#include <QToolTip>
#include <QTabWidget>
#include <QIcon>
#include <QImage>
#include <QInputMethodEvent>
#include <QLabel>
#include <QInputDialog>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLayout>
#include <QLineEdit>
#include <QLocalServer>
#include <QLocalSocket>
#include <QListWidget>
#include <QListView>
#include <QMimeData>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QProgressDialog>
#include <QProcess>
#include <QRadioButton>
#include <QScrollBar>
#include <QScrollArea>
#include <QScreen>
#include <QScopeGuard>
#include <QSettings>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QSplitter>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QStyleOptionComboBox>
#include <QPushButton>
#include <QTabBar>
#include <QTemporaryDir>
#include <QTimer>
#include <QTextBlock>
#include <QTextLayout>
#include <QToolBar>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QUrl>
#include <QUrlQuery>
#include <QUuid>
#include <QWheelEvent>
#include <QtTest>

#include <algorithm>

#ifdef Q_OS_MACOS
bool nativeProbeTerminalMarkText(QWidget *terminal, const QString &text);
bool nativeProbeTerminalCommitText(QWidget *terminal, const QString &text);
bool nativeProbeTerminalEscape(QWidget *terminal);
bool nativeProbeTerminalCommandV(QWidget *terminal);
bool nativeProbeTerminalOptionArrow(QWidget *terminal, bool left);
bool nativeProbeTitlebarClick(QWidget *window, const QString &identifier);
bool nativeProbeTitlebarControlExists(QWidget *window, const QString &identifier);
bool nativeProbeTitlebarSelect(QWidget *window, int index, int mode);
bool nativeProbeTitlebarTabMenu(QWidget *window, int index, const QString &actionName);
bool nativeProbeSelectTheme(QWidget *window, int mode);
bool nativeProbeCaptureWindow(QWidget *window, const QString &path);
#endif
#include <functional>
#include <utility>

#ifdef Q_OS_MACOS
#include <Security/Security.h>
#include <QJsonDocument>
#include <QJsonObject>
#endif

static noxshell::ui::FilePanel *activeFilePanel(QWidget *window)
{
    auto *stack = window->findChild<QStackedWidget *>(QStringLiteral("terminalSessionStack"));
    auto *group = stack ? stack->currentWidget() : nullptr;
    auto *pane = group ? group->property("activeTerminalPane").value<QWidget *>() : nullptr;
    return pane ? pane->findChild<noxshell::ui::FilePanel *>() : nullptr;
}

class MemoryCredentialStore final : public noxshell::CredentialStore {
public:
    bool save(const QString &reference, const noxshell::CredentialSecret &secret) override
    {
        ++saveCalls;
        if (failSaves) { error = QStringLiteral("测试存储不可写"); return false; }
        error.clear();
        secrets.insert(reference, secret);
        return true;
    }

    noxshell::CredentialSecret load(const QString &reference) override
    {
        ++loadCalls;
        // Exercise provider reentrancy/cancellation, without real Keychain UI.
        if (auto callback = std::exchange(onLoad, {})) callback();
        error = failLoads ? QStringLiteral("测试凭据库已锁定") : QString{};
        return failLoads ? noxshell::CredentialSecret{} : secrets.value(reference);
    }

    bool remove(const QString &reference) override
    {
        error.clear();
        secrets.remove(reference);
        return true;
    }

    QString lastError() const override { return error; }

    QHash<QString, noxshell::CredentialSecret> secrets;
    bool failLoads{};
    bool failSaves{};
    int saveCalls{};
    int loadCalls{};
    std::function<void()> onLoad;
    QString error;
};

class SettingsGuard {
public:
    SettingsGuard(){QSettings s;for(const auto &k:s.allKeys())saved.insert(k,s.value(k));appearance=noxshell::ui::TerminalView::defaultAppearance();}
    ~SettingsGuard(){QSettings s;s.clear();for(auto it=saved.begin();it!=saved.end();++it)s.setValue(it.key(),it.value());s.sync();emit noxshell::AppSettings::instance()->changed({});noxshell::ui::TerminalView::setDefaultAppearance(appearance);noxshell::ui::applyApplicationTheme(noxshell::ui::ThemeMode::Light);}
private:QVariantMap saved;decltype(noxshell::ui::TerminalView::defaultAppearance()) appearance;
};

static bool writeTextFile(const QString &path,const QString &text);

class LocalDirectoryUrlCapture final : public QObject {
    Q_OBJECT
public:
    QList<QUrl> urls;
public slots:
    void capture(const QUrl &url) { urls.append(url); }
};

// Repeated dialogs are answered too, so a regression fails a count assertion
// instead of leaving unattended tests blocked inside a modal event loop.
class CloseDialogResponder {
public:
    explicit CloseDialogResponder(QMessageBox::StandardButton response = QMessageBox::Yes)
        : answer(response)
    {
        QObject::connect(&timer, &QTimer::timeout, &timer, [this] {
            auto *dialog = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (!dialog || last == dialog || responding) return;
            responding = true;
            last = dialog;
            ++count;
            names.append(dialog->objectName());
            texts.append(dialog->text());
            safeDefault &= dialog->defaultButton() == dialog->button(QMessageBox::Cancel);
            if (beforeAnswer) beforeAnswer(dialog);
            if (escape) QTest::keyClick(dialog, Qt::Key_Escape);
            else if (auto *button = dialog->button(answer)) button->click();
            else dialog->reject();
            responding = false;
        });
        timer.start(5);
    }
    QTimer timer;
    QPointer<QMessageBox> last;
    QMessageBox::StandardButton answer;
    QStringList names, texts;
    int count{};
    bool safeDefault{true};
    bool escape{};
    bool responding{};
    std::function<void(QMessageBox *)> beforeAnswer;
};

static int answerClose(const std::function<void()> &action)
{
    CloseDialogResponder responder;
    action();
    return responder.count;
}

#ifdef Q_OS_MACOS
void nativeProbeCloseWindow(QWidget *window);
void nativeProbeReopenApplication();
void nativeProbeQuitApplication();
bool nativeProbeQuitDialogIsFront(QWidget *dialog);
#endif

// Run a real application event loop in a child process: accepted Quit must
// terminate it, but cancellation/reentrancy/dirty child dialogs must not.
static int runWindowLifecycleProbe(noxshell::ui::Application &app)
{
    QTemporaryDir directory;
    if (!directory.isValid()) return 2;
    MemoryCredentialStore credentials;
    noxshell::ui::MainWindow window(directory.filePath(QStringLiteral("lifecycle.sqlite3")), nullptr, &credentials);
    app.setMainWindow(&window);
    auto *workspace = window.findChild<noxshell::ui::TerminalWorkspace *>();
    if (!workspace) return 3;
    noxshell::ServerProfile profile;
    profile.id = QStringLiteral("lifecycle-demo");
    profile.name = QStringLiteral("关闭测试 · 演示连接");
    profile.connectionMode = noxshell::ConnectionMode::Demo;
    workspace->openOrActivate(profile, true);
    auto *session = workspace->findChild<noxshell::SshSession *>();
    auto *terminal = workspace->findChild<noxshell::ui::TerminalView *>();
    if (!session || !terminal) return 4;
    terminal->feedText(QStringLiteral("buffer-survives-window-hide"));
    window.show();
    int phase = 0;
    int confirmations = 0;
    int quitting = 0;
    bool canceledTransfer = false;
    bool completedTransfer = false;
    const auto downloadPath = directory.filePath(QStringLiteral("hidden-window-download.txt"));
    QObject::connect(session, &noxshell::SshSession::transferTaskChanged, &window,
        [&](const noxshell::FileTransferTask &task) {
            canceledTransfer |= task.state == noxshell::TransferState::Canceled;
            completedTransfer |= task.state == noxshell::TransferState::Completed;
        });
    QObject::connect(&app, &QCoreApplication::aboutToQuit, &window, [&] { ++quitting; });
    QSignalSpy sessionClosed(workspace, &noxshell::ui::TerminalWorkspace::sessionClosed);
    const bool native = QGuiApplication::platformName() == QStringLiteral("cocoa");
    const auto quit = [&] {
#ifdef Q_OS_MACOS
        if (native) { nativeProbeQuitApplication(); return; }
#endif
        app.quit();
    };
    class UnsavedDialog : public QDialog {
    public:
        using QDialog::QDialog;
        bool veto{true};
        void closeEvent(QCloseEvent *event) override { event->setAccepted(!veto); }
    } unsaved(&window);
    QTimer driver;
    driver.setInterval(60);
    QObject::connect(&driver, &QTimer::timeout, &window, [&] {
        driver.stop(); // Modal loops must not advance the probe concurrently.
        const auto fail = [&](int code) { app.exit(code); };
        if (phase == 0) {
            if (!session->isConnected()) { driver.start(); return; }
            session->writeFile(QStringLiteral("/root/hidden-window.txt"), QByteArrayLiteral("demo-only-transfer"), true);
            session->downloadFile(QStringLiteral("/root/hidden-window.txt"), downloadPath);
#ifdef Q_OS_MACOS
            if (native) nativeProbeCloseWindow(&window);
            else window.close();
#else
            window.hide();
#endif
        } else if (phase == 1) {
            if (window.isVisible() || !session->isConnected() || !sessionClosed.isEmpty()) { fail(10); return; }
#ifdef Q_OS_MACOS
            if (native) nativeProbeReopenApplication();
            else app.applicationStateChanged(Qt::ApplicationActive);
#else
            window.show();
#endif
        } else if (phase == 2) {
            if (!window.isVisible() || workspace->sessionCount() != 1
                || !terminal->plainText().contains(QStringLiteral("buffer-survives-window-hide"))) { fail(11); return; }
            if (!completedTransfer || canceledTransfer || !QFileInfo::exists(downloadPath)) { fail(16); return; }
            CloseDialogResponder responder(QMessageBox::Cancel);
            bool nestedIgnored = false;
            responder.beforeAnswer = [&](QMessageBox *) {
                QEvent nested(QEvent::Quit);
                QCoreApplication::sendEvent(&app, &nested);
                nestedIgnored = !nested.isAccepted();
            };
            quit();
            confirmations += responder.count;
            if (responder.count != 1 || !responder.safeDefault || !nestedIgnored) { fail(12); return; }
        } else if (phase == 3) {
            if (!window.isVisible() || !session->isConnected() || quitting) { fail(13); return; }
            // A parented, unsaved editor can veto even after application approval.
            unsaved.show();
            CloseDialogResponder responder;
            quit();
            confirmations += responder.count;
            if (responder.count != 1 || !window.isVisible() || !unsaved.isVisible() || quitting) { fail(14); return; }
            unsaved.veto = false;
            unsaved.close();
#ifdef Q_OS_MACOS
            window.close();
#endif
        } else if (phase == 4) {
            CloseDialogResponder responder;
            bool front = false;
            responder.beforeAnswer = [&](QMessageBox *dialog) {
                front = dialog->windowFlags().testFlag(Qt::WindowStaysOnTopHint)
                    && dialog->windowModality() == Qt::ApplicationModal;
#ifdef Q_OS_MACOS
                if (native) {
                    QElapsedTimer timer;
                    timer.start();
                    while (!nativeProbeQuitDialogIsFront(dialog) && timer.elapsed() < 1000) QTest::qWait(10);
                    front &= nativeProbeQuitDialogIsFront(dialog) && !window.isVisible();
                }
#endif
            };
            quit(); // Quit remains available while the main window is hidden.
            confirmations += responder.count;
            if (!front || responder.count != 1 || responder.names != QStringList{QStringLiteral("applicationQuitConfirmation")}) {
                fail(15); return;
            }
            ++phase;
            return;
        }
        ++phase;
        driver.start();
    });
    QTimer::singleShot(8000, &window, [&] { app.exit(20); });
    driver.start();
    const int result = app.exec();
    app.setMainWindow(nullptr);
    if (result) return result;
    if (phase != 5 || confirmations != 3 || quitting != 1 || credentials.loadCalls != 0
        || !sessionClosed.isEmpty() || canceledTransfer || !completedTransfer) return 21;
    qInfo("NOXSHELL_WINDOW_LIFECYCLE_OK");
    return 0;
}

static bool writeTextFile(const QString &path,const QString &text)
{
    QFile file(path);return file.open(QIODevice::WriteOnly)&&file.write(text.toUtf8())==text.toUtf8().size();
}

static bool loopbackTcpAvailable(QString *error = nullptr)
{
    QTcpServer probe;
    if (probe.listen(QHostAddress::LocalHost, 0)) {
        probe.close();
        return true;
    }
    if (error) *error = probe.errorString();
    return false;
}

static bool localSocketAvailable(QString *error = nullptr)
{
    const auto path = QDir(QDir::tempPath()).filePath(
        QStringLiteral("noxshell-smoke-%1.sock").arg(QUuid::createUuid().toString(QUuid::WithoutBraces)));
    QLocalServer::removeServer(path);
    QLocalServer probe;
    const bool available = probe.listen(path);
    if (!available && error) *error = probe.errorString();
    probe.close();
    QLocalServer::removeServer(path);
    return available;
}

class SmokeTest final : public QObject {
    Q_OBJECT

private slots:
    void asciiCredentialInputNormalizesOnlyNewEdits_data()
    {
        QTest::addColumn<bool>("revealed");
        QTest::newRow("masked") << false;
        QTest::newRow("revealed") << true;
    }

    void asciiCredentialInputNormalizesOnlyNewEdits()
    {
        QFETCH(bool, revealed);
        QLineEdit editor;
        QLabel feedback;
        editor.setEchoMode(revealed ? QLineEdit::Normal : QLineEdit::Password);
        noxshell::ui::configureAsciiCredentialInput(&editor, &feedback);
        QVERIFY(editor.inputMethodHints().testFlag(Qt::ImhLatinOnly));
        QVERIFY(editor.inputMethodHints().testFlag(Qt::ImhSensitiveData));
        QString ascii, fullwidth;
        for (ushort code = 0x21; code <= 0x7e; ++code) {
            ascii.append(QChar(code));
            fullwidth.append(QChar(code + 0xfee0));
        }
        editor.insert(QStringLiteral("  ") + ascii + QStringLiteral("  "));
        QCOMPARE(editor.text(), QStringLiteral("  ") + ascii + QStringLiteral("  "));
        editor.clear();
        editor.insert(fullwidth);
        QCOMPARE(editor.text(), ascii);
        QCOMPARE(editor.cursorPosition(), ascii.size());
        QVERIFY(feedback.text().contains(QStringLiteral("已将")));
        editor.selectAll();
        editor.insert(QStringLiteral("。｡、\u3000\u00a0‘’“”–—…【】"));
        QCOMPARE(editor.text(), QStringLiteral("..,  ''\"\"--...[]"));
        editor.clear();
        QVERIFY(feedback.text().contains(QStringLiteral("仅英文半角")));
        editor.insert(QStringLiteral("Ab cd"));
        editor.setCursorPosition(2);
        editor.insert(QStringLiteral("…"));
        QCOMPARE(editor.text(), QStringLiteral("Ab... cd"));
        QCOMPARE(editor.cursorPosition(), 5);
        editor.setSelection(2, 3);
        editor.insert(QStringLiteral("。"));
        QCOMPARE(editor.text(), QStringLiteral("Ab. cd"));
        QCOMPARE(editor.cursorPosition(), 3);

        // Reject the whole edit, including mixed pastes, without erasing a selection.
        for (const auto &invalid : {QStringLiteral("中文"), QStringLiteral("é"),
                 QStringLiteral("🔑"), QStringLiteral("valid。but中文"),
                 QStringLiteral("line\nbreak"), QStringLiteral("\t")}) {
            editor.setSelection(0, 2);
            editor.insert(invalid);
            QCOMPARE(editor.text(), QStringLiteral("Ab. cd"));
            QVERIFY(feedback.text().contains(QStringLiteral("未写入")));
            QCOMPARE(editor.selectionStart(), 0);
            QCOMPARE(editor.selectedText(), QStringLiteral("Ab"));
        }
        editor.setEchoMode(revealed ? QLineEdit::Password : QLineEdit::Normal);
        QVERIFY(editor.inputMethodHints().testFlag(Qt::ImhLatinOnly));
        editor.selectAll();
        editor.insert(QStringLiteral("Ｓｓｈ１２３。！"));
        QCOMPARE(editor.text(), QStringLiteral("Ssh123.!"));
        editor.insert(QStringLiteral("中"));
        QCOMPARE(editor.text(), QStringLiteral("Ssh123.!"));
        QVERIFY(editor.hasAcceptableInput());
    }

    void asciiCredentialInputHandlesClipboardAndIme()
    {
        QLineEdit editor;
        QLabel feedback;
        editor.setEchoMode(QLineEdit::Password);
        noxshell::ui::configureAsciiCredentialInput(&editor, &feedback);
        const auto *clipboardData = QApplication::clipboard()->mimeData();
        QMap<QString, QByteArray> clipboardBackup;
        if (clipboardData) {
            for (const auto &format : clipboardData->formats()) clipboardBackup.insert(format, clipboardData->data(format));
        }
        const auto restoreClipboard = qScopeGuard([&] {
            auto *restored = new QMimeData;
            for (auto it = clipboardBackup.cbegin(); it != clipboardBackup.cend(); ++it) restored->setData(it.key(), it.value());
            QApplication::clipboard()->setMimeData(restored);
        });
        QApplication::clipboard()->setText(QStringLiteral("  Ａbc。１２３！  "));
        editor.paste();
        QCOMPARE(editor.text(), QStringLiteral("  Abc.123!  "));
        editor.selectAll();
        QApplication::clipboard()->setText(QStringLiteral("abc中文"));
        editor.paste();
        QCOMPARE(editor.text(), QStringLiteral("  Abc.123!  "));
        QVERIFY(feedback.text().contains(QStringLiteral("未写入")));

        editor.clear();
        QInputMethodEvent preedit(QStringLiteral("zhong"), {});
        QApplication::sendEvent(&editor, &preedit);
        QVERIFY(editor.text().isEmpty());
        QInputMethodEvent chineseCommit;
        chineseCommit.setCommitString(QStringLiteral("中文"));
        QApplication::sendEvent(&editor, &chineseCommit);
        QVERIFY(editor.text().isEmpty());
        QVERIFY(feedback.text().contains(QStringLiteral("未写入")));
        QInputMethodEvent punctuationCommit;
        punctuationCommit.setCommitString(QStringLiteral("ＳＳＨ。１２３！"));
        QApplication::sendEvent(&editor, &punctuationCommit);
        QCOMPARE(editor.text(), QStringLiteral("SSH.123!"));
        QCOMPARE(editor.cursorPosition(), 8);
        editor.setEchoMode(QLineEdit::Normal);
        editor.setSelection(3, 1);
        punctuationCommit.setCommitString(QStringLiteral("…"));
        QApplication::sendEvent(&editor, &punctuationCommit);
        QCOMPARE(editor.text(), QStringLiteral("SSH...123!"));
        QCOMPARE(editor.cursorPosition(), 6);
        editor.clear();
        editor.insert(QStringLiteral("base"));
        editor.insert(QStringLiteral("！"));
        QCOMPARE(editor.text(), QStringLiteral("base!"));
        if (editor.isUndoAvailable()) {
            editor.undo();
            QVERIFY(!editor.text().contains(QChar(0xff01)));
            editor.redo();
            QCOMPARE(editor.text(), QStringLiteral("base!"));
        }
    }

    void allCredentialEditorsUseAsciiInputPolicy()
    {
        noxshell::ui::ServerDialog ssh;
        noxshell::ui::RdpDialog rdp;
        MemoryCredentialStore credentials;
        noxshell::ui::TerminalWorkspace workspace(nullptr, &credentials);
        noxshell::ServerProfile profile;
        profile.id = QStringLiteral("ascii-input-only");
        profile.name = profile.id;
        profile.host = QStringLiteral("192.0.2.20");
        profile.connectionMode = noxshell::ConnectionMode::Ssh;
        workspace.openOrActivate(profile, false); // Never connect to an external host.
        const QList<QLineEdit *> editors{
            ssh.findChild<QLineEdit *>(QStringLiteral("passwordEditor")),
            ssh.findChild<QLineEdit *>(QStringLiteral("passphraseEditor")),
            rdp.findChild<QLineEdit *>(QStringLiteral("rdpPasswordEditor")),
            workspace.findChild<QLineEdit *>(QStringLiteral("terminalConnectionPassword"))};
        for (auto *editor : editors) {
            QVERIFY(editor);
            QVERIFY(editor->validator());
            QVERIFY(editor->inputMethodHints().testFlag(Qt::ImhLatinOnly));
            editor->insert(QStringLiteral("Ａbc。１２３！"));
            QCOMPARE(editor->text(), QStringLiteral("Abc.123!"));
            editor->insert(QStringLiteral("中"));
            QCOMPARE(editor->text(), QStringLiteral("Abc.123!"));
        }
    }

    void monitoringScheduleReducesExpensiveRemoteQueries()
    {
        noxshell::MetricsCollectionPolicy policy;
        int processQueries = 0;
        int diskQueries = 0;
        for (int second = 0; second < 60; ++second) {
            const auto command = policy.command(second * 1000);
            QVERIFY(command.contains("/proc/stat"));
            QVERIFY(command.contains("command -v awk"));
            QVERIFY(!command.contains("getconf"));
            QVERIFY(!command.contains("sudo"));
            processQueries += command.contains("ps -eo");
            diskQueries += command.contains("df -Pkl");
        }
        QCOMPARE(processQueries, 12);
        QCOMPARE(diskQueries, 2);
        // An immediate second request must not repeat the expensive queries.
        QVERIFY(!policy.command(59001).contains("ps -eo"));
        policy = {};
        QVERIFY(policy.command(0).contains("df -Pkl"));
    }

    void partialMetricsKeepSlowSectionsWithoutStaleCpuCounters()
    {
        const QByteArray base = "__CPU__\ncpu 10 0 2 50 0 0 0 0\ncpu0 10 0 2 50 0 0 0 0\n"
            "__MEM__\nMemTotal: 1024 kB\nMemAvailable: 512 kB\n__LOAD__\n0.1 0.2 0.3 1/10 22\n";
        noxshell::LinuxMetricsSnapshot previous, current;
        QString error;
        QVERIFY2(noxshell::LinuxMetricsParser::parse(base + "__DISK__\n/dev/test 100 20 80 20% /\n"
            "__PROC__\n42 user 1.0 2.0 10 sh\n", previous, &error), qPrintable(error));
        QCOMPARE(previous.cpuCoreCount, 1); // Derived from /proc/stat, no getconf/nproc process.
        QVERIFY(noxshell::LinuxMetricsParser::parse(base, current));
        current.cpu.user = 25;
        noxshell::LinuxMetricsParser::retainSlowMetrics(current, previous);
        QCOMPARE(current.cpu.user, quint64(25));
        QCOMPARE(current.disks.size(), 1);
        QCOMPARE(current.processes.size(), 1);
        QVERIFY(noxshell::LinuxMetricsParser::parse(base + "__DISK__\n__PROC__\n", current));
        noxshell::LinuxMetricsParser::retainSlowMetrics(current, previous);
        QVERIFY(current.disks.isEmpty());
        QVERIFY(current.processes.isEmpty());
    }

    void lightweightAwkCollectorParsesSyntheticProcFiles()
    {
        const auto awk = QStandardPaths::findExecutable(QStringLiteral("awk"));
        if (awk.isEmpty()) QSKIP("Local awk unavailable; remote command has a grep/cat fallback");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QVERIFY(QDir().mkpath(directory.filePath(QStringLiteral("net"))));
        const QList<QPair<QString, QByteArray>> files{
            {"stat", "cpu 10 0 2 50 0 0 0 0\ncpu0 10 0 2 50 0 0 0 0\nintr 123456\n"},
            {"meminfo", "MemTotal: 1024 kB\nMemAvailable: 512 kB\n"},
            {"loadavg", "0.1 0.2 0.3 1/10 22\n"},
            {"uptime", "42.5 30.0\n"},
            {"net/dev", "eth0: 100 0 0 0 0 0 0 0 200 0 0 0 0 0 0 0\n"},
        };
        QStringList paths;
        for (const auto &item : files) {
            const auto path = directory.filePath(item.first);
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QCOMPARE(file.write(item.second), item.second.size());
            paths.append(path);
        }
        noxshell::MetricsCollectionPolicy policy;
        const auto command = policy.command(0);
        const auto start = command.indexOf("awk '") + 5;
        const auto end = command.indexOf("' /proc/stat", start);
        QVERIFY(start >= 5 && end > start);
        auto program = command.mid(start, end - start);
        auto prefix = directory.path().toUtf8();
        prefix.replace("\\", "\\\\").replace("\"", "\\\"");
        program.replace("/proc", prefix);
        QProcess process;
        process.start(awk, QStringList{QString::fromUtf8(program)} + paths);
        QVERIFY(process.waitForFinished(5000));
        QCOMPARE(process.exitCode(), 0);
        const auto payload = process.readAllStandardOutput();
        QVERIFY(!payload.contains("intr 123456"));
        noxshell::LinuxMetricsSnapshot snapshot;
        QString error;
        QVERIFY2(noxshell::LinuxMetricsParser::parse(payload, snapshot, &error), qPrintable(error));
        QCOMPARE(snapshot.cpuCoreCount, 1);
        QCOMPARE(snapshot.uptimeSeconds, quint64(42));
        QCOMPARE(snapshot.networks.size(), 1);
        QCOMPARE(snapshot.networks.first().transmittedBytes, quint64(200));
    }

    void duplicateDirectoryAndMetricsRequestsAreCoalesced()
    {
        noxshell::SshSession session;
        noxshell::ServerProfile profile;
        profile.name = QStringLiteral("synthetic-request-test");
        profile.host = QStringLiteral("example.invalid");
        profile.user = QStringLiteral("test");
        profile.password = QStringLiteral("synthetic-secret");
        profile.keyPassphrase = QStringLiteral("synthetic-passphrase");
        session.connectTo(profile);
        QTRY_VERIFY(session.isConnected());
        QVERIFY(session.profile().password.isEmpty());
        QVERIFY(session.profile().keyPassphrase.isEmpty());
        QSignalSpy directories(&session, &noxshell::SshSession::directoryListed);
        session.listDirectory(QStringLiteral("/tmp"));
        session.listDirectory(QStringLiteral("/tmp/"));
        QTRY_COMPARE(directories.size(), 1);
        session.listDirectory(QStringLiteral("/tmp"));
        QTRY_COMPARE(directories.size(), 2); // Explicit refresh after completion still works.
        QSignalSpy samples(&session, &noxshell::SshSession::metricSampleReceived);
        session.requestMetrics();
        QTRY_COMPARE(samples.size(), 1);
        QVERIFY(session.lastMetricSample().has_value());
        QCOMPARE(session.lastMetricSample()->capturedAt,
            qvariant_cast<noxshell::MetricSample>(samples.first().first()).capturedAt);
        session.requestMetrics();
        QTest::qWait(30);
        QCOMPARE(samples.size(), 1);
        session.listDirectory(QStringLiteral("/old-host"));
        session.disconnectFromHost();
        QVERIFY(!session.lastMetricSample().has_value());
        QTest::qWait(50);
        QCOMPARE(directories.size(), 2);
    }

    void streamedTerminalSearchRefreshesInBatches()
    {
        noxshell::ui::TerminalView view;
        view.resize(800, 400);
        view.show();
        view.showSearch();
        auto *input = view.findChild<QLineEdit *>(QStringLiteral("terminalSearchInput"));
        auto *timer = view.findChild<QTimer *>(QStringLiteral("terminalSearchRefreshTimer"));
        QVERIFY(input);
        QVERIFY(timer);
        input->setText(QStringLiteral("needle"));
        QSignalSpy refreshes(timer, &QTimer::timeout);
        for (int index = 0; index < 200; ++index) view.feedData("needle\r\n");
        QCOMPARE(refreshes.size(), 0);
        QCOMPARE(view.searchMatchCount(), 0);
        QTRY_COMPARE(view.searchMatchCount(), 200);
        QCOMPARE(refreshes.size(), 1);
        view.feedData("needle\r\n");
        view.findNext(); // Navigation must flush pending matches immediately.
        QCOMPARE(view.searchMatchCount(), 201);
        QVERIFY(!timer->isActive());
        view.feedData("needle\r\n");
        view.hideSearch();
        QVERIFY(!timer->isActive());
        QCOMPARE(view.searchMatchCount(), 0);
    }

    void localCredentialRoundTripWithSyntheticEntryOnly()
    {
#ifdef Q_OS_MACOS
        QTemporaryDir vaultDirectory;
        QVERIFY(vaultDirectory.isValid());
        noxshell::CredentialStore store(vaultDirectory.path(), noxshell::CredentialStore::LegacyReader{}, nullptr);
        const auto reference = QStringLiteral("noxshell-test-owned-") + QUuid::createUuid().toString(QUuid::WithoutBraces);
        const auto cleanup = qScopeGuard([&] { store.remove(reference); });
        // Each step runs in a fresh bounded process: verifies storage across app
        // restarts, not a memory cache. Every operation starts with interaction ON.
        for (const auto &operation : {"create", "read", "read", "read", "update", "read-updated", "delete", "delete"}) {
            QProcess probe;
            probe.start(QCoreApplication::applicationFilePath(),
                {QStringLiteral("--owned-vault-probe"), reference, QString::fromLatin1(operation), vaultDirectory.path()});
            if (!probe.waitForFinished(5000)) {
                probe.kill();
                probe.waitForFinished(1000);
                QFAIL("Local vault operation exceeded five seconds");
            }
            QCOMPARE(probe.exitStatus(), QProcess::NormalExit);
            QVERIFY2(probe.exitCode() == 0, qPrintable(QStringLiteral("%1: exit %2").arg(QString::fromLatin1(operation)).arg(probe.exitCode())));
        }
#else
        QSKIP("macOS-only local credential backend");
#endif
    }

    void inaccessibleLegacyCredentialNeverOpensAuthorization()
    {
#ifdef Q_OS_MACOS
        if (!qEnvironmentVariableIsSet("NOXSHELL_TEST_NATIVE_KEYCHAIN")) {
            QSKIP("Legacy Keychain compatibility test uses one opt-in synthetic entry only");
        }
        const auto reference = QStringLiteral("noxshell-test-legacy-")
            + QUuid::createUuid().toString(QUuid::WithoutBraces);
        const auto runSecurity = [](const QStringList &arguments) {
            QProcess process;
            process.start(QStringLiteral("/usr/bin/security"), arguments);
            if (!process.waitForFinished(10000)) {
                process.kill();
                process.waitForFinished(1000);
                return false;
            }
            return process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
        };
        const auto cleanup = qScopeGuard([&] {
            runSecurity({QStringLiteral("delete-generic-password"), QStringLiteral("-s"),
                QStringLiteral("com.noxshell.ops.ssh"), QStringLiteral("-a"), reference});
        });
        // Reproduce the pre-0.2.62 creator/ACL. The only argv secret here is a
        // fixed, synthetic test value; production writes continue using SecItem.
        const auto password = QStringLiteral("legacy-synthetic-only 中文 $();");
        const auto keyPassphrase = QStringLiteral("legacy-synthetic-passphrase");
        const auto payload = QJsonDocument(QJsonObject{
            {QStringLiteral("password"), password}, {QStringLiteral("keyPassphrase"), keyPassphrase}})
            .toJson(QJsonDocument::Compact).toBase64();
        QVERIFY(runSecurity({QStringLiteral("add-generic-password"), QStringLiteral("-s"),
            QStringLiteral("com.noxshell.ops.ssh"), QStringLiteral("-a"), reference,
            QStringLiteral("-w"), QString::fromLatin1(payload)}));
        // A separate bounded process catches accidental dialogs/hangs without
        // blocking the test runner or skipping cleanup of the synthetic item.
        QProcess probe;
        QTemporaryDir vaultDirectory;
        QVERIFY(vaultDirectory.isValid());
        probe.start(QCoreApplication::applicationFilePath(),
            {QStringLiteral("--silent-keychain-probe"), reference, vaultDirectory.path()});
        if (!probe.waitForFinished(5000)) {
            probe.kill();
            probe.waitForFinished(1000);
            QFAIL("Silent credential read exceeded 5 seconds; possible unexpected authorization UI");
        }
        QCOMPARE(probe.exitStatus(), QProcess::NormalExit);
        QCOMPARE(probe.exitCode(), 0);
        noxshell::CredentialStore store(vaultDirectory.filePath(QStringLiteral("missing")), nullptr);
        runSecurity({QStringLiteral("delete-generic-password"), QStringLiteral("-s"),
            QStringLiteral("com.noxshell.ops.ssh"), QStringLiteral("-a"), reference});
        QVERIFY(store.load(reference).password.isEmpty());
        QVERIFY(!store.lastError().isEmpty());
        QVERIFY(!store.authorizationRequired());
#else
        QSKIP("macOS-only legacy Keychain compatibility");
#endif
    }

    void applicationBrandIsNoxShell()
    {
        QCOMPARE(QApplication::applicationName(), QStringLiteral("玄壳"));
        QCOMPARE(QApplication::organizationName(), QStringLiteral("NoxShell"));
        QCOMPARE(QApplication::applicationVersion(), QString::fromLatin1(NOXSHELL_APP_VERSION));
    }

    void applicationIconResourceLoadsAtDockSize()
    {
        const QImage image(QStringLiteral(":/assets/app-icon.png"));
        QVERIFY(!image.isNull());
        QVERIFY(image.hasAlphaChannel());
        QCOMPARE(image.pixelColor(0, 0).alpha(), 0);
        const QIcon icon(QStringLiteral(":/assets/app-icon.png"));
        QVERIFY(!icon.isNull());
        const auto pixmap = icon.pixmap(QSize(128, 128));
        QVERIFY(!pixmap.isNull());
        QCOMPARE(pixmap.size(), QSize(128, 128));
    }

    void workspaceSurfacesConnectWithoutHeavyBorders_data()
    {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }

    void workspaceSurfacesConnectWithoutHeavyBorders()
    {
        QFETCH(bool, dark);
        using namespace noxshell;
        using namespace noxshell::ui;
        SettingsGuard guard;
        AppSettings::instance()->setValue("general/openTerminal", false);
        AppSettings::instance()->setValue("files/autoSave", false);
        QTemporaryDir directory;
        MemoryCredentialStore credentials;
        MainWindow window(directory.filePath("workspace-surfaces.sqlite"), nullptr, &credentials);
        window.resize(1500, 960); window.show();
        const auto mode=dark ? ThemeMode::Dark : ThemeMode::Light;
#ifdef Q_OS_MACOS
        if(QApplication::platformName()=="cocoa") {
            QTRY_VERIFY_WITH_TIMEOUT(nativeProbeSelectTheme(&window,static_cast<int>(mode)),1000);
        }
        else
#endif
        {
            auto *themeAction=window.findChild<QAction *>(dark ? "themeDarkAction" : "themeLightAction");
            QVERIFY(themeAction);themeAction->trigger();
        }
        auto *workspace = window.findChild<TerminalWorkspace *>();
        ServerProfile profile;
        profile.id="surfaces-demo"; profile.name=QStringLiteral("演示工作区");
        profile.host="192.0.2.10"; profile.user="root"; profile.connectionMode=ConnectionMode::Demo;
        workspace->openOrActivate(profile, true);
        auto *stack = workspace->findChild<QStackedWidget *>("terminalSessionStack");
        auto *pane = stack->currentWidget()->property("activeTerminalPane").value<QWidget *>();
        auto *session = pane->findChild<SshSession *>();
        QTRY_VERIFY(session->isConnected());
        auto *canvas = pane->findChild<TerminalView *>();
        auto *workspaceContainer = window.findChild<QWidget *>("terminalWorkspacePane");
        QVERIFY(canvas && workspaceContainer);
        QCOMPARE(canvas->mapTo(workspaceContainer, canvas->rect().topLeft()).x(), 0);
        QCOMPARE(canvas->mapTo(workspaceContainer, canvas->rect().topRight()).x(), workspaceContainer->width() - 1);
        auto *rail = window.findChild<QWidget *>("monitorRail");
        rail->show();
        workspace->setFileWorkspaceVisible(true);
        auto *files = pane->findChild<FilePanel *>();
        auto *tree = files->findChild<QTreeWidget *>("remoteFileTree");
        QTRY_COMPARE(tree->topLevelItemCount(), 8);
        QTreeWidgetItem *readme = nullptr;
        for (int i=0;i<tree->topLevelItemCount();++i)
            if(tree->topLevelItem(i)->text(0)=="README.md")readme=tree->topLevelItem(i);
        QVERIFY(readme); tree->itemDoubleClicked(readme,0);
        auto *editor = pane->findChild<RemoteFileEditor *>();
        QVERIFY(editor);
        auto *text = editor->findChild<QPlainTextEdit *>("remoteFileEditorText");
        QTRY_VERIFY(text->isEnabled());
        const auto theme=workspaceColors(dark);
        const auto originalBuffer=pane->findChild<TerminalView *>()->plainText();
        QSignalSpy connections(session,&SshSession::connectionChanged);
        QSignalSpy writes(session,&SshSession::writeFileRequested);
        text->selectAll();
        text->insertPlainText(QStringLiteral("# 演示工作区\n\n终端与文件编辑分别保留自己的上下文。\n\n- 拖拽中间分隔条调整宽度\n- Cmd/Ctrl+S 保存\n- 每个分屏独立保留草稿\n"));
        const auto draft=text->toPlainText();
        QCoreApplication::processEvents();
        auto *header=pane->findChild<QFrame *>("terminalPaneHeader");
        auto *input=pane->findChild<QLineEdit *>("terminalInput");
        auto *toolbar=files->findChild<QWidget *>("fileToolbar");
        QCOMPARE(header->height(),36);
        QCOMPARE(header->palette().color(QPalette::Window),theme.surface);
        QCOMPARE(input->palette().color(QPalette::Base),theme.canvas);
        QCOMPARE(toolbar->palette().color(QPalette::Window),theme.surface);
        QCOMPARE(text->palette().color(QPalette::Base),theme.surface);
        QCOMPARE(tree->palette().color(QPalette::Base),theme.surface);
        QCOMPARE(tree->palette().color(QPalette::AlternateBase),theme.canvas);
        QCOMPARE(tree->font().weight(),QFont::Normal);
        QCOMPARE(text->font().weight(),QFont::Normal);
        QVERIFY(qAbs(theme.line.lightness()-theme.surface.lightness())<40);
        QVERIFY(qAbs(theme.text.lightness()-theme.canvas.lightness())>120);
        auto *outer=pane->findChild<QSplitter *>("paneEditorSplitter");
        auto *left=pane->findChild<QSplitter *>("terminalFileSplitter");
        auto *commandColumn=pane->findChild<QWidget *>("terminalCommandColumn");
        QVERIFY(commandColumn && commandColumn->isAncestorOf(left));
        QCOMPARE(outer->widget(0),commandColumn); QCOMPARE(outer->widget(1),editor);
        QCOMPARE(editor->height(),commandColumn->height());
        QCOMPARE(editor->height(),left->height()+header->height());
        const auto capture=[&](const QString &state){
            const auto path=qEnvironmentVariable("NOXSHELL_WORKSPACE_STYLE_SCREENSHOT_DIR");
            if(path.isEmpty())return true;
            QDir().mkpath(path);QTest::qWait(120);
            const auto file=QDir(path).filePath(QStringLiteral("workspace-%1-%2.png").arg(dark?"dark":"light",state));
#ifdef Q_OS_MACOS
            if(QApplication::platformName()=="cocoa")return nativeProbeCaptureWindow(&window,file);
#endif
            return window.grab().save(file);
        };
        const auto borderPixel = [](QWidget *widget) {
            const auto image = widget->grab().toImage();
            return image.pixelColor(0, image.height() / 2);
        };
        QVERIFY(!pane->property("showSplitBorders").toBool());
        QVERIFY(borderPixel(pane) != theme.focusLine && borderPixel(pane) != theme.line);
        QVERIFY(capture("single"));
        workspace->splitActivePane(Qt::Horizontal);
        auto *second=stack->currentWidget()->property("activeTerminalPane").value<QWidget *>();
        QTRY_VERIFY(second->findChild<SshSession *>()->isConnected());
        QCOMPARE(pane->property("activeSplitPane").toBool(),false);
        QCOMPARE(second->property("activeSplitPane").toBool(),true);
        QVERIFY(pane->property("showSplitBorders").toBool());
        QVERIFY(second->property("showSplitBorders").toBool());
        QCOMPARE(borderPixel(pane), theme.line);
        QCOMPARE(borderPixel(second), theme.focusLine);
        QVERIFY(capture("split"));
        auto *expand = second->findChild<QToolButton *>("terminalPaneExpandButton");
        QVERIFY(expand);
        expand->click();
        QVERIFY(pane->isHidden());
        QVERIFY(!second->property("showSplitBorders").toBool());
        QVERIFY(borderPixel(second) != theme.focusLine && borderPixel(second) != theme.line);
        expand->click();
        QVERIFY(pane->isVisible());
        QCOMPARE(borderPixel(second), theme.focusLine);
        AppSettings::instance()->setValue("tabs/confirmClose", false);
        second->findChild<QToolButton *>("terminalPaneCloseButton")->click();
        QCOMPARE(workspace->activePaneCount(), 1);
        QVERIFY(!pane->property("showSplitBorders").toBool());
        QVERIFY(borderPixel(pane) != theme.focusLine && borderPixel(pane) != theme.line);
        QCOMPARE(text->toPlainText(),draft);
        // The narrower split can introduce soft wraps, not change content.
        const auto unwrapped=[](QString value){return value.remove(QRegularExpression(QStringLiteral("\\s+")));};
        QCOMPARE(unwrapped(pane->findChild<TerminalView *>()->plainText()),unwrapped(originalBuffer));
        QCOMPARE(connections.count(),0);QCOMPARE(writes.count(),0);QCOMPARE(credentials.loadCalls,0);
    }

    void applicationThemeModesResolveAndProduceDistinctPalettes()
    {
        using noxshell::ui::ThemeMode;
        QCOMPARE(noxshell::ui::themeModeFromSetting(QStringLiteral("system")), ThemeMode::System);
        QCOMPARE(noxshell::ui::themeModeFromSetting(QStringLiteral("LIGHT")), ThemeMode::Light);
        QCOMPARE(noxshell::ui::themeModeFromSetting(QStringLiteral("dark")), ThemeMode::Dark);
        QCOMPARE(noxshell::ui::themeModeFromSetting(QStringLiteral("invalid")), ThemeMode::System);
        QCOMPARE(noxshell::ui::themeModeSettingValue(ThemeMode::System), QStringLiteral("system"));
        QCOMPARE(noxshell::ui::themeModeSettingValue(ThemeMode::Light), QStringLiteral("light"));
        QCOMPARE(noxshell::ui::themeModeSettingValue(ThemeMode::Dark), QStringLiteral("dark"));
        for(bool dark : {false,true}) {
            const auto style=noxshell::ui::applicationStyleSheet(dark);
            const auto colors=noxshell::ui::workspaceColors(dark);
            for(const auto color : {colors.canvas,colors.surface,colors.line,colors.text})
                QVERIFY(style.contains(color.name()));
            QVERIFY(!style.contains(QLatin1Char('@')));
            QVERIFY(style.contains(QStringLiteral("QFrame#terminalSplitPane[showSplitBorders=\"true\"][activeSplitPane=\"true\"]")));
        }
    }

    void terminalThemeChangesPreserveAnsiAndExistingOutput()
    {
        using namespace noxshell::ui;
        const auto previous = isApplicationDarkTheme() ? ThemeMode::Dark : ThemeMode::Light;
        const auto restore = qScopeGuard([previous] { applyApplicationTheme(previous); });
        applyApplicationTheme(ThemeMode::Dark);
        TerminalView view;
        view.resize(800, 300);
        view.show();
        QCoreApplication::processEvents();
        view.feedText(QStringLiteral("\x1b[?25lDEFAULT\r\n"
            "\x1b[48;2;12;24;37m   \x1b[49m   \r\n"
            "\x1b[38;2;208;219;229m████\x1b[39m████\r\n"
            "\x1b[7m   \x1b[27m\r\n"
            "\x1b[42m   \x1b[0m\r\n"
            "\x1b[48;5;196m   \x1b[49m\r\n"));
        const auto originalText = view.plainText();
        const auto originalGrid = QSize(view.columns(), view.rows());
        QSignalSpy resizeSpy(&view, &TerminalView::terminalSizeChanged);
        const auto cell = view.cellSize();
        const auto origin = view.contentOrigin();
        const auto pixel = [&](const QImage &image, qreal column, qreal row) {
            const qreal ratio = image.devicePixelRatio();
            return image.pixelColor(qRound((origin.x() + column * cell.width()) * ratio),
                qRound((origin.y() + row * cell.height()) * ratio));
        };
        const auto hasColor = [&](const QImage &image, int fromColumn, int toColumn,
                                  int row, const QColor &color) {
            const qreal ratio = image.devicePixelRatio();
            const QRect area(qRound((origin.x() + fromColumn * cell.width()) * ratio),
                qRound((origin.y() + row * cell.height()) * ratio),
                qRound((toColumn - fromColumn) * cell.width() * ratio), qRound(cell.height() * ratio));
            for (int y = area.top(); y <= area.bottom(); ++y)
                for (int x = area.left(); x <= area.right(); ++x)
                    if (image.pixelColor(x, y) == color) return true;
            return false;
        };
        for (const auto mode : {ThemeMode::Light, ThemeMode::Dark, ThemeMode::Light, ThemeMode::System}) {
            applyApplicationTheme(mode);
            QCoreApplication::processEvents();
            const auto colors = terminalColors(isApplicationDarkTheme());
            const auto image = view.grab().toImage();
            QCOMPARE(image.pixelColor(2, 2), colors.background);
            QCOMPARE(pixel(image, 0.5, 1.5), QColor("#0C1825")); // Explicit RGB matching the old default.
            QCOMPARE(pixel(image, 4.5, 1.5), colors.background); // SGR 49 follows theme again.
            QVERIFY(hasColor(image, 0, 4, 2, QColor("#D0DBE5")));
            QVERIFY(hasColor(image, 4, 8, 2, colors.foreground)); // SGR 39 follows theme again.
            QVERIFY(hasColor(image, 0, 7, 0, colors.foreground));
            QCOMPARE(pixel(image, 0.5, 3.5), colors.foreground); // Inverse default colors.
            QCOMPARE(pixel(image, 0.5, 4.5), QColor("#53C99C")); // ANSI 16-color background.
            QCOMPARE(pixel(image, 0.5, 5.5), QColor("#FF0000")); // ANSI 256-color background.
            QCOMPARE(view.plainText(), originalText);
            QCOMPARE(QSize(view.columns(), view.rows()), originalGrid);
            view.feedText(QStringLiteral("\x1b[?5h"));
            const auto reversed = view.grab().toImage();
            QCOMPARE(reversed.pixelColor(2, 2), colors.foreground);
            QCOMPARE(pixel(reversed, 0.5, 3.5), colors.background);
            view.feedText(QStringLiteral("\x1b[?5l"));
        }
        QCOMPARE(resizeSpy.count(), 0);

        view.feedText(QStringLiteral("\x1b[?1049h\x1b[?25lALTERNATE"));
        for (const auto mode : {ThemeMode::Dark, ThemeMode::Light}) {
            applyApplicationTheme(mode);
            QCoreApplication::processEvents();
            const auto colors = terminalColors(isApplicationDarkTheme());
            const auto image = view.grab().toImage();
            QCOMPARE(image.pixelColor(2, 2), colors.background);
            QVERIFY(hasColor(image, 0, 9, 0, colors.foreground));
            QCOMPARE(view.plainText().trimmed(), QStringLiteral("ALTERNATE"));
        }
        view.feedText(QStringLiteral("\x1b[?1049l"));
        QCOMPARE(view.plainText(), originalText);

        // Scrollback and wrapped lines retain the semantic default/explicit distinction.
        VtTerminalModel model(12, 2);
        model.feed(QStringLiteral("\x1b[48;2;12;24;37m  \x1b[49m \r\nsecond\r\nthird"));
        QVERIFY(model.historyLineCount() > 0);
        QVERIFY(!model.documentCell(0, 0).defaultBackground);
        QVERIFY(model.documentCell(0, 2).defaultBackground);
        model.resize(6, 2);
        model.resize(12, 2);
        QVERIFY(!model.documentCell(0, 0).defaultBackground);
        QVERIFY(model.documentCell(0, 2).defaultBackground);
        model.feed(QStringLiteral("\x1b[31;44mX\x1b[0mY"));
        QVERIFY(!model.cell(model.cursorRow(), model.cursorColumn() - 2).defaultForeground);
        QVERIFY(!model.cell(model.cursorRow(), model.cursorColumn() - 2).defaultBackground);
        QVERIFY(model.cell(model.cursorRow(), model.cursorColumn() - 1).defaultForeground);
        QVERIFY(model.cell(model.cursorRow(), model.cursorColumn() - 1).defaultBackground);
    }

    void terminalDefaultForegroundColorCanOverrideAndResetPalette()
    {
        using namespace noxshell;
        using namespace noxshell::ui;
        SettingsGuard guard;
        applyApplicationTheme(ThemeMode::Dark);
        TerminalView view;

        AppSettings::instance()->setValue("terminal/palette", "solarized");
        const auto solarized = QColor("#839496");
        QCOMPARE(view.paletteColors().foreground, solarized);

        AppSettings::instance()->setValue("terminal/foregroundColor", "#d0dbe5");
        QCOMPARE(AppSettings::value("terminal/foregroundColor").toString(), QStringLiteral("#d0dbe5"));
        QCOMPARE(view.paletteColors().foreground, QColor("#D0DBE5"));

        AppSettings::instance()->setValue("terminal/foregroundColor", "not-a-color");
        QCOMPARE(view.paletteColors().foreground, QColor("#D0DBE5"));

        AppSettings::instance()->setValue("terminal/foregroundColor", QString{});
        QCOMPARE(AppSettings::value("terminal/foregroundColor").toString(), QString{});
        QCOMPARE(view.paletteColors().foreground, solarized);
    }

    void splitTerminalsAndControlsFollowApplicationTheme()
    {
        using namespace noxshell::ui;
        QSettings settings;
        const auto previousSetting = settings.value(QStringLiteral("ui/themeMode"));
        const auto previous = storedThemeMode();
        const auto restore = qScopeGuard([&] {
            if (previousSetting.isValid()) settings.setValue(QStringLiteral("ui/themeMode"), previousSetting);
            else settings.remove(QStringLiteral("ui/themeMode"));
            applyApplicationTheme(previous);
        });
        QTemporaryDir directory;
        MemoryCredentialStore credentials;
        MainWindow window(directory.filePath(QStringLiteral("theme.sqlite")), nullptr, &credentials);
        window.resize(1400, 900);
        window.show();
        const auto selectTheme = [&](ThemeMode mode) {
#ifdef Q_OS_MACOS
            if (QApplication::platformName() == QStringLiteral("cocoa"))
                return nativeProbeSelectTheme(&window, static_cast<int>(mode));
#endif
            const auto name = mode == ThemeMode::Light ? QStringLiteral("themeLightAction")
                : mode == ThemeMode::Dark ? QStringLiteral("themeDarkAction") : QStringLiteral("themeSystemAction");
            auto *action = window.findChild<QAction *>(name);
            if (!action) return false;
            action->trigger();
            return true;
        };
        QTRY_VERIFY_WITH_TIMEOUT(selectTheme(ThemeMode::Light), 1000);
        auto *workspace = window.findChild<TerminalWorkspace *>();
        noxshell::ServerProfile profile;
        profile.id = QStringLiteral("theme-demo");
        profile.name = QStringLiteral("主题测试");
        profile.host = QStringLiteral("demo.example");
        profile.user = QStringLiteral("root");
        profile.connectionMode = noxshell::ConnectionMode::Demo;
        workspace->openOrActivate(profile, true);
        auto *stack = window.findChild<QStackedWidget *>(QStringLiteral("terminalSessionStack"));
        auto *group = stack->currentWidget();
        auto *first = group->property("activeTerminalPane").value<QWidget *>();
        auto *firstSession = first->findChild<noxshell::SshSession *>();
        QTRY_VERIFY(firstSession->isConnected());
        QVERIFY(selectTheme(ThemeMode::Dark));
        first->findChild<QAction *>(QStringLiteral("terminalSplitVerticalAction"))->trigger();
        QCOMPARE(workspace->activePaneCount(), 2);
        auto *second = group->property("activeTerminalPane").value<QWidget *>();
        auto *secondSession = second->findChild<noxshell::SshSession *>();
        QTRY_VERIFY(secondSession->isConnected());
        auto *firstView = first->findChild<TerminalView *>();
        auto *secondView = second->findChild<TerminalView *>();
        QTRY_VERIFY(firstView->isVisible() && secondView->isVisible());
        QTest::qWait(80);
        QCOMPARE(secondView->grab().toImage().pixelColor(2, 2), terminalColors(true).background);
        firstView->feedText(QStringLiteral("\r\n[root@demo ~]# echo light\r\nSSH follows the application theme\r\n"));
        secondView->feedText(QStringLiteral("\r\n[root@demo ~]# echo colors\r\n\x1b[32mANSI colors are preserved\x1b[0m\r\n"));
        const auto firstText = firstView->plainText();
        const auto secondText = secondView->plainText();
        QSignalSpy firstConnection(firstSession, &noxshell::SshSession::connectionChanged);
        QSignalSpy secondConnection(secondSession, &noxshell::SshSession::connectionChanged);
        const auto captureDir = qEnvironmentVariable("NOXSHELL_TERMINAL_THEME_SCREENSHOT_DIR");
        for (const auto mode : {ThemeMode::Light, ThemeMode::Dark, ThemeMode::System, ThemeMode::Light}) {
            QVERIFY(selectTheme(mode));
            QCoreApplication::processEvents();
            const bool dark = isApplicationDarkTheme();
            const auto colors = terminalColors(dark);
            QVERIFY(!applicationStyleSheet(dark).contains(QLatin1Char('@')));
            for (auto *pane : {first, second}) {
                auto *view = pane->findChild<TerminalView *>();
                QCOMPARE(view->grab().toImage().pixelColor(2, 2), colors.background);
                const auto *input = pane->findChild<QLineEdit *>(QStringLiteral("terminalInput"));
                QCOMPARE(input->palette().color(QPalette::Text), colors.foreground);
                QCOMPARE(input->palette().color(QPalette::Base), workspaceColors(dark).canvas);
                const auto *label = pane->findChild<QLabel *>(QStringLiteral("terminalPaneIdentity"));
                QCOMPARE(label->palette().color(QPalette::WindowText), workspaceColors(dark).muted);
                const auto *title = pane->findChild<QLabel *>(QStringLiteral("terminalLoadingTitle"));
                QCOMPARE(title->palette().color(QPalette::WindowText), colors.foreground);
            }
            QCOMPARE(firstView->plainText(), firstText);
            QCOMPARE(secondView->plainText(), secondText);
            QVERIFY(firstSession->isConnected() && secondSession->isConnected());
            if (!captureDir.isEmpty()) {
                QDir().mkpath(captureDir);
                QTest::qWait(120);
                const auto path = QDir(captureDir).filePath(QStringLiteral("terminal-%1.png").arg(themeModeSettingValue(mode)));
#ifdef Q_OS_MACOS
                if (QApplication::platformName() == QStringLiteral("cocoa"))
                    QVERIFY(nativeProbeCaptureWindow(&window, path));
                else
#endif
                    QVERIFY(window.grab().save(path));
            }
        }
        QCOMPARE(firstConnection.count(), 0);
        QCOMPARE(secondConnection.count(), 0);
        QCOMPARE(workspace->activePaneCount(), 2);
    }

    void numericEditorsRenderAcrossThemeChanges()
    {
        using namespace noxshell::ui;
        const auto restoreTheme = qScopeGuard([] { applyApplicationTheme(ThemeMode::Light); });
        applyApplicationTheme(ThemeMode::System);
        const bool systemWasDark = isApplicationDarkTheme();
        ServerDialog ssh;
        ssh.setObjectName(QStringLiteral("sshServerDialog"));
        RdpDialog rdp;
        TerminalSettingsDialog terminal(TerminalAppearance{});
        const QList<QDialog *> dialogs{&ssh, &rdp, &terminal};
        const auto captureDir = qEnvironmentVariable("NOXSHELL_THEME_CAPTURE_DIR");
        if (!captureDir.isEmpty()) QVERIFY(QDir().mkpath(captureDir));
        QHash<QWidget *, QSize> sizes;
        // Exercise existing controls as well as controls created after a theme change.
        for (const auto mode : {ThemeMode::Light, ThemeMode::Dark, ThemeMode::Light,
                 ThemeMode::Dark, ThemeMode::System}) {
            applyApplicationTheme(mode);
            if (mode == ThemeMode::System) QCOMPARE(isApplicationDarkTheme(), systemWasDark);
            for (auto *dialog : dialogs) {
                dialog->show();
                QTest::qWait(30);
                if (!captureDir.isEmpty()) {
                    QVERIFY(dialog->grab().save(captureDir + QLatin1Char('/')
                        + dialog->objectName() + QLatin1Char('-') + themeModeSettingValue(mode)
                        + QStringLiteral(".png")));
                }
                const bool dark = isApplicationDarkTheme();
                for (auto *spin : dialog->findChildren<QAbstractSpinBox *>()) {
                    const auto label = spin->objectName().toUtf8();
                    auto *editor = spin->findChild<QLineEdit *>();
                    QVERIFY2(editor, label.constData());
                    QVERIFY2(editor->height() >= editor->fontMetrics().height(), label.constData());
                    if (sizes.contains(spin)) QCOMPARE(spin->size(), sizes.value(spin));
                    sizes.insert(spin, spin->size());
                    // Inspect actual pixels: macOS can paint a native white bezel even
                    // when the widget's palette reports a dark Base color.
                    const auto pixels = spin->grab().toImage();
                    int bright = 0;
                    for (int y = 2; y < pixels.height() - 2; ++y) {
                        for (int x = 2; x < pixels.width() - 2; ++x) {
                            if (pixels.pixelColor(x, y).lightness() > 230) ++bright;
                        }
                    }
                    const double brightRatio = double(bright)
                        / ((pixels.width() - 4) * (pixels.height() - 4));
                    QVERIFY2(dark ? brightRatio < 0.1 : brightRatio > 0.5, label.constData());
                    QVERIFY2(dark ? editor->palette().color(QPalette::Text).lightness() > 180
                                  : editor->palette().color(QPalette::Text).lightness() < 100, label.constData());
                }
                dialog->hide();
            }
            QDoubleSpinBox fresh;
            fresh.setSuffix(QStringLiteral(" %"));
            fresh.ensurePolished();
            QCOMPARE(fresh.palette().color(QPalette::Base).lightness() < 128,
                isApplicationDarkTheme());
        }
        auto *port = ssh.findChild<QSpinBox *>(QStringLiteral("portEditor"));
        QVERIFY(port);
        ssh.show();
        port->setValue(22);
        QTest::mouseClick(port, Qt::LeftButton, Qt::NoModifier, QPoint(port->width() - 10, 8));
        QCOMPARE(port->value(), 23);
        QTest::mouseClick(port, Qt::LeftButton, Qt::NoModifier,
            QPoint(port->width() - 10, port->height() - 8));
        QCOMPARE(port->value(), 22);
        port->setFocus();
        port->selectAll();
        QTest::keyClicks(port, "65535");
        QTest::keyClick(port, Qt::Key_Tab);
        QCOMPARE(port->value(), 65535);
        port->stepUp();
        QCOMPARE(port->value(), 65535);
        port->stepDown();
        QCOMPARE(port->value(), 65534);
        port->setValue(1);
        port->stepDown();
        QCOMPARE(port->value(), 1);
    }

    void ubuntuDirectoryFallbackQuotesPathsAndParsesFindOutput()
    {
        const auto command = noxshell::detail::fallbackDirectoryListingCommand(
            QStringLiteral("/home/user/a'b"));
        QVERIFY(command.contains("find -- '/home/user/a'\\''b'"));
        QVERIFY(command.contains("-printf '%f\\0%y\\0%s\\0%T@\\0%m\\0%u\\0%g\\0'"));

        QByteArray payload;
        const auto appendEntry = [&payload](const QByteArray &name, const QByteArray &type,
                                     const QByteArray &size, const QByteArray &modified,
                                     const QByteArray &mode, const QByteArray &owner,
                                     const QByteArray &group) {
            for (const auto &field : {name, type, size, modified, mode, owner, group}) {
                payload.append(field);
                payload.append('\0');
            }
        };
        appendEntry("项目 文件", "d", "4096", "1788249600.25", "755", "ubuntu", "ubuntu");
        appendEntry("release.txt", "f", "128", "1788249660.5", "640", "ubuntu", "deploy");
        appendEntry("current", "l", "11", "1788249700", "777", "ubuntu", "ubuntu");

        noxshell::RemoteFileEntries entries;
        QString failure;
        QVERIFY(noxshell::detail::parseFallbackDirectoryListing(
            QStringLiteral("/home/ubuntu"), payload, entries, failure));
        QVERIFY(failure.isEmpty());
        QCOMPARE(entries.size(), 3);
        QCOMPARE(entries.at(0).name, QStringLiteral("项目 文件"));
        QCOMPARE(entries.at(0).path, QStringLiteral("/home/ubuntu/项目 文件"));
        QVERIFY(entries.at(0).directory);
        QCOMPARE(entries.at(0).permissions & 0777U, quint32{0755});
        QCOMPARE(entries.at(1).size, quint64{128});
        QCOMPARE(entries.at(1).owner, QStringLiteral("ubuntu"));
        QCOMPARE(entries.at(1).group, QStringLiteral("deploy"));
        QVERIFY(entries.at(2).symbolicLink);

        auto malformed = payload;
        malformed.append("extra");
        QVERIFY(!noxshell::detail::parseFallbackDirectoryListing(
            QStringLiteral("/home/ubuntu"), malformed, entries, failure));
        QVERIFY(!failure.isEmpty());
    }

    void loggerRedactsCommonSecrets()
    {
        const auto sanitized = noxshell::AppLogger::sanitize(
            QStringLiteral("password=hunter2 token:abc123 Authorization=BearerValue Bearer ey.secret.token"));
        QVERIFY(!sanitized.contains(QStringLiteral("hunter2")));
        QVERIFY(!sanitized.contains(QStringLiteral("abc123")));
        QVERIFY(!sanitized.contains(QStringLiteral("BearerValue")));
        QVERIFY(!sanitized.contains(QStringLiteral("ey.secret.token")));
        QVERIFY(sanitized.contains(QStringLiteral("<redacted>")));
    }

    void savedCredentialsRotateAtomicallyAndKeepSharedConnections()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        noxshell::ServerRepository repository(directory.filePath(QStringLiteral("saved.sqlite")), false);
        const auto legacyConnection = QUuid::createUuid().toString();
        {
            auto database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), legacyConnection);
            database.setDatabaseName(repository.databasePath());
            QVERIFY(database.open());
            QSqlQuery query(database);
            QVERIFY(query.exec(QStringLiteral("CREATE TABLE saved_credentials ("
                "id TEXT PRIMARY KEY,name TEXT NOT NULL,user_name TEXT NOT NULL,credential_ref TEXT NOT NULL UNIQUE)")));
            QVERIFY(query.exec(QStringLiteral("INSERT INTO saved_credentials VALUES('legacy','legacy','root','legacy-ref')")));
        }
        QSqlDatabase::removeDatabase(legacyConnection);
        QVERIFY(repository.initialize());
        const auto legacy = repository.loadSavedCredentials();
        QCOMPARE(legacy.size(), 1);
        QCOMPARE(legacy.first().port, quint16(22));
        QCOMPARE(legacy.first().credentialRef, QStringLiteral("legacy-ref"));
        QVERIFY(repository.deleteSavedCredential(legacy.first()));
        MemoryCredentialStore store;
        noxshell::SavedCredentialManager manager(&repository, &store);
        QSignalSpy changed(&manager, &noxshell::SavedCredentialManager::changed);
        noxshell::SavedCredential account{{}, QStringLiteral("测试 root"), QStringLiteral("root"), {}};
        QVERIFY(manager.save(account, QStringLiteral("synthetic-A!")));
        QVERIFY(account.credentialRef.startsWith(QStringLiteral("managed/")));
        QCOMPARE(store.loadCalls, 0);
        const auto original = account;
        auto server = noxshell::ServerProfile{};
        server.name = QStringLiteral("shared-A"); server.host = QStringLiteral("192.0.2.5");
        server.user = account.user; server.connectionMode = noxshell::ConnectionMode::Ssh;
        server.credentialRef = account.credentialRef;
        QVERIFY(repository.saveServer(server));
        server.id.clear(); server.name = QStringLiteral("shared-B");
        QVERIFY(repository.saveServer(server));
        QVERIFY(!manager.remove(account));
        QVERIFY(store.secrets.contains(account.credentialRef));

        store.failSaves = true;
        account.name = QStringLiteral("改名");
        QVERIFY(!manager.save(account, QStringLiteral("synthetic-B!"), &original));
        QCOMPARE(repository.loadSavedCredentials().first().credentialRef, original.credentialRef);
        store.failSaves = false;
        account.user = QStringLiteral("admin");
        QVERIFY(manager.save(account, QStringLiteral("synthetic-B!"), &original));
        QVERIFY(!store.secrets.contains(original.credentialRef));
        QCOMPARE(store.secrets.value(account.credentialRef).password, QStringLiteral("synthetic-B!"));
        const auto servers = repository.loadServers();
        QCOMPARE(servers.size(), 2);
        for (const auto &saved : servers) { QCOMPARE(saved.credentialRef, account.credentialRef); QCOMPARE(saved.user, account.user); }
        const auto faultConnection = QUuid::createUuid().toString();
        {
            auto database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), faultConnection);
            database.setDatabaseName(repository.databasePath());
            QVERIFY(database.open());
            QSqlQuery fault(database);
            QVERIFY(fault.exec(QStringLiteral("CREATE TRIGGER fail_rotation BEFORE UPDATE OF credential_ref ON servers "
                "BEGIN SELECT RAISE(ABORT, 'synthetic rollback test'); END")));
            const auto beforeFault = account;
            const auto secretsBeforeFault = store.secrets.size();
            auto failedUpdate = account;
            failedUpdate.user = QStringLiteral("should-not-commit");
            QVERIFY(!manager.save(failedUpdate, QStringLiteral("synthetic-rejected!"), &beforeFault));
            QCOMPARE(repository.loadSavedCredentials().first().credentialRef, account.credentialRef);
            QCOMPARE(repository.loadServers().first().credentialRef, account.credentialRef);
            QCOMPARE(repository.loadServers().first().user, account.user);
            QCOMPARE(store.secrets.size(), secretsBeforeFault);
            QVERIFY(fault.exec(QStringLiteral("DROP TRIGGER fail_rotation")));
            database.close();
        }
        QSqlDatabase::removeDatabase(faultConnection);
        auto stale = original;
        const auto count = store.secrets.size();
        QVERIFY(!manager.save(stale, QStringLiteral("synthetic-stale!"), &original));
        QCOMPARE(store.secrets.size(), count); // Only the failed new version is cleaned up.
        QCOMPARE(repository.loadSavedCredentials().first().credentialRef, account.credentialRef);
        const auto beforeRename = account;
        account.name = QStringLiteral("只改名称");
        account.port = 2222;
        const int writes = store.saveCalls;
        QVERIFY(manager.save(account, {}, &beforeRename));
        QCOMPARE(store.saveCalls, writes);
        QCOMPARE(store.loadCalls, 0);
        {
            noxshell::ServerRepository reopened(repository.databasePath(), false);
            QVERIFY(reopened.initialize());
            QCOMPARE(reopened.loadSavedCredentials().first().name, account.name);
            QCOMPARE(reopened.loadSavedCredentials().first().port, quint16(2222));
            for (const auto &saved : reopened.loadServers()) QVERIFY(saved.password.isEmpty());
        }
        for (const auto &saved : servers) QVERIFY(repository.deleteServer(saved.id));
        QVERIFY(manager.remove(account));
        QVERIFY(repository.loadSavedCredentials().isEmpty());
        QVERIFY(store.secrets.isEmpty());
        QCOMPARE(changed.count(), 4);
    }

    void savedCredentialSelectorsPreserveMaskedStateWithoutReadingSecrets()
    {
        QTemporaryDir directory;
        noxshell::ServerRepository repository(directory.filePath(QStringLiteral("dialogs.sqlite")), false);
        QVERIFY(repository.initialize());
        MemoryCredentialStore store;
        noxshell::SavedCredentialManager manager(&repository, &store);
        noxshell::SavedCredential account{{}, QStringLiteral("常用管理员"), QStringLiteral("admin"), {}};
        QVERIFY(manager.save(account, QStringLiteral("synthetic-only!")));
        noxshell::ServerProfile existing;
        existing.id = QStringLiteral("saved-mask"); existing.name = existing.id;
        existing.host = QStringLiteral("192.0.2.7"); existing.user = QStringLiteral("root");
        existing.authentication = noxshell::AuthenticationMethod::Password;
        existing.credentialRef = QStringLiteral("server/saved-mask");
        noxshell::ui::ServerDialog edit(existing);
        edit.setConnectionServices(&repository, &store);
        auto *password = edit.findChild<QLineEdit *>(QStringLiteral("passwordEditor"));
        auto *choice = edit.findChild<QComboBox *>(QStringLiteral("credentialChoice"));
        QVERIFY(password && choice);
        QVERIFY(password->text().isEmpty());
        QVERIFY(password->placeholderText().contains(QStringLiteral("●●●●●●")));
        QVERIFY(edit.findChild<QLabel *>(QStringLiteral("passwordSourceHint"))->text().contains(QStringLiteral("已保存")));
        QCOMPARE(edit.profile().credentialRef, existing.credentialRef);
        QCOMPARE(store.loadCalls, 0);
        choice->setCurrentIndex(choice->findData(account.credentialRef));
        QCOMPARE(edit.profile().user, account.user);
        QCOMPARE(edit.profile().credentialRef, account.credentialRef);
        QVERIFY(edit.profile().password.isEmpty());
        QVERIFY(!password->isEnabled());
        QCOMPARE(store.loadCalls, 0);
        choice->setCurrentIndex(0);
        QVERIFY(password->isEnabled());
        password->setText(QStringLiteral("manual-only!"));
        QCOMPARE(edit.profile().password, QStringLiteral("manual-only!"));

        existing.credentialRef = account.credentialRef;
        noxshell::ui::ServerDialog shared(existing);
        shared.setConnectionServices(&repository, &store);
        QCOMPARE(shared.profile().credentialRef, account.credentialRef);
        shared.findChild<QComboBox *>(QStringLiteral("credentialChoice"))->setCurrentIndex(0);
        QVERIFY(shared.profile().credentialRef.isEmpty()); // Manual never silently reuses shared credentials.
        noxshell::ui::RdpDialog rdp(existing);
        rdp.setConnectionRepository(&repository);
        QCOMPARE(rdp.profile().credentialRef, account.credentialRef);
        QCOMPARE(rdp.profile().user, account.user);
        QCOMPARE(store.loadCalls, 0);
    }

    void credentialManagerPanelCreatesAndEditsWithoutRevealingPasswords()
    {
        QTemporaryDir directory;
        noxshell::ServerRepository repository(directory.filePath(QStringLiteral("panel.sqlite")), false);
        QVERIFY(repository.initialize());
        MemoryCredentialStore store;
        noxshell::ui::CredentialManagerPanel panel(&repository, &store);
        panel.resize(900, 450); panel.show();
        bool edited = false;
        const auto fillDialog = [&](bool adding) {
            auto *dialog = panel.findChild<QDialog *>(QStringLiteral("savedCredentialDialog"));
            if (!dialog) return;
            auto *password = dialog->findChild<QLineEdit *>(QStringLiteral("savedCredentialPassword"));
            edited = password && password->text().isEmpty() && password->echoMode() == QLineEdit::Password;
            if (!adding) edited = edited && password->placeholderText().contains(QStringLiteral("已保存"));
            dialog->findChild<QLineEdit *>(QStringLiteral("savedCredentialName"))->setText(QStringLiteral("测试用账密"));
            dialog->findChild<QLineEdit *>(QStringLiteral("savedCredentialUser"))->setText(adding ? QStringLiteral("root") : QStringLiteral("admin"));
            auto *port = dialog->findChild<QSpinBox *>(QStringLiteral("savedCredentialPort"));
            if (!port) { dialog->reject(); return; }
            edited &= port->value() == (adding ? 22 : 2222);
            port->setValue(adding ? 2222 : 2223);
            if (adding) password->setText(QStringLiteral("synthetic-panel-only!"));
            QTest::mouseClick(dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save), Qt::LeftButton);
        };
        QTimer::singleShot(0, &panel, [&] { fillDialog(true); });
        QTest::mouseClick(panel.findChild<QPushButton *>(QStringLiteral("addSavedCredential")), Qt::LeftButton);
        QVERIFY(edited);
        auto *list = panel.findChild<QTreeWidget *>(QStringLiteral("savedCredentialList"));
        QCOMPARE(list->topLevelItemCount(), 1);
        QCOMPARE(list->topLevelItem(0)->text(2), QStringLiteral("2222"));
        QVERIFY(list->topLevelItem(0)->text(3).contains(QStringLiteral("●●●●●●")));
        list->setCurrentItem(list->topLevelItem(0));
        const auto reference = repository.loadSavedCredentials().first().credentialRef;
        edited = false;
        QTimer::singleShot(0, &panel, [&] { fillDialog(false); });
        QTest::mouseClick(panel.findChild<QPushButton *>(QStringLiteral("editSavedCredential")), Qt::LeftButton);
        QVERIFY(edited);
        QCOMPARE(repository.loadSavedCredentials().first().user, QStringLiteral("admin"));
        QCOMPARE(repository.loadSavedCredentials().first().port, quint16(2223));
        QCOMPARE(repository.loadSavedCredentials().first().credentialRef, reference);
        QCOMPARE(store.loadCalls, 0);
    }

    void connectionLinkResolvesSavedCredentialAndReusesServer()
    {
        using namespace noxshell;
        using namespace noxshell::ui;
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        MemoryCredentialStore store;
        // A locked store stops the connection before any network I/O, while
        // still exercising the normal SSH credential lookup and password form.
        store.failLoads = true;
        const auto path = directory.filePath(QStringLiteral("link.sqlite3"));
        ServerRepository repository(path, false);
        QVERIFY(repository.initialize());
        SavedCredentialManager manager(&repository, &store);
        SavedCredential account{{}, QStringLiteral("动态&凭据"), QStringLiteral("link-user"), {}, 2227};
        QVERIFY(manager.save(account, QStringLiteral("synthetic-link-password")));
        SavedCredential replacement{{}, QStringLiteral("新凭据"), QStringLiteral("other-user"), {}, 2228};
        QVERIFY(manager.save(replacement, QStringLiteral("synthetic-replacement-password")));
        MainWindow window(path, nullptr, &store);
        auto *app = static_cast<Application *>(qApp);
        const auto clear = qScopeGuard([app] { app->setMainWindow(nullptr); });

        QUrl link(QStringLiteral("noxshell://connect"));
        QUrlQuery query;
        query.addQueryItem(QStringLiteral("host"), QStringLiteral("192.0.2.85"));
        query.addQueryItem(QStringLiteral("cred"), QStringLiteral("动态%26凭据"));
        query.addQueryItem(QStringLiteral("name"), QStringLiteral("动态·demo"));
        query.addQueryItem(QStringLiteral("group"), QStringLiteral("动态分组"));
        link.setQuery(query);
        const auto sendLink = [app](const QUrl &url) {
            QFileOpenEvent event(QUrl::fromEncoded(url.toEncoded()));
            return QCoreApplication::sendEvent(app, &event) && event.isAccepted();
        };
        auto *workspace = window.findChild<TerminalWorkspace *>();
        QVERIFY(workspace);
        QVERIFY(sendLink(link)); // Cold launch: the window has not been registered.
        QCOMPARE(workspace->sessionCount(), 0);
        CloseDialogResponder responder;
        responder.beforeAnswer = [&](QMessageBox *) { QCOMPARE(store.loadCalls, 0); };
        app->setMainWindow(&window);
        QTRY_COMPARE(workspace->sessionCount(), 1);
        QCOMPARE(responder.names, QStringList{QStringLiteral("connectionLinkConfirmation")});
        QCOMPARE(store.loadCalls, 1);
        auto *session = workspace->findChild<SshSession *>();
        QVERIFY(session);
        QCOMPARE(session->profile().name, QStringLiteral("动态·demo"));
        QCOMPARE(session->profile().group, QStringLiteral("动态分组"));
        QCOMPARE(session->profile().host, QStringLiteral("192.0.2.85"));
        QCOMPARE(session->profile().port, quint16(2227));
        QCOMPARE(session->profile().user, account.user);
        QCOMPARE(session->profile().credentialRef, account.credentialRef);
        QVERIFY(session->profile().password.isEmpty());
        QVERIFY(repository.loadServerGroups().contains(QStringLiteral("动态分组")));
        const auto originalId = session->profile().id;
        const auto serverCount = repository.loadServers().size();
        responder.beforeAnswer = {};
        QVERIFY(sendLink(link)); // Unchanged settings open the saved connection without a prompt.
        QTRY_COMPARE(store.loadCalls, 2);
        QCOMPARE(workspace->sessionCount(), 1);
        QCOMPARE(responder.count, 1);

        query.removeQueryItem(QStringLiteral("host"));
        query.addQueryItem(QStringLiteral("host"), QStringLiteral("new.example.invalid"));
        query.removeQueryItem(QStringLiteral("cred"));
        query.addQueryItem(QStringLiteral("cred"), replacement.name);
        link.setQuery(query);
        QVERIFY(sendLink(link)); // Same group and name, with a new endpoint and account.
        QTRY_COMPARE(store.loadCalls, 3);
        QCOMPARE(responder.count, 2);
        QCOMPARE(repository.loadServers().size(), serverCount);
        const auto updated = repository.loadServers().last();
        QCOMPARE(updated.id, originalId);
        QCOMPARE(updated.host, QStringLiteral("new.example.invalid"));
        QCOMPARE(updated.port, replacement.port);
        QCOMPARE(updated.user, replacement.user);
        QCOMPARE(updated.credentialRef, replacement.credentialRef);
        auto *stack = workspace->findChild<QStackedWidget *>(QStringLiteral("terminalSessionStack"));
        QVERIFY(stack && stack->currentWidget());
        const auto *updatedSession = stack->currentWidget()->findChild<SshSession *>();
        QVERIFY(updatedSession);
        QCOMPARE(updatedSession->profile().id, originalId);
        QCOMPARE(updatedSession->profile().host, updated.host);
        QCOMPARE(updatedSession->profile().credentialRef, updated.credentialRef);

        query.removeQueryItem(QStringLiteral("group"));
        query.addQueryItem(QStringLiteral("group"), QStringLiteral("另一个分组"));
        link.setQuery(query);
        QVERIFY(sendLink(link)); // Same destination and name in a different group is a new record.
        QTRY_COMPARE(store.loadCalls, 4);
        QCOMPARE(responder.count, 3);
        QCOMPARE(repository.loadServers().size(), serverCount + 1);
        QCOMPARE(repository.loadServers().last().group, QStringLiteral("另一个分组"));
        QVERIFY(repository.loadServers().last().id != originalId);

        // Existing duplicate labels must not select an arbitrary record to overwrite.
        auto duplicate = updated;
        duplicate.id.clear();
        QVERIFY(repository.saveServer(duplicate));
        query.removeQueryItem(QStringLiteral("group"));
        query.addQueryItem(QStringLiteral("group"), updated.group);
        link.setQuery(query);
        QVERIFY(sendLink(link));
        QTRY_COMPARE(responder.count, 4);
        QVERIFY(responder.texts.last().contains(QStringLiteral("同名连接")));
        QCOMPARE(store.loadCalls, 4);
        QCOMPARE(repository.loadServers().size(), serverCount + 2);

        query.addQueryItem(QStringLiteral("password"), QStringLiteral("synthetic-rejected"));
        link.setQuery(query);
        QVERIFY(sendLink(link));
        QTRY_COMPARE(responder.count, 5);
        QCOMPARE(store.loadCalls, 4);
        QVERIFY(!responder.texts.last().contains(QStringLiteral("synthetic-rejected")));

    }

    void managedCredentialsWorkAcrossConnectionForms_data()
    {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }

    void managedCredentialsWorkAcrossConnectionForms()
    {
        QFETCH(bool, dark);
        const auto previous = noxshell::ui::storedThemeMode();
        QSettings settings;
        const auto previousSetting = settings.value(QStringLiteral("ui/themeMode"));
        settings.setValue(QStringLiteral("ui/themeMode"), dark ? QStringLiteral("dark") : QStringLiteral("light"));
        const auto restore = qScopeGuard([&] {
            if (previousSetting.isValid()) settings.setValue(QStringLiteral("ui/themeMode"), previousSetting);
            else settings.remove(QStringLiteral("ui/themeMode"));
            noxshell::ui::applyApplicationTheme(previous);
        });
        noxshell::ui::applyApplicationTheme(dark ? noxshell::ui::ThemeMode::Dark : noxshell::ui::ThemeMode::Light);
        QTemporaryDir directory;
        noxshell::ServerRepository repository(directory.filePath(QStringLiteral("integration.sqlite")), false);
        QVERIFY(repository.initialize());
        MemoryCredentialStore store;
        noxshell::SavedCredentialManager manager(&repository, &store);
        noxshell::SavedCredential account{{}, QStringLiteral("测试运维账号"), QStringLiteral("root"), {}};
        QVERIFY(manager.save(account, QStringLiteral("synthetic-shared-only!")));
        noxshell::ui::MainWindow window(repository.databasePath(), nullptr, &store);
        window.resize(1200, 800); window.show();
        auto *sidebar = window.findChild<noxshell::ui::HostSidebar *>();
        auto *panel = window.findChild<noxshell::ui::CredentialManagerPanel *>();
        auto *home = window.findChild<QTabWidget *>(QStringLiteral("connectionHomeTabs"));
        QVERIFY(sidebar && panel && home);
        QCOMPARE(home->count(), 3);
        const auto initialServers = repository.loadServers().size();
        bool filled = false;
        QTimer::singleShot(0, &window, [&] {
            auto *dialog = window.findChild<noxshell::ui::ServerDialog *>();
            if (!dialog) return;
            dialog->findChild<QLineEdit *>(QStringLiteral("nameEditor"))->setText(QStringLiteral("共享 SSH"));
            dialog->findChild<QLineEdit *>(QStringLiteral("hostEditor"))->setText(QStringLiteral("192.0.2.9"));
            dialog->findChild<QComboBox *>(QStringLiteral("credentialChoice"))->setCurrentIndex(1);
            filled = true;
            dialog->findChild<QPushButton *>(QStringLiteral("primaryButton"))->click();
        });
        sidebar->addServerRequested();
        QVERIFY(filled);
        QCOMPARE(repository.loadServers().size(), initialServers + 1);
        QCOMPARE(repository.loadServers().last().credentialRef, account.credentialRef);
        QCOMPARE(store.saveCalls, 1);
        QCOMPARE(store.loadCalls, 0);
        filled = false;
        QTimer::singleShot(0, &window, [&] {
            auto *dialog = window.findChild<noxshell::ui::RdpDialog *>();
            if (!dialog) return;
            dialog->findChild<QLineEdit *>(QStringLiteral("rdpNameEditor"))->setText(QStringLiteral("共享远程桌面"));
            dialog->findChild<QLineEdit *>(QStringLiteral("rdpHostEditor"))->setText(QStringLiteral("192.0.2.10"));
            dialog->findChild<QComboBox *>(QStringLiteral("credentialChoice"))->setCurrentIndex(1);
            filled = true;
            dialog->findChild<QPushButton *>(QStringLiteral("primaryButton"))->click();
        });
        sidebar->addRdpServerRequested();
        QVERIFY(filled);
        QCOMPARE(repository.loadServers().size(), initialServers + 2);
        QCOMPARE(store.saveCalls, 1);
        home->setCurrentIndex(1);
        auto *list = panel->findChild<QTreeWidget *>(QStringLiteral("savedCredentialList"));
        QCOMPARE(list->topLevelItem(0)->text(4), QStringLiteral("2"));
        list->setCurrentItem(list->topLevelItem(0));
        QTimer::singleShot(0, &window, [&] {
            auto *dialog = panel->findChild<QDialog *>(QStringLiteral("savedCredentialDialog"));
            if (!dialog) return;
            dialog->findChild<QLineEdit *>(QStringLiteral("savedCredentialUser"))->setText(QStringLiteral("admin"));
            dialog->findChild<QLineEdit *>(QStringLiteral("savedCredentialPassword"))->setText(QStringLiteral("synthetic-updated-only!"));
            dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
        });
        panel->findChild<QPushButton *>(QStringLiteral("editSavedCredential"))->click();
        const auto updated = repository.loadSavedCredentials().first();
        QVERIFY(updated.credentialRef != account.credentialRef);
        for (const auto &server : sidebar->servers()) {
            if (!server.credentialRef.startsWith(QStringLiteral("managed/"))) continue;
            QCOMPARE(server.credentialRef, updated.credentialRef);
            QCOMPARE(server.user, QStringLiteral("admin"));
        }
        QCOMPARE(store.loadCalls, 0);
        const auto captureDir = qEnvironmentVariable("NOXSHELL_CREDENTIAL_SCREENSHOT_DIR");
        if (!captureDir.isEmpty()) {
            QApplication::processEvents();
            QVERIFY(window.grab().save(QDir(captureDir).filePath(dark ? QStringLiteral("passwords-dark.png") : QStringLiteral("passwords-light.png"))));
        }
        // Deleting a host must not remove the credential used by another host.
        {
            CloseDialogResponder confirm;
            sidebar->serverDeleteRequested(sidebar->servers().last());
        }
        QCOMPARE(repository.loadServers().size(), initialServers + 1);
        QVERIFY(store.secrets.contains(updated.credentialRef));
        QCOMPARE(repository.loadSavedCredentials().size(), 1);
    }

    void workspaceHeadersDoNotRepeatServerNames_data()
    {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }

    void workspaceHeadersDoNotRepeatServerNames()
    {
        QFETCH(bool, dark);
        const auto previous = noxshell::ui::isApplicationDarkTheme();
        auto restore = qScopeGuard([&] { noxshell::ui::applyApplicationTheme(previous
            ? noxshell::ui::ThemeMode::Dark : noxshell::ui::ThemeMode::Light); });
        noxshell::ui::applyApplicationTheme(dark ? noxshell::ui::ThemeMode::Dark : noxshell::ui::ThemeMode::Light);
        QTemporaryDir directory;
        noxshell::ServerRepository repository(directory.filePath(QStringLiteral("headers.sqlite")), false);
        QVERIFY(repository.initialize());
        MemoryCredentialStore credentials;
        noxshell::SshSession session(nullptr, &credentials);
        QSignalSpy connections(&session, &noxshell::SshSession::connectRequested);
        noxshell::ui::TerminalPanel terminal(&session, &repository);
        noxshell::ui::FilePanel files(&session);
        auto *input = terminal.findChild<QLineEdit *>(QStringLiteral("terminalInput"));
        QVERIFY(input);
        QVERIFY(!files.findChild<QLabel *>(QStringLiteral("fileServerLabel")));
        QVERIFY(!files.findChild<QLabel *>(QStringLiteral("filePanelTitle")));
        noxshell::ServerProfile profile;
        profile.id = QStringLiteral("header-fixture");
        profile.name = QStringLiteral("网宿·住宅");
        profile.host = QStringLiteral("192.0.2.10");
        profile.user = QStringLiteral("root");
        profile.connectionMode = noxshell::ConnectionMode::Ssh;
        for (const auto &name : {QStringLiteral("网宿·住宅"), QStringLiteral("renamed-host")}) {
            profile.name = name;
            terminal.setServer(profile);
            files.updateServer(profile);
            session.promptChanged(QStringLiteral("root@%1:~$ ").arg(name));
            QCOMPARE(input->placeholderText(), QStringLiteral("输入命令…"));
        }
        // Remote output is untouched: only the client's duplicate labels go.
        const QString remotePrompt = QStringLiteral("root@remote-linux:~# ");
        session.rawOutputReceived(remotePrompt.toUtf8());
        QVERIFY(terminal.findChild<noxshell::ui::TerminalView *>()->plainText().contains(remotePrompt.trimmed()));
        QCOMPARE(connections.count(), 0);
    }

    void serverToolsAreBoundedCancelableAndNeverUseTerminal_data()
    {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }

    void serverToolsAreBoundedCancelableAndNeverUseTerminal()
    {
        QFETCH(bool, dark);
        const auto previous = noxshell::ui::isApplicationDarkTheme();
        auto restore = qScopeGuard([&] { noxshell::ui::applyApplicationTheme(previous
            ? noxshell::ui::ThemeMode::Dark : noxshell::ui::ThemeMode::Light); });
        noxshell::ui::applyApplicationTheme(dark ? noxshell::ui::ThemeMode::Dark : noxshell::ui::ThemeMode::Light);
        MemoryCredentialStore credentials;
        noxshell::SshSession session(nullptr, &credentials);
        QObject::disconnect(&session, &noxshell::SshSession::connectRequested, nullptr, nullptr);
        QObject::disconnect(&session, &noxshell::SshSession::serverToolRequested, nullptr, nullptr);
        QSignalSpy connections(&session, &noxshell::SshSession::connectRequested);
        QSignalSpy tools(&session, &noxshell::SshSession::serverToolRequested);
        QSignalSpy metrics(&session, &noxshell::SshSession::collectMetricsRequested);
        QSignalSpy terminalWrites(&session, &noxshell::SshSession::executeRequested);
        noxshell::ui::TerminalPanel panel(&session, nullptr);
        auto *canvas = panel.findChild<noxshell::ui::TerminalView *>();
        auto appearance = canvas->appearance(); appearance.autoEnglishInput = false; canvas->setAppearance(appearance);
        noxshell::ServerProfile profile;
        profile.id = profile.name = QStringLiteral("tool-fixture"); profile.host = "192.0.2.10";
        profile.user = "fixture"; profile.password = "synthetic-only"; profile.connectionMode = noxshell::ConnectionMode::Ssh;
        session.connectTo(profile);
        QCOMPARE(connections.size(), 1);
        QVERIFY(QMetaObject::invokeMethod(&session, "handleConnectionChanged", Qt::DirectConnection,
            Q_ARG(bool, true), Q_ARG(QString, QStringLiteral("fixture connected")), Q_ARG(quint64, connections.first().at(1).toULongLong())));
        panel.resize(980, 560); panel.show();
        QCoreApplication::processEvents();
        QVERIFY(panel.window()->testAttribute(Qt::WA_AlwaysShowToolTips));
        auto *fileButton = panel.findChild<QToolButton *>(QStringLiteral("fileWorkspaceToggleButton"));
        QVERIFY(fileButton);
        auto *footer = panel.findChild<QWidget *>(QStringLiteral("terminalInputRow"));
        QVERIFY(footer);
        QCOMPARE(footer->findChildren<QToolButton *>().size(), 3);
        auto *toolsButton = footer->findChild<QToolButton *>(QStringLiteral("serverToolsButton"));
        QVERIFY(toolsButton);
        QVERIFY(!toolsButton->icon().isNull());
        QCOMPARE(toolsButton->size(), fileButton->size());
        QCOMPARE(toolsButton->iconSize(), fileButton->iconSize());
        QCOMPARE(toolsButton->autoRaise(), fileButton->autoRaise());
        QVERIFY(toolsButton->property("terminalFooterButton").toBool());
        QCOMPARE(toolsButton->toolTip(), QStringLiteral("服务器工具"));
        QCOMPARE(toolsButton->grab().toImage().pixelColor(1, 1), fileButton->grab().toImage().pixelColor(1, 1));
        QHelpEvent help(QEvent::ToolTip, toolsButton->rect().center(), toolsButton->mapToGlobal(toolsButton->rect().center()));
        QApplication::sendEvent(toolsButton, &help);
        QTRY_VERIFY(QToolTip::isVisible());
        QCOMPARE(QToolTip::text(), toolsButton->toolTip());
        QToolTip::hideText();
        QTest::mouseClick(toolsButton, Qt::LeftButton);
        auto *dialog = panel.findChild<noxshell::ui::ServerToolsDialog *>();
        QVERIFY(dialog && dialog->isVisible());
        auto *tabs = dialog->findChild<QTabWidget *>(QStringLiteral("serverToolsTabs"));
        QVERIFY(tabs);
        const QStringList toolNames{QStringLiteral("进程管理"), QStringLiteral("网速测试"), QStringLiteral("流量观测")};
        QCOMPARE(tabs->count(), toolNames.size());
        for (int index = 0; index < tabs->count(); ++index) QCOMPARE(tabs->tabText(index), toolNames[index]);
        QCOMPARE(tabs->currentIndex(), 0);
        QCOMPARE(tools.size(), 1);
        QVERIFY(session.serverToolBusy());
        QCOMPARE(session.runServerTool({{"operation", "traffic"}}), quint64(0));
        session.requestMetrics(); QCOMPARE(metrics.size(), 0);
        const auto reply = [&](quint64 request, const QJsonObject &result, const QString &error = QString()) {
            QVERIFY(QMetaObject::invokeMethod(&session, "handleServerToolFinished", Qt::DirectConnection,
                Q_ARG(quint64, request), Q_ARG(QByteArray, QJsonDocument(result).toJson(QJsonDocument::Compact)), Q_ARG(QString, error)));
        };
        const auto first = tools.last().at(0).toULongLong();
        reply(first - 1, {{"rows", QJsonArray{}}}); QVERIFY(session.serverToolBusy());
        QJsonArray rows;
        for (int i = 0; i < 1000; ++i) rows.append(QJsonObject{{"pid", i + 100}, {"name", QStringLiteral("worker-%1").arg(i)}, {"start", "42"}, {"cpu", 1}, {"rss", 1024}});
        reply(first, {{"rows", rows}, {"safeSignals", true}});
        auto *processes = dialog->findChild<QTreeWidget *>(QStringLiteral("managedProcessList"));
        QCOMPARE(processes->topLevelItemCount(), 100);
        processes->setCurrentItem(processes->topLevelItem(0));
        auto *terminate = dialog->findChild<QPushButton *>(QStringLiteral("processActionTERM")); QVERIFY(terminate->isEnabled());
        const auto cancelConfirmation = [](QPushButton *button) {
            QVERIFY(button->isEnabled());
            bool handled = false;
            QTimer timer; timer.setInterval(10);
            QObject::connect(&timer, &QTimer::timeout, &timer, [&] {
                auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
                if (!box) for (auto *widget : QApplication::topLevelWidgets()) {
                    auto *candidate = qobject_cast<QMessageBox *>(widget);
                    if (candidate && candidate->isVisible()) { box = candidate; break; }
                }
                if (!box) return;
                handled = true;
                QCOMPARE(box->defaultButton(), box->button(QMessageBox::Cancel));
                box->reject(); timer.stop();
            });
            timer.start(); button->click(); timer.stop();
            QVERIFY(handled);
        };
        cancelConfirmation(terminate); QCOMPARE(tools.size(), 1);
        tabs->setCurrentIndex(2);
        toolsButton->click();
        QCOMPARE(panel.findChildren<noxshell::ui::ServerToolsDialog *>().size(), 1);
        QCOMPARE(tabs->currentIndex(), 2);
        QCOMPARE(tools.size(), 2);
        rows = {};
        for (int i = 0; i < 2000; ++i) rows.append(QJsonObject{{"ip", QStringLiteral("198.51.100.%1").arg(i % 250 + 1)},
            {"connections", 200 - i % 10}, {"tx", 2048}, {"rx", i ? QJsonValue(4096) : QJsonValue()}, {"complete", i != 0}});
        reply(tools.last().at(0).toULongLong(), {{"rows", rows}, {"partial", true}});
        auto *clients = dialog->findChild<QTreeWidget *>(QStringLiteral("trafficClientList"));
        QCOMPARE(clients->topLevelItemCount(), 10);
        QVERIFY(clients->topLevelItem(0)->text(3).contains(QStringLiteral("不可用")));
        auto *limit = dialog->findChild<QSpinBox *>(QStringLiteral("trafficClientLimit")); QCOMPARE(limit->maximum(), 100);
        QVERIFY(!dialog->findChild<QCheckBox *>(QStringLiteral("serverToolsAutoRefresh"))->isChecked());
        tabs->setCurrentIndex(1); QCOMPARE(tools.size(), 3);
        reply(tools.last().at(0).toULongLong(), {{"rows", QJsonArray{QJsonObject{{"name", "eth0"}, {"ip", "10.0.0.2"}, {"private", true}}}}});
        QCOMPARE(dialog->findChild<QComboBox *>(QStringLiteral("speedSourceAddress"))->count(), 2);
        QCOMPARE(dialog->findChild<QSpinBox *>(QStringLiteral("speedTestMbps"))->value(), 10);
        dialog->findChild<QLineEdit *>(QStringLiteral("speedTestTarget"))->setText("192.0.2.1");
        cancelConfirmation(dialog->findChild<QPushButton *>(QStringLiteral("startSpeedTest"))); QCOMPARE(tools.size(), 3);
        const auto screenshots = qEnvironmentVariable("NOXSHELL_SERVER_TOOLS_SCREENSHOT_DIR");
        if (!screenshots.isEmpty()) {
            QVERIFY(panel.findChild<QWidget *>(QStringLiteral("terminalInputRow"))->grab().save(
                QDir(screenshots).filePath(QStringLiteral("footer-%1.png").arg(dark ? "dark" : "light"))));
            for (int page = 0; page < 3; ++page) {
                tabs->blockSignals(true); tabs->setCurrentIndex(page); tabs->blockSignals(false);
                QVERIFY(dialog->grab().save(QDir(screenshots).filePath(QStringLiteral("tools-%1-%2.png").arg(dark ? "dark" : "light").arg(page))));
            }
        }
        auto *cancel = dialog->findChild<QPushButton *>(QStringLiteral("cancelServerTools"));
        auto *automatic = dialog->findChild<QCheckBox *>(QStringLiteral("serverToolsAutoRefresh"));
        auto *status = dialog->findChild<QLabel *>(QStringLiteral("serverToolsStatus"));
        QVERIFY(cancel && automatic && status);
        QVERIFY(!cancel->isEnabled()); QCOMPARE(cancel->text(), QStringLiteral("无运行任务"));
        automatic->setChecked(true);
        QVERIFY(cancel->isEnabled()); QCOMPARE(cancel->text(), QStringLiteral("停止自动刷新"));
        cancel->click(); QVERIFY(!automatic->isChecked());
        QVERIFY(status->text().contains(QStringLiteral("自动刷新已停止")));
        dialog->findChild<QPushButton *>(QStringLiteral("refreshServerTools"))->click();
        QVERIFY(session.serverToolBusy());
        automatic->setChecked(true);
        tabs->setCurrentIndex(tabs->currentIndex() == 0 ? 1 : 0); // queues a page query after cancel
        const auto requestsBeforeCancel = tools.size();
        cancel->click();
        QCOMPARE(cancel->text(), QStringLiteral("正在取消…")); QVERIFY(!cancel->isEnabled());
        QVERIFY(status->text().contains(QStringLiteral("正在取消")));
        QVERIFY(!automatic->isChecked()); QVERIFY(!automatic->isEnabled());
        tabs->setCurrentIndex(2); // manual cancel must also suppress later page changes
        QCOMPARE(session.runServerTool({{"operation", "traffic"}}), quint64(0));
        // A successful result racing with the click must not overwrite the old list.
        reply(tools.last().at(0).toULongLong(), {{"rows", QJsonArray{QJsonObject{{"ip", "203.0.113.1"}}}}});
        QVERIFY(!session.serverToolBusy());
        QCOMPARE(tools.size(), requestsBeforeCancel);
        QCOMPARE(clients->topLevelItemCount(), 10);
        QVERIFY(status->text().contains(QStringLiteral("任务已取消")));
        QVERIFY(!cancel->isEnabled()); QCOMPARE(cancel->text(), QStringLiteral("无运行任务"));
        QVERIFY(automatic->isEnabled());
        QVERIFY(!dialog->findChild<QTimer *>(QStringLiteral("serverToolsRefreshTimer"))->isActive());
        // A new explicit refresh works normally after the channel is released.
        dialog->findChild<QPushButton *>(QStringLiteral("refreshServerTools"))->click();
        QCOMPARE(tools.size(), requestsBeforeCancel + 1);
        reply(tools.last().at(0).toULongLong(), {{"rows", QJsonArray{}}});
        QVERIFY(status->text().contains(QStringLiteral("查询已完成")));
        dialog->findChild<QPushButton *>(QStringLiteral("refreshServerTools"))->click();
        cancel->click();
        reply(tools.last().at(0).toULongLong(), {}, QStringLiteral("已取消"));
        QVERIFY(!session.serverToolBusy());
        QVERIFY(status->text().contains(QStringLiteral("任务已取消")));
        dialog->close(); QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCOMPARE(terminalWrites.count(), 0); QCOMPARE(connections.count(), 1);
        const auto unsafe = noxshell::detail::serverToolCommand({{"operation", "speed"}, {"target", "x';$(touch BAD)"}});
        QVERIFY(!unsafe.isEmpty()); QVERIFY(!unsafe.contains("$(touch BAD)"));
        QVERIFY(noxshell::detail::serverToolCommand({{"operation", "arbitrary-command"}}).isEmpty());
    }

    void softwareInstallerRequiresConfirmationAndKeepsBackgroundJob_data()
    {
        QTest::addColumn<bool>("dark");QTest::newRow("light")<<false;QTest::newRow("dark")<<true;
    }

    void softwareInstallerRequiresConfirmationAndKeepsBackgroundJob()
    {
        using namespace noxshell;using namespace noxshell::ui;
        QFETCH(bool,dark);SettingsGuard settings;
        const auto previous=isApplicationDarkTheme()?ThemeMode::Dark:ThemeMode::Light;
        const auto restore=qScopeGuard([&]{applyApplicationTheme(previous);});applyApplicationTheme(dark?ThemeMode::Dark:ThemeMode::Light);
        MemoryCredentialStore credentials;SshSession session(nullptr,&credentials);
        QObject::disconnect(&session,&SshSession::connectRequested,nullptr,nullptr);
        QObject::disconnect(&session,&SshSession::serverToolRequested,nullptr,nullptr);
        QSignalSpy connections(&session,&SshSession::connectRequested),requests(&session,&SshSession::serverToolRequested),rawInput(&session,&SshSession::inputRequested);
        ServerProfile profile;profile.id=QUuid::createUuid().toString();profile.name="software-fixture";profile.host="192.0.2.71";profile.user="root";profile.password="synthetic-only";profile.connectionMode=ConnectionMode::Ssh;
        session.connectTo(profile);QCOMPARE(connections.size(),1);
        QVERIFY(QMetaObject::invokeMethod(&session,"handleConnectionChanged",Qt::DirectConnection,Q_ARG(bool,true),Q_ARG(QString,QString("synthetic connected")),Q_ARG(quint64,connections.last().at(1).toULongLong())));
        TerminalPanel panel(&session,nullptr);panel.resize(1100,650);panel.show();QCoreApplication::processEvents();
        auto *button=panel.findChild<QToolButton *>("softwareInstallButton");auto *files=panel.findChild<QToolButton *>("fileWorkspaceToggleButton");
        QVERIFY(button && files);QCOMPARE(button->toolTip(),QString("软件安装"));QCOMPARE(button->size(),files->size());QCOMPARE(button->iconSize(),files->iconSize());
        QVERIFY(button->property("terminalFooterButton").toBool());button->click();
        auto *dialog=panel.findChild<SoftwareInstallDialog *>();QVERIFY(dialog&&dialog->isVisible());QCOMPARE(requests.size(),1);
        const auto options=[&]{
            const auto command=requests.last().at(1).toByteArray();
            return QJsonDocument::fromJson(QByteArray::fromBase64(command.mid(command.lastIndexOf("' '")+3).chopped(1))).object();
        };
        const auto reply=[&](QJsonObject result,const QString &error=QString{}){
            QVERIFY(QMetaObject::invokeMethod(&session,"handleServerToolFinished",Qt::DirectConnection,Q_ARG(quint64,requests.last().at(0).toULongLong()),Q_ARG(QByteArray,QJsonDocument(result).toJson(QJsonDocument::Compact)),Q_ARG(QString,error)));
        };
        QCOMPARE(options().value("operation").toString(),QString("packages.search"));
        QJsonArray rows;
        rows.append(QJsonObject{{"name","nginx"},{"description","HTTP / reverse proxy server"},{"installed",false}});
        rows.append(QJsonObject{{"name","curl"},{"description","文件传输工具"},{"installed",true}});
        for(int i=0;i<100;++i)rows.append(QJsonObject{{"name",QString("tool%1").arg(i)},{"description","bounded fixture"},{"installed",false}});
        reply({{"manager","apt"},{"canInstall",false},{"rows",rows},{"partial",true}});
        auto *tree=dialog->findChild<QTreeWidget *>("availableSoftwareList");QCOMPARE(tree->topLevelItemCount(),50);
        auto *install=dialog->findChild<QPushButton *>("installSelectedSoftware");tree->topLevelItem(0)->setCheckState(0,Qt::Checked);QVERIFY(!install->isEnabled());
        QVERIFY(!(tree->topLevelItem(1)->flags()&Qt::ItemIsUserCheckable));
        dialog->findChild<QLineEdit *>("softwareSearch")->setText("nginx");dialog->findChild<QPushButton *>("searchSoftware")->click();QCOMPARE(options().value("query").toString(),QString("nginx"));
        reply({{"manager","apt"},{"canInstall",true},{"rows",rows}});
        tree->topLevelItem(0)->setCheckState(0,Qt::Checked);QVERIFY(install->isEnabled());
        for(int i=2;i<12;++i)tree->topLevelItem(i)->setCheckState(0,Qt::Checked);
        QVERIFY(!install->isEnabled());for(int i=2;i<12;++i)tree->topLevelItem(i)->setCheckState(0,Qt::Unchecked);QVERIFY(install->isEnabled());
        const QJsonObject plan{{"manager","apt"},{"packages",QJsonArray{"nginx"}},{"plan",QString(64,'a')},{"command","DEBIAN_FRONTEND=noninteractive /usr/bin/apt-get -y --no-remove install nginx"}};
        install->click();QCOMPARE(options().value("operation").toString(),QString("packages.plan"));
        bool confirmed=false,sawConfirmation=false;QTimer responder;responder.setInterval(5);
        connect(&responder,&QTimer::timeout,dialog,[&]{
            auto *approval=qobject_cast<QDialog *>(QApplication::activeModalWidget());if(!approval||approval->objectName()!="softwareInstallConfirmation")return;
            sawConfirmation=true;
            QCOMPARE(approval->findChild<QPlainTextEdit *>("softwareInstallCommand")->toPlainText(),plan.value("command").toString());
            QVERIFY(approval->findChild<QLabel *>("softwareApprovalTarget")->text().contains("root@192.0.2.71:22"));
            if(confirmed)approval->accept();else approval->reject();
        });
        // A completed plan racing with hide/reopen must not reopen an old
        // approval dialog, even if the cancellation RPC loses that race.
        dialog->hide();dialog->showManager();responder.start();reply(plan);responder.stop();
        QVERIFY(!sawConfirmation);QCOMPARE(requests.size(),3);QVERIFY(!session.serverToolBusy());
        install->click();responder.start();reply(plan);responder.stop();
        QVERIFY(sawConfirmation);QCOMPARE(requests.size(),4);QVERIFY(!session.serverToolBusy());
        install->click();confirmed=true;responder.start();reply(plan);responder.stop();
        QCOMPARE(options().value("operation").toString(),QString("packages.install"));
        QCOMPARE(options().value("packages").toArray(),QJsonArray{"nginx"});const auto job=options().value("job").toString();QCOMPARE(job.size(),32);
        const auto clearPersisted=qScopeGuard([&]{
            const QStringList identity{profile.id,profile.host,QString::number(profile.port),profile.user};
            QSettings().remove("packageJobs/"+QString::fromLatin1(QCryptographicHash::hash(identity.join('\n').toUtf8(),QCryptographicHash::Sha256).toHex()));
        });
        reply({{"job",job},{"phase","starting"},{"logPath","/tmp/noxshell-install-"+job+"/output.log"}});
        QVERIFY(!install->isEnabled());auto *timer=dialog->findChild<QTimer *>("softwareJobPollTimer");QVERIFY(timer->isActive());
        const auto count=requests.size();dialog->close();QVERIFY(!timer->isActive());QCOMPARE(requests.size(),count);
        button->click();QCOMPARE(panel.findChildren<SoftwareInstallDialog *>().size(),1);QCOMPARE(options().value("operation").toString(),QString("packages.status"));QCOMPARE(options().value("job").toString(),job);
        reply({{"job",job},{"phase","running"},{"packages",QJsonArray{"nginx"}},{"log","正在安装依赖…\n"},{"logPath","/tmp/test-output.log"}});
        QCoreApplication::processEvents();
        auto *status=dialog->findChild<QLabel *>("softwareInstallStatus");
        QVERIFY(dialog->rect().contains(status->geometry()));QVERIFY(status->height()>=3*status->fontMetrics().height());
        QVERIFY(!install->isEnabled());QVERIFY(dialog->findChild<QPlainTextEdit *>("softwareInstallLog")->toPlainText().contains("安装依赖"));
        const auto screenshots=qEnvironmentVariable("NOXSHELL_SOFTWARE_SCREENSHOT_DIR");
        if(!screenshots.isEmpty()){QVERIFY(QDir().mkpath(screenshots));QVERIFY(dialog->grab().save(QDir(screenshots).filePath(dark?"software-dark.png":"software-light.png")));}
        dialog->findChild<QPushButton *>("refreshSoftwareJob")->click();reply({{"job",job},{"phase","succeeded"},{"packages",QJsonArray{"nginx"}},{"log","安装完成\n"},{"logPath","/tmp/test-output.log"}});
        QVERIFY(!timer->isActive());QCOMPARE(tree->topLevelItem(0)->text(2),QString("已安装"));QVERIFY(!install->isEnabled());
        dialog->findChild<QPushButton *>("clearSoftwareSearch")->click();QCOMPARE(options().value("query").toString(),QString{});reply({{"manager","apt"},{"canInstall",true},{"rows",QJsonArray{}}});
        dialog->close();QCOMPARE(rawInput.size(),0);QCOMPARE(connections.size(),1);QCOMPARE(credentials.loadCalls,0);
        QVERIFY(!detail::serverToolCommand({{"operation","packages.search"},{"query","x';$(touch BAD)"}}).isEmpty());
        QVERIFY(!detail::serverToolCommand({{"operation","packages.search"},{"query","x';$(touch BAD)"}}).contains("$(touch BAD)"));
    }

    void softwareInstallerNeverInstallsInDemoOrAfterTargetChanges()
    {
        using namespace noxshell;using namespace noxshell::ui;SettingsGuard settings;
        MemoryCredentialStore credentials;
        {
            SshSession demo(nullptr,&credentials);ServerProfile profile;profile.connectionMode=ConnectionMode::Demo;demo.connectTo(profile);
            QSignalSpy requests(&demo,&SshSession::serverToolRequested);
            SoftwareInstallDialog dialog(&demo);dialog.showManager();
            QVERIFY(!dialog.findChild<QPushButton *>("installSelectedSoftware")->isEnabled());QCOMPARE(requests.size(),0);dialog.close();
        }
        SshSession session(nullptr,&credentials);
        QObject::disconnect(&session,&SshSession::connectRequested,nullptr,nullptr);QObject::disconnect(&session,&SshSession::serverToolRequested,nullptr,nullptr);
        QSignalSpy connections(&session,&SshSession::connectRequested),requests(&session,&SshSession::serverToolRequested),rawInput(&session,&SshSession::inputRequested);
        ServerProfile profile;profile.id=QUuid::createUuid().toString();profile.name="recover-software-fixture";profile.host="192.0.2.72";profile.user="root";profile.password="synthetic-only";profile.connectionMode=ConnectionMode::Ssh;
        session.connectTo(profile);
        QVERIFY(QMetaObject::invokeMethod(&session,"handleConnectionChanged",Qt::DirectConnection,Q_ARG(bool,true),Q_ARG(QString,QString("synthetic connected")),Q_ARG(quint64,connections.last().at(1).toULongLong())));
        const QStringList identity{profile.id,profile.host,QString::number(profile.port),profile.user};
        const auto key="packageJobs/"+QString::fromLatin1(QCryptographicHash::hash(identity.join('\n').toUtf8(),QCryptographicHash::Sha256).toHex())+"/job";
        const auto cleanup=qScopeGuard([&]{QSettings().remove(key);});QSettings().setValue(key,QString(32,'a'));
        SoftwareInstallDialog dialog(&session);dialog.showManager();QCOMPARE(requests.size(),1);
        const auto options=[&]{const auto command=requests.last().at(1).toByteArray();return QJsonDocument::fromJson(QByteArray::fromBase64(command.mid(command.lastIndexOf("' '")+3).chopped(1))).object();};
        const auto reply=[&](QJsonObject result){QVERIFY(QMetaObject::invokeMethod(&session,"handleServerToolFinished",Qt::DirectConnection,Q_ARG(quint64,requests.last().at(0).toULongLong()),Q_ARG(QByteArray,QJsonDocument(result).toJson(QJsonDocument::Compact)),Q_ARG(QString,QString{})));};
        QCOMPARE(options().value("operation").toString(),QString("packages.status"));
        reply({{"error","任务记录不存在（模拟）"}});
        auto *forget=dialog.findChild<QPushButton *>("forgetSoftwareJob");QVERIFY(forget->isEnabled());
        QVERIFY(!dialog.findChild<QPushButton *>("searchSoftware")->isEnabled());
        bool accept=false,sawWarning=false;QTimer responder;responder.setInterval(5);
        connect(&responder,&QTimer::timeout,&dialog,[&]{
            auto *box=qobject_cast<QMessageBox *>(QApplication::activeModalWidget());if(!box)return;sawWarning=true;
            QCOMPARE(box->defaultButton(),box->button(QMessageBox::Cancel));box->done(accept?QMessageBox::Ok:QMessageBox::Cancel);
        });
        responder.start();forget->click();responder.stop();QVERIFY(sawWarning);QVERIFY(QSettings().contains(key));QCOMPARE(requests.size(),1);
        accept=true;responder.start();forget->click();responder.stop();QVERIFY(!QSettings().contains(key));QCOMPARE(requests.size(),1);
        dialog.findChild<QPushButton *>("searchSoftware")->click();reply({{"manager","apt"},{"canInstall",true},{"rows",QJsonArray{QJsonObject{{"name","nginx"},{"installed",false}}}}});
        dialog.findChild<QTreeWidget *>("availableSoftwareList")->topLevelItem(0)->setCheckState(0,Qt::Checked);
        auto *install=dialog.findChild<QPushButton *>("installSelectedSoftware");QVERIFY(install->isEnabled());install->click();QCOMPARE(requests.size(),3);
        responder.disconnect(&dialog);bool changed=false;
        connect(&responder,&QTimer::timeout,&dialog,[&]{
            auto *approval=qobject_cast<QDialog *>(QApplication::activeModalWidget());if(!approval||approval->objectName()!="softwareInstallConfirmation")return;
            changed=true;auto other=profile;other.id="another-target";other.host="192.0.2.73";session.connectTo(other);approval->accept();
        });
        responder.start();reply({{"manager","apt"},{"packages",QJsonArray{"nginx"}},{"plan",QString(64,'a')},{"command","apt-get install nginx"}});responder.stop();
        QVERIFY(changed);QVERIFY(!dialog.belongsToCurrentProfile());QCOMPARE(requests.size(),3);QVERIFY(!install->isEnabled());QCOMPARE(rawInput.size(),0);dialog.close();
    }

    void terminalResizePreservesShellOutputAndWideCells()
    {
        noxshell::ui::VtTerminalModel model(80, 20);
        const QString line = QStringLiteral("split-resize-buffer-中文-tail");
        model.feed((line + QStringLiteral("\r\n")).repeated(35));
        const auto before = QString(model.plainText()).remove(QLatin1Char('\n')).remove(QLatin1Char(' '));
        model.resize(19, 6);
        model.resize(53, 15);
        model.resize(12, 4);
        const auto after = QString(model.plainText()).remove(QLatin1Char('\n')).remove(QLatin1Char(' '));
        QCOMPARE(after, before);
        QVERIFY(model.cursorColumn() < model.columns());
        QVERIFY(model.cursorRow() < model.rows());
        for (int row = 0; row < model.rows(); ++row) {
            QVERIFY(!model.cell(row, 0).wideContinuation);
            for (int col = 1; col < model.columns(); ++col) {
                if (model.cell(row, col).wideContinuation) QVERIFY(model.cell(row, col - 1).text != QStringLiteral(" "));
            }
        }
        model.feed(QStringLiteral("\x1b[?1049hvi-content"));
        model.resize(8, 3);
        model.feed(QStringLiteral("\x1b[?1049l"));
        const auto restored = QString(model.plainText()).remove(QLatin1Char('\n')).remove(QLatin1Char(' '));
        QCOMPARE(restored, before);
    }

    void terminalReflowRestoresLinesAfterRepeatedResizes()
    {
        noxshell::ui::VtTerminalModel model(80, 12);
        for (int line = 0; line < 24; ++line) {
            model.feed(QStringLiteral("\x1b[32mline-%1\x1b[0m: Ubuntu 20.04 /var/www 中文 e\u0301  spaced text\r\n").arg(line));
            if (line % 5 == 0) model.feed(QStringLiteral("\r\n"));
        }
        model.feed(QStringLiteral("natural-wrap:") + QStringLiteral("abcdefghij").repeated(10)
            + QStringLiteral("\r\nroot@host:/var/www# "));
        const auto original = model.plainText();
        const int cursorColumn = model.cursorColumn();
        const int cursorLine = model.historyLineCount() + model.cursorRow();
        for (int repeat = 0; repeat < 6; ++repeat) {
            model.resize(7, 4);
            model.resize(2, 3);
            model.resize(31, 7);
            model.resize(11, 5);
            model.resize(80, 12);
            QCOMPARE(model.plainText(), original);
            QCOMPARE(model.cursorColumn(), cursorColumn);
            QCOMPARE(model.historyLineCount() + model.cursorRow(), cursorLine);
        }
        model.feed(QStringLiteral("echo done"));
        QVERIFY(model.plainText().endsWith(QStringLiteral("root@host:/var/www# echo done")));
        const auto withCommand = model.plainText();
        model.feed(QStringLiteral("\x1b[?1049h\x1b[Hvim"));
        model.resize(3, 3);
        model.resize(80, 12);
        model.feed(QStringLiteral("\x1b[?1049l"));
        QCOMPARE(model.plainText(), withCommand);
    }

    void terminalReflowPreservesWideCellsAndPendingWrap()
    {
        noxshell::ui::VtTerminalModel model(8, 6);
        model.feed(QStringLiteral("1234567中\x1b[31m文\x1b[0me\u0301 \r\n\r\n12345678"));
        const auto original = model.plainText();
        for (const int width : {2, 5, 3, 8}) model.resize(width, 6);
        QCOMPARE(model.plainText(), original);
        QCOMPARE(model.cell(1, 0).text, QStringLiteral("中"));
        QVERIFY(model.cell(1, 1).wideContinuation);
        QCOMPARE(model.cell(1, 2).text, QStringLiteral("文"));
        QCOMPARE(model.cell(1, 2).foreground, QColor(QStringLiteral("#E06C75")));
        QCOMPARE(model.cell(1, 4).text, QStringLiteral("e\u0301"));
        model.feed(QStringLiteral("Z"));
        QVERIFY(model.plainText().endsWith(QStringLiteral("12345678\nZ")));
        model.resize(20, 9);
        QVERIFY(model.plainText().endsWith(QStringLiteral("12345678Z")));
        model.feed(QStringLiteral("\r\nhard-newline"));
        model.resize(2, 3);
        model.resize(20, 9);
        QVERIFY(model.plainText().endsWith(QStringLiteral("12345678Z\nhard-newline")));
        noxshell::ui::VtTerminalModel styledWrap(4, 4);
        styledWrap.feed(QStringLiteral("1234\x1b[31mZ\x1b[0m"));
        QCOMPARE(styledWrap.plainText(), QStringLiteral("1234\nZ"));
        styledWrap.resize(10, 4);
        QCOMPARE(styledWrap.plainText(), QStringLiteral("1234Z"));
        QCOMPARE(styledWrap.cell(0, 4).foreground, QColor(QStringLiteral("#E06C75")));
    }

    void terminalSplitterDragRestoresBothBuffers()
    {
        QSplitter splitter(Qt::Horizontal);
        auto *left = new noxshell::ui::TerminalView;
        auto *right = new noxshell::ui::TerminalView;
        for (auto *view : {left, right}) {
            auto appearance = view->appearance();
            appearance.autoEnglishInput = false;
            view->setAppearance(appearance);
            splitter.addWidget(view);
        }
        splitter.setChildrenCollapsible(false);
        splitter.resize(1200, 540);
        splitter.show();
        QTest::qWait(30);
        const auto sizes = splitter.sizes();
        const int leftColumns = left->columns();
        const int rightColumns = right->columns();
        const auto output = QStringLiteral("Welcome to Ubuntu 20.04 LTS\r\n\r\n"
            "Run 'do-release-upgrade' to upgrade to it.\r\n"
            "Last login: Sat Oct 24 13:06:43 2026\r\n"
            "中文目录 /var/www/app\r\n").repeated(6) + QStringLiteral("root@host:~# ");
        left->feedText(output);
        right->feedText(output);
        const auto originalLeft = left->plainText();
        const auto originalRight = right->plainText();
        QSignalSpy leftSizes(left, &noxshell::ui::TerminalView::terminalSizeChanged);
        QSignalSpy rightSizes(right, &noxshell::ui::TerminalView::terminalSizeChanged);
        for (int repeat = 0; repeat < 6; ++repeat) {
            for (const int x : {20, 1100, 260, 850}) {
                auto *handle = splitter.handle(1);
                const auto center = handle->rect().center();
                QTest::mousePress(handle, Qt::LeftButton, Qt::NoModifier, center);
                const auto target = handle->mapFrom(&splitter, QPoint(x, splitter.height() / 2));
                QMouseEvent move(QEvent::MouseMove, target, handle->mapToGlobal(target),
                    Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
                QApplication::sendEvent(handle, &move);
                QTest::mouseRelease(handle, Qt::LeftButton, Qt::NoModifier, target);
                QCoreApplication::processEvents();
            }
            splitter.setSizes(sizes);
            QCoreApplication::processEvents();
            QCOMPARE(left->columns(), leftColumns);
            QCOMPARE(right->columns(), rightColumns);
            QCOMPARE(left->plainText(), originalLeft);
            QCOMPARE(right->plainText(), originalRight);
        }
        bool leftNarrowed = false;
        bool rightNarrowed = false;
        for (const auto &size : leftSizes) leftNarrowed |= size.at(0).toInt() < leftColumns;
        for (const auto &size : rightSizes) rightNarrowed |= size.at(0).toInt() < rightColumns;
        QVERIFY(leftNarrowed && rightNarrowed);
        for (auto *view : {left, right}) {
            view->feedText(QStringLiteral("echo restored\r\n"));
            QVERIFY(view->plainText().contains(QStringLiteral("root@host:~# echo restored")));
        }
        const auto screenshots = qEnvironmentVariable("NOXSHELL_SPLIT_SCREENSHOT_DIR");
        if (!screenshots.isEmpty()) QVERIFY(splitter.grab().save(QDir(screenshots).filePath(QStringLiteral("reflow-restored.png"))));
    }

    void terminalFullScreenHidesHistoryPreservesResizeAndCursor()
    {
        noxshell::ui::VtTerminalModel model(20, 6);
        model.feed(QStringLiteral("shell\r\n").repeated(50));
        const auto history = model.historyLineCount();
        QVERIFY(history > 0);
        model.feed(QStringLiteral("\x1b[?1049h\x1b[2J\x1b[Hvi-content\x1b[2 q"));
        QCOMPARE(model.historyLineCount(), 0);
        QCOMPARE(model.documentLineCount(), model.rows());
        QVERIFY(model.documentLineText(0).startsWith(QStringLiteral("vi-content")));
        QCOMPARE(model.cursorStyle(), 2);
        model.resize(32, 9);
        model.feed(QStringLiteral("\x1b[?25l\x1b[?25h\x1b[?1049l"));
        QCOMPARE(model.historyLineCount(), history);
        QVERIFY(model.cursorVisible());
        for (int row = 0; row < model.rows(); ++row) for (int col = 0; col < model.columns(); ++col) (void)model.cell(row, col);
        model.feed(QStringLiteral("\x1b[?1049h"));
        model.resize(10, 3);
        model.feed(QStringLiteral("\x1b[?1049l"));
        QVERIFY(model.cursorColumn() < 10 && model.cursorRow() < 3);
    }

    void terminalViInputAvoidsHistoryScanningAndCommandRecording()
    {
        noxshell::ui::TerminalView view;
        auto appearance = view.appearance(); appearance.autoEnglishInput = false; view.setAppearance(appearance);
        view.resize(800, 400); view.show(); view.setFocus();
        view.feedText(QStringLiteral("history without prompt\r\n").repeated(1500));
        auto *scroll = view.findChild<QScrollBar *>(QStringLiteral("terminalScrollBar"));
        scroll->setValue(0);
        QSignalSpy mode(&view, &noxshell::ui::TerminalView::fullScreenModeChanged);
        QSignalSpy commands(&view, &noxshell::ui::TerminalView::commandSubmitted);
        QSignalSpy keys(&view, &noxshell::ui::TerminalView::inputGenerated);
        view.feedText(QStringLiteral("\x1b[?1049h\x1b[Hvi\x1b[2 q"));
        QCOMPARE(scroll->maximum(), 0);
        QTest::mouseMove(&view, view.contentOrigin().toPoint() + QPoint(20, 20));
        QElapsedTimer elapsed; elapsed.start();
        for (int index = 0; index < 500; ++index) {
            view.feedText(QStringLiteral("\x1b[3;3Htext\x1b[3;3H"));
            if (index % 10 == 0) QApplication::processEvents();
        }
        qInfo() << "500 vi updates including repaint:" << elapsed.elapsed() << "ms";
        QVERIFY2(elapsed.elapsed() < 2000, "Small vi updates must not rescan scrollback");
        QTest::keyClicks(&view, QStringLiteral("insert"));
        QTest::keyClick(&view, Qt::Key_Return);
        QTest::keyClick(&view, Qt::Key_Escape);
        QCOMPARE(commands.count(), 0);
        QCOMPARE(keys.count(), 8);
        QTest::keyClick(&view, Qt::Key_F, Qt::ControlModifier);
        QCOMPARE(keys.last().at(0).toByteArray(), QByteArray(1, '\x06'));
        QVERIFY(view.findChild<QFrame *>(QStringLiteral("terminalSearchBar"))->isHidden());
#ifdef Q_OS_MACOS
        QTest::keyClick(&view, Qt::Key_V, Qt::MetaModifier);
#else
        QTest::keyClick(&view, Qt::Key_V, Qt::ControlModifier);
#endif
        QCOMPARE(keys.last().at(0).toByteArray(), QByteArray(1, '\x16'));
        QFocusEvent focus(QEvent::FocusIn); QApplication::sendEvent(&view, &focus);
        const auto image = view.grab().toImage();
        QInputMethodQueryEvent query(Qt::ImCursorRectangle);
        QApplication::sendEvent(&view, &query);
        const auto cursor = query.value(Qt::ImCursorRectangle).toRectF();
        QCOMPARE(image.pixelColor(QPoint(qRound(cursor.left()) + 1, qRound(cursor.top()) + 3)),
            noxshell::ui::terminalColors(noxshell::ui::isApplicationDarkTheme()).cursor);
        view.clear(); // Clearing history while vi redraws must retain full-screen modes.
        QCOMPARE(scroll->maximum(), 0);
        QCOMPARE(mode.count(), 1);
        view.feedText(QStringLiteral("\x1b[?1049l"));
        QCOMPARE(scroll->maximum(), 0); // Explicit clear also cleared the old history.
        QCOMPARE(mode.count(), 2);
    }

    void terminalInteractiveUseDefersMetricsUntilExitAndIdle()
    {
        noxshell::SshSession session;
        noxshell::ServerProfile profile;
        profile.connectionMode = noxshell::ConnectionMode::Demo;
        profile.name = QStringLiteral("synthetic-terminal");
        session.connectTo(profile);
        QTRY_VERIFY(session.isConnected());
        QSignalSpy samples(&session, &noxshell::SshSession::metricSampleReceived);
        session.setTerminalFullScreen(true);
        session.requestMetrics();
        QTest::qWait(30);
        QCOMPARE(samples.count(), 0);
        session.setTerminalFullScreen(false);
        session.sendInput(QByteArray("i"));
        session.requestMetrics();
        QTest::qWait(30);
        QCOMPARE(samples.count(), 0);
        QTest::qWait(1220);
        session.requestMetrics();
        QTRY_COMPARE(samples.count(), 1);
    }

    void vtTerminalParsesAnsiCursorColorAndAlternateScreen()
    {
        noxshell::ui::VtTerminalModel model(12, 4);
        model.feed(QStringLiteral("hello"));
        QCOMPARE(model.plainText(), QStringLiteral("hello"));
        model.feed(QStringLiteral("\x1b[31;1mR\x1b[0m"));
        QCOMPARE(model.cell(0, 5).text, QStringLiteral("R"));
        QVERIFY(model.cell(0, 5).bold);
        QCOMPARE(model.cell(0, 5).foreground, QColor(QStringLiteral("#E06C75")));

        model.feed(QStringLiteral("\x1b[2;3H中"));
        QCOMPARE(model.cell(1, 2).text, QStringLiteral("中"));
        QVERIFY(model.cell(1, 3).wideContinuation);
        model.feed(QStringLiteral("\x1b[?25l"));
        QVERIFY(!model.cursorVisible());
        model.feed(QStringLiteral("\x1b[?5h"));
        QVERIFY(model.reverseVideo());
        model.feed(QStringLiteral("\x1b[?5l"));
        QVERIFY(!model.reverseVideo());
        model.feed(QStringLiteral("\x1b[?1049hALT"));
        QVERIFY(model.plainText().contains(QStringLiteral("ALT")));
        QVERIFY(!model.plainText().contains(QStringLiteral("hello")));
        model.feed(QStringLiteral("\x1b[?1049l"));
        QVERIFY(model.plainText().contains(QStringLiteral("helloR")));

        model.feed(QStringLiteral("\x1b[2J\x1b[Hone\r\ntwo"));
        QCOMPARE(model.plainText(), QStringLiteral("one\ntwo"));
    }

    void terminalViewGeneratesRawKeySequencesAndResizes()
    {
        noxshell::ui::TerminalView view;
        QSignalSpy inputSpy(&view, &noxshell::ui::TerminalView::inputGenerated);
        QSignalSpy sizeSpy(&view, &noxshell::ui::TerminalView::terminalSizeChanged);
        view.resize(640, 240);
        view.show();
        QTest::qWait(20);
        view.setFocus();
        QTest::keyClick(&view, Qt::Key_Up);
        QTest::keyClick(&view, Qt::Key_C, Qt::ControlModifier);
        QTest::keyClick(&view, Qt::Key_C, Qt::MetaModifier);
        QTest::keyClick(&view, Qt::Key_Tab);
        QTest::keyClick(&view, Qt::Key_Backtab);
        QTRY_COMPARE_WITH_TIMEOUT(inputSpy.count(), 5, 1000);
        QCOMPARE(inputSpy.at(0).at(0).toByteArray(), QByteArray("\x1b[A"));
        QCOMPARE(inputSpy.at(1).at(0).toByteArray(), QByteArray(1, '\x03'));
        QCOMPARE(inputSpy.at(2).at(0).toByteArray(), QByteArray(1, '\x03'));
        QCOMPARE(inputSpy.at(3).at(0).toByteArray(), QByteArray("\t"));
        QCOMPARE(inputSpy.at(4).at(0).toByteArray(), QByteArray("\x1b[Z"));
        QVERIFY(view.hasFocus());
        QVERIFY(!sizeSpy.isEmpty());
    }

    void terminalOptionArrowsMoveByWordAndKeepTuiModifiers()
    {
        using namespace noxshell::ui;
        TerminalView view;
        view.resize(900, 300); view.show();
        QSignalSpy input(&view, &TerminalView::inputGenerated);
        QSignalSpy commands(&view, &TerminalView::commandSubmitted);
        QTest::keyClick(&view, Qt::Key_Left, Qt::AltModifier);
        QTest::keyClick(&view, Qt::Key_Right, Qt::AltModifier);
        QCOMPARE(input.count(), 2);
        QCOMPARE(input.at(0).at(0).toByteArray(), QByteArray("\x1b" "b"));
        QCOMPARE(input.at(1).at(0).toByteArray(), QByteArray("\x1b" "f"));
        view.feedText("root@test:~# echo alpha NEW tail\x1b[23G");
        QTest::keyClick(&view, Qt::Key_Return);
        QCOMPARE(commands.count(), 1);
        QCOMPARE(commands.last().at(0).toString(), QString("echo alpha NEW tail"));
        view.feedText("\x1b[?1h");
        QTest::keyClick(&view, Qt::Key_Left, Qt::AltModifier);
        QCOMPARE(input.last().at(0).toByteArray(), QByteArray("\x1b[1;3D"));
        view.feedText("\x1b[?1049h");
        QTest::keyClick(&view, Qt::Key_Right, Qt::AltModifier);
        QCOMPARE(input.last().at(0).toByteArray(), QByteArray("\x1b[1;3C"));
        QCOMPARE(commands.count(), 1);
        view.feedText("\x1b[?1049l\x1b[?1l");
        QTest::keyClick(&view, Qt::Key_Left);
        QCOMPARE(input.last().at(0).toByteArray(), QByteArray("\x1b[D"));
    }

    void terminalOptionArrowsAcceptNativeKeypadFlag()
    {
        using namespace noxshell::ui;
        TerminalView view;
        QSignalSpy input(&view, &TerminalView::inputGenerated);
        for (const int key : {Qt::Key_Left, Qt::Key_Right}) {
            QKeyEvent shortcut(QEvent::ShortcutOverride, key, Qt::AltModifier | Qt::KeypadModifier);
            shortcut.setAccepted(false);
            QApplication::sendEvent(&view, &shortcut);
            QVERIFY(shortcut.isAccepted());
            QKeyEvent event(QEvent::KeyPress, key, Qt::AltModifier | Qt::KeypadModifier);
            QApplication::sendEvent(&view, &event);
        }
        QCOMPARE(input.count(), 2);
        QCOMPARE(input.at(0).at(0).toByteArray(), QByteArray("\x1b" "b"));
        QCOMPARE(input.at(1).at(0).toByteArray(), QByteArray("\x1b" "f"));
        for (const auto extra : {Qt::ShiftModifier, Qt::ControlModifier, Qt::MetaModifier}) {
            QKeyEvent event(QEvent::KeyPress, Qt::Key_Left, Qt::AltModifier | Qt::KeypadModifier | extra);
            QApplication::sendEvent(&view, &event);
            QCOMPARE(input.last().at(0).toByteArray(), QByteArray("\x1b[D"));
        }
        QSignalSpy commands(&view, &TerminalView::commandSubmitted);
        QKeyEvent wordLeft(QEvent::KeyPress, Qt::Key_Left, Qt::AltModifier | Qt::KeypadModifier);
        QApplication::sendEvent(&view, &wordLeft);
        view.feedText("root@test:~# echo complete suffix\x1b[20G");
        QTest::keyClick(&view, Qt::Key_Return);
        QCOMPARE(commands.count(), 1);
        QCOMPARE(commands.first().at(0).toString(), QString("echo complete suffix"));
    }

    void nativeTerminalOptionArrowsReachTheRemoteStream()
    {
#ifdef Q_OS_MACOS
        if (QApplication::platformName() != "cocoa") QSKIP("Requires Cocoa");
        using namespace noxshell::ui;
        TerminalView view;
        auto appearance = view.appearance(); appearance.autoEnglishInput = false; view.setAppearance(appearance);
        view.resize(700, 300); view.show(); view.raise(); view.activateWindow(); view.setFocus();
        QVERIFY(QTest::qWaitForWindowActive(&view));
        QSignalSpy input(&view, &TerminalView::inputGenerated);
        QVERIFY(nativeProbeTerminalOptionArrow(&view, true));
        QTRY_COMPARE(input.count(), 1);
        QCOMPARE(input.last().at(0).toByteArray(), QByteArray("\x1b" "b"));
        QVERIFY(nativeProbeTerminalOptionArrow(&view, false));
        QTRY_COMPARE(input.count(), 2);
        QCOMPARE(input.last().at(0).toByteArray(), QByteArray("\x1b" "f"));
        view.feedText("\x1b[?1049h\x1b[?1h");
        QVERIFY(nativeProbeTerminalOptionArrow(&view, true));
        QTRY_COMPARE(input.count(), 3);
        QCOMPARE(input.last().at(0).toByteArray(), QByteArray("\x1b[1;3D"));
#else
        QSKIP("Requires macOS");
#endif
    }

    void terminalOptionClickNavigatesOnlyCurrentShellInput()
    {
        using namespace noxshell::ui;
        TerminalView view;
        auto appearance = view.appearance(); appearance.autoEnglishInput = false; view.setAppearance(appearance);
        view.resize(640, 400); view.show();
        QTest::qWait(20);
        const QString prompt = "root@test:~# ";
        const QString command = QStringLiteral("echo abc 中文 xyz tail");
        view.feedText(prompt + command);
        QSignalSpy input(&view, &TerminalView::inputGenerated);
        const auto point = [&](int column, int row) {
            return (view.contentOrigin() + QPointF((column + 0.25) * view.cellSize().width(),
                (row + 0.5) * view.cellSize().height())).toPoint();
        };
        const int target = prompt.size() + command.indexOf("abc");
        const int arrows = command.size() - command.indexOf("abc");
        QTest::mouseClick(&view, Qt::LeftButton, Qt::AltModifier, point(target, 0));
        QCOMPARE(input.count(), 1);
        QCOMPARE(input.last().at(0).toByteArray(), QByteArray("\x1b[D").repeated(arrows));
        // Do not send a second relative move using an unacknowledged cursor.
        QTest::mouseClick(&view, Qt::LeftButton, Qt::AltModifier, point(target + 1, 0));
        QCOMPARE(input.count(), 1);
        view.feedText(QStringLiteral("\x1b[%1G").arg(target + 1));
        const int endColumn = prompt.size() + command.size() + 2; // Two CJK wide cells.
        QTest::mouseClick(&view, Qt::LeftButton, Qt::AltModifier, point(endColumn + 2, 0));
        QCOMPARE(input.count(), 2);
        QCOMPARE(input.last().at(0).toByteArray(), QByteArray("\x1b[C").repeated(arrows));

        view.clear(true);
        const QString wrapped = "echo " + QString(view.columns() + 12, 'a') + " tail";
        view.feedText(prompt + wrapped);
        input.clear();
        QTest::mouseClick(&view, Qt::LeftButton, Qt::AltModifier, point(prompt.size() + 5, 0));
        QCOMPARE(input.count(), 1);
        QCOMPARE(input.last().at(0).toByteArray(), QByteArray("\x1b[D").repeated(wrapped.size() - 5));
        QSignalSpy commands(&view, &TerminalView::commandSubmitted);
        view.feedText(QStringLiteral("\x1b[1;%1H").arg(prompt.size() + 6));
        QTest::keyClick(&view, Qt::Key_Return);
        QCOMPARE(commands.count(), 1);
        QCOMPARE(commands.first().at(0).toString(), wrapped);

        const auto refuse = [&](const QString &screen, int row = 0) {
            view.clear(true); view.feedText(screen); input.clear();
            QTest::mouseClick(&view, Qt::LeftButton, Qt::AltModifier, point(18, row));
            return input.isEmpty();
        };
        QVERIFY(refuse("root@test:~# echo old\r\noutput\r\nroot@test:~# echo new"));
        QVERIFY(refuse("root@test:~# sudo true\r\nPassword: ", 1));
        QVERIFY(refuse("\x1b[?1049hroot@test:~# echo fake"));
        QVERIFY(refuse("\x1b[?1hroot@test:~# echo fake"));
        QVERIFY(refuse(QStringLiteral("root@test:~# echo e\u0301 test")));
        view.clear(true); view.feedText(prompt + QString(600, 'a')); input.clear();
        QTest::mouseClick(&view, Qt::LeftButton, Qt::AltModifier, point(prompt.size(), 0));
        QVERIFY(input.isEmpty()); // Bound relative movement, even for long input.
        view.clear(true); view.feedText(prompt + command); input.clear();
        QInputMethodEvent preedit(QStringLiteral("拼"), {});
        QApplication::sendEvent(&view, &preedit);
        QTest::keyClick(&view, Qt::Key_Left, Qt::AltModifier);
        QVERIFY(input.isEmpty());
        QKeyEvent keypadArrow(QEvent::KeyPress, Qt::Key_Left, Qt::AltModifier | Qt::KeypadModifier);
        QApplication::sendEvent(&view, &keypadArrow);
        QVERIFY(input.isEmpty());
        QTest::mouseClick(&view, Qt::LeftButton, Qt::AltModifier, point(target, 0));
        QVERIFY(input.isEmpty());
        QInputMethodEvent cancel; QApplication::sendEvent(&view, &cancel);
        view.showSearch();
        QTest::mouseClick(&view, Qt::LeftButton, Qt::AltModifier, point(target, 0));
        QVERIFY(input.isEmpty());
    }

    void terminalViewFollowsApplicationCursorModeForVi()
    {
        noxshell::ui::TerminalView view;
        QSignalSpy inputSpy(&view, &noxshell::ui::TerminalView::inputGenerated);
        view.resize(640, 240);
        view.show();
        view.setFocus();

        // vi/vim enables DECCKM while its full-screen editor is active. In
        // that mode xterm cursor keys use SS3 (ESC O), not CSI (ESC [).
        view.feedText(QStringLiteral("\x1b[?1h"));
        QTest::keyClick(&view, Qt::Key_Up);
        QTest::keyClick(&view, Qt::Key_Down);
        QTest::keyClick(&view, Qt::Key_Right);
        QTest::keyClick(&view, Qt::Key_Left);
        QCOMPARE(inputSpy.at(0).at(0).toByteArray(), QByteArray("\x1bOA"));
        QCOMPARE(inputSpy.at(1).at(0).toByteArray(), QByteArray("\x1bOB"));
        QCOMPARE(inputSpy.at(2).at(0).toByteArray(), QByteArray("\x1bOC"));
        QCOMPARE(inputSpy.at(3).at(0).toByteArray(), QByteArray("\x1bOD"));

        view.feedText(QStringLiteral("\x1b[?1l"));
        QTest::keyClick(&view, Qt::Key_Up);
        QCOMPARE(inputSpy.at(4).at(0).toByteArray(), QByteArray("\x1b[A"));
    }

    void terminalPastesMultilineTextIntoVim()
    {
#ifdef Q_OS_WIN
        QSKIP("Requires a POSIX PTY");
#else
        using namespace noxshell;
        using namespace noxshell::ui;
        const auto vim = QStandardPaths::findExecutable(QStringLiteral("vim"));
        if (vim.isEmpty()) QSKIP("Vim is required");
        SettingsGuard guard;
        AppSettings::instance()->setValue("terminal/bracketedPaste", true);
        AppSettings::instance()->setValue("terminal/warnMultilinePaste", false);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        SshSession session;
        TerminalPanel panel(&session, nullptr);
        panel.resize(820, 480);
        panel.show();
        panel.activateWindow();
        auto profile = local::profile();
        profile.localDirectory = directory.path();
        profile.remoteShell = vim;
        profile.localShellArguments = {"-Nu", "NONE", "-i", "NONE", "-n", "paste.txt"};
        auto *view = panel.findChild<TerminalView *>();
        QVERIFY(view);
        QSignalSpy fullScreen(view, &TerminalView::fullScreenModeChanged);
        panel.connectToServer(profile);
        QTRY_VERIFY(session.isConnected());
        QTRY_COMPARE(fullScreen.count(), 1);
        QTRY_VERIFY(view->plainText().contains(QStringLiteral("paste.txt")));
        QTRY_VERIFY(view->hasFocus());
        QTest::keyClick(view, Qt::Key_I);
        const auto clipboardText = QStringLiteral("第一行\r\n  second line\n最后一行");
        QApplication::clipboard()->setText(clipboardText);
        QSignalSpy input(view, &TerminalView::inputGenerated);
#ifdef Q_OS_MACOS
        if (QApplication::platformName() == QStringLiteral("cocoa")) {
            QVERIFY(nativeProbeTerminalCommandV(view));
        } else {
            QTest::keyClick(view, Qt::Key_V, Qt::ControlModifier);
        }
#else
        QTest::keyClick(view, Qt::Key_V, Qt::ControlModifier | Qt::ShiftModifier);
#endif
        QCOMPARE(input.count(), 1);
        QCOMPARE(input.first().at(0).toByteArray(),
            QByteArray("\x1b[200~") + QStringLiteral("第一行\n  second line\n最后一行").toUtf8() + QByteArray("\x1b[201~"));
        QTest::keyClick(view, Qt::Key_Escape);
        QTest::keyClicks(view, ":wq");
        QTest::keyClick(view, Qt::Key_Return);
        QTRY_VERIFY(!session.isConnected());
        QFile file(directory.filePath(QStringLiteral("paste.txt")));
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), QStringLiteral("第一行\n  second line\n最后一行\n").toUtf8());
#endif
    }

    void terminalScrollBarKeepsTranslucentThumbVisible()
    {
        using namespace noxshell;
        using namespace noxshell::ui;
        SettingsGuard guard;
        applyApplicationTheme(ThemeMode::Light);
        AppSettings::instance()->setValue("terminal/palette", "solarized");
        TerminalView view;
        view.resize(640, 220);
        view.show();
        view.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&view));
        auto *scroll = view.findChild<QScrollBar *>("terminalScrollBar");
        QVERIFY(scroll && scroll->isVisible());
        auto *window = view.windowHandle();
        const auto background = view.paletteColors().background;
        const QPoint edge = scroll->geometry().bottomLeft() + QPoint(scroll->width() / 2, -10);
        const QPoint center = view.rect().center();
        const auto render = [&view] {
            QImage image(view.size(), QImage::Format_RGB32);
            view.render(&image);
            return image;
        };
        QTest::mouseMove(window, center);
        QTRY_VERIFY(!scroll->underMouse());
        QCOMPARE(scroll->maximum(), 0);
        const auto thumb = render().pixelColor(edge);
        QVERIFY(thumb.red() > background.red() && thumb.red() < 133);

        view.feedText(QStringLiteral("scrollback row\r\n").repeated(100));
        const int bottom = scroll->maximum();
        QVERIFY(bottom > 3);
        QCOMPARE(render().pixelColor(edge), thumb);
        QCOMPARE(render().pixelColor(edge.x(), view.height() / 4), background);

        QWheelEvent wheel(QPointF(center), QPointF(view.mapToGlobal(center)), QPoint(), QPoint(0, 120),
            Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(&view, &wheel);
        QCOMPARE(scroll->value(), bottom - 3);
        scroll->setValue(bottom);
        QSignalSpy gridChanges(&view, &TerminalView::terminalSizeChanged);
        QTest::mouseMove(window, edge);
        QTRY_VERIFY(scroll->underMouse());
        QCOMPARE(render().pixelColor(edge), thumb);

        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, edge);
        QVERIFY(scroll->isSliderDown());
        const QPoint dragEnd(edge.x() - 12, view.height() / 2);
        QTest::mouseMove(window, dragEnd);
        QVERIFY(scroll->isSliderDown());
        QVERIFY(scroll->value() < bottom);
        QCOMPARE(render().pixelColor(edge.x(), dragEnd.y()), thumb);
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, dragEnd);
        QTest::mouseMove(window, center);
        QTRY_VERIFY(!scroll->underMouse());
        QVERIFY(!scroll->isSliderDown());
        QCOMPARE(render().pixelColor(edge.x(), dragEnd.y()), thumb);
        QCOMPARE(gridChanges.count(), 0);
    }

    void terminalViewSearchesHighlightsAndNavigatesOutput()
    {
        noxshell::ui::TerminalView view;
        view.resize(640, 220);
        view.show();
        view.feedText(QStringLiteral("first needle result\r\nsecond line\r\nthird NEEDLE result"));
        QTest::qWait(20);

#ifdef Q_OS_MAC
        QTest::keyClick(&view, Qt::Key_F, Qt::MetaModifier);
#else
        QTest::keyClick(&view, Qt::Key_F, Qt::ControlModifier);
#endif
        QCoreApplication::processEvents();
        auto *searchInput = view.findChild<QLineEdit *>(QStringLiteral("terminalSearchInput"));
        auto *counter = view.findChild<QLabel *>(QStringLiteral("terminalSearchCounter"));
        auto *previous = view.findChild<QToolButton *>(QStringLiteral("terminalSearchPrevious"));
        auto *next = view.findChild<QToolButton *>(QStringLiteral("terminalSearchNext"));
        auto *close = view.findChild<QToolButton *>(QStringLiteral("terminalSearchClose"));
        auto *searchMarkers = view.findChild<noxshell::ui::SearchMarkerScrollBar *>(
            QStringLiteral("terminalScrollBar"));
        QVERIFY(searchInput);
        QVERIFY(counter);
        QVERIFY(previous);
        QVERIFY(next);
        QVERIFY(close);
        QVERIFY(searchMarkers);
        QVERIFY(searchInput->isVisible());

        searchInput->setText(QStringLiteral("needle"));
        QCOMPARE(view.searchMatchCount(), 2);
        QCOMPARE(view.currentSearchMatch(), 0);
        QCOMPARE(counter->text(), QStringLiteral("1 / 2"));
        QCOMPARE(searchMarkers->searchMarkerCount(), 2);
        QCOMPARE(searchMarkers->currentSearchMarker(), 0);

        QImage rendered(view.size(), QImage::Format_ARGB32);
        view.render(&rendered);
        bool foundHighlight = false;
        bool foundScrollMarker = false;
        for (int y = 0; y < rendered.height() && !foundHighlight; ++y) {
            for (int x = 0; x < rendered.width(); ++x) {
                const auto color = rendered.pixelColor(x, y);
                if (color == QColor(QStringLiteral("#FFB938"))
                    || color == QColor(QStringLiteral("#FFF36A"))) {
                    foundHighlight = true;
                    break;
                }
            }
        }
        for (int y = 0; y < rendered.height() && !foundScrollMarker; ++y) {
            for (int x = qMax(0, rendered.width() - searchMarkers->width()); x < rendered.width(); ++x) {
                const auto color = rendered.pixelColor(x, y);
                if (color == QColor(QStringLiteral("#FFD84D"))
                    || color == QColor(QStringLiteral("#FF8A00"))) {
                    foundScrollMarker = true;
                    break;
                }
            }
        }
        QVERIFY(foundHighlight);
        QVERIFY(foundScrollMarker);

        QTest::mouseClick(searchMarkers, Qt::LeftButton, Qt::NoModifier,
            searchMarkers->searchMarkerRect(1).center());
        QCOMPARE(view.currentSearchMatch(), 1);
        QCOMPARE(counter->text(), QStringLiteral("2 / 2"));
        QCOMPARE(searchMarkers->currentSearchMarker(), 1);

        QTest::mouseClick(next, Qt::LeftButton);
        QCOMPARE(view.currentSearchMatch(), 0);
        QCOMPARE(counter->text(), QStringLiteral("1 / 2"));
        QTest::mouseClick(previous, Qt::LeftButton);
        QCOMPARE(view.currentSearchMatch(), 1);

        searchInput->setText(QStringLiteral("not present"));
        QCOMPARE(view.searchMatchCount(), 0);
        QCOMPARE(searchMarkers->searchMarkerCount(), 0);
        QCOMPARE(counter->text(), QStringLiteral("0 / 0"));
        QVERIFY(!previous->isEnabled());
        QVERIFY(!next->isEnabled());

        QTest::mouseClick(close, Qt::LeftButton);
        QVERIFY(!searchInput->isVisible());
    }

    void terminalCommandBlockHoverCopiesTextAndImageWithoutRelayout()
    {
        using namespace noxshell::ui;
        const auto previous = isApplicationDarkTheme() ? ThemeMode::Dark : ThemeMode::Light;
        const auto restore = qScopeGuard([previous] { applyApplicationTheme(previous); });
        noxshell::ui::TerminalView view;
        view.resize(720, 260);
        view.show();
        view.raise();
        view.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&view));
        QTest::qWait(20);
        view.feedText(QStringLiteral(
            "[root@test-host ~]# ls\r\none\r\ntwo\r\n[root@test-host ~]# "));
        QTest::mouseMove(&view, QPoint(2, 2));
        QCoreApplication::processEvents();

        auto *tools = view.findChild<QFrame *>(QStringLiteral("terminalCommandBlockTools"));
        auto *copyText = view.findChild<QToolButton *>(QStringLiteral("terminalCommandBlockCopyText"));
        auto *copyImage = view.findChild<QToolButton *>(QStringLiteral("terminalCommandBlockCopyImage"));
        QVERIFY(tools);
        QVERIFY(copyText);
        QVERIFY(copyImage);
        QVERIFY(!tools->isVisible());

        const auto originalSize = view.size();
        const auto originalRows = view.rows();
        QSignalSpy resizeSpy(&view, &noxshell::ui::TerminalView::terminalSizeChanged);
        const auto hoverPoint = view.contentOrigin().toPoint()
            + QPoint(80, qRound(view.cellSize().height() * 1.5));
        QTest::mouseMove(&view, hoverPoint);
        QTRY_VERIFY_WITH_TIMEOUT(tools->isVisible(), 3000);
        QCOMPARE(view.size(), originalSize);
        QCOMPARE(view.rows(), originalRows);
        QCOMPARE(resizeSpy.count(), 0);

        QApplication::clipboard()->clear();
        QTest::mouseClick(copyText, Qt::LeftButton);
        QCOMPARE(QApplication::clipboard()->text(),
            QStringLiteral("[root@test-host ~]# ls\none\ntwo"));
        QTest::mouseClick(copyImage, Qt::LeftButton);
        const auto copiedImage = QApplication::clipboard()->image();
        QVERIFY(!copiedImage.isNull());
        QVERIFY(copiedImage.width() > 300);
        QVERIFY(copiedImage.height() >= qCeil(view.cellSize().height() * 3));

        for (const auto mode : {ThemeMode::Dark, ThemeMode::Light}) {
            applyApplicationTheme(mode);
            QCoreApplication::processEvents();
            QTest::mouseMove(&view, hoverPoint);
            QTRY_VERIFY_WITH_TIMEOUT(tools->isVisible(), 3000);
            QTest::mouseClick(copyImage, Qt::LeftButton);
            const auto themedImage = QApplication::clipboard()->image();
            QCOMPARE(themedImage.pixelColor(1, 1), terminalColors(isApplicationDarkTheme()).background);
            QCOMPARE(view.size(), originalSize);
            QCOMPARE(view.rows(), originalRows);
            QCOMPARE(resizeSpy.count(), 0);
        }

        QTest::mouseMove(&view, QPoint(2, 2));
        QTRY_VERIFY_WITH_TIMEOUT(!tools->isVisible(), 3000);
    }

    void terminalLongMultilineCommandKeepsCopyTools()
    {
        using namespace noxshell::ui;
        SettingsGuard guard;
        noxshell::AppSettings::instance()->setValue("terminal/scrollback", 1000);
        TerminalView view;
        view.resize(800, 420); view.show();
        QString transcript = "root@test:~# echo previous\r\nprevious-output\r\n"
            "root@test:~# for port in {10000..10599}; do\r\n> echo $port\r\n> done\r\n";
        for (int index = 0; index < 600; ++index) transcript += QStringLiteral("client-%1\r\n").arg(index);
        transcript += "root@test:~# ";
        view.feedText(transcript);
        auto *scroll = view.findChild<QScrollBar *>("terminalScrollBar");
        auto *tools = view.findChild<QFrame *>("terminalCommandBlockTools");
        auto *copy = tools->findChild<QToolButton *>("terminalCommandBlockCopyText");
        scroll->setValue(0);
        const auto point = view.contentOrigin().toPoint() + QPoint(80, qRound(view.cellSize().height() * 2.5));
        const auto hover = [&] {
            QMouseEvent event(QEvent::MouseMove, point, view.mapToGlobal(point), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(&view, &event);
        };
        hover();
        QVERIFY(tools->isVisible());
        QTest::mouseClick(copy, Qt::LeftButton);
        const auto copied = QApplication::clipboard()->text();
        QVERIFY(copied.startsWith("root@test:~# for port"));
        QVERIFY(copied.contains("> echo $port\n> done\n"));
        QVERIFY(copied.endsWith("client-599"));
        QVERIFY(!copied.contains("previous-output"));
        QElapsedTimer elapsed; elapsed.start();
        for (int index = 0; index < 300; ++index) hover();
        QVERIFY2(elapsed.elapsed() < 2000, "Mouse motion must reuse prompt boundaries without rescanning long output");
        // Find the same block far beyond the old 256-line backward limit.
        scroll->setValue(scroll->maximum() - 5);
        hover();
        QVERIFY(tools->isVisible());
        QTest::mouseClick(copy, Qt::LeftButton);
        QCOMPARE(QApplication::clipboard()->text(), copied);
        QTest::mouseClick(tools->findChild<QToolButton *>("terminalCommandBlockCopyImage"), Qt::LeftButton);
        const auto picture = QApplication::clipboard()->image();
        QVERIFY(!picture.isNull());
        QVERIFY(picture.sizeInBytes() <= 32 * 1024 * 1024);
        QVERIFY(picture.height() <= qCeil(view.cellSize().height() * 300) + 20);
        view.feedText(QStringLiteral("noise\r\n").repeated(1100));
        scroll->setValue(0); hover();
        QVERIFY(!tools->isVisible()); // Prompt indices must survive history eviction.
        view.clear(true);
        view.feedText("root@test:~# echo fresh\r\nfresh\r\nroot@test:~# ");
        scroll->setValue(0); hover();
        // A bare final prompt must not select the previous region.
        QVERIFY(!tools->isVisible());
    }

    void terminalViewSendsTabOncePerPhysicalKeyPress()
    {
        noxshell::ui::TerminalView view;
        QSignalSpy inputSpy(&view, &noxshell::ui::TerminalView::inputGenerated);
        view.resize(640, 240);
        view.show();
        view.setFocus();

        QKeyEvent firstPress(QEvent::KeyPress, Qt::Key_Tab, Qt::NoModifier, QStringLiteral("\t"));
        QKeyEvent duplicatePress(QEvent::KeyPress, Qt::Key_Tab, Qt::NoModifier, QStringLiteral("\t"));
        QKeyEvent repeatPress(QEvent::KeyPress, Qt::Key_Tab, Qt::NoModifier, QStringLiteral("\t"), true, 2);
        QKeyEvent release(QEvent::KeyRelease, Qt::Key_Tab, Qt::NoModifier, QStringLiteral("\t"));
        QApplication::sendEvent(&view, &firstPress);
        QApplication::sendEvent(&view, &duplicatePress);
        QApplication::sendEvent(&view, &repeatPress);
        QApplication::sendEvent(&view, &release);

        QCOMPARE(inputSpy.count(), 1);
        QCOMPARE(inputSpy.first().at(0).toByteArray(), QByteArray("\t"));

        QTest::keyClick(&view, Qt::Key_Tab);
        QCOMPARE(inputSpy.count(), 2);
        QCOMPARE(inputSpy.last().at(0).toByteArray(), QByteArray("\t"));
    }

    void terminalAppearanceUpdatesFontAndLineSpacing()
    {
        const auto originalDefault = noxshell::ui::TerminalView::defaultAppearance();
        noxshell::ui::TerminalView view;
        view.resize(640, 300);
        view.show();
        QTest::qWait(20);

        const auto originalCellHeight = view.cellSize().height();
        auto changed = originalDefault;
        changed.pointSize = qMin(32, qMax(8, originalDefault.pointSize + 2));
        changed.lineSpacing = 1.5;
        view.setAppearance(changed);

        QCOMPARE(view.appearance().pointSize, changed.pointSize);
        QCOMPARE(view.appearance().lineSpacing, changed.lineSpacing);
        QVERIFY(view.cellSize().height() > originalCellHeight);
        noxshell::ui::TerminalView::setDefaultAppearance(originalDefault);
    }

    void terminalSettingsDialogExposesFontSizeAndSpacingControls()
    {
        noxshell::ui::TerminalSettingsDialog dialog(noxshell::ui::TerminalView::defaultAppearance());
        auto *fontFamily = dialog.findChild<QFontComboBox *>(QStringLiteral("terminalFontFamilyCombo"));
        QVERIFY(fontFamily);
        QVERIFY(!fontFamily->isEditable());
        QVERIFY(fontFamily->count() > 0);
        QVERIFY(fontFamily->toolTip().contains(QStringLiteral("系统")));
        QVERIFY(dialog.findChild<QSpinBox *>(QStringLiteral("terminalFontSizeSpin")));
        QVERIFY(dialog.findChild<QDoubleSpinBox *>(QStringLiteral("terminalLineSpacingSpin")));
        QVERIFY(dialog.findChild<QLabel *>(QStringLiteral("terminalAppearancePreview")));
        auto *autoEnglish = dialog.findChild<QCheckBox *>(QStringLiteral("terminalAutoEnglishInputCheck"));
        QVERIFY(autoEnglish);
        QSignalSpy preview(&dialog, &noxshell::ui::TerminalSettingsDialog::appearancePreviewRequested);
        autoEnglish->setChecked(false);
        QVERIFY(!dialog.appearance().autoEnglishInput);
        QVERIFY(!preview.isEmpty());
        QCOMPARE(preview.last().at(3).toBool(), false);
        dialog.findChild<QPushButton *>(QStringLiteral("terminalSettingsResetButton"))->click();
        QVERIFY(dialog.appearance().autoEnglishInput);
    }

    void terminalPreeditIsVisibleButNeverSentUntilCommitted()
    {
        noxshell::ui::TerminalView view;
        view.resize(640, 260);
        view.show();
        view.activateWindow();
        view.setFocus();
        QTest::qWait(30);
        view.feedText(QStringLiteral("\x1b[?1049h\x1b[2J\x1b[Hvi buffer\r\n"));
        const auto contents = view.plainText();
        const auto before = view.grab().toImage();
        QSignalSpy input(&view, &noxshell::ui::TerminalView::inputGenerated);
        QSignalSpy commands(&view, &noxshell::ui::TerminalView::commandSubmitted);
        QTextCharFormat marked;
        marked.setBackground(Qt::darkBlue);
        QInputMethodEvent composing(QStringLiteral("zhongwen"), {
            {QInputMethodEvent::Cursor, 5, 1, {}},
            {QInputMethodEvent::TextFormat, 0, 5, marked}});
        QApplication::sendEvent(&view, &composing);
        QVERIFY(view.grab().toImage() != before);
        QCOMPARE(view.plainText(), contents);
        QCOMPARE(input.count(), 0);
        QCOMPARE(commands.count(), 0);

        QInputMethodQueryEvent query(Qt::ImQueryInput | Qt::ImAbsolutePosition | Qt::ImTextBeforeCursor | Qt::ImTextAfterCursor);
        QApplication::sendEvent(&view, &query);
        QVERIFY(query.value(Qt::ImSurroundingText).isValid());
        QVERIFY(query.value(Qt::ImSurroundingText).toString().isEmpty());
        QCOMPARE(query.value(Qt::ImCursorPosition).toInt(), 0);
        QVERIFY(query.value(Qt::ImCursorPosition).isValid());
        QVERIFY(query.value(Qt::ImAnchorPosition).isValid());
        QVERIFY(query.value(Qt::ImAbsolutePosition).isValid());
        QVERIFY(view.rect().contains(query.value(Qt::ImCursorRectangle).toRectF().toAlignedRect()));

        QInputMethodEvent committed;
        committed.setCommitString(QStringLiteral("中文"));
        QApplication::sendEvent(&view, &committed);
        QCOMPARE(input.count(), 1);
        QCOMPARE(input.first().at(0).toByteArray(), QStringLiteral("中文").toUtf8());
        QCOMPARE(view.plainText(), contents);
        QCOMPARE(view.grab().toImage(), before);
    }

    void terminalPreeditCancelDoesNotLeakAndViKeysStillWork()
    {
        noxshell::ui::TerminalView view;
        view.resize(640, 260);
        view.show();
        view.activateWindow();
        view.setFocus();
        QTest::qWait(20);
        QSignalSpy input(&view, &noxshell::ui::TerminalView::inputGenerated);
        const auto before = view.grab().toImage();
        QInputMethodEvent composing(QStringLiteral("weiwancheng"), {});
        QApplication::sendEvent(&view, &composing);
        QTest::keyClick(&view, Qt::Key_Escape);
        QCOMPARE(input.count(), 1);
        QCOMPARE(input.takeFirst().at(0).toByteArray(), QByteArray("\x1b"));
        QCOMPARE(view.grab().toImage(), before);

        QApplication::sendEvent(&view, &composing);
        view.clear();
        QCOMPARE(input.count(), 0);
        QCOMPARE(view.grab().toImage(), before);
        QApplication::sendEvent(&view, &composing);
        view.setEnabled(false);
        view.setEnabled(true);
        view.setFocus();
        QCOMPARE(input.count(), 0);
        QCOMPARE(view.grab().toImage(), before);

        QTest::keyClicks(&view, QStringLiteral("ihello"));
        QTest::keyClick(&view, Qt::Key_Escape);
        QTest::keyClicks(&view, QStringLiteral(":wq"));
        QTest::keyClick(&view, Qt::Key_Return);
        QByteArray bytes;
        for (const auto &event : input) bytes += event.at(0).toByteArray();
        QCOMPARE(bytes, QByteArray("ihello\x1b:wq\r"));
    }

    void terminalPreeditLongTextAndResizeKeepCandidateVisible()
    {
        noxshell::ui::TerminalView view;
        view.resize(480, 180);
        view.show();
        view.setFocus();
        view.feedText(QStringLiteral("\x1b[99;99H"));
        QInputMethodEvent composing(QString(200, QChar('x')), {{QInputMethodEvent::Cursor, 198, 1, {}}});
        QApplication::sendEvent(&view, &composing);
        for (const int width : {640, 400}) {
            view.resize(width, 240);
            QInputMethodQueryEvent query(Qt::ImCursorRectangle);
            QApplication::sendEvent(&view, &query);
            QVERIFY(view.rect().contains(query.value(Qt::ImCursorRectangle).toRectF().toAlignedRect()));
            QVERIFY(!view.grab().isNull());
        }
    }

    void terminalPreeditConfirmationAndFocusLossStayLocal()
    {
        QWidget window;
        auto *layout = new QVBoxLayout(&window);
        auto *view = new noxshell::ui::TerminalView;
        auto *other = new QLineEdit;
        layout->addWidget(view);
        layout->addWidget(other);
        window.resize(640, 300);
        window.show();
        window.activateWindow();
        view->setFocus();
        QTest::qWait(30);
        QSignalSpy input(view, &noxshell::ui::TerminalView::inputGenerated);
        const auto before = view->grab().toImage();
        QInputMethodEvent composing(QStringLiteral("unfinished"), {});
        QApplication::sendEvent(view, &composing);
        QTest::keyClick(view, Qt::Key_Return);
        for (const auto &event : input) QVERIFY(!event.at(0).toByteArray().contains('\r'));
        input.clear();
        QApplication::sendEvent(view, &composing);
        other->setFocus();
        view->setFocus();
        QCOMPARE(input.count(), 0);
        QCOMPARE(view->grab().toImage(), before);
        QApplication::sendEvent(view, &composing);
        QTest::keyClick(view, Qt::Key_C, Qt::ControlModifier);
        QCOMPARE(input.count(), 1);
        QCOMPARE(input.takeFirst().at(0).toByteArray(), QByteArray(1, '\x03'));
        QApplication::sendEvent(view, &composing);
        QApplication::clipboard()->setText(QStringLiteral("paste"));
        view->feedText(QStringLiteral("\x1b[?2004h"));
        QTest::keyClick(view, Qt::Key_V, Qt::ControlModifier);
        QCOMPARE(input.count(), 1);
        QCOMPARE(input.first().at(0).toByteArray(), QByteArray("\x1b[200~paste\x1b[201~"));
        QCOMPARE(view->grab().toImage(), before);
    }

    void settingsTabSuppressesServerMonitor_data()
    {
        QTest::addColumn<bool>("dark");QTest::addColumn<bool>("monitorVisible");
        for(const bool dark:{false,true})for(const bool visible:{false,true})
            QTest::newRow(qPrintable(QString("%1-%2").arg(dark?"dark":"light").arg(visible?"shown":"hidden")))<<dark<<visible;
    }
    void settingsTabSuppressesServerMonitor()
    {
        using namespace noxshell;using namespace noxshell::ui;SettingsGuard guard;QFETCH(bool,dark);QFETCH(bool,monitorVisible);
        AppSettings::instance()->setValue("general/serverStatus",false);
        AppSettings::instance()->setValue("tabs/confirmClose",false);
        QTemporaryDir temporary;MemoryCredentialStore credentials;MainWindow window(temporary.filePath("settings-monitor.sqlite"),nullptr,&credentials);
        window.resize(1500,900);window.show();applyApplicationTheme(dark?ThemeMode::Dark:ThemeMode::Light);QTest::qWait(50);
        auto *workspace=window.findChild<TerminalWorkspace*>();auto *rail=window.findChild<QWidget*>("monitorRail");
        auto *timer=window.findChild<QTimer*>("metricsPollTimer");QVERIFY(workspace && rail && timer);
        ServerProfile profile;profile.id="settings-monitor-fixture";profile.name="fixture";profile.host="192.0.2.10";profile.user="root";profile.connectionMode=ConnectionMode::Demo;
        workspace->openOrActivate(profile,true);auto *session=workspace->findChild<SshSession*>();QVERIFY(session);QTRY_VERIFY(session->isConnected());
        auto *monitorToggle = window.findChild<QToolButton *>("monitorToggleButton");
        QVERIFY(monitorToggle && monitorToggle->isVisible());
        QVERIFY(!rail->isHidden());
        monitorToggle->click();
        QTRY_VERIFY(rail->isHidden());
        monitorToggle->click();
        QTRY_VERIFY(!rail->isHidden());
        QTest::qWait(30);
        auto *view=workspace->findChild<TerminalView*>();auto *input=workspace->findChild<QLineEdit*>("terminalInput");QVERIFY(view && input);
        view->feedText("\r\nkept transcript\r\n");input->setText("unsubmitted draft");
        MetricSample sample;sample.capturedAt=QDateTime::fromMSecsSinceEpoch(100000);sample.networkRates={{"eth0",123,456}};
        session->metricSampleReceived(sample);
        auto *chart=static_cast<NetworkRateChart*>(window.findChild<QWidget*>("networkRateChart"));QVERIFY(chart);QCOMPARE(chart->rates().size(),1);
        const auto point=chart->rates().last();QSignalSpy closed(workspace,&TerminalWorkspace::sessionClosed),grid(view,&TerminalView::terminalSizeChanged);
        workspace->showSettings(new SettingsPage(&credentials));QVERIFY(workspace->isSettingsPageVisible());
        QTRY_VERIFY(rail->isHidden());QVERIFY(window.findChild<QLabel*>("connectionSafetyLabel")->isHidden());
        QVERIFY(!monitorToggle->isVisibleTo(&window));
        const int settingsIndex=workspace->sessionTabs()->currentIndex();
        workspace->showSettings(new SettingsPage(&credentials));QCOMPARE(workspace->sessionTabs()->currentIndex(),settingsIndex);
        AppSettings::instance()->setValue("general/serverStatus",true);timer->stop();
        QSignalSpy samples(session,&SshSession::metricSampleReceived);
        QVERIFY(QMetaObject::invokeMethod(timer,"timeout",Qt::DirectConnection));QTest::qWait(30);QCOMPARE(samples.count(),0);
        QCOMPARE(grid.count(),0);QVERIFY(session->isConnected());QCOMPARE(workspace->sessionCount(),1);
        workspace->selectSessionTab(0);QVERIFY(!workspace->isSettingsPageVisible());QTRY_VERIFY(!rail->isHidden());
        QTest::qWait(30);QCOMPARE(grid.count(),0);
        QCOMPARE(chart->rates().size(),1);QCOMPARE(chart->rates().last().timestampMs,point.timestampMs);
        QCOMPARE(input->text(),QString("unsubmitted draft"));QVERIFY(view->plainText().contains("kept transcript"));
        QVERIFY(window.findChild<QLabel*>("connectionSafetyLabel")->isVisible());QVERIFY(closed.isEmpty());
        QCOMPARE(workspace->findChild<SshSession*>(),session);
        workspace->selectSessionTab(settingsIndex);QVERIFY(rail->isHidden());
        workspace->sessionTabs()->tabCloseRequested(settingsIndex);QTRY_VERIFY(!rail->isHidden());
        QVERIFY(!workspace->isSettingsPageVisible());QVERIFY(session->isConnected());
        // If the last server is closed while Settings is selected, exiting
        // Settings must not resurrect a stale monitor rail.
        workspace->showSettings(new SettingsPage(&credentials));QVERIFY(rail->isHidden());
        workspace->sessionTabs()->tabCloseRequested(0);QTRY_COMPARE(workspace->sessionCount(),0);QVERIFY(rail->isHidden());
        workspace->sessionTabs()->tabCloseRequested(0);QVERIFY(workspace->isHomePageVisible());QVERIFY(rail->isHidden());
        QCOMPARE(credentials.loadCalls,0);QCOMPARE(credentials.saveCalls,0);
    }

    void settingsOnlyStartupNeverShowsServerMonitor()
    {
        using namespace noxshell;using namespace noxshell::ui;SettingsGuard guard;QTemporaryDir temporary;MemoryCredentialStore credentials;
        MainWindow window(temporary.filePath("settings-only.sqlite"),nullptr,&credentials);window.show();QTest::qWait(30);
        auto *workspace=window.findChild<TerminalWorkspace*>();auto *rail=window.findChild<QWidget*>("monitorRail");QVERIFY(workspace && rail);
        workspace->showSettings(new SettingsPage(&credentials));QVERIFY(workspace->isSettingsPageVisible());QVERIFY(rail->isHidden());QCOMPARE(workspace->sessionCount(),0);
        workspace->sessionTabs()->tabCloseRequested(0);QVERIFY(!workspace->isSettingsPageVisible());QVERIFY(rail->isHidden());
        QVERIFY(workspace->isHomePageVisible());QVERIFY(!workspace->findChild<SshSession*>());
    }

    void homePageSuppressesServerMonitor_data()
    {
        settingsTabSuppressesServerMonitor_data();
    }
    void homePageSuppressesServerMonitor()
    {
        using namespace noxshell;using namespace noxshell::ui;SettingsGuard guard;QFETCH(bool,dark);QFETCH(bool,monitorVisible);
        AppSettings::instance()->setValue("general/serverStatus",false);
        AppSettings::instance()->setValue("tabs/confirmClose",false);
        QTemporaryDir temporary;MemoryCredentialStore credentials;MainWindow window(temporary.filePath("home-monitor.sqlite"),nullptr,&credentials);
        window.resize(1500,900);window.show();applyApplicationTheme(dark?ThemeMode::Dark:ThemeMode::Light);QTest::qWait(50);
        auto *workspace=window.findChild<TerminalWorkspace*>();auto *rail=window.findChild<QWidget*>("monitorRail");
        auto *timer=window.findChild<QTimer*>("metricsPollTimer");auto *safety=window.findChild<QLabel*>("connectionSafetyLabel");
        auto *home=window.findChild<QTabWidget*>("connectionHomeTabs");QVERIFY(workspace && rail && timer && safety && home);
        QVERIFY(rail->isHidden());QVERIFY(safety->isHidden());QVERIFY(!workspace->isConnectionPageVisible());
        auto *monitorToggle = window.findChild<QToolButton *>("monitorToggleButton");
        QVERIFY(monitorToggle);
        ServerProfile profile;profile.id="home-monitor-fixture";profile.name="fixture";profile.host="192.0.2.10";profile.user="root";profile.connectionMode=ConnectionMode::Demo;
        workspace->openOrActivate(profile,true);auto *session=workspace->findChild<SshSession*>();QVERIFY(session);QTRY_VERIFY(session->isConnected());
        workspace->splitActivePane(Qt::Horizontal);QCOMPARE(workspace->activePaneCount(),2);
        for(auto *source:workspace->findChildren<SshSession*>())QTRY_VERIFY(source->isConnected());
        QVERIFY(monitorToggle->isVisibleTo(&window));
        QVERIFY(!rail->isHidden());
        QTest::qWait(40);
        const auto sources=workspace->findChildren<SshSession*>();QCOMPARE(sources.size(),2);
        const auto views=workspace->findChildren<TerminalView*>();QVERIFY(views.size()>=2);
        auto *input=workspace->findChild<QLineEdit*>("terminalInput");QVERIFY(input);input->setText("unsubmitted home draft");
        views.first()->feedText("\r\nkept home transcript\r\n");
        MetricSample sample;sample.capturedAt=QDateTime::fromMSecsSinceEpoch(100000);sample.networkRates={{"eth0",123,456}};session->metricSampleReceived(sample);
        auto *chart=static_cast<NetworkRateChart*>(window.findChild<QWidget*>("networkRateChart"));QVERIFY(chart);QCOMPARE(chart->rates().size(),1);
        const auto point=chart->rates().last();QSignalSpy grid(views.first(),&TerminalView::terminalSizeChanged),closed(workspace,&TerminalWorkspace::sessionClosed);
        QSignalSpy samples(session,&SshSession::metricSampleReceived);
        for(int round=0;round<3;++round){
            workspace->showServerManager();QVERIFY(workspace->isHomePageVisible());QVERIFY(!workspace->isConnectionPageVisible());
            QVERIFY(rail->isHidden());QVERIFY(safety->isHidden());
            workspace->showServerManager();workspace->showCredentialManager();home->setCurrentIndex(2);
            QVERIFY(rail->isHidden());
            if(round==1){
                // Home -> Settings -> Home must stay suppressed without losing
                // the visibility preference saved when leaving the connection.
                workspace->showSettings(new SettingsPage(&credentials));QVERIFY(workspace->isSettingsPageVisible());
                QVERIFY(rail->isHidden());workspace->showServerManager();
            }
            AppSettings::instance()->setValue("general/serverStatus",true);timer->stop();
            QVERIFY(QMetaObject::invokeMethod(timer,"timeout",Qt::DirectConnection));QTest::qWait(25);QCOMPARE(samples.count(),0);
            AppSettings::instance()->setValue("general/serverStatus",false);
            workspace->selectSessionTab(0);QVERIFY(workspace->isConnectionPageVisible());QVERIFY(monitorToggle->isVisibleTo(&window));
            QTRY_VERIFY(!rail->isHidden());QTest::qWait(30);
            QCOMPARE(grid.count(),0);QVERIFY(safety->isVisible());QCOMPARE(workspace->activePaneCount(),2);
            QCOMPARE(chart->rates().size(),1);QCOMPARE(chart->rates().last().timestampMs,point.timestampMs);
            QCOMPARE(input->text(),QString("unsubmitted home draft"));QVERIFY(views.first()->plainText().contains("kept home transcript"));
            QCOMPARE(workspace->findChildren<SshSession*>(),sources);QVERIFY(closed.isEmpty());
            QCOMPARE(window.findChildren<QWidget*>("monitorRail").size(),1);
        }
        // Closing the last connection from Home cannot bring its old rail back.
        workspace->showServerManager();workspace->sessionTabs()->tabCloseRequested(0);QTRY_COMPARE(workspace->sessionCount(),0);
        QVERIFY(rail->isHidden());QVERIFY(safety->isHidden());
        workspace->sessionTabs()->tabCloseRequested(0);QVERIFY(workspace->isHomePageVisible());QVERIFY(rail->isHidden());
        QCOMPARE(credentials.loadCalls,0);QCOMPARE(credentials.saveCalls,0);
    }

    void terminalInputSettingPersistsInWorkspaceTab()
    {
        if (QApplication::platformName() == "cocoa") QSKIP("Native settings is tested separately");
        using namespace noxshell;using namespace noxshell::ui;
        const auto original=TerminalView::defaultAppearance();const auto stored=QSettings().value("terminal/autoEnglishInput");
        const auto cleanup=qScopeGuard([&]{if(stored.isValid())QSettings().setValue("terminal/autoEnglishInput",stored);else QSettings().remove("terminal/autoEnglishInput");TerminalView::setDefaultAppearance(original);});
        AppSettings::instance()->setValue("terminal/autoEnglishInput",true);
        QTemporaryDir directory;MemoryCredentialStore credentials;
        const auto database=directory.filePath("settings.sqlite");
        {
            MainWindow window(database,nullptr,&credentials);
            auto *button=window.findChild<QToolButton*>("terminalSettingsButton");QVERIFY(button);button->click();
            auto *page=window.findChild<SettingsPage*>();QVERIFY(page);
            auto *workspace=window.findChild<TerminalWorkspace*>();auto *tabs=workspace->sessionTabs();
            QCOMPARE(workspace->sessionCount(),0);QCOMPARE(tabs->count(),1);
            auto *check=page->findChild<QCheckBox*>("setting_terminal_autoEnglishInput");QVERIFY(check);check->setChecked(false);
            QVERIFY(!AppSettings::value("terminal/autoEnglishInput").toBool());QVERIFY(!TerminalView::defaultAppearance().autoEnglishInput);
            button->click();QCOMPARE(tabs->count(),1);QCOMPARE(window.findChildren<SettingsPage*>().size(),1);
            QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);QCOMPARE(window.findChildren<SettingsPage*>().size(),1);
            tabs->tabCloseRequested(0);QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);QCOMPARE(tabs->count(),0);
            button->click();QVERIFY(!window.findChild<SettingsPage*>()->findChild<QCheckBox*>("setting_terminal_autoEnglishInput")->isChecked());
        }
        MainWindow reopened(database,nullptr,&credentials);QVERIFY(!TerminalView::defaultAppearance().autoEnglishInput);
    }

    void settingsPagesAndIndependentAgentPanes()
    {
        using namespace noxshell;using namespace noxshell::ui;
        SettingsGuard guard;
        AppSettings::instance()->setValue("general/openTerminal",false);
        AppSettings::instance()->setValue("ui/themeMode","light");
        QTemporaryDir dir;MemoryCredentialStore credentials;MainWindow window(dir.filePath("pages.sqlite"),nullptr,&credentials);
        window.resize(1320,880);window.show();QTest::qWait(80);
        auto *workspace=window.findChild<TerminalWorkspace*>();QVERIFY(workspace);
        ServerProfile profile;profile.id="settings-demo";profile.name="Agent demo";profile.host="demo.local";profile.user="demo";profile.connectionMode=ConnectionMode::Demo;
        workspace->openOrActivate(profile,true);QTRY_VERIFY(workspace->hasConnectedSession(profile.id));
        workspace->splitActivePane(Qt::Horizontal);QCOMPARE(workspace->activePaneCount(),2);
        auto modes=workspace->findChildren<QTabBar*>("terminalModeTabs");QCOMPARE(modes.size(),2);
        auto files=workspace->findChildren<FilePanel*>();QCOMPARE(files.size(),2);QVERIFY(files[0]!=files[1]);
        for(auto *session:workspace->findChildren<SshSession*>())if(!session->isConnected())session->connectTo(profile);
        for(auto *session:workspace->findChildren<SshSession*>())QTRY_VERIFY(session->isConnected());
        for(auto *mode:modes)mode->setCurrentIndex(1);
        auto agents=workspace->findChildren<AgentPanel*>();QCOMPARE(agents.size(),2);
        QVERIFY(agents[0]->localProcess()!=agents[1]->localProcess());
        agents[0]->findChild<QPushButton*>("agentStart")->click();
        QVERIFY(agents[0]->findChild<QLabel*>("agentStatus")->text().contains("真实 SSH"));QVERIFY(!agents[0]->localProcess()->isRunning());
        for(auto *mode:modes)mode->setCurrentIndex(0);QVERIFY(workspace->hasConnectedSession(profile.id));
#ifdef Q_OS_MACOS
        if(QApplication::platformName()=="cocoa")QVERIFY(nativeProbeTitlebarClick(&window,"settingsButton"));else
#endif
        window.findChild<QToolButton*>("terminalSettingsButton")->click();
        auto *page=window.findChild<SettingsPage*>();QVERIFY(page);QCOMPARE(workspace->sessionCount(),1);
        auto *nav=page->findChild<QListWidget*>("settingsNavigation");auto *pages=page->findChild<QStackedWidget*>("settingsPages");
        QCOMPARE(nav->count(),9);QCOMPARE(pages->count(),9);
        const auto capture=qEnvironmentVariable("NOXSHELL_SETTINGS_SCREENSHOT_DIR");if(!capture.isEmpty())QVERIFY(QDir().mkpath(capture));
        for(int theme=0;theme<2;++theme){
            auto *combo=page->findChild<QComboBox*>("setting_ui_themeMode");combo->setCurrentIndex(combo->findData(theme?"dark":"light"));
            for(int i=0;i<nav->count();++i){nav->setCurrentRow(i);QTest::qWait(15);QCOMPARE(pages->currentIndex(),i);
                QVERIFY(pages->currentWidget()->isVisible());
                if(!capture.isEmpty()){
                    const auto path=QDir(capture).filePath(QString("settings-%1-%2.png").arg(theme?"dark":"light").arg(i));
#ifdef Q_OS_MACOS
                    if(QApplication::platformName()=="cocoa")QVERIFY(nativeProbeCaptureWindow(&window,path));else
#endif
                    QVERIFY(window.grab().save(path));
                }
            }
        }
        page->findChild<QSpinBox*>("setting_terminal_scrollback")->setValue(37);
        QCOMPARE(AppSettings::value("terminal/scrollback").toInt(),37);
        auto *api=page->findChild<QLineEdit*>("aiApiKey");api->setText("synthetic-api-key");
        page->findChild<QLineEdit*>("aiEndpoint")->setText("https://service.example/v1");page->findChild<QLineEdit*>("aiModel")->setText("test-model");
        page->findChild<QPushButton*>("saveAiSettings")->click();QCOMPARE(credentials.secrets.value("noxshell.ai.api").password,QString("synthetic-api-key"));QVERIFY(api->text().isEmpty());
        QVERIFY(!QSettings().allKeys().contains("ai/apiKey"));
        page->findChild<QLineEdit*>("aiEndpoint")->setText("https://user:secret@service.example/v1");page->findChild<QPushButton*>("saveAiSettings")->click();
        QCOMPARE(AppSettings::value("ai/baseUrl").toString(),QString("https://service.example/v1"));
        auto *proxy=page->findChild<QComboBox*>("proxyMode");proxy->setCurrentIndex(proxy->findData("manual"));
        page->findChild<QLineEdit*>("proxyPassword")->setText("synthetic-proxy-key");page->findChild<QPushButton*>("saveProxySettings")->click();
        QCOMPARE(credentials.secrets.value("noxshell.proxy").password,QString("synthetic-proxy-key"));
        page->findChild<QPushButton*>("deleteProxyPassword")->click();QVERIFY(!credentials.secrets.contains("noxshell.proxy"));QVERIFY(AppSettings::value("proxy/credentialRef").toString().isEmpty());
        workspace->sessionTabs()->setCurrentIndex(0);QCOMPARE(workspace->activePaneCount(),2);QVERIFY(workspace->hasConnectedSession(profile.id));
        QCOMPARE(workspace->findChildren<FilePanel*>(),files);
    }

    void settingsImportIsValidatedAndRefreshesNonAiControls()
    {
        using namespace noxshell; using namespace noxshell::ui; SettingsGuard guard;
        MemoryCredentialStore credentials; SettingsPage page(&credentials);
        const auto originalSize=AppSettings::value("terminal/fontSize");
        const auto originalAi=AppSettings::value("ai/enabled"), originalAgent=AppSettings::value("agent/default");
        AppSettings::instance()->setValue("proxy/credentialRef","synthetic-existing-reference");
        QSettings().setValue("private/password","must-not-export");
        const auto exported=AppSettings::exportSettings();
        QVERIFY(!exported.contains("must-not-export"));QVERIFY(!exported.contains("synthetic-existing-reference"));
        QJsonObject values{{"terminal/fontSize",18},{"terminal/lineSpacing",1.4},{"terminal/copyOnSelect",true},
            {"terminal/backgroundOpacity",55},{"terminal/cursorShape","beam"},{"proxy/mode","manual"},
            {"proxy/host","fixture-proxy.invalid"},{"proxy/port",19080},{"shortcuts/files","Ctrl+Alt+F6"},
            {"proxy/credentialRef","must-not-import"},{"unknown/future-setting",123}};
        const auto document=[&]{return QJsonDocument(QJsonObject{{"format","noxshell-settings-v1"},{"settings",values}}).toJson();};
        QSignalSpy changes(AppSettings::instance(),&AppSettings::changed);
        values["terminal/fontSize"]=900;
        QVERIFY(AppSettings::importSettings(document()).contains(QStringLiteral("未应用")));
        QCOMPARE(AppSettings::value("terminal/fontSize"),originalSize);QCOMPARE(changes.count(),0);
        values["terminal/fontSize"]=18;
        const auto error=AppSettings::importSettings(document());QVERIFY2(error.isEmpty(),qPrintable(error));
        QCOMPARE(changes.count(),1);
        QCOMPARE(page.findChild<QSpinBox*>("setting_terminal_fontSize")->value(),18);
        QCOMPARE(page.findChild<QDoubleSpinBox*>("setting_terminal_lineSpacing")->value(),1.4);
        QVERIFY(page.findChild<QCheckBox*>("setting_terminal_copyOnSelect")->isChecked());
        QCOMPARE(page.findChild<QSlider*>("setting_terminal_backgroundOpacity")->value(),55);
        QCOMPARE(page.findChild<QComboBox*>("setting_terminal_cursorShape")->currentData().toString(),QString("beam"));
        QCOMPARE(page.findChild<QLineEdit*>("proxyHost")->text(),QString("fixture-proxy.invalid"));
        QVERIFY(page.findChild<QLineEdit*>("proxyHost")->isEnabled());
        QCOMPARE(page.findChild<QKeySequenceEdit*>("setting_shortcuts_files")->keySequence(),QKeySequence("Ctrl+Alt+F6"));
        QCOMPARE(page.findChild<QStackedWidget*>("settingsPages")->count(),9);
        QVERIFY(AppSettings::value("proxy/credentialRef").toString().isEmpty()); // new endpoint must not inherit the old password
        AppSettings::instance()->setValue("proxy/credentialRef","synthetic-existing-reference");
        QVERIFY(AppSettings::importSettings(document()).isEmpty()); // unchanged endpoint keeps its existing reference
        QCOMPARE(AppSettings::value("proxy/credentialRef").toString(),QString("synthetic-existing-reference"));
        QCOMPARE(AppSettings::value("ai/enabled"),originalAi);QCOMPARE(AppSettings::value("agent/default"),originalAgent);
        QCOMPARE(credentials.loadCalls,0);QCOMPARE(credentials.saveCalls,0);
        QVERIFY(!AppSettings::importSettings("invalid json").isEmpty());
        QVERIFY(!AppSettings::importSettings(QByteArray(1024*1024+1,'x')).isEmpty());
        values["terminal/backgroundImage"]=QJsonObject{{"invalid","not a path"}};
        const auto beforeInvalid=AppSettings::exportSettings();
        QVERIFY(!AppSettings::importSettings(document()).isEmpty());QCOMPARE(AppSettings::exportSettings(),beforeInvalid);
    }

    void settingsShortcutsAreSafeLiveAndResettable()
    {
        using namespace noxshell;using namespace noxshell::ui;SettingsGuard guard;
        QTemporaryDir temporary;MemoryCredentialStore credentials;
        MainWindow window(temporary.filePath("settings-shortcuts.sqlite"),nullptr,&credentials);
        auto *workspace=window.findChild<TerminalWorkspace*>();
        ServerProfile profile;profile.id="shortcuts-fixture";profile.connectionMode=ConnectionMode::Demo;
        workspace->openOrActivate(profile,false);
        SettingsPage page(&credentials);
        const QString key="shortcuts/files";
        AppSettings::instance()->setValue(key,"Ctrl+Alt+F6");
        QCOMPARE(workspace->findChild<QAction*>("terminalSplitVerticalAction")->shortcut(),QKeySequence(AppSettings::defaultValue("shortcuts/splitVertical").toString()));
        AppSettings::instance()->setValue("shortcuts/splitVertical","Ctrl+Alt+F7");
        QCOMPARE(workspace->findChild<QAction*>("terminalSplitVerticalAction")->shortcut(),QKeySequence("Ctrl+Alt+F7"));
        AppSettings::instance()->setValue("shortcuts/settings","Ctrl+Alt+F8");
        QCOMPARE(window.findChild<QShortcut*>("openSettingsShortcut")->key(),QKeySequence("Ctrl+Alt+F8"));
        AppSettings::instance()->setValue(key,"Ctrl+C");QCOMPARE(AppSettings::value(key).toString(),QString("Ctrl+Alt+F6"));
        AppSettings::instance()->setValue(key,"A");QCOMPARE(AppSettings::value(key).toString(),QString("Ctrl+Alt+F6"));
        AppSettings::instance()->setValue(key,"Alt+Left");QCOMPARE(AppSettings::value(key).toString(),QString("Ctrl+Alt+F6"));
        AppSettings::instance()->setValue(key,"Ctrl+Alt+F7");QCOMPARE(AppSettings::value(key).toString(),QString("Ctrl+Alt+F6"));
        auto *edit=page.findChild<QKeySequenceEdit*>("setting_shortcuts_files");edit->setKeySequence(QKeySequence("Ctrl+C"));
        QVERIFY(QMetaObject::invokeMethod(edit,"editingFinished",Qt::DirectConnection));
        QCOMPARE(edit->keySequence(),QKeySequence("Ctrl+Alt+F6"));
        const QJsonObject collision{{"shortcuts/files","Ctrl+Alt+F9"},{"shortcuts/settings","Ctrl+Alt+F9"},{"terminal/fontSize",21}};
        const auto fontBefore=AppSettings::value("terminal/fontSize");
        QVERIFY(!AppSettings::importSettings(QJsonDocument(QJsonObject{{"format","noxshell-settings-v1"},{"settings",collision}}).toJson()).isEmpty());
        QCOMPARE(AppSettings::value("terminal/fontSize"),fontBefore);
        QPushButton *reset=nullptr;for(auto *button:page.findChildren<QPushButton*>())if(button->text()==QStringLiteral("恢复默认快捷键"))reset=button;
        QVERIFY(reset);reset->click();
        QCOMPARE(edit->keySequence(),QKeySequence(AppSettings::defaultValue(key).toString()));
        QCOMPARE(window.findChild<QShortcut*>("openSettingsShortcut")->key(),QKeySequence(AppSettings::defaultValue("shortcuts/settings").toString()));
        AppSettings::instance()->setValue(key,"Ctrl+Alt+F6");AppSettings::instance()->reset();
        QCOMPARE(AppSettings::value(key),AppSettings::defaultValue(key));
        QCOMPARE(edit->keySequence(),QKeySequence(AppSettings::defaultValue(key).toString()));
    }

    void settingsHistoryCompletionDoesNotExecuteOnAccept()
    {
        using namespace noxshell;using namespace noxshell::ui;SettingsGuard guard;
        QTemporaryDir temporary;ServerRepository repository(temporary.filePath("completion.sqlite"),false);QVERIFY(repository.initialize());
        ServerProfile profile;profile.id="completion-fixture";profile.name="fixture";profile.host="demo.local";profile.user="root";profile.connectionMode=ConnectionMode::Demo;
        QVERIFY(repository.saveServer(profile));
        QVERIFY(repository.recordCommand(profile.id,"echo alpha",QDateTime::currentDateTime().addSecs(-20)));
        QVERIFY(repository.recordCommand(profile.id,"echo zeta",QDateTime::currentDateTime()));
        AppSettings::instance()->setValue("terminal/autoComplete",true);AppSettings::instance()->setValue("terminal/completionAccept","Tab");
        AppSettings::instance()->setValue("terminal/prediction",true);
        SshSession session(&repository,nullptr);TerminalPanel panel(&session,&repository);panel.resize(900,500);panel.show();
        panel.connectToServer(profile);QTRY_VERIFY(session.isConnected());
        auto *input=panel.findChild<QLineEdit*>("terminalInput");QVERIFY(input && input->completer());
        auto *completer=input->completer();QSignalSpy submitted(&panel,&TerminalPanel::commandSubmitted);
        const auto open=[&]{input->setFocus();input->setText("echo ");completer->setCompletionPrefix("echo ");completer->complete();completer->popup()->setCurrentIndex(completer->completionModel()->index(0,0));};
        open();QTRY_VERIFY(completer->popup()->isVisible());QTest::keyClick(input,Qt::Key_Tab);
        QCOMPARE(input->text(),QString("echo zeta"));QCOMPARE(submitted.count(),0);
        AppSettings::instance()->setValue("terminal/prediction",false);open();
        QTRY_VERIFY(completer->popup()->isVisible());QTest::keyClick(input,Qt::Key_Tab);
        QCOMPARE(input->text(),QString("echo alpha"));QCOMPARE(submitted.count(),0);
        AppSettings::instance()->setValue("terminal/completionCycle","ctrl");
        AppSettings::instance()->setValue("terminal/completionWrap",true);open();QTRY_VERIFY(completer->popup()->isVisible());
#ifdef Q_OS_MACOS
        constexpr auto controlModifier=Qt::MetaModifier;
#else
        constexpr auto controlModifier=Qt::ControlModifier;
#endif
        QTest::keyClick(input,Qt::Key_N,controlModifier);QCOMPARE(completer->popup()->currentIndex().row(),1);
        QTest::keyClick(input,Qt::Key_N,controlModifier);QCOMPARE(completer->popup()->currentIndex().row(),0);
        completer->popup()->hide();
        AppSettings::instance()->setValue("terminal/completionAccept","Enter");open();
        QTRY_VERIFY(completer->popup()->isVisible());QTest::keyClick(input,Qt::Key_Return);
        QCOMPARE(input->text(),QString("echo alpha"));QCOMPARE(submitted.count(),0);
        QTest::keyClick(input,Qt::Key_Return);QCOMPARE(submitted.count(),1);
        AppSettings::instance()->setValue("terminal/autoComplete",false);QVERIFY(!input->completer());
        AppSettings::instance()->setValue("terminal/autoComplete",true);QVERIFY(input->completer());
    }

    void settingsAutoSaveAppliesToExistingDrafts()
    {
        using namespace noxshell;using namespace noxshell::ui;SettingsGuard guard;
        AppSettings::instance()->setValue("files/autoSave",false);
        SshSession session(nullptr,nullptr);ServerProfile profile;profile.id="auto-save-fixture";profile.connectionMode=ConnectionMode::Demo;
        session.connectTo(profile);QTRY_VERIFY(session.isConnected());
        RemoteFileEditor editor(&session,"fixture","/var/www/app/README.md");
        auto *text=editor.findChild<QPlainTextEdit*>("remoteFileEditorText");QVERIFY(text);QTRY_VERIFY(text->isEnabled());
        QSignalSpy writes(&session,&SshSession::remoteFileWritten);
        text->setPlainText("draft written before enabling auto-save");
        AppSettings::instance()->setValue("files/autoSave",true);QTRY_COMPARE_WITH_TIMEOUT(writes.count(),1,4500);
        text->setPlainText("second draft");AppSettings::instance()->setValue("files/autoSave",false);
        QTest::qWait(3300);QCOMPARE(writes.count(),1);
        AppSettings::instance()->setValue("files/autoSave",true);QTRY_COMPARE_WITH_TIMEOUT(writes.count(),2,4500);
    }

    void settingsBackgroundImagesAreBoundedAndVisible()
    {
        using namespace noxshell;using namespace noxshell::ui;SettingsGuard guard;
        QTemporaryDir temporary;QImage fixture(16,12,QImage::Format_RGB32);fixture.fill(QColor("#C02030"));
        const auto path=temporary.filePath("background.png");QVERIFY(fixture.save(path));QString error;
        QVERIFY(!TerminalView::readBackgroundImage(path,&error).isNull());QVERIFY(error.isEmpty());
        QVERIFY(TerminalView::readBackgroundImage(temporary.filePath("missing.png"),&error).isNull());QVERIFY(!error.isEmpty());
        QImage oversized(8193,1,QImage::Format_RGB32);oversized.fill(Qt::red);const auto big=temporary.filePath("oversized.png");QVERIFY(oversized.save(big));
        QVERIFY(TerminalView::readBackgroundImage(big,&error).isNull());QVERIFY(!error.isEmpty());
        AppSettings::instance()->setValue("terminal/palette","light");AppSettings::instance()->setValue("terminal/cursorBlink",false);
        const auto previousTheme = isApplicationDarkTheme() ? ThemeMode::Dark : ThemeMode::Light;
        auto restoreTheme = qScopeGuard([&] { applyApplicationTheme(previousTheme); });
        applyApplicationTheme(ThemeMode::Light);
        SshSession session;
        TerminalPanel panel(&session, nullptr);
        panel.resize(600, 335);
        panel.show();
        auto *view = panel.findChild<TerminalView *>();
        auto *footer = panel.findChild<QWidget *>(QStringLiteral("terminalInputRow"));
        auto *input = footer ? footer->findChild<QLineEdit *>(QStringLiteral("terminalInput")) : nullptr;
        QVERIFY(view && footer && input);
        const auto centerColor = [](QWidget *widget) {
            const auto image = widget->grab().toImage();
            return image.pixelColor(image.rect().center());
        };
        AppSettings::instance()->setValue("terminal/backgroundFit","stretch");AppSettings::instance()->setValue("terminal/backgroundOpacity",100);
        AppSettings::instance()->setValue("terminal/backgroundImage",path);QCoreApplication::processEvents();
        QCOMPARE(centerColor(view), QColor("#C02030"));
        QCOMPARE(centerColor(footer), terminalColors(false).background);
        AppSettings::instance()->setValue("terminal/backgroundOpacity",0);QCoreApplication::processEvents();
        for (const auto &[name, background] : QList<QPair<QString, QColor>>{
                 {"light", terminalColors(false).background}, {"dark", terminalColors(true).background},
                 {"solarized", QColor("#002B36")}, {"dracula", QColor("#282A36")},
                 {"follow", terminalColors(false).background}}) {
            AppSettings::instance()->setValue("terminal/palette", name);
            QCOMPARE(centerColor(view), background);
            QCOMPARE(centerColor(footer), background);
            QCOMPARE(centerColor(input), background);
            const auto image = footer->grab().toImage();
            QCOMPARE(image.pixelColor(image.width() - 2, image.height() / 2), background);
        }
        applyApplicationTheme(ThemeMode::Dark);
        QCOMPARE(centerColor(view), terminalColors(true).background);
        QCOMPARE(centerColor(footer), terminalColors(true).background);
        SettingsPage page(nullptr);QVERIFY(page.findChild<QLabel*>("settingsRendererStatus"));
        AppSettings::instance()->setValue("terminal/backgroundImage",temporary.filePath("missing.png"));
        QVERIFY(page.findChild<QLabel*>("terminalBackgroundStatus")->text().contains(QStringLiteral("不可读")));
    }

    void settingsPasteCopyAndWheelRespectSafetyFlags()
    {
        using namespace noxshell;using namespace noxshell::ui;SettingsGuard guard;
        TerminalView view;view.resize(640,320);view.show();view.feedText("alpha beta");QTest::qWait(20);
        const auto cell=view.cellSize();const auto origin=view.contentOrigin().toPoint();
        const auto select=[&]{
            view.clearSelection();const auto start=origin+QPoint(cell.width()/2,cell.height()/2);
            const auto end=origin+QPoint(cell.width()*5+cell.width()/2,cell.height()/2);
            QTest::mousePress(&view,Qt::LeftButton,Qt::NoModifier,start);QTest::mouseMove(&view,end);QTest::mouseRelease(&view,Qt::LeftButton,Qt::NoModifier,end);
        };
        AppSettings::instance()->setValue("terminal/copyOnSelect",false);QApplication::clipboard()->setText("unchanged");select();
        QVERIFY(!view.selectedText().isEmpty());QCOMPARE(QApplication::clipboard()->text(),QString("unchanged"));
        AppSettings::instance()->setValue("terminal/copyOnSelect",true);select();QCOMPARE(QApplication::clipboard()->text(),view.selectedText());
        QSignalSpy input(&view,&TerminalView::inputGenerated);
        const auto context=[&]{QContextMenuEvent event(QContextMenuEvent::Mouse,QPoint(20,20),view.mapToGlobal(QPoint(20,20)));QApplication::sendEvent(&view,&event);};
        AppSettings::instance()->setValue("terminal/rightClick","paste");AppSettings::instance()->setValue("terminal/bracketedPaste",true);
        view.feedText("\x1b[?2004h");QApplication::clipboard()->setText("fixture");context();QCOMPARE(input.last()[0].toByteArray(),QByteArray("\x1b[200~fixture\x1b[201~"));
        AppSettings::instance()->setValue("terminal/bracketedPaste",false);context();QCOMPARE(input.last()[0].toByteArray(),QByteArray("fixture"));
        view.feedText("\x1b[?1049h");
        QApplication::clipboard()->setText("first\r\nsecond\nthird");
        QTest::keyClick(&view, Qt::Key_Insert, Qt::ShiftModifier);
        QCOMPARE(input.last()[0].toByteArray(), QByteArray("first\rsecond\rthird"));
        input.clear();AppSettings::instance()->setValue("terminal/warnMultilinePaste",true);QApplication::clipboard()->setText("first\nsecond");
        QTimer::singleShot(0,[]{auto *warning=qobject_cast<QMessageBox*>(QApplication::activeModalWidget());QVERIFY(warning);warning->button(QMessageBox::Cancel)->click();});
        context();QCOMPARE(input.count(),0);
        AppSettings::instance()->setValue("terminal/rightClick","menu");context();
        if(auto *menu=view.findChild<QMenu*>())menu->hide();QCOMPARE(input.count(),0);
        view.clear(true);view.feedText("\x1b[?1049h");
        const auto wheel=[&]{QWheelEvent event(QPointF(100,100),QPointF(view.mapToGlobal(QPoint(100,100))),QPoint{},QPoint(0,120),Qt::NoButton,Qt::NoModifier,Qt::NoScrollPhase,false);QApplication::sendEvent(&view,&event);};
        AppSettings::instance()->setValue("terminal/wheelBehavior","arrows");wheel();QVERIFY(!input.isEmpty());input.clear();
        AppSettings::instance()->setValue("terminal/wheelBehavior","scroll");wheel();QCOMPARE(input.count(),0);
    }

    void settingsHighlightLimitAndImportRefreshAreReal()
    {
        using namespace noxshell;using namespace noxshell::ui;SettingsGuard guard;
        QList<HighlightRule> rules;for(int i=0;i<64;++i)rules.append({QString("audit-%1").arg(i),QString("规则 %1").arg(i),QString("MARK%1").arg(i),QColor("#123456"),true,true});
        AppSettings::saveHighlightRules(rules);SettingsPage page(nullptr);
        bool warned=false;QTimer::singleShot(0,[&]{auto *message=qobject_cast<QMessageBox*>(QApplication::activeModalWidget());QVERIFY(message);warned=true;message->accept();});
        page.findChild<QPushButton*>("addHighlightRule")->click();QVERIFY(warned);QCOMPARE(AppSettings::highlightRules().size(),64);
        const QJsonObject values{{"highlight/rules","[]"}};
        const auto error=AppSettings::importSettings(QJsonDocument(QJsonObject{{"format","noxshell-settings-v1"},{"settings",values}}).toJson());
        QVERIFY2(error.isEmpty(),qPrintable(error));QVERIFY(AppSettings::highlightRules().isEmpty());
        for(auto *check:page.findChildren<QCheckBox*>())QVERIFY(!check->objectName().startsWith("highlight_"));
        QCOMPARE(page.findChild<QStackedWidget*>("settingsPages")->count(),9);
    }

    void settingsRdpFullscreenChangesGeneratedConfiguration()
    {
        using namespace noxshell;SettingsGuard guard;ServerProfile profile;profile.host="192.0.2.20";profile.user="fixture";profile.connectionMode=ConnectionMode::Rdp;
        for(const bool fullscreen:{false,true}) {
            AppSettings::instance()->setValue("general/rdpImmersive",fullscreen);
            QVERIFY(RdpLauncher::connectionFileContents(profile).contains(QString("screen mode id:i:%1").arg(fullscreen?2:1)));
            QCOMPARE(RdpLauncher::launchSpec(profile,RdpClientPlatform::Linux,"xfreerdp").arguments.contains("/f"),fullscreen);
        }
    }

    void settingsAppearanceAndMonitoringApplyToOpenSessions()
    {
        using namespace noxshell;using namespace noxshell::ui;SettingsGuard guard;
        QTemporaryDir temporary;MemoryCredentialStore credentials;MainWindow window(temporary.filePath("live-settings.sqlite"),nullptr,&credentials);
        window.resize(1400,900);window.show();QTest::qWait(30);
        auto *workspace=window.findChild<TerminalWorkspace*>();
        ServerProfile profile;profile.id="live-settings-demo";profile.name="fixture";profile.connectionMode=ConnectionMode::Demo;
        workspace->openOrActivate(profile,true);auto *session=workspace->findChild<SshSession*>();QVERIFY(session);QTRY_VERIFY(session->isConnected());
        auto *view=workspace->findChild<TerminalView*>();QVERIFY(view);
        view->feedText("\r\nkeep this transcript\r\n");
        AppSettings::instance()->setValue("terminal/fontSize",18);QCOMPARE(view->appearance().pointSize,18);
        AppSettings::instance()->setValue("terminal/lineSpacing",1.5);QCOMPARE(view->appearance().lineSpacing,1.5);
        AppSettings::instance()->setValue("terminal/autoEnglishInput",false);QVERIFY(!view->appearance().autoEnglishInput);
        QVERIFY2(view->plainText().contains("keep this transcript"),qPrintable(view->plainText()));
        auto *timer=window.findChild<QTimer*>("metricsPollTimer");QVERIFY(timer);
        AppSettings::instance()->setValue("general/serverStatus",false);QVERIFY(!timer->isActive());
        QCoreApplication::processEvents();QSignalSpy samples(session,&SshSession::metricSampleReceived);
        QVERIFY(QMetaObject::invokeMethod(timer,"timeout",Qt::DirectConnection));QTest::qWait(30);QCOMPARE(samples.count(),0);
        AppSettings::instance()->setValue("general/serverStatus",true);QVERIFY(timer->isActive());timer->stop();
        QTest::qWait(1250);QVERIFY(QMetaObject::invokeMethod(timer,"timeout",Qt::DirectConnection));QTRY_VERIFY(!samples.isEmpty());
        QCOMPARE(workspace->findChild<SshSession*>(),session);QVERIFY(session->isConnected());
    }

    void settingsLocalShellSelectionDoesNotRunOrInstallAnything()
    {
        QVERIFY(noxshell::local::shell("invalid; shell").isEmpty());
#ifndef Q_OS_WIN
        const auto shell=noxshell::local::shell("sh");QVERIFY(!shell.isEmpty());QVERIFY(QFileInfo(shell).isExecutable());
        QCOMPARE(QFileInfo(shell).fileName(),QString("sh"));
        QCOMPARE(noxshell::local::shellArguments("sh"),QStringList({"-l","-i"}));
#endif
    }

    void settingsValidationAndStartupRestore()
    {
        using namespace noxshell;using namespace noxshell::ui;SettingsGuard guard;
        AppSettings::instance()->setValue("terminal/scrollback",91);AppSettings::instance()->setValue("terminal/scrollback",-1);QCOMPARE(AppSettings::value("terminal/scrollback").toInt(),91);
        AppSettings::instance()->setValue("terminal/shell","bash; unwanted");QCOMPARE(AppSettings::value("terminal/shell").toString(),QString("default"));
        auto rules=AppSettings::highlightRules();rules.append({"custom-test","Test","\\bHELLO\\b",QColor("#123456"),true,true});AppSettings::saveHighlightRules(rules);
        QCOMPARE(AppSettings::highlightRules().last().pattern,QString("\\bHELLO\\b"));
        rules.last().pattern="[";AppSettings::saveHighlightRules(rules);QCOMPARE(AppSettings::highlightRules().last().pattern,QString("\\bHELLO\\b"));
        QTemporaryDir dir;ServerRepository repo(dir.filePath("restore.sqlite"),true);QVERIFY(repo.initialize());auto servers=repo.loadServers();QVERIFY(servers.size()>2);
        QVERIFY(repo.saveTerminalState({servers[0].id,servers[2].id},1));MemoryCredentialStore credentials;
        AppSettings::instance()->setValue("general/openTerminal",true);
        ServerProfile options; options.localDirectory = dir.path();
#ifndef Q_OS_WIN
        options.remoteShell = "/bin/sh"; options.localShellArguments = {"-c", "printf 'startup-local-ready\\n'; IFS= read -r value"};
#else
        options.remoteShell = dir.filePath("missing-test-shell.exe"); // Do not launch the real user shell from tests.
#endif
        {TerminalWorkspace workspace(&repo,&credentials);QCOMPARE(workspace.sessionCount(),0);
            workspace.initializeStartup(options);
            QCOMPARE(workspace.sessionCount(),1);QCOMPARE(workspace.sessionTabs()->count(),1);
            auto *session = workspace.findChild<SshSession *>(); QVERIFY(session);
            QCOMPARE(session->profile().connectionMode, ConnectionMode::Local);
            QCOMPARE(session->profile().host, QStringLiteral("localhost"));
#ifndef Q_OS_WIN
            QTRY_VERIFY(session->isConnected());
            auto *view = workspace.findChild<TerminalPanel *>()->findChild<TerminalView *>();
            QTRY_VERIFY(view->plainText().contains("startup-local-ready"));
#endif
            workspace.initializeStartup(options);QCOMPARE(workspace.sessionCount(),1);
            QCOMPARE(credentials.loadCalls,0); QCOMPARE(repo.loadServers().size(),servers.size());
            QCOMPARE(repo.loadTerminalState().serverIds, QStringList({servers[0].id, servers[2].id}));
            workspace.showSettings(new SettingsPage(&credentials));QCOMPARE(workspace.sessionCount(),1);
            QCOMPARE(repo.loadServers().size(), servers.size());
        }
        AppSettings::instance()->setValue("general/openTerminal",false);TerminalWorkspace empty(&repo,&credentials);empty.initializeStartup(options);QCOMPARE(empty.sessionCount(),0);
        AppSettings::instance()->setValue("general/openTerminal",true);
        MainWindow window(repo.databasePath(), nullptr, &credentials);
        auto *workspace = window.findChild<TerminalWorkspace *>(); QVERIFY(workspace);
        QCOMPARE(workspace->sessionCount(),0);
        window.initializeStartup(options);QCOMPARE(workspace->sessionCount(),1);
        window.initializeStartup(options);QCOMPARE(workspace->sessionCount(),1);
        QCOMPARE(workspace->findChild<SshSession *>()->profile().connectionMode,ConnectionMode::Local);
        QCOMPARE(credentials.loadCalls,0);
    }

    void agentAiRequestsAreExplicitAndPaneScoped()
    {
        using namespace noxshell;using namespace noxshell::ui;SettingsGuard guard;
        QTcpServer server;
        if (!server.listen(QHostAddress::LocalHost, 0))
            QSKIP(qPrintable(QStringLiteral("Loopback TCP unavailable: ") + server.errorString()));
        AppSettings::instance()->setValue("ai/enabled",true);AppSettings::instance()->setValue("ai/model","fixture-model");
        AppSettings::instance()->setValue("ai/baseUrl",QString("http://127.0.0.1:%1/v1").arg(server.serverPort()));AppSettings::instance()->setValue("ai/credentialRef","test-ai");
        AppSettings::instance()->setValue("proxy/mode","direct");MemoryCredentialStore credentials;credentials.secrets.insert("test-ai",{"synthetic-token",{}});
        SshSession shell(nullptr,&credentials);AgentPanel first(&shell,nullptr,&credentials),second(&shell,nullptr,&credentials);
        auto *select=first.findChild<QComboBox*>("agentSelector");select->setCurrentIndex(select->findData("ai"));
        QTest::qWait(20);QVERIFY(!server.hasPendingConnections());
        auto *input=first.findChild<QLineEdit*>("agentAiQuestion");auto *send=first.findChild<QPushButton*>("agentAiSend");
        input->setText("manual question");send->click();QTRY_VERIFY_WITH_TIMEOUT(server.hasPendingConnections(),2000);
        auto *socket=server.nextPendingConnection();QByteArray request;
        QTRY_VERIFY_WITH_TIMEOUT((request+=socket->readAll()).contains("manual question"),2000);
        QVERIFY(request.startsWith("POST /v1/chat/completions HTTP/1.1"));QVERIFY(request.contains("Authorization: Bearer synthetic-token"));QVERIFY(request.contains("fixture-model"));
        const auto json=QByteArrayLiteral("{\"choices\":[{\"message\":{\"content\":\"fixture answer\"}}]}");
        socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: "+QByteArray::number(json.size())+"\r\nConnection: close\r\n\r\n"+json);socket->disconnectFromHost();
        auto *chat=first.findChild<QTextBrowser*>("agentAiConversation");QTRY_VERIFY(chat->toPlainText().contains("fixture answer"));
        QVERIFY(second.findChild<QTextBrowser*>("agentAiConversation")->toPlainText().isEmpty());QVERIFY(send->isEnabled());
        input->setText("cancel question");send->click();QTRY_VERIFY_WITH_TIMEOUT(server.hasPendingConnections(),2000);auto *pending=server.nextPendingConnection();
        first.findChild<QPushButton*>("agentStop")->click();QTRY_VERIFY(send->isEnabled());QVERIFY(first.findChild<QLabel*>("agentStatus")->text().contains("停止"));pending->close();
    }

    void localAgentDiscoveryFindsBundledCodexWithoutShellPath_data()
    {
        QTest::addColumn<QString>("application");
        QTest::addColumn<QString>("entry");
        for (const auto &application : {QString("ChatGPT.app"), QString("Codex.app")}) {
            QTest::newRow(qPrintable(application+"-binary")) << application
                << QString("Contents/Resources/codex-cli/CodexCLI.app/Contents/MacOS/codex");
            QTest::newRow(qPrintable(application+"-launcher")) << application
                << QString("Contents/Resources/codex-cli/bin/codex");
        }
    }

    void localAgentDiscoveryFindsBundledCodexWithoutShellPath()
    {
#ifndef Q_OS_MACOS
        QSKIP("Desktop bundle fallback is macOS-only");
#else
        using namespace noxshell;
        QFETCH(QString, application); QFETCH(QString, entry);
        QTemporaryDir directory; QVERIFY(directory.isValid());
        const auto root = directory.filePath("Applications with spaces");
        const auto executable = QDir(root).filePath(application+"/"+entry);
        QVERIFY(QDir().mkpath(QFileInfo(executable).absolutePath()));
        // Discovery must not execute even a version/login check. Only the
        // explicit start below may create this synthetic marker.
        QVERIFY(writeTextFile(executable, "#!/bin/sh\nprintf 'bundled-fixture:%s\\n' \"$1\"\n: > started\n"));
        const QStringList paths{directory.filePath("empty-bin")};
        const QStringList roots{directory.filePath("missing-apps"), root};
        QVERIFY(LocalAgentProcess::findCli("codex", paths, roots).isEmpty());
        QVERIFY(QFile::setPermissions(executable, QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner));
        QCOMPARE(LocalAgentProcess::findCli("codex", paths, roots), executable);
        QVERIFY(LocalAgentProcess::findCli("claude", paths, roots).isEmpty());
        QVERIFY(LocalAgentProcess::findCli("../codex", paths, roots).isEmpty());
        QVERIFY(LocalAgentProcess::findCli("arbitrary-tool", paths, roots).isEmpty());
        QVERIFY(LocalAgentProcess::findCli("codex", paths, {"relative-root"}).isEmpty());
        QVERIFY(!QFileInfo::exists(directory.filePath("started")));

        // A separately installed CLI retains priority over app fallbacks.
        QVERIFY(QDir().mkpath(paths.first()));
        const auto installed = QDir(paths.first()).filePath("codex");
        QVERIFY(writeTextFile(installed, "#!/bin/sh\nexit 0\n"));
        QVERIFY(QFile::setPermissions(installed, QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner));
        QCOMPARE(LocalAgentProcess::findCli("codex", paths, roots), installed);

        LocalAgentProcess process;
        QSignalSpy output(&process, &LocalAgentProcess::outputReceived), finished(&process, &LocalAgentProcess::finished);
        QVERIFY(process.start(executable, {"one argument with spaces"}, directory.path()));
        QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 2000);
        QCOMPARE(finished.first().first().toInt(), 0);
        QByteArray captured;
        for (const auto &row : output) captured += row.first().toByteArray();
        QVERIFY(captured.contains("bundled-fixture:one argument with spaces"));
        QVERIFY(QFileInfo::exists(directory.filePath("started")));

        QVERIFY(QFile::remove(executable));
        QVERIFY(QDir().mkpath(executable));
        QVERIFY(LocalAgentProcess::findCli("codex", {directory.filePath("absent-bin")}, roots).isEmpty());
#endif
    }

    void localAgentDiscoveryWorksWithFinderPathWithoutStartingTheAgent()
    {
#ifndef Q_OS_MACOS
        QSKIP("Finder discovery is macOS-only");
#else
        using namespace noxshell; using namespace noxshell::ui;
        bool hasBundle = false;
        for (const auto &root : {QDir::homePath()+"/Applications", QString("/Applications")})
            for (const auto &app : {QString("ChatGPT.app"), QString("Codex.app")})
                for (const auto &entry : {QString("Contents/Resources/codex-cli/CodexCLI.app/Contents/MacOS/codex"),
                                         QString("Contents/Resources/codex-cli/bin/codex")}) {
                    const QFileInfo file(QDir(root).filePath(app+"/"+entry));
                    hasBundle |= file.isFile() && file.isExecutable();
                }
        if (!hasBundle) QSKIP("No installed desktop bundle; synthetic bundle coverage is independent");
        const auto previousPath = qgetenv("PATH");
        const auto restore = qScopeGuard([&] { qputenv("PATH", previousPath); });
        qputenv("PATH", "/usr/bin:/bin:/usr/sbin:/sbin");
        const auto executable = LocalAgentProcess::findCli("codex");
        QVERIFY(!executable.isEmpty());
        QVERIFY(QFileInfo(executable).isFile()); QVERIFY(QFileInfo(executable).isExecutable());
        SettingsGuard settings; MemoryCredentialStore credentials; SshSession shell(nullptr, &credentials);
        AgentPanel panel(&shell, nullptr, &credentials);
        auto *selector = panel.findChild<QComboBox *>("agentSelector");
        selector->setCurrentIndex(selector->findData("codex"));
        panel.findChild<QPushButton *>("agentDetect")->click();
        QVERIFY(panel.findChild<QLabel *>("agentStatus")->text().contains(executable));
        QVERIFY(!panel.localProcess()->isRunning()); QVERIFY(!panel.taskRunning());
        QVERIFY(panel.workspaceDirectory().isEmpty()); QCOMPARE(credentials.loadCalls, 0);
#endif
    }

    void agentChineseGuideIsCompactAndNeverApprovesTools_data()
    {
        QTest::addColumn<bool>("dark"); QTest::addColumn<int>("width");
        for (const auto dark : {false, true})
            for (const int width : {1440, 680, 440})
                QTest::newRow(qPrintable(QString("%1-%2").arg(dark?"dark":"light").arg(width))) << dark << width;
    }

    void agentChineseGuideIsCompactAndNeverApprovesTools()
    {
        using namespace noxshell; using namespace noxshell::ui;
        QFETCH(bool, dark); QFETCH(int, width); SettingsGuard settings;
        const auto previous = isApplicationDarkTheme()?ThemeMode::Dark:ThemeMode::Light;
        const auto restore = qScopeGuard([&] { applyApplicationTheme(previous); });
        applyApplicationTheme(dark?ThemeMode::Dark:ThemeMode::Light);
        MemoryCredentialStore credentials; SshSession shell(nullptr, &credentials);
        AgentPanel panel(&shell, nullptr, &credentials);
        auto *selector = panel.findChild<QComboBox *>("agentSelector");
        selector->setCurrentIndex(selector->findData("codex"));
        auto *terminal = panel.findChild<TerminalView *>("agentTerminal");
        auto *toolbar = panel.findChild<QWidget *>("agentToolbar");
        auto *help = panel.findChild<QPushButton *>("agentChineseHelp");
        auto *guide = panel.findChild<QTextBrowser *>("agentChineseGuide");
        auto *hint = panel.findChild<QLabel *>("agentLanguageHint");
        QVERIFY(terminal && toolbar && help && guide && hint);
        QSignalSpy input(terminal, &TerminalView::inputGenerated), commands(&shell, &SshSession::serverToolRequested);
        panel.resize(width, 720); panel.show(); QCoreApplication::processEvents();
        QCOMPARE(panel.width(), width);
        QVERIFY(guide->isHidden()); QVERIFY(help->isVisible()); QVERIFY(hint->isVisible());
        QVERIFY(selector->width() <= 144); QVERIFY(toolbar->height() <= (width>=600?32:60));
        QVERIFY(!terminal->customHighlightsEnabled());
        TerminalView ordinaryShell; QVERIFY(ordinaryShell.customHighlightsEnabled());
        AppSettings::instance()->setValue("terminal/copyOnSelect", !AppSettings::value("terminal/copyOnSelect").toBool());
        QVERIFY(!terminal->customHighlightsEnabled()); QVERIFY(ordinaryShell.customHighlightsEnabled());
        for (const auto name : {"agentStart", "agentResume", "agentStop", "agentDetect", "agentChineseHelp"}) {
            const auto *button = panel.findChild<QPushButton *>(name);
            QVERIFY(button->isVisible()); QVERIFY(panel.rect().contains(QRect(button->mapTo(&panel, QPoint{}), button->size())));
        }
        // Render synthetic CLI text verbatim: the guide must never replace
        // strings inside commands, logs or permission prompts.
        const auto transcript = QString::fromUtf8(
            ">_ OpenAI Codex\r\n\r\n"
            "› 检查服务器更新，需要修改前先告诉我风险\r\n\r\n"
            "• 我会先检查系统类型和包管理器，再说明建议步骤。\r\n\r\n"
            "Allow the noxshell MCP server to run tool \"ssh_execute\"?\r\n\r\n"
            "1. Allow\r\n2. Allow for this session\r\n3. Always allow\r\n4. Cancel\r\n"
            "\r\ncommand: printf '%s' 'Always allow'\r\n");
        terminal->feedText(transcript); const auto unchanged = terminal->plainText();
        QVERIFY(unchanged.contains("printf '%s' 'Always allow'"));
        help->click(); QCoreApplication::processEvents();
        QVERIFY(guide->isVisible()); QVERIFY(guide->height() <= 186);
        QVERIFY(guide->toPlainText().contains("仅允许本次"));
        QVERIFY(guide->toPlainText().contains("后续可能不再询问"));
        QVERIFY(guide->toPlainText().contains("中文确认"));
        QCOMPARE(terminal->plainText(), unchanged); QCOMPARE(input.count(), 0); QCOMPARE(commands.count(), 0);
        const auto captures = qEnvironmentVariable("NOXSHELL_AGENT_CHINESE_SCREENSHOT_DIR");
        if (!captures.isEmpty() && width == 1440) {
            QVERIFY(QDir().mkpath(captures));
            QVERIFY(panel.grab().save(QDir(captures).filePath(dark?"agent-chinese-dark.png":"agent-chinese-light.png")));
        }
        help->click(); QVERIFY(guide->isHidden());
        selector->setCurrentIndex(selector->findData("ai"));
        QVERIFY(help->isHidden()); QVERIFY(hint->isHidden()); QVERIFY(guide->isHidden());
        QVERIFY(panel.findChild<QPushButton *>("agentDetect")->isHidden());
        QVERIFY(!panel.localProcess()->isRunning()); QVERIFY(panel.workspaceDirectory().isEmpty());
        QCOMPARE(input.count(), 0); QCOMPARE(commands.count(), 0); QCOMPARE(credentials.loadCalls, 0);
    }

    void localShellHasCorrectGridBeforeFirstOutput_data()
    {
        QTest::addColumn<int>("columns"); QTest::addColumn<int>("rows");
        QTest::newRow("wide") << 137 << 41;
        QTest::newRow("narrow") << 79 << 22;
        QTest::newRow("startup") << 190 << 29;
    }
    void localShellHasCorrectGridBeforeFirstOutput()
    {
#ifdef Q_OS_WIN
        QSKIP("POSIX PTY dimensions fixture");
#else
        using namespace noxshell;
        QFETCH(int, columns); QFETCH(int, rows);
        QTemporaryDir directory; QVERIFY(directory.isValid());
        SshSession session;
        QSignalSpy output(&session, &SshSession::rawOutputReceived);
        auto profile = local::profile(); profile.remoteShell = "/bin/sh";
        profile.localShellArguments = {"-c", "printf 'preserved-banner\\nBOOT:'; stty size; printf 'ENV:%s:%s\\n' \"$COLUMNS\" \"$LINES\"; IFS= read -r value"};
        profile.localDirectory = directory.path();
        session.resizeTerminal(columns, rows, 1100, 600);
        session.connectTo(profile);
        const auto text = [&] {QByteArray bytes; for (const auto &args : output) bytes += args.first().toByteArray(); return bytes.replace("\r", "");};
        QTRY_VERIFY_WITH_TIMEOUT(text().contains("ENV:"), 2500);
        QVERIFY2(text().contains(QByteArray("BOOT:") + QByteArray::number(rows) + ' ' + QByteArray::number(columns)), text().constData());
        QVERIFY2(text().contains(QByteArray("ENV:") + QByteArray::number(columns) + ':' + QByteArray::number(rows)), text().constData());
        QVERIFY(text().contains("preserved-banner")); // No automatic clear or output discard.
        session.disconnectFromHost();
#endif
    }

    void localFirstPromptMatchesVisibleGridAndCancelDoesNotLaunch()
    {
#ifdef Q_OS_WIN
        QSKIP("POSIX first-prompt fixture");
#else
        using namespace noxshell; using namespace noxshell::ui;
        QTemporaryDir directory; QVERIFY(directory.isValid());
        ServerProfile options; options.remoteShell = "/bin/sh"; options.localDirectory = directory.path();
        options.localShellArguments = {"-c", "printf 'FIRST_GRID:'; stty size; printf '%%'; i=1; while [ \"$i\" -lt \"$COLUMNS\" ]; do printf ' '; i=$((i+1)); done; printf '\\rfixture@local %% '; IFS= read -r value"};
        MemoryCredentialStore credentials;
        MainWindow window(directory.filePath("first-prompt.sqlite"), nullptr, &credentials);
        auto *workspace = window.findChild<TerminalWorkspace *>(); QVERIFY(workspace);
        // Exercise launch before the first visible layout, not only warmed-up tabs.
        workspace->openLocalTerminal(true, options);
        window.resize(1320, 820); window.show();
        auto *view = workspace->findChild<TerminalPanel *>()->findChild<TerminalView *>(); QVERIFY(view);
        QTRY_VERIFY_WITH_TIMEOUT(view->plainText().contains("fixture@local %"), 3000);
        const auto expected = QStringLiteral("FIRST_GRID:%1 %2").arg(view->rows()).arg(view->columns());
        QVERIFY2(view->plainText().contains(expected), qPrintable(view->plainText()));
        const auto lines = view->plainText().split('\n');
        int promptLines = 0;
        for (const auto &line : lines) {
            QVERIFY(line.trimmed() != QStringLiteral("%"));
            promptLines += line.contains(QStringLiteral("fixture@local %"));
        }
        QCOMPARE(promptLines, 1);
        QCOMPARE(credentials.loadCalls, 0);
        SshSession canceled;
        QSignalSpy output(&canceled, &SshSession::rawOutputReceived);
        auto profile = local::profile(); profile.remoteShell = options.remoteShell;
        profile.localShellArguments = options.localShellArguments; profile.localDirectory = directory.path();
        canceled.connectTo(profile); QVERIFY(canceled.isConnecting());
        canceled.disconnectFromHost();
        QTest::qWait(80);
        QVERIFY(!canceled.isConnected()); QVERIFY(!canceled.isConnecting());
        QCOMPARE(output.count(), 0);
        auto *process = canceled.findChild<LocalAgentProcess *>(); QVERIFY(process);
        QVERIFY(!process->isRunning());
#endif
    }

    void localPtyStopDuringStartupDoesNotBlockTheUi()
    {
#ifdef Q_OS_WIN
        QSKIP("POSIX PTY lifecycle fixture");
#else
        using namespace noxshell;
        QTemporaryDir directory; QVERIFY(directory.isValid());
        LocalAgentProcess process;
        QSignalSpy finished(&process, &LocalAgentProcess::finished);
        for (int i = 0; i < 8; ++i) {
            QVERIFY(process.start("/bin/sh", {"-c", "IFS= read -r value"}, directory.path()));
            QElapsedTimer stop; stop.start();
            process.stop();
            QVERIFY2(stop.elapsed() < 300, "Stopping a newly created PTY must not wait synchronously for the child");
            QVERIFY(!process.isRunning());
        }
        QCOMPARE(finished.count(), 8);
        QTest::qWait(100); // Late child exits must not finish or corrupt a later run.
        QCOMPARE(finished.count(), 8);
#endif
    }

    void localConnectionUsesTheSharedWorkspace()
    {
#ifdef Q_OS_WIN
        QSKIP("POSIX fixture only; Windows basic PowerShell transport is not exercised here");
#else
        using namespace noxshell; using namespace noxshell::ui;
        QTemporaryDir directory; QVERIFY(directory.isValid());
        QFile file(directory.filePath("edit-local.txt")); QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("local editor fixture\n"); file.close();
        MemoryCredentialStore credentials;
        MainWindow window(directory.filePath("local-workspace.sqlite"), nullptr, &credentials);
        window.resize(1300, 850); window.show();
        auto *workspace = window.findChild<TerminalWorkspace *>(); QVERIFY(workspace);
        ServerProfile options;
        options.remoteShell = "/bin/sh"; options.localShellArguments = {"-c", "printf 'local-ready\\n'; while IFS= read -r value; do case \"$value\" in ping) printf 'local-pong\\n';; quit) exit 7;; esac; done"};
        options.localDirectory = directory.path();
        workspace->openLocalTerminal(true, options);
        QCOMPARE(workspace->sessionCount(), 1); QCOMPARE(workspace->activePaneCount(), 1);
        auto *session = workspace->findChild<SshSession *>(); QVERIFY(session);
        QTRY_VERIFY(session->isConnected());
        QCOMPARE(session->profile().connectionMode, ConnectionMode::Local);
        QCOMPARE(session->profile().os, local::profile().os);
        auto *panel = workspace->findChild<TerminalPanel *>(); QVERIFY(panel);
        auto *view = panel->findChild<TerminalView *>(); QVERIFY(view);
        auto *files = workspace->findChild<FilePanel *>(); QVERIFY(files);
        auto *modes = workspace->findChild<QTabBar *>(QStringLiteral("terminalModeTabs"));
        QVERIFY(modes); QCOMPARE(modes->count(), 2);
        modes->setCurrentIndex(1); QVERIFY(workspace->findChild<AgentPanel *>());
        modes->setCurrentIndex(0); // Lazy Agent UI, never launch a real CLI.
        QTRY_VERIFY(view->plainText().contains("local-ready"));
        QTest::keyClicks(view, "ping"); QTest::keyClick(view, Qt::Key_Return);
        QTRY_VERIFY(view->plainText().contains("local-pong"));
        auto *tree = files->findChild<QTreeWidget *>("remoteFileTree"); QVERIFY(tree);
        QTRY_COMPARE(files->currentPath(), directory.path());
        const auto findFile = [tree]() -> QTreeWidgetItem * {
            for (int i = 0; i < tree->topLevelItemCount(); ++i)
                if (tree->topLevelItem(i)->text(0) == "edit-local.txt") return tree->topLevelItem(i);
            return nullptr;
        };
        QTRY_VERIFY(findFile());
        tree->itemDoubleClicked(findFile(), 0);
        QTRY_VERIFY(workspace->findChild<RemoteFileEditor *>());
        auto *editor = workspace->findChild<RemoteFileEditor *>();
        auto *text = editor->findChild<QPlainTextEdit *>(); QVERIFY(text);
        QTRY_COMPARE(text->toPlainText(), QStringLiteral("local editor fixture\n"));
        auto *rail = window.findChild<QWidget *>("monitorRail"); QVERIFY(rail);
        QVERIFY(!rail->isHidden());
        const auto capture = qEnvironmentVariable("NOXSHELL_LOCAL_CONNECTION_CAPTURE");
        if (!capture.isEmpty()) {
            QTest::qWait(250);
            session->requestMetrics();
            QTRY_VERIFY_WITH_TIMEOUT(session->lastMetricSample().has_value(), 4000);
            QVERIFY(window.grab().save(capture));
        }
        QCOMPARE(workspace->findChildren<TcpLatencyProbe *>().size(), 0);
        QCOMPARE(credentials.loadCalls, 0);
        // This is a real pane: splitting uses another local transport, not SSH.
        workspace->splitActivePane(Qt::Horizontal);
        QCOMPARE(workspace->activePaneCount(), 2);
        QTRY_COMPARE(workspace->findChildren<SshSession *>().size(), 2);
        for (auto *source : workspace->findChildren<SshSession *>()) {
            QTRY_VERIFY(source->isConnected());
            QCOMPARE(source->profile().connectionMode, ConnectionMode::Local);
            QCOMPARE(source->profile().localDirectory, directory.path());
        }
        const auto confirm = AppSettings::value("tabs/confirmClose");
        const auto restore = qScopeGuard([&] {AppSettings::instance()->setValue("tabs/confirmClose", confirm);});
        AppSettings::instance()->setValue("tabs/confirmClose", true);
        QTimer::singleShot(0, [] {
            auto *dialog = qobject_cast<QMessageBox *>(QApplication::activeModalWidget()); QVERIFY(dialog);
            QCOMPARE(dialog->defaultButton(), dialog->button(QMessageBox::Cancel));
            dialog->button(QMessageBox::Cancel)->click();
        });
        workspace->sessionTabs()->tabCloseRequested(0);
        QCOMPARE(workspace->sessionCount(), 1); QVERIFY(session->isConnected());
        AppSettings::instance()->setValue("tabs/confirmClose", false);
        workspace->sessionTabs()->tabCloseRequested(0);
        QCOMPARE(workspace->sessionCount(), 0); QVERIFY(!session->isConnected());
#endif
    }

    void localConnectionFileOperationsAndCancellationAreBounded()
    {
#ifdef Q_OS_WIN
        QSKIP("POSIX fixture only");
#else
        using namespace noxshell;
        QTemporaryDir directory; QVERIFY(directory.isValid());
        MemoryCredentialStore credentials; SshSession session(nullptr, &credentials);
        auto profile = local::profile(); profile.remoteShell = "/bin/sh";
        profile.localShellArguments = {"-c", "printf 'fixture-ready\\n'; IFS= read -r value"};
        profile.localDirectory = directory.path();
        QSignalSpy ssh(&session, &SshSession::connectRequested), passwords(&session, &SshSession::passwordRequired);
        session.connectTo(profile); QTRY_VERIFY(session.isConnected());
        QSignalSpy written(&session, &SshSession::remoteFileWritten), read(&session, &SshSession::remoteFileRead);
        QSignalSpy failed(&session, &SshSession::remoteFileWriteFailed), operations(&session, &SshSession::fileOperationFinished);
        const auto path = directory.filePath("local.txt");
        session.writeFile(path, "original", false); QTRY_COMPARE(written.count(), 1);
        session.readFile(path); QTRY_COMPARE(read.count(), 1);
        QCOMPARE(read.last()[2].toByteArray(), QByteArray("original"));
        session.writeFile(path, "forbidden", false); QTRY_COMPARE(failed.count(), 1);
        session.createDirectory(directory.filePath("empty")); QTRY_COMPARE(operations.count(), 1);
        session.renamePath(path, directory.filePath("renamed.txt")); QTRY_COMPARE(operations.count(), 2);
        session.uploadFile(directory.filePath("renamed.txt"), directory.filePath("copied.txt"));
        QTRY_COMPARE(operations.count(), 3);
        QFile copied(directory.filePath("copied.txt")); QVERIFY(copied.open(QIODevice::ReadOnly));
        QCOMPARE(copied.readAll(), QByteArray("original")); copied.close();
        // Use the real temporary path: deletion intentionally refuses symlink
        // parents such as macOS /var -> /private/var.
        session.removePath(QFileInfo(directory.filePath("empty")).canonicalFilePath(), true); QTRY_COMPARE(operations.count(), 4);
        QVERIFY(!QFileInfo::exists(directory.filePath("empty")));
        QVERIFY(QFile::link(directory.filePath("renamed.txt"), directory.filePath("link")));
        session.writeFile(directory.filePath("link"), "no-link-write"); QTRY_COMPARE(failed.count(), 2);
        QSignalSpy samples(&session, &SshSession::metricSampleReceived);
        session.requestMetrics(); QTRY_COMPARE_WITH_TIMEOUT(samples.count(), 1, 4000);
        auto sample = qvariant_cast<MetricSample>(samples.last()[0]);
        QVERIFY(sample.memoryTotalBytes > 0); QVERIFY(sample.uptimeSeconds > 0);
        session.requestMetrics(); QTRY_COMPARE_WITH_TIMEOUT(samples.count(), 2, 4000);
        QVERIFY(qvariant_cast<MetricSample>(samples.last()[0]).cpuReady);
        // Cancellation never commits a partially copied file over an existing one.
        QFile big(directory.filePath("large")); QVERIFY(big.open(QIODevice::WriteOnly));
        big.write(QByteArray(128 * 1024, 'x')); big.close();
        session.setTransferRateLimit(1024);
        QSignalSpy tasks(&session, &SshSession::transferTaskChanged);
        session.uploadFile(big.fileName(), copied.fileName());
        QTRY_VERIFY(!tasks.isEmpty());
        const auto task = qvariant_cast<FileTransferTask>(tasks.last()[0]);
        session.cancelTransfer(task.id);
        QTRY_VERIFY_WITH_TIMEOUT([&] {
            for (const auto &args : tasks)
                if (qvariant_cast<FileTransferTask>(args[0]).state == TransferState::Canceled) return true;
            return false;
        }(), 2500);
        QVERIFY(copied.open(QIODevice::ReadOnly)); QCOMPARE(copied.readAll(), QByteArray("original")); copied.close();
        // Put another throttled copy ahead of the write, so cancellation is deterministic.
        session.uploadFile(big.fileName(), directory.filePath("cancel-before-write"));
        session.writeFile(directory.filePath("stale"), "must-not-commit");
        session.disconnectFromHost();
        QTest::qWait(80);
        QVERIFY(!QFileInfo::exists(directory.filePath("stale")));
        QCOMPARE(ssh.count(), 0); QCOMPARE(passwords.count(), 0); QCOMPARE(credentials.loadCalls, 0);
#endif
    }

    void localAgentPtyAndMcpBridgeStayInTheCurrentPane()
    {
        using namespace noxshell;
        QString socketError;
        if (!localSocketAvailable(&socketError))
            QSKIP(qPrintable(QStringLiteral("Local sockets unavailable: ") + socketError));
        QTemporaryDir directory;QVERIFY(directory.isValid());
        LocalAgentProcess process;QSignalSpy output(&process,&LocalAgentProcess::outputReceived);QSignalSpy finished(&process,&LocalAgentProcess::finished);
#ifndef Q_OS_WIN
        QVERIFY(process.start("/bin/sh",{"-c","printf 'local-agent-ready\\n'; IFS= read -r value; printf 'received:%s\\n' \"$value\"; exit 7"},directory.path()));
        process.resize(91,31);QTRY_VERIFY_WITH_TIMEOUT([&]{for(const auto &row:output)if(row.first().toByteArray().contains("local-agent-ready"))return true;return false;}(),1500);
        process.write("pane-input\n");QTRY_COMPARE_WITH_TIMEOUT(finished.size(),1,2000);QCOMPARE(finished.first().first().toInt(),7);
        QByteArray captured;for(const auto &row:output)captured+=row.first().toByteArray();QVERIFY(captured.contains("received:pane-input"));
#else
        QSKIP("PTY bridge test currently uses the POSIX test fixture");
#endif
        const auto socketPath=directory.filePath("bridge.sock"),configPath=directory.filePath("bridge.json");
        QLocalServer server;server.setSocketOptions(QLocalServer::UserAccessOption);QVERIFY(server.listen(socketPath));
        const QByteArray token=QByteArray(64,'a');QVERIFY(writeTextFile(configPath,QString::fromUtf8(QJsonDocument(QJsonObject{{"socket",socketPath},{"token",QString::fromLatin1(token)}}).toJson())));
        QProcess helper;helper.start(QCoreApplication::applicationFilePath(),{"--agent-mcp",configPath});QVERIFY(helper.waitForStarted(2000));
        helper.write("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{\"protocolVersion\":\"2024-11-05\"}}\n");
        helper.write("{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/list\"}\n");
        helper.write("{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"tools/call\",\"params\":{\"name\":\"ssh_execute\",\"arguments\":{\"command\":\"uname -a\"}}}\n");
        QTRY_VERIFY_WITH_TIMEOUT(server.hasPendingConnections(),2000);auto *client=server.nextPendingConnection();QVERIFY(client);
        QTRY_VERIFY_WITH_TIMEOUT(client->canReadLine(),2000);const auto bridgeRequest=QJsonDocument::fromJson(client->readLine()).object();
        QCOMPARE(bridgeRequest.value("token").toString(),QString::fromLatin1(token));QCOMPARE(bridgeRequest.value("command").toString(),QString("uname -a"));
        client->write(QJsonDocument(QJsonObject{{"text","exitCode: 0\\nLinux fixture"}}).toJson(QJsonDocument::Compact)+"\n");client->flush();
        QTRY_VERIFY_WITH_TIMEOUT(helper.canReadLine(),2000);
        auto initialize=QJsonDocument::fromJson(helper.readLine()).object();QCOMPARE(initialize.value("result").toObject().value("serverInfo").toObject().value("name").toString(),QString("noxshell-agent"));
        QTRY_VERIFY_WITH_TIMEOUT(helper.canReadLine(),2000);const auto listed=QJsonDocument::fromJson(helper.readLine()).object();QCOMPARE(listed.value("result").toObject().value("tools").toArray().first().toObject().value("name").toString(),QString("ssh_execute"));
        QTRY_VERIFY_WITH_TIMEOUT(helper.canReadLine(),2000);const auto called=QJsonDocument::fromJson(helper.readLine()).object();QCOMPARE(called.value("result").toObject().value("isError").toBool(),false);QVERIFY(called.value("result").toObject().value("content").toArray().first().toObject().value("text").toString().contains("Linux fixture"));
        helper.closeWriteChannel();QTRY_COMPARE_WITH_TIMEOUT(helper.state(),QProcess::NotRunning,2500);QCOMPARE(helper.exitCode(),0);
    }

    void localAgentLaunchUsesLocalCliAndConfirmsRemoteCommands()
    {
#ifdef Q_OS_WIN
        QSKIP("Uses a synthetic POSIX CLI, never a real coding agent");
#else
        using namespace noxshell;using namespace noxshell::ui;SettingsGuard guard;
        QString socketError;
        if (!localSocketAvailable(&socketError))
            QSKIP(qPrintable(QStringLiteral("Local sockets unavailable: ") + socketError));
        QTemporaryDir directory;QVERIFY(directory.isValid());
        const auto cli=directory.filePath("codex");QVERIFY(writeTextFile(cli,"#!/bin/sh\nprintf 'LOCAL_FIXTURE:%s\\n' \"$PWD\"\nprintf 'ARG:%s\\n' \"$@\"\nwhile IFS= read -r line; do printf 'INPUT:%s\\n' \"$line\"; done\n"));
        QVERIFY(QFile::setPermissions(cli,QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner));
        const auto previousPath=qgetenv("PATH");qputenv("PATH",directory.path().toUtf8()+":"+previousPath);
        const auto restoreEnv=qScopeGuard([&]{qputenv("PATH",previousPath);});
        const bool wasTest=QStandardPaths::isTestModeEnabled();QStandardPaths::setTestModeEnabled(true);
        const auto restorePaths=qScopeGuard([&]{QStandardPaths::setTestModeEnabled(wasTest);});
        MemoryCredentialStore credentials;SshSession shell(nullptr,&credentials);
        QObject::disconnect(&shell,&SshSession::connectRequested,nullptr,nullptr);
        QObject::disconnect(&shell,&SshSession::serverToolRequested,nullptr,nullptr);
        QSignalSpy connects(&shell,&SshSession::connectRequested),commands(&shell,&SshSession::serverToolRequested),rawInput(&shell,&SshSession::inputRequested);
        ServerProfile profile;profile.id="local-agent-synthetic-test";profile.name="Test";profile.user="fixture";profile.host="192.0.2.19";profile.password="synthetic-ssh-secret";profile.connectionMode=ConnectionMode::Ssh;
        shell.connectTo(profile);QCOMPARE(connects.size(),1);
        QVERIFY(QMetaObject::invokeMethod(&shell,"handleConnectionChanged",Qt::DirectConnection,Q_ARG(bool,true),Q_ARG(QString,QString("synthetic connected")),Q_ARG(quint64,connects.first().at(1).toULongLong())));
        AgentPanel panel(&shell,nullptr,&credentials);auto *selector=panel.findChild<QComboBox*>("agentSelector");selector->setCurrentIndex(selector->findData("codex"));panel.resize(1000,500);panel.show();
        panel.findChild<QPushButton*>("agentStart")->click();QVERIFY(panel.localProcess()->isRunning());QVERIFY(panel.taskRunning());
        const auto workspace=panel.workspaceDirectory();const auto cleanup=qScopeGuard([&]{panel.findChild<QPushButton*>("agentStop")->click();QDir(workspace).removeRecursively();});
        QFile instructions(workspace+"/AGENTS.md");QVERIFY(instructions.open(QIODevice::ReadOnly));
        const auto guidance=QString::fromUtf8(instructions.readAll());instructions.close();
        QVERIFY(guidance.contains("默认使用简体中文"));QVERIFY(guidance.contains("不要重复大段工具输出"));
        QVERIFY(guidance.contains("原始报错保留原文"));QVERIFY(guidance.contains("`ssh_execute`"));
        QVERIFY(guidance.contains("逐条确认"));QVERIFY(guidance.contains("不得代替用户授权"));
        QVERIFY(!guidance.contains("synthetic-ssh-secret"));
        auto *terminal=panel.findChild<TerminalView*>("agentTerminal");QTRY_VERIFY_WITH_TIMEOUT(terminal->plainText().contains("--agent-mcp"),2000);
        QVERIFY(!terminal->plainText().contains("synthetic-ssh-secret"));QCOMPARE(rawInput.size(),0);QCOMPARE(connects.size(),1);QCOMPARE(credentials.loadCalls,0);
        QFile bridgeFile(workspace+"/.noxshell-bridge.json");QVERIFY(bridgeFile.open(QIODevice::ReadOnly));const auto bytes=bridgeFile.readAll();bridgeFile.close();QVERIFY(!bytes.contains("synthetic-ssh-secret"));
        const auto bridge=QJsonDocument::fromJson(bytes).object();const auto socketPath=bridge.value("socket").toString();
        QLocalSocket rejected;rejected.connectToServer(socketPath);QVERIFY(rejected.waitForConnected(1000));
        rejected.write("{\"token\":\"wrong\",\"command\":\"echo forbidden\"}\n");rejected.flush();QTRY_VERIFY_WITH_TIMEOUT(rejected.canReadLine(),1000);QVERIFY(rejected.readLine().contains("error"));QCOMPARE(commands.size(),0);
        QTimer responder;bool sawComplete=false;const auto longCommand=QString("printf '%1'\n").arg(QString(5000,'x'));
        connect(&responder,&QTimer::timeout,&panel,[&]{auto *dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget());if(!dialog)return;if(auto *preview=dialog->findChild<QPlainTextEdit*>("agentCommandPreview")){sawComplete=preview->toPlainText()==longCommand;dialog->reject();}});responder.start(5);
        QLocalSocket canceled;canceled.connectToServer(socketPath);QVERIFY(canceled.waitForConnected(1000));
        canceled.write(QJsonDocument(QJsonObject{{"token",bridge.value("token")},{"command",longCommand}}).toJson(QJsonDocument::Compact)+"\n");canceled.flush();
        QTRY_VERIFY_WITH_TIMEOUT(canceled.canReadLine(),1500);QVERIFY(sawComplete);QVERIFY(canceled.readLine().contains("error"));QCOMPARE(commands.size(),0);responder.stop();
        responder.disconnect(&panel);connect(&responder,&QTimer::timeout,&panel,[&]{if(auto *dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget()))if(dialog->findChild<QPlainTextEdit*>("agentCommandPreview"))dialog->accept();});responder.start(5);
        bool wrapperWorked=false;
        const auto commandHandler=connect(&shell,&SshSession::serverToolRequested,&panel,[&](quint64 request,const QByteArray &wire){
            QProcess helper;helper.start("/bin/sh",{"-c",QString::fromUtf8(wire)});if(!helper.waitForStarted(1000))return;
            helper.waitForFinished(3000);const auto output=helper.readAllStandardOutput();const auto parsed=QJsonDocument::fromJson(output).object();
            wrapperWorked=QByteArray::fromBase64(parsed.value("stdout").toString().toLatin1())=="approved-local-fixture";
            QTimer::singleShot(10,&shell,[&,request,output]{QVERIFY(QMetaObject::invokeMethod(&shell,"handleServerToolFinished",Qt::DirectConnection,Q_ARG(quint64,request),Q_ARG(QByteArray,output),Q_ARG(QString,QString{})));});
        });
        QLocalSocket approved;approved.connectToServer(socketPath);QVERIFY(approved.waitForConnected(1000));approved.write(QJsonDocument(QJsonObject{{"token",bridge.value("token")},{"command","printf approved-local-fixture"}}).toJson(QJsonDocument::Compact)+"\n");approved.flush();
        QTRY_VERIFY_WITH_TIMEOUT(approved.canReadLine(),5000);QVERIFY(wrapperWorked);QVERIFY(approved.readLine().contains("approved-local-fixture"));QCOMPARE(commands.size(),1);
        QObject::disconnect(commandHandler);
        connect(&shell,&SshSession::serverToolRequested,&panel,[&](quint64 request,const QByteArray &){
            QTimer::singleShot(10,&shell,[&,request]{QVERIFY(QMetaObject::invokeMethod(&shell,"handleServerToolFinished",Qt::DirectConnection,Q_ARG(quint64,request),Q_ARG(QByteArray,QByteArray("python3: command not found")),Q_ARG(QString,QString{})));});
        });
        QLocalSocket malformed;malformed.connectToServer(socketPath);QVERIFY(malformed.waitForConnected(1000));malformed.write(QJsonDocument(QJsonObject{{"token",bridge.value("token")},{"command","printf invalid-response-fixture"}}).toJson(QJsonDocument::Compact)+"\n");malformed.flush();
        QTRY_VERIFY_WITH_TIMEOUT(malformed.canReadLine(),2000);QVERIFY(QJsonDocument::fromJson(malformed.readLine()).object().contains("error"));QCOMPARE(commands.size(),2);responder.stop();
        responder.disconnect(&panel);connect(&responder,&QTimer::timeout,&panel,[&]{if(auto *dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget()))if(dialog->findChild<QPlainTextEdit*>("agentCommandPreview")){panel.findChild<QPushButton*>("agentStop")->click();dialog->accept();}});responder.start(5);
        QLocalSocket stopped;stopped.connectToServer(socketPath);QVERIFY(stopped.waitForConnected(1000));stopped.write(QJsonDocument(QJsonObject{{"token",bridge.value("token")},{"command","printf must-not-run-after-stop"}}).toJson(QJsonDocument::Compact)+"\n");stopped.flush();
        QTRY_VERIFY_WITH_TIMEOUT(!panel.localProcess()->isRunning(),2000);responder.stop();QCOMPARE(commands.size(),2);
        QVERIFY(!QFile::exists(workspace+"/.noxshell-bridge.json"));QVERIFY(shell.isConnected());QCOMPARE(connects.size(),1);QCOMPARE(rawInput.size(),0);
#endif
    }

    void sshProxyTunnelHandshakes()
    {
        using namespace noxshell;
        QString socketError;
        if (!loopbackTcpAvailable(&socketError))
            QSKIP(qPrintable(QStringLiteral("Loopback TCP unavailable: ") + socketError));
        for(int kind=0;kind<5;++kind){
            std::promise<quint16> portPromise;auto future=portPromise.get_future();
            auto server=std::async(std::launch::async,[&portPromise,kind]{
                QTcpServer listener;if(!listener.listen(QHostAddress::LocalHost, 0)){portPromise.set_value(0);return false;}portPromise.set_value(listener.serverPort());
                if(!listener.waitForNewConnection(3000))return false;std::unique_ptr<QTcpSocket> socket(listener.nextPendingConnection());
                auto read=[&](int length){QByteArray b;while(b.size()<length){if(!socket->bytesAvailable()&&!socket->waitForReadyRead(2000))break;b+=socket->read(length-b.size());}return b;};
                auto send=[&](const QByteArray &b){socket->write(b);return socket->waitForBytesWritten(1000);};
                if(kind<2){QByteArray b;while(!b.endsWith("\r\n\r\n")&&b.size()<16384){auto next=read(1);if(next.isEmpty())return false;b+=next;}
                    if(!b.startsWith("CONNECT target.example:22 HTTP/1.1")||!b.contains("Proxy-Authorization: Basic dXNlcjpwYXNz"))return false;
                    send(kind==0?"HTTP/1.1 200 Connection established\r\n\r\nSSH-2.0-fixture\r\n":"HTTP/1.1 407 Denied\r\n\r\n");
                }else{
                    if(read(4)!=QByteArray::fromHex("05020002"))return false;if(!send(QByteArray::fromHex("0502")))return false;
                    if(read(11)!=QByteArray::fromHex("0104757365720470617373"))return false;if(!send(QByteArray::fromHex("0100")))return false;
                    const auto prefix=read(4);if(prefix.size()!=4)return false;
                    if(kind==4){if(prefix!=QByteArray::fromHex("05010004")||read(18)!=QByteArray::fromHex("000000000000000000000000000000010016"))return false;}
                    else{if(prefix!=QByteArray::fromHex("05010003"))return false;const auto n=read(1);if(n.isEmpty()||read(quint8(n[0])+2)!=QByteArray("target.example\0\x16",16))return false;}
                    send(kind==3?QByteArray::fromHex("05050001000000000000"):QByteArray::fromHex("05000001000000000000")+"SSH-2.0-fixture\r\n");
                }
                socket->disconnectFromHost();return true;
            });
            const auto port=future.get();QVERIFY(port);QTcpSocket client;client.setProxy(QNetworkProxy::NoProxy);client.connectToHost(QHostAddress::LocalHost,port);QVERIFY(client.waitForConnected(2000));
            QString error;QNetworkProxy proxy(kind<2?QNetworkProxy::HttpProxy:QNetworkProxy::Socks5Proxy,"127.0.0.1",port,"user","pass");
            const bool ok=negotiateProxyTunnel(client.socketDescriptor(),proxy,kind==4?"::1":"target.example",22,3000,[]{return false;},error);
            QCOMPARE(ok,kind!=1&&kind!=3);QVERIFY(server.get());
            if(ok){if(!client.bytesAvailable())client.waitForReadyRead(1000);QVERIFY(client.readAll().startsWith("SSH-2.0-fixture"));QVERIFY(error.isEmpty());}else QVERIFY(!error.isEmpty());
        }
    }

    void terminalInputSourcePolicyRespectsManualChoiceAndFailures()
    {
        using namespace noxshell::ui;
        QString current = QStringLiteral("pinyin");
        QString ascii = QStringLiteral("abc");
        QStringList selections;
        bool succeeds = true;
        TerminalInputSourceBackend backend{
            [&] { return current; }, [&] { return current == ascii; }, [&] { return ascii; },
            [&](const QString &source) { selections << source; if (succeeds) current = source; return succeeds; }};
        TerminalInputSourceScope scope;
        scope.enter(false, backend);
        QVERIFY(selections.isEmpty());
        scope.enter(true, backend);
        QCOMPARE(current, ascii);
        scope.enter(true, backend);
        QCOMPARE(selections.size(), 1);
        scope.leave(true, backend);
        QCOMPARE(current, QStringLiteral("pinyin"));
        scope.enter(true, backend);
        current = QStringLiteral("manual-chinese");
        scope.leave(true, backend);
        QCOMPARE(current, QStringLiteral("manual-chinese"));
        scope.enter(true, backend);
        scope.leave(false, backend); // Never change another app's input source.
        QCOMPARE(current, ascii);
        selections.clear();
        scope.enter(true, backend); // Already ASCII: no unnecessary selection.
        scope.leave(true, backend);
        QVERIFY(selections.isEmpty());
        current = QStringLiteral("pinyin");
        succeeds = false;
        scope.enter(true, backend);
        scope.leave(true, backend);
        QCOMPARE(selections.size(), 1);
        QCOMPARE(current, QStringLiteral("pinyin"));
        selections.clear();
        ascii.clear();
        scope.enter(true, backend);
        QVERIFY(selections.isEmpty());
    }

    void terminalNativeMarkedTextEscapeAndCommit()
    {
#ifdef Q_OS_MACOS
        if (QApplication::platformName() != QStringLiteral("cocoa")) QSKIP("Requires native Cocoa text input");
        noxshell::ui::TerminalView view;
        view.resize(640, 260);
        view.show();
        view.activateWindow();
        view.setFocus();
        QVERIFY(QTest::qWaitForWindowActive(&view));
        QSignalSpy input(&view, &noxshell::ui::TerminalView::inputGenerated);
        const auto before = view.grab().toImage();
        QVERIFY(nativeProbeTerminalMarkText(&view, QStringLiteral("pinyin")));
        QCOMPARE(input.count(), 0);
        QVERIFY(view.grab().toImage() != before);
        QVERIFY(nativeProbeTerminalEscape(&view));
        QCOMPARE(input.count(), 1);
        QCOMPARE(input.takeFirst().at(0).toByteArray(), QByteArray("\x1b"));
        QCOMPARE(view.grab().toImage(), before);
        QVERIFY(nativeProbeTerminalMarkText(&view, QStringLiteral("zhongwen")));
        QVERIFY(nativeProbeTerminalCommitText(&view, QStringLiteral("中文")));
        QCOMPARE(input.count(), 1);
        QCOMPARE(input.first().at(0).toByteArray(), QStringLiteral("中文").toUtf8());
        input.clear();
        // The native route must preserve Qt object filters: an open history
        // panel consumes its first Esc; only the next Esc reaches the session.
        class ConsumeEscape final : public QObject {
            bool eventFilter(QObject *, QEvent *event) override {
                return event->type() == QEvent::KeyPress
                    && static_cast<QKeyEvent *>(event)->key() == Qt::Key_Escape;
            }
        } filter;
        view.installEventFilter(&filter);
        QVERIFY(nativeProbeTerminalEscape(&view));
        QCOMPARE(input.count(), 0);
        view.removeEventFilter(&filter);
        QVERIFY(nativeProbeTerminalEscape(&view));
        QCOMPARE(input.count(), 1);
        QCOMPARE(input.first().at(0).toByteArray(), QByteArray("\x1b"));
#else
        QSKIP("Requires macOS");
#endif
    }

    void terminalViewReportsSubmittedCommandAfterEditing()
    {
        noxshell::ui::TerminalView view;
        QSignalSpy commandSpy(&view, &noxshell::ui::TerminalView::commandSubmitted);
        view.resize(640, 240);
        view.show();
        view.setFocus();
        QTest::keyClicks(&view, QStringLiteral("cd /vaz"));
        QTest::keyClick(&view, Qt::Key_Backspace);
        QTest::keyClick(&view, Qt::Key_R);
        QTest::keyClick(&view, Qt::Key_Return);
        QCOMPARE(commandSpy.count(), 1);
        QCOMPARE(commandSpy.first().at(0).toString(), QStringLiteral("cd /var"));
    }

    void terminalInputClearsSelectionAndUsesThinCursor()
    {
        noxshell::ui::TerminalView view;
        view.resize(480, 180);
        view.show();
        view.feedText(QStringLiteral("[root@linux ~]# wrong"));
        QTest::qWait(20);

        const auto cellSize = view.cellSize();
        const int cellWidth = qCeil(cellSize.width());
        const int cellHeight = qCeil(cellSize.height());
        const auto origin = view.contentOrigin().toPoint();
        QTest::mousePress(&view, Qt::LeftButton, Qt::NoModifier,
            origin + QPoint(cellWidth / 2, cellHeight / 2));
        QTest::mouseMove(&view, origin + QPoint(cellWidth * 6, cellHeight / 2));
        QTest::mouseRelease(&view, Qt::LeftButton, Qt::NoModifier,
            origin + QPoint(cellWidth * 6, cellHeight / 2));
        QVERIFY(!view.selectedText().isEmpty());

        QSignalSpy inputSpy(&view, &noxshell::ui::TerminalView::inputGenerated);
        view.setFocus();
        QTest::keyClick(&view, Qt::Key_Backspace);
        QCOMPARE(inputSpy.count(), 1);
        QCOMPARE(inputSpy.first().at(0).toByteArray(), QByteArray(1, '\x7f'));
        QVERIFY(view.selectedText().isEmpty());
    }

    void terminalBackspaceEchoErasesOneCharacterWithoutLeavingReverseVideo()
    {
        noxshell::ui::VtTerminalModel model(40, 3);
        model.feed(QStringLiteral("[root@localhost ~]# 123"));
        model.feed(QStringLiteral("\b\x1b[K\b\x1b[K\b\x1b[K"));
        QCOMPARE(model.plainText(), QStringLiteral("[root@localhost ~]#"));
        QCOMPARE(model.cursorColumn(), 20);
        QVERIFY(!model.reverseVideo());

        model.feed(QStringLiteral("X\x1b[1K"));
        QVERIFY(model.plainText().isEmpty());

        model.feed(QStringLiteral("\x1b[?5h\x1b[?5l"));
        QVERIFY(!model.reverseVideo());
        for (int column = model.cursorColumn(); column < model.columns(); ++column) {
            QCOMPARE(model.cell(0, column).background, QColor(QStringLiteral("#0C1825")));
            QVERIFY(!model.cell(0, column).inverse);
        }
    }

    void emptyHostSidebarShowsAddHintInsteadOfBlankList()
    {
        noxshell::ui::HostSidebar sidebar;
        sidebar.show();
        auto *tree = sidebar.findChild<QTreeWidget *>(QStringLiteral("hostList"));
        QVERIFY(tree);
        QCOMPARE(sidebar.servers().size(), 0);
        QCOMPARE(tree->topLevelItemCount(), 1);
        QVERIFY(tree->topLevelItem(0)->text(0).contains(QStringLiteral("新建分组")));
        QVERIFY(!(tree->topLevelItem(0)->flags() & Qt::ItemIsSelectable));
    }

    void hostSidebarSelectsWithoutConnectingAndActivatesOnDoubleClick()
    {
        noxshell::ServerProfile profile;
        profile.id = QStringLiteral("sidebar-host");
        profile.name = QStringLiteral("sidebar-host");
        profile.host = QStringLiteral("192.0.2.10");
        profile.group = QStringLiteral("生产环境");
        noxshell::ui::HostSidebar sidebar({profile}, {QStringLiteral("生产环境"), QStringLiteral("测试环境")});
        QSignalSpy selectedSpy(&sidebar, &noxshell::ui::HostSidebar::serverSelected);
        QSignalSpy connectSpy(&sidebar, &noxshell::ui::HostSidebar::serverConnectRequested);
        QSignalSpy groupChangedSpy(&sidebar, &noxshell::ui::HostSidebar::serverGroupChanged);
        QSignalSpy addInGroupSpy(&sidebar, &noxshell::ui::HostSidebar::addServerInGroupRequested);
        QSignalSpy addRdpInGroupSpy(&sidebar, &noxshell::ui::HostSidebar::addRdpServerInGroupRequested);
        sidebar.show();
        sidebar.selectFirstServer();
        QCOMPARE(selectedSpy.count(), 1);
        QCOMPARE(connectSpy.count(), 0);

        auto *tree = sidebar.findChild<QTreeWidget *>(QStringLiteral("hostList"));
        QVERIFY(tree);
        QCOMPARE(tree->topLevelItemCount(), 2);
        QCOMPARE(tree->topLevelItem(0)->childCount(), 1);
        QCOMPARE(tree->topLevelItem(1)->childCount(), 0);
        QVERIFY(tree->topLevelItem(0)->isExpanded());
        QVERIFY(tree->dragEnabled());
        QVERIFY(tree->acceptDrops());
        auto *search = sidebar.findChild<QLineEdit *>(QStringLiteral("hostSearch"));
        auto *addButton = sidebar.findChild<QPushButton *>(QStringLiteral("hostAddButton"));
        QVERIFY(search);
        QVERIFY(addButton);
        QVERIFY(addButton->menu());
        QVERIFY(sidebar.findChild<QAction *>(QStringLiteral("hostAddSshAction")));
        QVERIFY(sidebar.findChild<QAction *>(QStringLiteral("hostAddRdpAction")));
        QVERIFY(addButton->mapTo(&sidebar, QPoint{}).y() < search->mapTo(&sidebar, QPoint{}).y());
        auto *hostItem = tree->topLevelItem(0)->child(0);
        QCOMPARE(tree->columnCount(), 7);
        QVERIFY(!tree->isHeaderHidden());
        QCOMPARE(hostItem->text(0), QStringLiteral("sidebar-host"));
        QCOMPARE(hostItem->text(1), QStringLiteral("192.0.2.10"));
        QCOMPARE(hostItem->text(2), QStringLiteral("22"));
        QCOMPARE(hostItem->text(4), QStringLiteral("SSH"));
        QCOMPARE(hostItem->text(5), QStringLiteral("密码"));
        QVERIFY(hostItem->sizeHint(0).height() <= 42);
        QVERIFY(!hostItem->toolTip(0).contains(QStringLiteral("离线")));
        QVERIFY(!hostItem->toolTip(0).contains(QStringLiteral("在线")));
        QVERIFY(sidebar.setServerState(profile.id, noxshell::ServerState::Online));
        tree->itemDoubleClicked(hostItem, 1);
        QCOMPARE(connectSpy.count(), 1);
        QCOMPARE(qvariant_cast<noxshell::ServerProfile>(connectSpy.first().at(0)).id, profile.id);
        QVERIFY(sidebar.moveServerToGroup(profile.id, QStringLiteral("测试环境")));
        QCOMPARE(groupChangedSpy.count(), 1);
        QCOMPARE(sidebar.servers().first().group, QStringLiteral("测试环境"));
        QCOMPARE(tree->topLevelItem(0)->childCount(), 0);
        QCOMPARE(tree->topLevelItem(1)->childCount(), 1);
        QVERIFY(sidebar.findChild<QAction *>(QStringLiteral("hostConnectAction")));
        QVERIFY(sidebar.findChild<QAction *>(QStringLiteral("hostDuplicateAction")));
        QVERIFY(sidebar.findChild<QAction *>(QStringLiteral("hostDeleteAction")));
        QVERIFY(sidebar.findChild<QAction *>(QStringLiteral("hostNewGroupAction")));
        auto *newConnection = sidebar.findChild<QAction *>(QStringLiteral("hostNewConnectionAction"));
        QVERIFY(newConnection);
        QCOMPARE(newConnection->text(), QStringLiteral("新建连接"));
        tree->customContextMenuRequested(tree->visualItemRect(tree->topLevelItem(1)).center());
        QVERIFY(newConnection->isVisible());
        auto *newSshConnection = sidebar.findChild<QAction *>(QStringLiteral("hostNewSshConnectionAction"));
        auto *newRdpConnection = sidebar.findChild<QAction *>(QStringLiteral("hostNewRdpConnectionAction"));
        QVERIFY(newSshConnection);
        QVERIFY(newRdpConnection);
        newSshConnection->trigger();
        QCOMPARE(addInGroupSpy.count(), 1);
        QCOMPARE(addInGroupSpy.first().at(0).toString(), QStringLiteral("测试环境"));
        newRdpConnection->trigger();
        QCOMPARE(addRdpInGroupSpy.count(), 1);
        QCOMPARE(addRdpInGroupSpy.first().at(0).toString(), QStringLiteral("测试环境"));
        QVERIFY(sidebar.findChild<QAction *>(QStringLiteral("hostRenameGroupAction")));
        QVERIFY(sidebar.findChild<QAction *>(QStringLiteral("hostDeleteGroupAction")));
        QVERIFY(sidebar.findChild<QMenu *>(QStringLiteral("hostMoveGroupMenu")));
        auto *groups = sidebar.findChild<QComboBox *>(QStringLiteral("hostGroupFilter"));
        auto *summary = sidebar.findChild<QLabel *>(QStringLiteral("hostSummary"));
        QVERIFY(groups && summary);
        groups->setCurrentIndex(groups->findData(QStringLiteral("生产环境")));
        QVERIFY(tree->topLevelItem(1)->isHidden());
        QVERIFY(summary->text().contains(QStringLiteral("0 / 1")));
        groups->setCurrentIndex(groups->findData(QStringLiteral("测试环境")));
        QVERIFY(!tree->topLevelItem(1)->isHidden());
        search->setText(QStringLiteral("not-a-host"));
        QVERIFY(tree->topLevelItem(1)->isHidden());
        search->clear();
        QVERIFY(!tree->topLevelItem(1)->isHidden());
        sidebar.renameGroup(QStringLiteral("测试环境"), QStringLiteral("新测试环境"));
        QCOMPARE(groups->currentIndex(), 0);
        QVERIFY(groups->findData(QStringLiteral("测试环境")) < 0);
        QVERIFY(groups->findData(QStringLiteral("新测试环境")) > 0);
    }

    void serverListLinkHelpCopiesEncodedExample()
    {
        noxshell::ui::HostSidebar sidebar;
        sidebar.show();
        auto *help = sidebar.findChild<QToolButton *>(QStringLiteral("hostConnectionLinkHelpButton"));
        auto *local = sidebar.findChild<QPushButton *>(QStringLiteral("hostLocalTerminalButton"));
        QVERIFY(help && local && help->isVisible());
        QVERIFY(help->geometry().right() < local->geometry().left());
        QUrl copied;
        QString example;
        bool acknowledged = false;
        QTimer responder;
        connect(&responder, &QTimer::timeout, &sidebar, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog) return;
            if (dialog->objectName() == QStringLiteral("connectionLinkHelpDialog")) {
                auto *field = dialog->findChild<QLineEdit *>(QStringLiteral("connectionLinkExample"));
                auto *copy = dialog->findChild<QPushButton *>(QStringLiteral("copyConnectionLinkExample"));
                if (field && field->isReadOnly() && copy) {
                    example = field->text();
                    copy->click();
                    const auto clipboard = QApplication::clipboard()->text();
                    if (clipboard.contains(QStringLiteral("%E5"))) copied = QUrl(clipboard, QUrl::StrictMode);
                    acknowledged = copy->text() == QStringLiteral("已复制");
                }
            }
            dialog->reject();
        });
        responder.start(10);
        help->click();
        QVERIFY(acknowledged);
        QCOMPARE(copied.scheme(), QStringLiteral("noxshell"));
        QCOMPARE(copied.host(), QStringLiteral("connect"));
        const QUrlQuery query(copied);
        QCOMPARE(query.queryItemValue(QStringLiteral("group")), QStringLiteral("动态分组"));
        QCOMPARE(query.queryItemValue(QStringLiteral("name")), QStringLiteral("动态·demo"));
        QCOMPARE(query.queryItemValue(QStringLiteral("host")), QStringLiteral("192.168.0.1"));
        QCOMPARE(query.queryItemValue(QStringLiteral("cred")), QStringLiteral("动态"));
        QCOMPARE(query.queryItems().size(), 4);
        QCOMPARE(example, copied.toDisplayString());
    }

    void ungroupedHostsStayAtSidebarTopLevel()
    {
        noxshell::ServerProfile profile;
        profile.id = QStringLiteral("ungrouped-host");
        profile.name = QStringLiteral("无分组主机");
        profile.host = QStringLiteral("192.0.2.30");
        profile.group.clear();
        noxshell::ui::HostSidebar sidebar({profile}, {QStringLiteral("demo")});
        sidebar.show();

        auto *tree = sidebar.findChild<QTreeWidget *>(QStringLiteral("hostList"));
        QVERIFY(tree);
        QCOMPARE(tree->topLevelItemCount(), 2);
        auto *hostItem = tree->topLevelItem(0);
        QVERIFY(hostItem);
        QCOMPARE(hostItem->childCount(), 0);
        QVERIFY(!hostItem->parent());
        QCOMPARE(hostItem->text(0), QStringLiteral("无分组主机"));
        QVERIFY(!tree->topLevelItem(0)->text(0).contains(QStringLiteral("未分组")));
        QVERIFY(tree->topLevelItem(1)->text(0).startsWith(QStringLiteral("demo")));

        sidebar.selectFirstServer();
        QCOMPARE(tree->currentItem(), hostItem);
    }

    void rdpProfilesBuildSafeNativeClientLaunches()
    {
        noxshell::ServerProfile profile;
        profile.name = QStringLiteral("Windows 办公电脑");
        profile.host = QStringLiteral("192.0.2.80");
        profile.port = 3390;
        profile.user = QStringLiteral("DOMAIN\\operator");
        profile.connectionMode = noxshell::ConnectionMode::Rdp;

        QCOMPARE(noxshell::RdpLauncher::endpoint(profile), QStringLiteral("192.0.2.80:3390"));
        const auto windows = noxshell::RdpLauncher::launchSpec(
            profile, noxshell::RdpClientPlatform::Windows);
        QCOMPARE(windows.program, QStringLiteral("mstsc.exe"));
        QVERIFY(windows.arguments.contains(QStringLiteral("/v:192.0.2.80:3390")));
        QVERIFY(windows.arguments.contains(QStringLiteral("/prompt")));
        QVERIFY(!windows.arguments.join(QLatin1Char(' ')).contains(QStringLiteral("password"), Qt::CaseInsensitive));

        const auto mac = noxshell::RdpLauncher::launchSpec(profile, noxshell::RdpClientPlatform::MacOS);
        QCOMPARE(mac.program, QStringLiteral("/usr/bin/open"));
        QCOMPARE(mac.arguments.size(), 3);
        QCOMPARE(mac.arguments.at(0), QStringLiteral("-b"));
        QCOMPARE(mac.arguments.at(1), QStringLiteral("com.microsoft.rdc.macos"));
        QVERIFY(mac.arguments.at(2).startsWith(QStringLiteral("rdp://")));
        QVERIFY(mac.arguments.at(2).contains(QStringLiteral("192.0.2.80:3390")));
        QVERIFY(mac.arguments.at(2).contains(QStringLiteral("DOMAIN")));

        profile.password = QStringLiteral("must-not-appear-in-rdp-file");
        const auto fileContents = noxshell::RdpLauncher::connectionFileContents(profile);
        QVERIFY(fileContents.contains(QStringLiteral("full address:s:192.0.2.80:3390")));
        QVERIFY(fileContents.contains(QStringLiteral("username:s:DOMAIN\\operator")));
        QVERIFY(fileContents.contains(QStringLiteral("prompt for credentials:i:0")));
        QVERIFY(!fileContents.contains(profile.password));

        profile.host = QStringLiteral("2001:db8::10");
        QCOMPARE(noxshell::RdpLauncher::endpoint(profile), QStringLiteral("[2001:db8::10]:3390"));
    }

    void rdpDialogCreatesWindowsDesktopProfileWithoutSecrets()
    {
        noxshell::ui::RdpDialog dialog;
        dialog.setAvailableGroups({QStringLiteral("办公电脑"), QStringLiteral("生产环境")});
        dialog.setInitialGroup(QStringLiteral("办公电脑"));
        auto *name = dialog.findChild<QLineEdit *>(QStringLiteral("rdpNameEditor"));
        auto *host = dialog.findChild<QLineEdit *>(QStringLiteral("rdpHostEditor"));
        auto *port = dialog.findChild<QSpinBox *>(QStringLiteral("rdpPortEditor"));
        auto *user = dialog.findChild<QLineEdit *>(QStringLiteral("rdpUserEditor"));
        auto *password = dialog.findChild<QLineEdit *>(QStringLiteral("rdpPasswordEditor"));
        auto *passwordReveal = dialog.findChild<QAction *>(QStringLiteral("rdpPasswordRevealAction"));
        auto *group = dialog.findChild<QComboBox *>(QStringLiteral("rdpGroupEditor"));
        QVERIFY(name);
        QVERIFY(host);
        QVERIFY(port);
        QVERIFY(user);
        QVERIFY(password);
        QVERIFY(passwordReveal);
        QVERIFY(group);
        QCOMPARE(port->value(), 3389);
        QCOMPARE(group->currentData().toString(), QStringLiteral("办公电脑"));
        name->setText(QStringLiteral("win-01"));
        host->setText(QStringLiteral("203.0.113.20"));
        user->setText(QStringLiteral("Administrator"));
        password->setText(QStringLiteral("rdp-secret"));
        QCOMPARE(password->echoMode(), QLineEdit::Password);
        passwordReveal->trigger();
        QCOMPARE(password->echoMode(), QLineEdit::Normal);
        const auto profile = dialog.profile();
        QCOMPARE(profile.connectionMode, noxshell::ConnectionMode::Rdp);
        QCOMPARE(profile.os, QStringLiteral("windows"));
        QCOMPARE(profile.port, static_cast<quint16>(3389));
        QCOMPARE(profile.user, QStringLiteral("Administrator"));
        QCOMPARE(profile.password, QStringLiteral("rdp-secret"));
        QVERIFY(profile.credentialRef.isEmpty());

        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        noxshell::ServerRepository repository(directory.filePath(QStringLiteral("rdp.sqlite3")), false);
        QVERIFY2(repository.initialize(), qPrintable(repository.lastError()));
        auto saved = profile;
        QVERIFY2(repository.saveServer(saved), qPrintable(repository.lastError()));
        const auto loaded = repository.loadServers();
        QCOMPARE(loaded.size(), 1);
        QCOMPARE(loaded.first().connectionMode, noxshell::ConnectionMode::Rdp);
        QCOMPARE(loaded.first().port, static_cast<quint16>(3389));
        QCOMPARE(loaded.first().user, QStringLiteral("Administrator"));
        QVERIFY(loaded.first().password.isEmpty());
    }

    void terminalCloseConfirmation_data()
    {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }

    void terminalCloseConfirmation()
    {
        QFETCH(bool, dark);
        const auto previousTheme = noxshell::ui::storedThemeMode();
        const auto restoreTheme = qScopeGuard([previousTheme] { noxshell::ui::applyApplicationTheme(previousTheme); });
        noxshell::ui::applyApplicationTheme(dark ? noxshell::ui::ThemeMode::Dark : noxshell::ui::ThemeMode::Light);
        noxshell::ui::TerminalWorkspace workspace(nullptr, nullptr);
        workspace.resize(900, 500);
        workspace.show();
        QList<noxshell::ServerProfile> profiles;
        for (int i = 0; i < 5; ++i) {
            noxshell::ServerProfile profile;
            profile.id = QStringLiteral("close-confirm-%1").arg(i);
            profile.name = QStringLiteral("服务器 <b>%1</b>").arg(i);
            profile.connectionMode = noxshell::ConnectionMode::Demo;
            profiles.append(profile);
            if (i < 3) workspace.openOrActivate(profile, true);
        }
        auto *tabs = workspace.findChild<QTabBar *>(QStringLiteral("terminalSessionTabs"));
        auto *stack = workspace.findChild<QStackedWidget *>(QStringLiteral("terminalSessionStack"));
        QVERIFY(tabs);
        QVERIFY(stack);
        auto *firstSession = stack->widget(0)->findChild<noxshell::SshSession *>();
        auto *firstOutput = stack->widget(0)->findChild<noxshell::ui::TerminalView *>();
        QVERIFY(firstSession);
        QVERIFY(firstOutput);
        QTRY_VERIFY_WITH_TIMEOUT(firstSession->isConnected(), 1000);
        workspace.openOrActivate(profiles.at(3), false);
        auto *offline = stack->widget(3)->findChild<noxshell::SshSession *>();
        QVERIFY(offline && !offline->isConnected() && !offline->isConnecting());
        QCOMPARE(answerClose([&] { tabs->tabCloseRequested(3); }), 0);
        QCOMPARE(tabs->count(), 3);
        QCOMPARE(stack->widget(0)->findChild<noxshell::SshSession *>(), firstSession);
        firstOutput->feedText(QStringLiteral("must-survive-cancel"));
        QSignalSpy closed(&workspace, &noxshell::ui::TerminalWorkspace::sessionClosed);
        auto *firstClose = tabs->tabButton(0, QTabBar::RightSide)
            ->findChild<QToolButton *>(QStringLiteral("terminalTabCloseButton"));
        QVERIFY(firstClose);
        {
            CloseDialogResponder responder(QMessageBox::Cancel);
            bool captured = true;
            responder.beforeAnswer = [&](QMessageBox *dialog) {
                const auto captureDir = qEnvironmentVariable("NOXSHELL_CLOSE_SCREENSHOT_DIR");
                if (captureDir.isEmpty()) return;
                captured = QDir().mkpath(captureDir) && dialog->grab().save(QDir(captureDir).filePath(
                    dark ? QStringLiteral("tab-close-dark.png") : QStringLiteral("tab-close-light.png")));
            };
            firstClose->click();
            QCOMPARE(responder.count, 1);
            QVERIFY(captured);
            QVERIFY(responder.safeDefault);
            QCOMPARE(responder.names, QStringList{QStringLiteral("terminalCloseConfirmation")});
            QVERIFY(responder.texts.first().contains(profiles.first().name));
        }
        {
            CloseDialogResponder responder;
            responder.escape = true;
            tabs->tabCloseRequested(0);
            QCOMPARE(responder.count, 1);
        }
        QCOMPARE(tabs->count(), 3);
        QVERIFY(firstSession->isConnected());
        QVERIFY(firstOutput->plainText().contains(QStringLiteral("must-survive-cancel")));
        QVERIFY(closed.isEmpty());
        const auto prepare = [&workspace](int index) {
            bool prepared = false;
            return QMetaObject::invokeMethod(&workspace, "prepareTabContextMenu", Qt::DirectConnection,
                Q_RETURN_ARG(bool, prepared), Q_ARG(int, index)) && prepared;
        };
        auto *closeCurrent = workspace.findChild<QAction *>(QStringLiteral("terminalCloseCurrentAction"));
        auto *closeOthers = workspace.findChild<QAction *>(QStringLiteral("terminalCloseOthersAction"));
        auto *closeAll = workspace.findChild<QAction *>(QStringLiteral("terminalCloseAllAction"));
        QVERIFY(closeCurrent);
        QVERIFY(closeOthers);
        QVERIFY(closeAll);
        QVERIFY(prepare(0));
        for (auto *action : {closeCurrent, closeOthers, closeAll}) {
            CloseDialogResponder responder(QMessageBox::Cancel);
            action->trigger();
            QCOMPARE(responder.count, 1);
            QCOMPARE(tabs->count(), 3);
            QVERIFY(closed.isEmpty());
            QVERIFY(firstSession->isConnected());
        }
        {
            CloseDialogResponder responder;
            bool plainText = false;
            responder.beforeAnswer = [&](QMessageBox *dialog) {
                plainText = dialog->textFormat() == Qt::PlainText;
                // A repeated close while confirming cannot create another dialog.
                tabs->tabCloseRequested(1);
                workspace.openOrActivate(profiles.at(3), false);
            };
            closeCurrent->trigger();
            QCOMPARE(responder.count, 1);
            QVERIFY(plainText);
        }
        QCOMPARE(tabs->count(), 3);
        QCOMPARE(closed.size(), 1);
        QCOMPARE(tabs->tabData(0).toString(), profiles.at(1).id);
        QCOMPARE(tabs->tabData(2).toString(), profiles.at(3).id);
        QVERIFY(prepare(0));
        {
            CloseDialogResponder responder;
            responder.beforeAnswer = [&](QMessageBox *) {
                // Asynchronous removal shifts indices; new tabs are not part of
                // the batch the user agreed to close.
                workspace.closeServer(profiles.at(2).id);
                workspace.openOrActivate(profiles.at(4), false);
            };
            closeOthers->trigger();
            QCOMPARE(responder.count, 1);
        }
        QCOMPARE(tabs->count(), 2);
        QCOMPARE(tabs->tabData(0).toString(), profiles.at(1).id);
        QCOMPARE(tabs->tabData(1).toString(), profiles.at(4).id);
        QCOMPARE(closed.size(), 3);
        QVERIFY(prepare(0));
        QCOMPARE(answerClose([&] { closeAll->trigger(); }), 1);
        QCOMPARE(tabs->count(), 0);
        QCOMPARE(closed.size(), 5);
    }

    void applicationWindowLifecycle()
    {
        QProcess probe;
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.remove(QStringLiteral("NOXSHELL_SSH_TEST_ENDPOINT"));
        environment.remove(QStringLiteral("NOXSHELL_TEST_NATIVE_KEYCHAIN"));
        probe.setProcessEnvironment(environment);
        probe.start(QCoreApplication::applicationFilePath(), {QStringLiteral("--window-lifecycle-probe")});
        QVERIFY(probe.waitForStarted(2000));
        QVERIFY(probe.waitForFinished(12000));
        const QByteArray output = probe.readAllStandardOutput() + probe.readAllStandardError();
        QCOMPARE(probe.exitStatus(), QProcess::NormalExit);
        QVERIFY2(probe.exitCode() == 0, qPrintable(QStringLiteral("exit %1: %2").arg(probe.exitCode()).arg(QString::fromUtf8(output))));
        QVERIFY(output.contains("NOXSHELL_WINDOW_LIFECYCLE_OK"));
    }

    void terminalTabContextMenuDuplicatesAndClosesSessions()
    {
        SettingsGuard settingsGuard;
        noxshell::AppSettings::instance()->setValue("tabs/showUser", false);
        noxshell::AppSettings::instance()->setValue("tabs/showHost", false);
        noxshell::AppSettings::instance()->setValue("tabs/maxTitleLength", 10);
        noxshell::ui::TerminalWorkspace workspace(nullptr, nullptr);
        workspace.resize(900, 500);

        auto *viewStack = workspace.findChild<QStackedWidget *>(QStringLiteral("terminalWorkspaceViewStack"));
        auto *recentPage = workspace.findChild<QWidget *>(QStringLiteral("terminalRecentPage"));
        auto *sessionsPage = workspace.findChild<QWidget *>(QStringLiteral("terminalSessionsPage"));
        auto *recentEmpty = workspace.findChild<QLabel *>(QStringLiteral("recentLoginEmpty"));
        QVERIFY(viewStack);
        QVERIFY(recentPage);
        QVERIFY(sessionsPage);
        QVERIFY(recentEmpty);
        QCOMPARE(viewStack->currentWidget(), recentPage);
        auto *tabToolbar = workspace.findChild<QWidget *>(QStringLiteral("terminalTabToolbar"));
        QVERIFY(tabToolbar);
        QVERIFY(!tabToolbar->isHidden());

        noxshell::ServerProfile first;
        first.id = QStringLiteral("tab-context-first");
        first.name = QStringLiteral("第一台超长服务器名称甲");
        first.connectionMode = noxshell::ConnectionMode::Demo;
        noxshell::ServerProfile second;
        second.id = QStringLiteral("tab-context-second");
        second.name = QStringLiteral("第二台");
        second.connectionMode = noxshell::ConnectionMode::Demo;
        workspace.openOrActivate(first, false);
        workspace.openOrActivate(second, false);
        QCOMPARE(viewStack->currentWidget(), sessionsPage);

        auto *tabs = workspace.findChild<QTabBar *>(QStringLiteral("terminalSessionTabs"));
        auto *connectAction = workspace.findChild<QAction *>(QStringLiteral("terminalConnectAction"));
        auto *disconnectAction = workspace.findChild<QAction *>(QStringLiteral("terminalDisconnectAction"));
        auto *clearAction = workspace.findChild<QAction *>(QStringLiteral("terminalClearAction"));
        auto *duplicateAction = workspace.findChild<QAction *>(QStringLiteral("terminalDuplicateAction"));
        auto *closeCurrentAction = workspace.findChild<QAction *>(QStringLiteral("terminalCloseCurrentAction"));
        auto *closeOthersAction = workspace.findChild<QAction *>(QStringLiteral("terminalCloseOthersAction"));
        auto *closeAllAction = workspace.findChild<QAction *>(QStringLiteral("terminalCloseAllAction"));
        auto *newTabButton = workspace.findChild<QToolButton *>(QStringLiteral("terminalNewTabButton"));
        QVERIFY(tabs);
        QVERIFY(connectAction);
        QVERIFY(disconnectAction);
        QVERIFY(clearAction);
        QVERIFY(duplicateAction);
        QVERIFY(closeCurrentAction);
        QVERIFY(closeOthersAction);
        QVERIFY(closeAllAction);
        QVERIFY(newTabButton);
        auto *quickConnectButton = workspace.findChild<QToolButton *>(QStringLiteral("terminalQuickConnectButton"));
        QVERIFY(quickConnectButton);
        auto *homeTabs = workspace.findChild<QTabWidget *>(QStringLiteral("connectionHomeTabs"));
        QVERIFY(homeTabs);
        QVERIFY(!workspace.findChild<QPushButton *>(QStringLiteral("clearTerminalButton")));
        QVERIFY(!workspace.findChild<QPushButton *>(QStringLiteral("duplicateTerminalButton")));
        QVERIFY(!tabToolbar->isHidden());
        auto *tabToolbarLayout = qobject_cast<QHBoxLayout *>(tabToolbar->layout());
        QVERIFY(tabToolbarLayout);
        QCOMPARE(tabToolbarLayout->indexOf(tabs), 0);
        QCOMPARE(tabToolbarLayout->indexOf(quickConnectButton), 1);
        QCOMPARE(tabToolbarLayout->count(), 2);
        QCOMPARE(tabToolbarLayout->stretch(0), 1);
        QVERIFY(tabs->sizeHint().width() >= 100);
        tabToolbarLayout->activate();
        QVERIFY(tabs->width() >= 100);
        tabs->resize(600, tabs->height());
        QVERIFY(tabs->tabRect(0).width() >= 95);
        QVERIFY(tabs->tabRect(0).left() < 20);
        QCOMPARE(tabs->count(), 2);
        QCOMPARE(tabs->tabText(0).size(), 10);
        QVERIFY(tabs->tabText(0).endsWith(QChar(0x2026)));
        QVERIFY(tabs->tabToolTip(0).contains(first.name));
        auto *firstCloseContainer = tabs->tabButton(0, QTabBar::RightSide);
        QVERIFY(firstCloseContainer);
        auto *firstCloseButton = firstCloseContainer->findChild<QToolButton *>(
            QStringLiteral("terminalTabCloseButton"));
        QVERIFY(firstCloseButton);
        QVERIFY(!tabs->tabButton(0, QTabBar::LeftSide));
        QCoreApplication::processEvents();
        const QRect firstTabRect = tabs->tabRect(0);
        const int closeRight = firstCloseButton->mapTo(tabs, firstCloseButton->rect().topRight()).x();
        QVERIFY(firstTabRect.right() - closeRight >= 5);
        const int lastTabRight = tabs->geometry().left() + tabs->tabRect(1).right();
        QVERIFY(newTabButton->x() >= lastTabRight);
        QVERIFY(newTabButton->x() <= lastTabRight + 8);
        QVERIFY(tabs->height() >= 30);
        QVERIFY(tabs->currentIndex() >= 0);
        QVERIFY(!tabs->tabText(tabs->currentIndex()).isEmpty());
        QVERIFY(!tabs->tabIcon(0).isNull());
        QVERIFY(tabs->tabToolTip(0).contains(QStringLiteral("未连接")));

        auto *sessionStack = workspace.findChild<QStackedWidget *>(QStringLiteral("terminalSessionStack"));
        QVERIFY(sessionStack);
        QCOMPARE(sessionStack->count(), 2);
        auto *firstOutput = sessionStack->widget(0)->findChild<noxshell::ui::TerminalView *>();
        auto *secondOutput = sessionStack->widget(1)->findChild<noxshell::ui::TerminalView *>();
        QVERIFY(firstOutput);
        QVERIFY(secondOutput);
        firstOutput->feedText(QStringLiteral("first-session-buffer"));
        secondOutput->feedText(QStringLiteral("second-session-buffer"));

        newTabButton->click();
        QCOMPARE(viewStack->currentWidget(), recentPage);
        QCOMPARE(tabs->count(), 2);
        QCOMPARE(homeTabs->currentIndex(), 0);
        tabs->tabBarClicked(1);
        QCOMPARE(viewStack->currentWidget(), sessionsPage);
        QCOMPARE(tabs->currentIndex(), 1);

        const auto prepareContext = [&workspace](int index) {
            bool prepared = false;
            const bool invoked = QMetaObject::invokeMethod(&workspace, "prepareTabContextMenu",
                Qt::DirectConnection, Q_RETURN_ARG(bool, prepared), Q_ARG(int, index));
            return invoked && prepared;
        };

        QVERIFY(prepareContext(1));
        clearAction->trigger();
        QVERIFY(firstOutput->plainText().contains(QStringLiteral("first-session-buffer")));
        QVERIFY(!secondOutput->plainText().contains(QStringLiteral("second-session-buffer")));

        QVERIFY(prepareContext(0));
        QVERIFY(connectAction->isEnabled());
        QVERIFY(!disconnectAction->isEnabled());
        connectAction->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(tabs->tabToolTip(0).contains(QStringLiteral("连接成功")), 1000);
        QVERIFY(prepareContext(0));
        QVERIFY(!connectAction->isEnabled());
        QVERIFY(disconnectAction->isEnabled());
        disconnectAction->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(tabs->tabToolTip(0).contains(QStringLiteral("未连接")), 1000);

        QVERIFY(prepareContext(0));
        duplicateAction->trigger();
        QCOMPARE(tabs->count(), 3);

        QVERIFY(prepareContext(1));
        QCOMPARE(answerClose([&] { closeOthersAction->trigger(); }), 1);
        QCOMPARE(tabs->count(), 1);
        QCOMPARE(tabs->tabText(0), QStringLiteral("第二台"));

        QVERIFY(prepareContext(0));
        duplicateAction->trigger();
        QCOMPARE(tabs->count(), 2);
        auto *secondCloseButton = tabs->tabButton(1, QTabBar::RightSide)
                                      ->findChild<QToolButton *>(QStringLiteral("terminalTabCloseButton"));
        QVERIFY(secondCloseButton);
        QCOMPARE(answerClose([&] { secondCloseButton->click(); }), 1);
        QCOMPARE(tabs->count(), 1);

        QVERIFY(prepareContext(0));
        duplicateAction->trigger();
        QCOMPARE(tabs->count(), 2);
        QVERIFY(prepareContext(0));
        QCOMPARE(answerClose([&] { closeAllAction->trigger(); }), 1);
        QCOMPARE(tabs->count(), 0);
        QCOMPARE(viewStack->currentWidget(), recentPage);
    }

    void editingServerKeepsOldConnectionSnapshotAndNextConnectUsesNewProfile()
    {
        noxshell::ui::TerminalWorkspace workspace(nullptr, nullptr);
        workspace.resize(900, 500);

        noxshell::ServerProfile original;
        original.id = QStringLiteral("edited-live-host");
        original.name = QStringLiteral("旧会话");
        original.host = QStringLiteral("192.0.2.10");
        original.port = 22;
        original.user = QStringLiteral("root");
        original.connectionMode = noxshell::ConnectionMode::Demo;

        workspace.openOrActivate(original, true);
        auto *tabs = workspace.findChild<QTabBar *>(QStringLiteral("terminalSessionTabs"));
        QVERIFY(tabs);
        QTRY_COMPARE_WITH_TIMEOUT(workspace.sessionCount(), 1, 1000);
        auto sessions = workspace.findChildren<noxshell::SshSession *>();
        QCOMPARE(sessions.size(), 1);
        auto *oldSession = sessions.first();
        QTRY_VERIFY_WITH_TIMEOUT(oldSession->isConnected(), 1000);
        QCOMPARE(oldSession->profile().host, original.host);
        QSignalSpy oldConnectionSpy(oldSession, &noxshell::SshSession::connectionChanged);

        auto edited = original;
        edited.name = QStringLiteral("新配置");
        edited.host = QStringLiteral("198.51.100.25");
        edited.port = 2224;
        workspace.updateServer(edited);

        QCOMPARE(workspace.sessionCount(), 1);
        QCOMPARE(tabs->tabText(0), original.name);
        QCOMPARE(oldSession->profile().host, original.host);
        QCOMPARE(oldSession->profile().port, original.port);
        QVERIFY(oldSession->isConnected());
        QCOMPARE(oldConnectionSpy.count(), 0);

        workspace.openOrActivate(edited, true);
        QTRY_COMPARE_WITH_TIMEOUT(workspace.sessionCount(), 2, 1000);
        QCOMPARE(tabs->tabText(0), original.name);
        QCOMPARE(tabs->tabText(1), edited.name);
        sessions = workspace.findChildren<noxshell::SshSession *>();
        QCOMPARE(sessions.size(), 2);
        const auto newSession = std::find_if(sessions.cbegin(), sessions.cend(), [&edited](const auto *session) {
            return session->profile().host == edited.host && session->profile().port == edited.port;
        });
        QVERIFY(newSession != sessions.cend());
        QTRY_VERIFY_WITH_TIMEOUT((*newSession)->isConnected(), 1000);
        QVERIFY(oldSession->isConnected());
        QCOMPARE(oldConnectionSpy.count(), 0);

        // Further Connect actions activate the current configuration instead
        // of creating another tab or reconnecting the preserved old channel.
        workspace.openOrActivate(edited, true);
        QCOMPARE(workspace.sessionCount(), 2);
        QCOMPARE(oldConnectionSpy.count(), 0);
    }

    void reconnectFromOldTabUsesEditedCredentialReference()
    {
        MemoryCredentialStore credentials;
        noxshell::ui::TerminalWorkspace workspace(nullptr, &credentials);
        noxshell::ServerProfile original;
        original.id = QStringLiteral("edited-password-reconnect");
        original.name = original.id;
        original.host = QStringLiteral("192.0.2.10");
        original.user = QStringLiteral("test");
        original.connectionMode = noxshell::ConnectionMode::Ssh;
        original.credentialRef = QStringLiteral("old-password-reference");
        credentials.secrets.insert(original.credentialRef, {QStringLiteral("old-test-password"), {}});
        workspace.openOrActivate(original, false);
        auto *session = workspace.findChild<noxshell::SshSession *>();
        QVERIFY(session);
        QObject::disconnect(session, &noxshell::SshSession::connectRequested, nullptr, nullptr);
        QSignalSpy requests(session, &noxshell::SshSession::connectRequested);
        workspace.openOrActivate(original, true);
        QCOMPARE(requests.size(), 1);
        session->disconnectFromHost();

        auto edited = original;
        edited.credentialRef = QStringLiteral("new-password-reference");
        credentials.secrets.insert(edited.credentialRef, {QStringLiteral("new-test-password"), {}});
        workspace.updateServer(edited);
        bool prepared = false;
        QVERIFY(QMetaObject::invokeMethod(&workspace, "prepareTabContextMenu", Qt::DirectConnection,
            Q_RETURN_ARG(bool, prepared), Q_ARG(int, 0)));
        QVERIFY(prepared);
        auto *connectAction = workspace.findChild<QAction *>(QStringLiteral("terminalConnectAction"));
        QVERIFY(connectAction && connectAction->isEnabled());
        connectAction->trigger();
        QCOMPARE(requests.size(), 2);
        QCOMPARE(qvariant_cast<noxshell::ServerProfile>(requests.last().at(0)).password, QStringLiteral("new-test-password"));
        QCOMPARE(qvariant_cast<noxshell::ServerProfile>(requests.last().at(0)).credentialRef, edited.credentialRef);
    }

    void vtTerminalKeepsBoundedScrollbackAndMouseModes()
    {
        noxshell::ui::VtTerminalModel model(16, 3);
        for (int line = 0; line < 5010; ++line) {
            model.feed(QStringLiteral("line-%1\r\n").arg(line, 4, 10, QLatin1Char('0')));
        }
        QCOMPARE(model.historyLineCount(), 5000);
        QVERIFY(model.plainText().contains(QStringLiteral("line-5009")));
        QVERIFY(!model.plainText().contains(QStringLiteral("line-0000")));

        model.feed(QStringLiteral("\x1b[?1002h\x1b[?1006h"));
        QCOMPARE(model.mouseTracking(), noxshell::ui::VtTerminalModel::MouseTracking::ButtonMotion);
        QVERIFY(model.sgrMouseEncoding());
        model.feed(QStringLiteral("\x1b[?1002l\x1b[?1006l"));
        QCOMPARE(model.mouseTracking(), noxshell::ui::VtTerminalModel::MouseTracking::None);
        QVERIFY(!model.sgrMouseEncoding());

        const int historyBeforeAlternate = model.historyLineCount();
        model.feed(QStringLiteral("\x1b[?1049h"));
        for (int line = 0; line < 20; ++line) model.feed(QStringLiteral("alt\r\n"));
        QCOMPARE(model.historyLineCount(), 0);
        QCOMPARE(model.documentLineCount(), model.rows());
        model.feed(QStringLiteral("\x1b[?1049l"));
        QCOMPARE(model.historyLineCount(), historyBeforeAlternate);
    }

    void terminalViewSelectsTextScrollsAndReportsMouse()
    {
        noxshell::ui::TerminalView view;
        view.resize(480, 180);
        view.show();
        view.feedText(QStringLiteral("alpha beta gamma\r\nsecond line"));
        QTest::qWait(20);

        const auto cellSize = view.cellSize();
        const int cellWidth = qCeil(cellSize.width());
        const int cellHeight = qCeil(cellSize.height());
        const auto origin = view.contentOrigin().toPoint();
        QVERIFY(origin.x() >= 14);
        QVERIFY(origin.y() >= 10);
        const QPoint start = origin + QPoint(cellWidth / 2, cellHeight / 2);
        const QPoint end = origin + QPoint(cellWidth * 5 + cellWidth / 2, cellHeight / 2);
        QTest::mousePress(&view, Qt::LeftButton, Qt::NoModifier, start);
        QTest::mouseMove(&view, end);
        QTest::mouseRelease(&view, Qt::LeftButton, Qt::NoModifier, end);
        QCOMPARE(view.selectedText(), QStringLiteral("alpha"));

        QSignalSpy inputSpy(&view, &noxshell::ui::TerminalView::inputGenerated);
        QApplication::clipboard()->clear();
        view.setFocus();
        QTest::keyClick(&view, Qt::Key_C, Qt::ControlModifier);
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("alpha"));
        QCOMPARE(inputSpy.count(), 0);

        QContextMenuEvent contextEvent(QContextMenuEvent::Mouse, end, view.mapToGlobal(end));
        QApplication::sendEvent(&view, &contextEvent);
        auto *copyAction = view.findChild<QAction *>(QStringLiteral("terminalCopyAction"));
        auto *pasteAction = view.findChild<QAction *>(QStringLiteral("terminalPasteAction"));
        auto *selectAllAction = view.findChild<QAction *>(QStringLiteral("terminalSelectAllAction"));
        QVERIFY(copyAction);
        QVERIFY(pasteAction);
        QVERIFY(selectAllAction);
        QVERIFY(copyAction->isEnabled());
        copyAction->trigger();
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("alpha"));

        QApplication::clipboard()->setText(QStringLiteral("echo pasted"));
        QVERIFY(pasteAction->isEnabled());
        pasteAction->trigger();
        QCOMPARE(inputSpy.count(), 1);
        QCOMPARE(inputSpy.last().at(0).toByteArray(), QByteArray("echo pasted"));
        QVERIFY(view.selectedText().isEmpty());

        QApplication::clipboard()->setText(QStringLiteral("ctrl-v pasted"));
        QTest::keyClick(&view, Qt::Key_V, Qt::ControlModifier);
        QCOMPARE(inputSpy.count(), 2);
        QCOMPARE(inputSpy.last().at(0).toByteArray(), QByteArray("ctrl-v pasted"));

        view.feedText(QStringLiteral("\x1b[?1000h\x1b[?1006h"));
        const int mouseReportStart = inputSpy.count();
        QTest::mouseClick(&view, Qt::LeftButton, Qt::NoModifier, start);
        QTRY_VERIFY_WITH_TIMEOUT(inputSpy.count() >= mouseReportStart + 2, 1000);
        QVERIFY(inputSpy.at(mouseReportStart).at(0).toByteArray().startsWith(QByteArray("\x1b[<0;1;1M")));
        QVERIFY(inputSpy.last().at(0).toByteArray().endsWith('m'));

        view.feedText(QStringLiteral("\x1b[?1000l"));
        for (int line = 0; line < 30; ++line) view.feedText(QStringLiteral("\r\nrow"));
        auto *scrollBar = view.findChild<QScrollBar *>(QStringLiteral("terminalScrollBar"));
        QVERIFY(scrollBar);
        QVERIFY(scrollBar->maximum() > 0);
    }

    void terminalCopiesWholeUrlAfterWideCharactersAndAcrossSoftWrap()
    {
        noxshell::ui::TerminalView view;
        view.resize(800, 180);
        view.show();
        const auto point = [&](int column, int row) {
            const auto cell = view.cellSize();
            return (view.contentOrigin() + QPointF((column + 0.4) * cell.width(),
                (row + 0.4) * cell.height())).toPoint();
        };
        const int startColumn = 7; // Three double-width characters and a space.
        const auto url = QStringLiteral("https://192.0.2.10:8090/panel?x=one&y=two#top");
        const auto output = QStringLiteral("地址： \x1b[34m") + url + QStringLiteral("\x1b[0m\r\n下一行");
        view.feedText(output);
        const auto start = point(startColumn, 0);
        const auto end = point(startColumn + url.size(), 0);
        QTest::mousePress(&view, Qt::LeftButton, Qt::NoModifier, start);
        QTest::mouseMove(&view, end);
        QTest::mouseRelease(&view, Qt::LeftButton, Qt::NoModifier, end);
        QCOMPARE(view.selectedText(), url);

        view.resize(qCeil(30 + 29.5 * view.cellSize().width()), 180);
        view.clear(true);
        QVERIFY(view.columns() < startColumn + url.size());
        QVERIFY(view.columns() > startColumn + 8);
        view.feedText(output);
        QTest::mouseDClick(&view, Qt::LeftButton, Qt::NoModifier, point(2, 1));
        QCOMPARE(view.selectedText(), url);
        QTest::keyClick(&view, Qt::Key_C, Qt::ControlModifier);
        QCOMPARE(QApplication::clipboard()->text(), url);
    }

    void metricHistoryKeepsNewestPointsWithinCapacityAndWindow()
    {
        noxshell::MetricHistory history(3);
        const auto start = QDateTime::fromString(QStringLiteral("2026-08-13T10:00:00"), Qt::ISODate);
        for (int index = 0; index < 5; ++index) {
            noxshell::MetricSample sample;
            sample.capturedAt = start.addSecs(index * 30);
            sample.cpuReady = index > 0;
            sample.cpuPercent = 20.0 + index;
            sample.memoryPercent = 40.0 + index;
            sample.load1 = 2.0;
            sample.cpuCoreCount = 4;
            sample.primaryDisk.usagePercent = 60 + index;
            history.append(sample);
        }

        QCOMPARE(history.capacity(), qsizetype{3});
        QCOMPARE(history.size(), qsizetype{3});
        const auto all = history.points(3600);
        QCOMPARE(all.size(), 3);
        QCOMPARE(all.first().capturedAt, start.addSecs(60));
        QCOMPARE(all.last().capturedAt, start.addSecs(120));
        QCOMPARE(all.last().loadPercent, 50.0);
        const auto lastMinute = history.points(60);
        QCOMPARE(lastMinute.size(), 3);
        const auto lastThirtySeconds = history.points(30);
        QCOMPARE(lastThirtySeconds.size(), 2);
        history.clear();
        QVERIFY(history.isEmpty());
    }

    void metricCardEmbedsReadingsAndShowsCpuPopoverOnHover()
    {
        noxshell::ui::MetricCard card(QStringLiteral("CPU"), QColor(QStringLiteral("#006EFF")));
        card.resize(220, 44);
        card.setValue(QStringLiteral("36.3%"), QStringLiteral("内核态 15.8%"), 36);
        card.setCoreValues({12.0, 34.0, 56.0, 78.0});
        // Keep the platform's real pointer away from this standalone card;
        // synthetic Leave events must not be followed by a real Enter.
        const auto available = card.screen()->availableGeometry();
        card.move(QCursor::pos().x() < available.center().x()
            ? QPoint(available.right() - 240, available.top() + 30)
            : available.topLeft() + QPoint(20, 30));
        card.show();
        QTest::qWait(30);

        auto *summaryProgress = card.findChild<QProgressBar *>(QStringLiteral("metricProgress"));
        auto *corePanel = card.findChild<QFrame *>(QStringLiteral("metricCorePanel"));
        QVERIFY(summaryProgress);
        QVERIFY(corePanel);
        QCOMPARE(summaryProgress->height(), 24);
        QVERIFY(!summaryProgress->isTextVisible());
        auto *value = card.findChild<QLabel *>(QStringLiteral("metricValue"));
        auto *detail = card.findChild<QLabel *>(QStringLiteral("metricDetail"));
        auto *title = card.findChild<QLabel *>(QStringLiteral("metricTitle"));
        QVERIFY(value);
        QVERIFY(detail);
        QVERIFY(title);
        QCOMPARE(value->text(), QStringLiteral("36.3%"));
        QCOMPARE(detail->text(), QStringLiteral("内核态 15.8%"));
        QCOMPARE(title->mapTo(&card, title->rect().center()).y(), detail->mapTo(&card, detail->rect().center()).y());
        QCOMPARE(value->geometry().center().y(), detail->geometry().center().y());
        QVERIFY(title->geometry().right() < summaryProgress->geometry().left());
        QVERIFY(detail->geometry().right() < value->geometry().left());
        QVERIFY(detail->alignment() & Qt::AlignLeft);
        QCOMPARE(value->parentWidget(), summaryProgress);
        QCOMPARE(detail->parentWidget(), summaryProgress);
        QVERIFY(summaryProgress->rect().contains(value->geometry()));
        QVERIFY(summaryProgress->rect().contains(detail->geometry()));
        QVERIFY(summaryProgress->format().contains(QStringLiteral("36.3%")));
        QVERIFY(summaryProgress->styleSheet().contains(QStringLiteral("border-radius:4px")));
        QEvent initialLeaveEvent(QEvent::Leave);
        QApplication::sendEvent(&card, &initialLeaveEvent);
        QApplication::sendEvent(corePanel, &initialLeaveEvent);
        QTRY_VERIFY(!corePanel->isVisible());

        QEnterEvent enterEvent(QPointF(10, 10), QPointF(10, 10), QPointF(10, 10));
        QApplication::sendEvent(&card, &enterEvent);
        QVERIFY(corePanel->isVisible());
        QCOMPARE(card.height(), 44);
        QVERIFY(corePanel->isWindow());
        QVERIFY(corePanel->windowFlags() & Qt::WindowDoesNotAcceptFocus);
        const auto coreProgresses = corePanel->findChildren<QProgressBar *>(QStringLiteral("metricCoreProgress"));
        QCOMPARE(coreProgresses.size(), 4);
        for (int index = 1; index < coreProgresses.size(); ++index) {
            QCOMPARE(coreProgresses.at(index)->x(), coreProgresses.first()->x());
            QVERIFY(coreProgresses.at(index)->parentWidget()->y()
                    > coreProgresses.at(index - 1)->parentWidget()->y());
        }
        const int expandedHeight = card.height();
        card.setCoreValues({22.0, 44.0, 66.0, 88.0});
        QCoreApplication::processEvents();
        QCOMPARE(card.height(), expandedHeight);
        const auto updatedProgresses = corePanel->findChildren<QProgressBar *>(QStringLiteral("metricCoreProgress"));
        QCOMPARE(updatedProgresses.size(), coreProgresses.size());
        for (int index = 0; index < coreProgresses.size(); ++index) {
            QCOMPARE(updatedProgresses.at(index), coreProgresses.at(index));
        }
        QCOMPARE(updatedProgresses.last()->value(), 88);

        QEvent leaveEvent(QEvent::Leave);
        QApplication::sendEvent(&card, &leaveEvent);
        QApplication::sendEvent(corePanel, &leaveEvent);
        QTRY_VERIFY(!corePanel->isVisible());
        QCOMPARE(card.height(), 44);

        // A changing numeric value must reallocate inline detail space even
        // when the card width stays unchanged between live samples.
        const auto longDetail = QStringLiteral("内核态 99.9% · 较长说明用于验证省略");
        const int cardWidth = card.width();
        card.setValue(QStringLiteral("100.0%"), longDetail, 100);
        QCoreApplication::processEvents();
        const int narrowDetailWidth = detail->width();
        QCOMPARE(detail->toolTip(), longDetail);
        QVERIFY(detail->fontMetrics().horizontalAdvance(detail->text()) <= detail->width());
        QVERIFY(detail->geometry().right() < value->geometry().left());
        card.setValue(QStringLiteral("1%"), longDetail, 1);
        QCoreApplication::processEvents();
        QCOMPARE(card.width(), cardWidth);
        QVERIFY(detail->width() > narrowDetailWidth);
        QVERIFY(detail->fontMetrics().horizontalAdvance(detail->text()) <= detail->width());
        QCOMPARE(value->text(), QStringLiteral("1%"));
    }

    void cpuPopoverKeepsScrollLayoutAndFocusStable_data()
    {
        QTest::addColumn<bool>("dark");
        QTest::addColumn<bool>("overflow");
        for (const bool dark : {false, true}) for (const bool overflow : {false, true})
            QTest::newRow(qPrintable(QStringLiteral("%1-%2").arg(dark ? "dark" : "light")
                .arg(overflow ? "scrolling" : "fits"))) << dark << overflow;
    }

    void cpuPopoverKeepsScrollLayoutAndFocusStable()
    {
        QFETCH(bool, dark);
        QFETCH(bool, overflow);
        const auto previous = noxshell::ui::isApplicationDarkTheme();
        auto restore = qScopeGuard([&] { noxshell::ui::applyApplicationTheme(previous
            ? noxshell::ui::ThemeMode::Dark : noxshell::ui::ThemeMode::Light); });
        noxshell::ui::applyApplicationTheme(dark ? noxshell::ui::ThemeMode::Dark : noxshell::ui::ThemeMode::Light);
        QWidget window;
        auto *outerLayout = new QHBoxLayout(&window);
        auto *scroll = new QScrollArea;
        scroll->setFixedWidth(236);
        scroll->setWidgetResizable(true);
        scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        auto *content = new QWidget;
        auto *layout = new QVBoxLayout(content);
        auto *card = new noxshell::ui::MetricCard(QStringLiteral("CPU"), QColor(QStringLiteral("#006EFF")));
        card->setValue(QStringLiteral("5.8%"), QStringLiteral("内核态 2.5%"), 6);
        card->setCoreValues({6.0, 7.0});
        layout->addWidget(card);
        auto *below = new QLabel(QStringLiteral("内存 / 网络 / 进程"));
        below->setFixedHeight(overflow ? 470 : 240);
        layout->addWidget(below);
        layout->addStretch();
        scroll->setWidget(content);
        outerLayout->addWidget(scroll);
        auto *input = new QLineEdit;
        outerLayout->addWidget(input);
        window.resize(620, 360);
        window.show();
        window.activateWindow();
        QApplication::setActiveWindow(&window);
        input->setFocus();
        QTRY_VERIFY(input->hasFocus());
        QTest::qWait(30);
        auto *bar = scroll->verticalScrollBar();
        QCOMPARE(bar->maximum() > 0, overflow);
        bar->setValue(overflow ? 8 : 0);
        QCoreApplication::processEvents();
        const int scrollMaximum = bar->maximum();
        const int scrollValue = bar->value();
        const auto contentSize = content->size();
        const auto belowGeometry = below->geometry();
        const auto cardGeometry = card->geometry();
        auto *popup = card->findChild<QFrame *>(QStringLiteral("metricCorePanel"));
        QVERIFY(popup);
        const auto enter = [&] {
            QEnterEvent event(QPointF(10, 10), QPointF(10, 10), card->mapToGlobal(QPoint(10, 10)));
            QApplication::sendEvent(card, &event);
        };
        const auto stableLayout = [&] {
            QCOMPARE(card->geometry(), cardGeometry);
            QCOMPARE(below->geometry(), belowGeometry);
            QCOMPARE(content->size(), contentSize);
            QCOMPARE(bar->maximum(), scrollMaximum);
            QCOMPARE(bar->value(), scrollValue);
            QCOMPARE(QApplication::focusWidget(), input);
        };
        enter();
        QTRY_VERIFY(popup->isVisible());
        stableLayout();
        QVERIFY(popup->screen()->availableGeometry().contains(popup->geometry()));
        QCOMPARE(popup->width(), card->width());
        const auto screenshots = qEnvironmentVariable("NOXSHELL_MONITOR_SCREENSHOT_DIR");
        if (!screenshots.isEmpty()) QVERIFY(popup->grab().save(QDir(screenshots).filePath(
            QStringLiteral("cpu-popover-%1-%2.png").arg(dark ? "dark" : "light").arg(overflow ? "scrolling" : "fits"))));
        const int smallHeight = popup->height();
        // Updating samples or rebuilding for a different core count must not
        // resize the monitor content or disturb the terminal's input focus.
        card->setCoreValues(QVector<double>(16, 12.0));
        QCoreApplication::processEvents();
        QVERIFY(popup->isVisible());
        QVERIFY2(popup->height() > smallHeight, qPrintable(QStringLiteral("popup heights %1 -> %2")
            .arg(smallHeight).arg(popup->height())));
        stableLayout();
        card->setCoreValues({5.0, 8.0});
        QCoreApplication::processEvents();
        QCOMPARE(popup->height(), smallHeight);
        stableLayout();
        QEvent leave(QEvent::Leave);
        QApplication::sendEvent(card, &leave);
        QEnterEvent popupEnter(QPointF(10, 10), QPointF(10, 10), popup->mapToGlobal(QPoint(10, 10)));
        QApplication::sendEvent(popup, &popupEnter);
        QTest::qWait(160);
        QVERIFY(popup->isVisible()); // The pointer can cross the small gap.
        QApplication::sendEvent(popup, &leave);
        QTRY_VERIFY(!popup->isVisible());
        stableLayout();
        enter();
        QTRY_VERIFY(popup->isVisible());
        QWheelEvent wheel(QPointF(4, 4), scroll->viewport()->mapToGlobal(QPoint(4, 4)),
            QPoint(), QPoint(0, 120), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        // Send the event to a non-scrolling widget so only the dismissal, not
        // normal wheel scrolling, is measured by the stable-layout assertion.
        QApplication::sendEvent(input, &wheel);
        QVERIFY(!popup->isVisible());
        stableLayout();
        if (overflow) {
            enter();
            QTRY_VERIFY(popup->isVisible());
            bar->setValue(scrollValue + 1);
            QTRY_VERIFY(!popup->isVisible());
            bar->setValue(scrollValue);
            stableLayout();
        }
        enter();
        QTRY_VERIFY(popup->isVisible());
        window.move(window.pos() + QPoint(5, 5));
        QTRY_VERIFY(!popup->isVisible());
        enter();
        QTRY_VERIFY(popup->isVisible());
        card->setCoreValues({});
        QVERIFY(!popup->isVisible());
        stableLayout();
        card->setCoreValues({6.0, 7.0});
        enter();
        QTRY_VERIFY(popup->isVisible());
        QEvent deactivate(QEvent::WindowDeactivate);
        QApplication::sendEvent(&window, &deactivate);
        QVERIFY(!popup->isVisible());
        enter();
        QTRY_VERIFY(popup->isVisible());
        window.hide();
        QVERIFY(!popup->isVisible());
    }

    void parsesLinuxMetricsAndCalculatesCpuDelta()
    {
        const QByteArray firstPayload =
            "__CPU__\n"
            "cpu 100 0 50 800 10 0 0 0\n"
            "cpu0 25 0 13 200 2 0 0 0\n"
            "cpu1 25 0 12 200 3 0 0 0\n"
            "cpu2 25 0 13 200 2 0 0 0\n"
            "cpu3 25 0 12 200 3 0 0 0\n"
            "__MEM__\n"
            "MemTotal:       1048576 kB\n"
            "MemAvailable:    419430 kB\n"
            "__LOAD__\n"
            "1.25 0.90 0.75 1/100 123\n"
            "__CORES__\n"
            "4\n"
            "__DISK__\n"
            "Filesystem 1024-blocks Used Available Capacity Mounted on\n"
            "/dev/vda1 104857600 76546048 28311552 73% /\n"
            "tmpfs 2048000 1024 2046976 1% /run\n"
            "__UPTIME__\n86461.23 0.0\n"
            "__NET__\n"
            "eth0: 100000 1 0 0 0 0 0 0 50000 1 0 0 0 0 0 0\n"
            "lo: 1000 1 0 0 0 0 0 0 1000 1 0 0 0 0 0 0\n"
            "__PROC__\n"
            "101 root 12.5 4.0 2048 nginx\n"
            "202 mysql 3.0 18.0 4096 mysqld\n";
        const QByteArray secondPayload =
            "__CPU__\n"
            "cpu 150 0 70 850 10 0 0 0\n"
            "cpu0 40 0 18 210 2 0 0 0\n"
            "cpu1 35 0 17 215 3 0 0 0\n"
            "cpu2 45 0 15 205 5 0 0 0\n"
            "cpu3 30 0 20 217 3 0 0 0\n"
            "__MEM__\n"
            "MemTotal:       1048576 kB\n"
            "MemAvailable:    419430 kB\n"
            "__LOAD__\n"
            "1.50 1.00 0.80 1/100 456\n"
            "__CORES__\n"
            "4\n"
            "__DISK__\n"
            "Filesystem 1024-blocks Used Available Capacity Mounted on\n"
            "/dev/vda1 104857600 76546048 28311552 73% /\n"
            "tmpfs 2048000 2048 2045952 1% /run\n"
            "__UPTIME__\n86462.23 0.0\n"
            "__NET__\n"
            "eth0: 112288 1 0 0 0 0 0 0 56144 1 0 0 0 0 0 0\n"
            "lo: 2000 1 0 0 0 0 0 0 2000 1 0 0 0 0 0 0\n"
            "__PROC__\n"
            "101 root 14.5 4.2 2200 nginx\n";

        noxshell::LinuxMetricsSnapshot first;
        noxshell::LinuxMetricsSnapshot second;
        QString error;
        QVERIFY2(noxshell::LinuxMetricsParser::parse(firstPayload, first, &error), qPrintable(error));
        QVERIFY2(noxshell::LinuxMetricsParser::parse(secondPayload, second, &error), qPrintable(error));
        first.capturedAt = QDateTime::fromMSecsSinceEpoch(1000);
        second.capturedAt = QDateTime::fromMSecsSinceEpoch(2000);

        const auto baseline = noxshell::LinuxMetricsParser::calculate(first);
        QVERIFY(!baseline.cpuReady);
        const auto sample = noxshell::LinuxMetricsParser::calculate(second, &first);
        QVERIFY(sample.cpuReady);
        QVERIFY(qAbs(sample.cpuPercent - 58.333) < 0.01);
        QVERIFY(qAbs(sample.kernelPercent - 16.666) < 0.01);
        QCOMPARE(sample.cpuCorePercents.size(), 4);
        QVERIFY(qAbs(sample.cpuCorePercents.at(0) - 66.666) < 0.01);
        QVERIFY(qAbs(sample.cpuCorePercents.at(1) - 50.0) < 0.01);
        QVERIFY(qAbs(sample.memoryPercent - 60.0) < 0.01);
        QCOMPARE(sample.cpuCoreCount, 4);
        QCOMPARE(sample.primaryDisk.fileSystem, QStringLiteral("/dev/vda1"));
        QCOMPARE(sample.primaryDisk.usagePercent, 73);
        QCOMPARE(sample.primaryDisk.totalBytes, quint64{104857600} * 1024);
        QCOMPARE(sample.uptimeSeconds, quint64{86462});
        QCOMPARE(sample.disks.size(), 2);
        QCOMPARE(sample.networkRates.size(), 2);
        QCOMPARE(sample.networkRates.first().interfaceName, QStringLiteral("eth0"));
        QCOMPARE(sample.networkRates.first().receivedBytesPerSecond, 12288.0);
        QCOMPARE(sample.networkRates.first().transmittedBytesPerSecond, 6144.0);
        QCOMPARE(sample.processes.size(), 1);
        QCOMPARE(sample.processes.first().command, QStringLiteral("nginx"));
        QCOMPARE(sample.processes.first().residentBytes, quint64{2200} * 1024);
    }

    void systemDetailPanelShowsRealtimeSystemData()
    {
        noxshell::ui::SystemDetailPanel panel;
        noxshell::MetricSample sample;
        sample.cpuReady = true;
        sample.cpuPercent = 27.5;
        sample.cpuCoreCount = 8;
        sample.memoryUsedBytes = 6ULL * 1024 * 1024 * 1024;
        sample.memoryTotalBytes = 16ULL * 1024 * 1024 * 1024;
        sample.memoryPercent = 37.5;
        sample.uptimeSeconds = 90061;
        sample.networkRates = {
            {QStringLiteral("lo"), 1024.0, 1024.0},
            {QStringLiteral("eth0"), 64.0 * 1024.0, 32.0 * 1024.0},
        };
        sample.processes = {
            {17, QStringLiteral("root"), 24.0, 2.0, 64ULL * 1024 * 1024, QStringLiteral("agent")},
            {33, QStringLiteral("www"), 4.0, 8.0, 256ULL * 1024 * 1024, QStringLiteral("worker")},
            {41, QStringLiteral("root"), 3.0, 4.0, 128ULL * 1024 * 1024, QStringLiteral("cache")},
            {52, QStringLiteral("ops"), 2.0, 3.0, 96ULL * 1024 * 1024, QStringLiteral("logger")},
            {63, QStringLiteral("ops"), 1.0, 1.0, 48ULL * 1024 * 1024, QStringLiteral("watcher")},
            {74, QStringLiteral("root"), 0.5, 0.5, 32ULL * 1024 * 1024, QStringLiteral("helper")},
        };
        sample.disks = {
            {QStringLiteral("/dev/vda1"), QStringLiteral("/"), 100ULL * 1024 * 1024 * 1024,
                40ULL * 1024 * 1024 * 1024, 60ULL * 1024 * 1024 * 1024, 40},
            {QStringLiteral("tmpfs"), QStringLiteral("/dev"), 2ULL * 1024 * 1024 * 1024,
                1ULL * 1024 * 1024 * 1024, 1ULL * 1024 * 1024 * 1024, 50},
            {QStringLiteral("tmpfs"), QStringLiteral("/run"), 2ULL * 1024 * 1024 * 1024,
                1ULL * 1024 * 1024 * 1024, 1ULL * 1024 * 1024 * 1024, 50},
            {QStringLiteral("/dev/vdb1"), QStringLiteral("/data"), 200ULL * 1024 * 1024 * 1024,
                20ULL * 1024 * 1024 * 1024, 180ULL * 1024 * 1024 * 1024, 10},
            {QStringLiteral("tmpfs"), QStringLiteral("/run/user/0"), 512ULL * 1024 * 1024,
                256ULL * 1024 * 1024, 256ULL * 1024 * 1024, 50},
        };
        panel.setSample(sample);
        auto *interfaces = panel.findChild<QComboBox *>(QStringLiteral("networkInterfaceCombo"));
        auto *upload = panel.findChild<QLabel *>(QStringLiteral("networkUploadRate"));
        auto *processes = panel.findChild<QTreeWidget *>(QStringLiteral("realtimeProcessList"));
        auto *fileSystems = panel.findChild<QTreeWidget *>(QStringLiteral("fileSystemUsageList"));
        QVERIFY(interfaces);
        QVERIFY(upload);
        QVERIFY(processes);
        QVERIFY(fileSystems);
        QVERIFY(panel.findChild<QFrame *>(QStringLiteral("networkSectionCard")));
        QVERIFY(panel.findChild<QFrame *>(QStringLiteral("processSectionCard")));
        QVERIFY(panel.findChild<QFrame *>(QStringLiteral("fileSystemSectionCard")));
        QCOMPARE(interfaces->count(), 3);
        QCOMPARE(interfaces->currentText(), QStringLiteral("全部网卡"));
        QVERIFY(interfaces->width() >= 100);
        QVERIFY(upload->text().contains(QStringLiteral("33.0 KB/s")));
        QVERIFY(panel.findChild<QWidget *>(QStringLiteral("networkRateChart")));
        interfaces->setCurrentIndex(interfaces->findData(QStringLiteral("eth0")));
        QVERIFY(upload->text().contains(QStringLiteral("32.0 KB/s")));
        QCOMPARE(processes->topLevelItemCount(), 4);
        QCOMPARE(processes->topLevelItem(0)->text(0), QStringLiteral("agent"));
        QCOMPARE(processes->verticalScrollBarPolicy(), Qt::ScrollBarAlwaysOff);
        QCOMPARE(fileSystems->topLevelItemCount(), 5);
        QCOMPARE(fileSystems->topLevelItem(0)->text(0), QStringLiteral("/"));
        QCOMPARE(fileSystems->verticalScrollBarPolicy(), Qt::ScrollBarAlwaysOff);
        QVERIFY(fileSystems->height() >= 24 + fileSystems->topLevelItemCount() * 21);
    }

    void networkRatesShareTheTimeAxis_data()
    {
        QTest::addColumn<bool>("dark");QTest::addColumn<int>("width");
        for(bool dark:{false,true})for(int width:{220,252,300})
            QTest::newRow(qPrintable(QStringLiteral("%1-%2").arg(dark?"dark":"light").arg(width)))<<dark<<width;
    }

    void networkRatesShareTheTimeAxis()
    {
        QFETCH(bool,dark);QFETCH(int,width);
        using namespace noxshell;using namespace noxshell::ui;
        SettingsGuard guard;applyApplicationTheme(dark?ThemeMode::Dark:ThemeMode::Light);
        SystemDetailPanel panel;panel.resize(width,650);panel.show();
        MetricSample sample;sample.capturedAt=QDateTime::fromMSecsSinceEpoch(160000);
        sample.networkRates={{"eth0",5500,5200}};panel.setSample(sample);
        QCoreApplication::processEvents();
        auto *chart=static_cast<NetworkRateChart *>(panel.findChild<QWidget *>("networkRateChart"));
        auto *row=panel.findChild<QWidget *>("networkRateRow");
        auto *up=panel.findChild<QLabel *>("networkUploadRate");
        auto *down=panel.findChild<QLabel *>("networkDownloadRate");
        QCOMPARE(row->parentWidget(),chart);
        QVERIFY(row->y()>=chart->height()-18);QVERIFY(row->height()<=15);
        QVERIFY(row->geometry().left()>=40);QVERIFY(row->geometry().right()<=chart->width()-34);
        QVERIFY(up->font().pixelSize()<=10);QVERIFY(down->font().pixelSize()<=10);
        QVERIFY(up->fontMetrics().horizontalAdvance(up->text())<=up->width());
        QVERIFY(down->fontMetrics().horizontalAdvance(down->text())<=down->width());
        QVERIFY(panel.findChild<QFrame *>("networkSectionCard")->height()<=160);
        // A flat blue line crosses the scale label's rectangle. The old
        // opaque badge erased it; transparent text leaves it visible.
        NetworkRateChart flat;flat.resize(200,92);
        flat.setRates({{100000,500,100},{160000,500,100}},160000);
        auto rendered=flat.grab().toImage().scaled(flat.size());
        const QColor blue(dark?"#7BAAFF":"#2F6FD6");int visible=0;
        for(int y=12;y<=17;++y)for(int x=8;x<48;++x){const auto c=rendered.pixelColor(x,y);
            if(qAbs(c.red()-blue.red())+qAbs(c.green()-blue.green())+qAbs(c.blue()-blue.blue())<70)++visible;}
        QVERIFY2(visible>12,"Scale labels must not paint a badge over the curve.");
        const auto dir=qEnvironmentVariable("NOXSHELL_NETWORK_SCREENSHOT_DIR");
        if(!dir.isEmpty()){QDir().mkpath(dir);QVERIFY(panel.findChild<QFrame *>("networkSectionCard")->grab()
            .save(QDir(dir).filePath(QStringLiteral("network-footer-%1-%2.png").arg(dark?"dark":"light").arg(width))));}
    }

    void networkChartUsesTimeWindowAndKeepsSamplesUnchanged()
    {
        noxshell::ui::SystemDetailPanel panel;
        auto *widget = panel.findChild<QWidget *>(QStringLiteral("networkRateChart"));
        auto *chart = static_cast<noxshell::ui::NetworkRateChart *>(widget);
        QVERIFY(chart);
        noxshell::MetricSample sample;
        const auto start = QDateTime::fromMSecsSinceEpoch(100000);
        for (int i = 0; i <= 20; ++i) {
            sample.capturedAt = start.addSecs(i * 5);
            sample.networkRates = {{QStringLiteral("eth0"), 1000.0 + i, 2000.0 + i}};
            panel.setSample(sample);
        }
        QCOMPARE(chart->rates().size(), 13); // 60 seconds, not 60 samples (300 seconds).
        QCOMPARE(chart->rates().first().timestampMs, sample.capturedAt.addSecs(-60).toMSecsSinceEpoch());
        QCOMPARE(chart->rates().last().upload, 2020.0);
        panel.setSample(sample);
        QCOMPARE(chart->rates().size(), 13); // Repainting the same sample must not append a point.
        sample.capturedAt = start;
        panel.setSample(sample);
        QCOMPARE(chart->rates().size(), 1); // Clock/reset going backwards does not draw backwards.
        panel.reset(QStringLiteral("未连接"));
        QVERIFY(chart->rates().isEmpty());

        chart->resize(236, 92);
        chart->setRates({{100000, 100, 80}, {120000, 900, 500}, {140000, 200, 100}, {160000, 1200, 900}}, 160000);
        QCOMPARE(chart->rates().at(1).upload, 900.0); // No numeric smoothing or peak loss.
        const auto rendered = chart->grab().toImage();
        int coloredPixels = 0;
        for (int y = 8; y < 72; ++y) for (int x = 49; x < 226; ++x) {
            const auto color = rendered.pixelColor(x, y);
            if (color.blue() > color.red() + 45 || color.green() > color.red() + 45) ++coloredPixels;
        }
        QVERIFY(coloredPixels > 200); // A connected curve, not just one end marker.
    }

    void networkInterfacePopupStaysReadableAndStable_data()
    {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }

    void networkInterfacePopupStaysReadableAndStable()
    {
        QFETCH(bool, dark);
        const auto previous = noxshell::ui::isApplicationDarkTheme();
        auto restore = qScopeGuard([&] { noxshell::ui::applyApplicationTheme(previous
            ? noxshell::ui::ThemeMode::Dark : noxshell::ui::ThemeMode::Light); });
        noxshell::ui::applyApplicationTheme(dark ? noxshell::ui::ThemeMode::Dark : noxshell::ui::ThemeMode::Light);
        noxshell::ui::SystemDetailPanel panel;
        panel.resize(220, 600);
        noxshell::MetricSample sample;
        sample.capturedAt = QDateTime::fromMSecsSinceEpoch(100000);
        sample.networkRates = {{"eth0", 100, 200}, {"lo", 0, 0}};
        panel.setSample(sample);
        panel.show();
        QTest::qWait(30);
        auto *combo = panel.findChild<QComboBox *>(QStringLiteral("networkInterfaceCombo"));
        QVERIFY(combo);
        QStyleOptionComboBox option;
        option.initFrom(combo);
        option.currentText = combo->currentText();
        const auto labelArea = combo->style()->subControlRect(QStyle::CC_ComboBox, &option,
            QStyle::SC_ComboBoxEditField, combo);
        QVERIFY(labelArea.width() >= combo->fontMetrics().horizontalAdvance(combo->currentText()));
        combo->showPopup();
        QTest::qWait(30);
        auto closePopup = qScopeGuard([&] { combo->hidePopup(); });
        auto *view = combo->view();
        QVERIFY(view->isVisible());
        QCOMPARE(combo->itemText(0), QStringLiteral("全部网卡"));
        const auto first = combo->model()->index(0, combo->modelColumn());
        QVERIFY(view->visualRect(first).height() >= 24);
        QVERIFY(view->visualRect(first).width() >= view->fontMetrics().horizontalAdvance(combo->itemText(0)) + 40);
        const auto popupImage = view->viewport()->grab().toImage().scaled(view->viewport()->size(),
            Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        const auto textRegion = view->visualRect(first).adjusted(3, 3, -3, -3).intersected(popupImage.rect());
        const QColor selectedText(dark ? "#E3EFFF" : "#1E5BAA");
        int readablePixels = 0;
        for (int y = textRegion.top(); y <= textRegion.bottom(); ++y)
            for (int x = textRegion.left(); x <= textRegion.right(); ++x) {
                const auto color = popupImage.pixelColor(x, y);
                if (qAbs(color.red() - selectedText.red()) + qAbs(color.green() - selectedText.green())
                    + qAbs(color.blue() - selectedText.blue()) < 100) ++readablePixels;
            }
        QVERIFY2(readablePixels > 20, "The selected 'all interfaces' label must have visible high-contrast text.");
        const auto screenshots = qEnvironmentVariable("NOXSHELL_NETWORK_SCREENSHOT_DIR");
        if (!screenshots.isEmpty()) QVERIFY(view->viewport()->grab().save(QDir(screenshots).filePath(
            QStringLiteral("network-popup-%1.png").arg(dark ? "dark" : "light"))));
        // Sample refreshes must not reset an open popup, its selected row or
        // the model while the set/order of available interfaces is unchanged.
        QSignalSpy removed(combo->model(), &QAbstractItemModel::rowsRemoved);
        QSignalSpy inserted(combo->model(), &QAbstractItemModel::rowsInserted);
        const auto popupRow = combo->model()->index(2, combo->modelColumn());
        view->setCurrentIndex(popupRow);
        for (int i = 1; i <= 4; ++i) {
            sample.capturedAt = sample.capturedAt.addSecs(1);
            sample.networkRates[0].receivedBytesPerSecond += 1;
            panel.setSample(sample);
        }
        QCOMPARE(removed.count(), 0);
        QCOMPARE(inserted.count(), 0);
        QCOMPARE(view->currentIndex(), popupRow);
        QCOMPARE(combo->currentData().toString(), QStringLiteral("__all__"));
        QVERIFY(view->isVisible());
        combo->hidePopup();
        combo->setCurrentIndex(combo->findData(QStringLiteral("eth0")));
        panel.setSample(sample);
        QCOMPARE(combo->currentData().toString(), QStringLiteral("eth0"));
        sample.networkRates.removeFirst();
        panel.setSample(sample);
        QCOMPARE(combo->currentText(), QStringLiteral("全部网卡"));
        QCOMPARE(combo->count(), 2);
        panel.reset(QStringLiteral("未连接"));
        QCOMPARE(combo->currentText(), QStringLiteral("全部网卡"));
    }

    void networkChartFillsWidthAndDistinguishesDirections_data()
    {
        QTest::addColumn<bool>("dark");
        QTest::addColumn<int>("width");
        for (const bool dark : {false, true}) for (const int width : {188, 214, 300})
            QTest::newRow(qPrintable(QStringLiteral("%1-%2").arg(dark ? "dark" : "light").arg(width))) << dark << width;
    }

    void networkChartFillsWidthAndDistinguishesDirections()
    {
        QFETCH(bool, dark);
        QFETCH(int, width);
        const auto previous = noxshell::ui::isApplicationDarkTheme();
        auto restore = qScopeGuard([&] { noxshell::ui::applyApplicationTheme(previous
            ? noxshell::ui::ThemeMode::Dark : noxshell::ui::ThemeMode::Light); });
        noxshell::ui::applyApplicationTheme(dark ? noxshell::ui::ThemeMode::Dark : noxshell::ui::ThemeMode::Light);
        noxshell::ui::NetworkRateChart chart;
        chart.resize(width, 92);
        const QColor up(dark ? "#7BAAFF" : "#2F6FD6");
        const QColor down(dark ? "#FFB15C" : "#B8600B");
        const auto near = [](const QColor &left, const QColor &right) {
            return qAbs(left.red() - right.red()) + qAbs(left.green() - right.green())
                + qAbs(left.blue() - right.blue()) < 80;
        };
        const QVector<noxshell::ui::NetworkRatePoint> samples = {
            {100000, 400, 100}, {112000, 900, 450}, {124000, 200, 100},
            {136000, 800, 600}, {148000, 200, 900}, {160000, 1200, 300}};
        chart.setRates(samples, 160000);
        auto rendered = chart.grab().toImage().scaled(chart.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        int upPixels = 0, downPixels = 0, leftPixels = 0;
        for (int y = 7; y < 73; ++y) for (int x = 5; x < width - 5; ++x) {
            const auto color = rendered.pixelColor(x, y);
            if (near(color, up)) ++upPixels;
            if (near(color, down)) ++downPixels;
            if (x < 36 && (near(color, up) || near(color, down))) ++leftPixels;
        }
        QVERIFY(upPixels > 80);
        QVERIFY(downPixels > 30);
        QVERIFY2(leftPixels > 10, "The former 49px gutter must now be available to the curves.");
        QCOMPARE(chart.rates().size(), samples.size());
        QCOMPARE(chart.rates().last().upload, 1200.0);
        const auto screenshots = qEnvironmentVariable("NOXSHELL_NETWORK_SCREENSHOT_DIR");
        if (!screenshots.isEmpty()) QVERIFY(chart.grab().save(QDir(screenshots).filePath(
            QStringLiteral("network-chart-%1-%2.png").arg(dark ? "dark" : "light").arg(width))));
        // On identical paths, gaps in the orange dash still reveal the blue
        // line underneath: direction must not depend on color alone.
        chart.setRates({{100000, 500, 500}, {160000, 500, 500}}, 160000);
        rendered = chart.grab().toImage().scaled(chart.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        upPixels = downPixels = 0;
        for (int y = 7; y < 73; ++y) for (int x = 60; x < width - 12; ++x) {
            if (near(rendered.pixelColor(x, y), up)) ++upPixels;
            if (near(rendered.pixelColor(x, y), down)) ++downPixels;
        }
        QVERIFY(upPixels > 10);
        QVERIFY(downPixels > 10);
        if (!screenshots.isEmpty()) QVERIFY(chart.grab().save(QDir(screenshots).filePath(
            QStringLiteral("network-chart-overlap-%1-%2.png").arg(dark ? "dark" : "light").arg(width))));
        // Very large scales and empty charts remain paintable in a narrow rail.
        chart.setRates({{100000, 12e9, 1e9}, {160000, 12e9, 1e9}}, 160000);
        QVERIFY(!chart.grab().isNull());
        chart.setRates({}, 160000);
        QVERIFY(!chart.grab().isNull());
    }

    void monitorRailVisualLayout_data()
    {
        QTest::addColumn<bool>("dark");
        QTest::addColumn<int>("railWidth");
        for (const bool dark : {false, true}) for (const int width : {220, 236, 252, 360})
            QTest::newRow(qPrintable(QStringLiteral("%1-%2").arg(dark ? "dark" : "light").arg(width))) << dark << width;
    }

    void monitorRailVisualLayout()
    {
        QFETCH(bool, dark);
        QFETCH(int, railWidth);
        const auto previous = noxshell::ui::isApplicationDarkTheme();
        auto restore = qScopeGuard([&] { noxshell::ui::applyApplicationTheme(previous
            ? noxshell::ui::ThemeMode::Dark : noxshell::ui::ThemeMode::Light); });
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        MemoryCredentialStore credentials;
        noxshell::ui::MainWindow window(directory.filePath(QStringLiteral("preview.sqlite")), nullptr, &credentials);
        noxshell::ui::applyApplicationTheme(dark ? noxshell::ui::ThemeMode::Dark : noxshell::ui::ThemeMode::Light);
        window.resize(1000, 1000);
        auto *rail = window.findChild<QWidget *>(QStringLiteral("monitorRail"));
        QVERIFY(rail);
        rail->setFixedWidth(railWidth);
        rail->show();
        window.findChild<QLabel *>(QStringLiteral("serverAddress"))->setText(QStringLiteral("203.0.113.8"));
        window.findChild<QLabel *>(QStringLiteral("monitorUptimeValue"))->setText(QStringLiteral("704 天 23 小时"));
        auto *summary = window.findChild<QFrame *>(QStringLiteral("monitorMetricSummary"));
        auto *identity = summary->findChild<QFrame *>(QStringLiteral("monitorIdentity"), Qt::FindDirectChildrenOnly);
        QVERIFY(identity);
        QVERIFY(identity->isAncestorOf(window.findChild<QLabel *>(QStringLiteral("serverAddress"))));
        auto rows = summary->findChildren<noxshell::ui::MetricCard *>(QStringLiteral("metricRow"));
        QCOMPARE(rows.size(), 3);
        rows[0]->setValue(QStringLiteral("19.1%"), QStringLiteral("内核态 2.0%"), 19);
        rows[1]->setValue(QStringLiteral("25.9%"), QStringLiteral("0.5 / 2.0 GiB"), 26);
        rows[2]->setValue(QStringLiteral("0.15"), QStringLiteral("1m / 1 核 · 5m 0.17"), 15);
        auto *panel = window.findChild<noxshell::ui::SystemDetailPanel *>();
        noxshell::MetricSample sample;
        const auto start = QDateTime::fromMSecsSinceEpoch(100000);
        sample.processes = {
            {20790, "root", 3.0, 2.0, 1024, "sshd"}, {22046, "root", 1.5, 4.0, 2048, "worker"},
            {22038, "root", 0.5, 1.0, 1024, "nginx"}, {22035, "root", 0.4, 1.0, 1024, "cache"}};
        for (const auto &path : {"/", "/dev", "/dev/shm", "/run", "/run/user/0", "/sys/fs/cgroup"})
            sample.disks.append({"ext4", QString::fromLatin1(path), 40ULL << 30, 3ULL << 30, 37ULL << 30, 8});
        for (int i = 0; i <= 60; ++i) {
            sample.capturedAt = start.addSecs(i);
            const double peak = i % 15 == 0 ? 50000 : 0;
            sample.networkRates = {{"eth0", 10000.0 + (i % 12) * 3000 + peak, 8000.0 + (i % 9) * 2400 + peak}};
            panel->setSample(sample);
        }
        window.show();
        QTest::qWait(25);
        for (int rowIndex = 0; rowIndex < rows.size(); ++rowIndex) {
            auto *row = rows.at(rowIndex);
            auto *value = row->findChild<QLabel *>(QStringLiteral("metricValue"));
            auto *progress = row->findChild<QProgressBar *>(QStringLiteral("metricProgress"));
            QCOMPARE(row->height(), 76);
            auto *circle = row->findChild<QWidget *>(QStringLiteral("metricCircularProgress"));
            QVERIFY(circle && circle->isVisible());
            QVERIFY(!progress->isVisible());
            QVERIFY(value->text() == QStringLiteral("19.1%")
                || value->text() == QStringLiteral("25.9%")
                || value->text() == QStringLiteral("0.15"));
        }
        const auto *cards = summary->findChild<QWidget *>(QStringLiteral("monitorMetricCards"));
        QVERIFY(cards);
        QCOMPARE(rows[0]->mapTo(cards, QPoint{}).y(), rows[1]->mapTo(cards, QPoint{}).y());
        QCOMPARE(rows[1]->mapTo(cards, QPoint{}).y(), rows[2]->mapTo(cards, QPoint{}).y());
        const auto *network = panel->findChild<QFrame *>(QStringLiteral("networkSectionCard"));
        QVERIFY(panel->findChildren<QLabel *>(QStringLiteral("networkRateCaption")).isEmpty());
        const auto *upload = panel->findChild<QLabel *>(QStringLiteral("networkUploadRate"));
        const auto *download = panel->findChild<QLabel *>(QStringLiteral("networkDownloadRate"));
        QCOMPARE(upload->y(), download->y());
        QCOMPARE(upload->parentWidget(), download->parentWidget());
        QVERIFY(upload->parentWidget()->height() <= 24);
        QCOMPARE(upload->accessibleName(), QStringLiteral("上传速率"));
        QCOMPARE(download->accessibleName(), QStringLiteral("下载速率"));
        const auto *processes = panel->findChild<QTreeWidget *>(QStringLiteral("realtimeProcessList"));
        QCOMPARE(network->mapTo(rail, QPoint()).x(), summary->mapTo(rail, QPoint()).x());
        QCOMPARE(network->width(), summary->width());
        QVERIFY(processes->columnWidth(0) >= 60);
        QVERIFY(processes->topLevelItem(0)->textAlignment(1) & Qt::AlignRight);
        const auto screenshots = qEnvironmentVariable("NOXSHELL_MONITOR_SCREENSHOT_DIR");
        if (!screenshots.isEmpty()) QVERIFY(rail->grab().save(QDir(screenshots).filePath(
            QStringLiteral("monitor-%1-%2.png").arg(dark ? "dark" : "light").arg(railWidth))));
        const auto *cpuCircle = rows[0]->findChild<QWidget *>(QStringLiteral("metricCircularProgress"));
        QVERIFY(cpuCircle);
        for (const auto &reading : {QStringLiteral("100.0%"), QStringLiteral("0.0%")}) {
            rows[0]->setValue(reading, QStringLiteral("内核态 100.0%"), reading.startsWith('1') ? 100 : 0);
            QCoreApplication::processEvents();
            const auto *value = rows[0]->findChild<QLabel *>(QStringLiteral("metricValue"));
            QCOMPARE(value->text(), reading);
            QVERIFY(cpuCircle->isVisible());
        }
        rows[0]->setValue(QStringLiteral("--"), QStringLiteral("等待连接：这是一段用于验证窄窗口省略与提示的较长状态说明").repeated(3), 0);
        QCoreApplication::processEvents();
        auto *detail = rows[0]->findChild<QLabel *>(QStringLiteral("metricDetail"));
        QVERIFY(detail->text().size() < detail->toolTip().size());
        QVERIFY(rows[0]->width() <= railWidth);
    }

    void parsesLegacyMemoryAvailabilityFallback()
    {
        const QByteArray payload =
            "__CPU__\ncpu 1 2 3 4 5 6 7 8\n"
            "__MEM__\nMemTotal: 1000 kB\nMemFree: 100 kB\nBuffers: 50 kB\nCached: 200 kB\nSReclaimable: 20 kB\nShmem: 10 kB\n"
            "__LOAD__\n0.10 0.20 0.30 1/1 1\n"
            "__CORES__\n2\n"
            "__DISK__\n";
        noxshell::LinuxMetricsSnapshot snapshot;
        QString error;
        QVERIFY2(noxshell::LinuxMetricsParser::parse(payload, snapshot, &error), qPrintable(error));
        QCOMPARE(snapshot.memoryAvailableBytes, quint64{360} * 1024);
        const auto sample = noxshell::LinuxMetricsParser::calculate(snapshot);
        QVERIFY(qAbs(sample.memoryPercent - 64.0) < 0.01);
    }

    void repositoryPersistsServersAndKnownHosts()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto databasePath = directory.filePath(QStringLiteral("test.sqlite3"));

        QString serverId;
        QDateTime newerLogin;
        {
            noxshell::ServerRepository repository(databasePath, false);
            QVERIFY2(repository.initialize(), qPrintable(repository.lastError()));
            noxshell::ServerProfile profile;
            profile.name = QStringLiteral("persisted-host");
            profile.host = QStringLiteral("192.0.2.10");
            profile.user = QStringLiteral("ops");
            profile.os = QStringLiteral("linux");
            profile.group = QStringLiteral("test");
            profile.connectionMode = noxshell::ConnectionMode::Ssh;
            profile.authentication = noxshell::AuthenticationMethod::PrivateKey;
            profile.privateKeyPath = QStringLiteral("~/.ssh/id_ed25519");
            profile.credentialRef = QStringLiteral("server/test-reference");
            QVERIFY2(repository.saveServer(profile), qPrintable(repository.lastError()));
            serverId = profile.id;
            QVERIFY(repository.saveKnownHost(profile.host, 22, QStringLiteral("ED25519"), QStringLiteral("SHA256:test-fingerprint")));
            QVERIFY2(repository.saveKnownHost(profile.host, 22, {}, QStringLiteral("SHA256:rotated-fingerprint")),
                qPrintable(repository.lastError()));
            QCOMPARE(repository.knownHostFingerprint(profile.host, 22), QStringLiteral("SHA256:rotated-fingerprint"));
            QVERIFY(repository.saveTerminalState({profile.id, profile.id}, 1));
            const auto olderLogin = QDateTime::currentDateTime().addSecs(-120);
            newerLogin = QDateTime::currentDateTime().addSecs(-30);
            QVERIFY(repository.recordSuccessfulLogin(profile.id, olderLogin));
            QVERIFY(repository.recordSuccessfulLogin(profile.id, newerLogin));
            QVERIFY(repository.recordSuccessfulLogin(profile.id, olderLogin));
            noxshell::MonitoringThresholds thresholds{70.0, 71.0, 72.0, 73.0};
            QVERIFY(repository.saveMonitoringThresholds(profile.id, thresholds));
            noxshell::MetricSample metric;
            metric.capturedAt = QDateTime::currentDateTime().addSecs(-5);
            metric.cpuReady = true;
            metric.cpuPercent = 42.0;
            metric.memoryPercent = 51.0;
            metric.load1 = 1.0;
            metric.cpuCoreCount = 2;
            metric.primaryDisk.totalBytes = 100;
            metric.primaryDisk.usagePercent = 64;
            QVERIFY(repository.saveMetricSample(profile.id, metric));
            noxshell::MonitoringAlert alert{0, profile.id, QStringLiteral("CPU"), 90.0, 70.0, QDateTime::currentDateTime()};
            QVERIFY(repository.recordMonitoringAlert(alert));
            noxshell::FileTransferTask transfer;
            transfer.id = 7;
            transfer.localPath = QStringLiteral("/tmp/local.bin");
            transfer.remotePath = QStringLiteral("/tmp/remote.bin");
            transfer.completed = 10;
            transfer.total = 100;
            transfer.state = noxshell::TransferState::Failed;
            transfer.message = QStringLiteral("network error");
            QVERIFY(repository.saveTransferTask(profile.id, transfer));
            profile.name = QStringLiteral("persisted-host-edited");
            profile.port = 2222;
            QVERIFY2(repository.saveServer(profile), qPrintable(repository.lastError()));
        }
        {
            noxshell::ServerRepository repository(databasePath, false);
            QVERIFY2(repository.initialize(), qPrintable(repository.lastError()));
            const auto servers = repository.loadServers();
            QCOMPARE(servers.size(), 1);
            QCOMPARE(servers.first().id, serverId);
            QCOMPARE(servers.first().name, QStringLiteral("persisted-host-edited"));
            QCOMPARE(servers.first().port, static_cast<quint16>(2222));
            QCOMPARE(servers.first().group, QStringLiteral("test"));
            QCOMPARE(servers.first().credentialRef, QStringLiteral("server/test-reference"));
            QVERIFY(repository.loadServerGroups().contains(QStringLiteral("test")));
            QVERIFY(repository.saveServerGroup(QStringLiteral("空分组")));
            QVERIFY(repository.loadServerGroups().contains(QStringLiteral("空分组")));
            QVERIFY(repository.renameServerGroup(QStringLiteral("test"), QStringLiteral("生产环境")));
            QCOMPARE(repository.loadServers().first().group, QStringLiteral("生产环境"));
            QVERIFY(repository.deleteServerGroup(QStringLiteral("生产环境")));
            QCOMPARE(repository.loadServers().first().group, QString{});
            QVERIFY(servers.first().password.isEmpty());
            QCOMPARE(repository.knownHostFingerprint(QStringLiteral("192.0.2.10"), 22), QStringLiteral("SHA256:rotated-fingerprint"));
            const auto terminalState = repository.loadTerminalState();
            QCOMPARE(terminalState.serverIds, QStringList({serverId, serverId}));
            QCOMPARE(terminalState.currentIndex, 1);
            const auto recentLogins = repository.loadRecentLogins();
            QCOMPARE(recentLogins.size(), 1);
            QCOMPARE(recentLogins.at(0).serverId, serverId);
            QCOMPARE(recentLogins.at(0).serverName, QStringLiteral("persisted-host-edited"));
            QCOMPARE(recentLogins.at(0).connectedAt.toUTC(), newerLogin.toUTC());
            const auto thresholds = repository.loadMonitoringThresholds(serverId);
            QCOMPARE(thresholds.cpuPercent, 70.0);
            QCOMPARE(thresholds.diskPercent, 73.0);
            const auto metrics = repository.loadMetricHistory(serverId, QDateTime::currentDateTime().addSecs(-60));
            QCOMPARE(metrics.size(), 1);
            QCOMPARE(metrics.first().cpuPercent, 42.0);
            QCOMPARE(metrics.first().diskPercent, 64.0);
            const auto alerts = repository.loadMonitoringAlerts(serverId);
            QCOMPARE(alerts.size(), 1);
            QCOMPARE(alerts.first().metric, QStringLiteral("CPU"));
            const auto transfers = repository.loadTransferTasks(serverId);
            QCOMPARE(transfers.size(), 1);
            QCOMPARE(transfers.first().id, quint64{7});
            QCOMPARE(transfers.first().state, noxshell::TransferState::Failed);
            QCOMPARE(transfers.first().message, QStringLiteral("network error"));
            QVERIFY2(repository.deleteServer(serverId), qPrintable(repository.lastError()));
            QVERIFY(repository.loadServers().isEmpty());
            QVERIFY(repository.loadRecentLogins().isEmpty());
            QVERIFY(!repository.deleteServer(serverId));
        }
    }

    void loginHistoryMigrationKeepsOnlyLatestRecordPerServer()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto databasePath = directory.filePath(QStringLiteral("legacy-history.sqlite3"));
        const auto seedConnection = QStringLiteral("legacy-history-seed");
        {
            auto database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), seedConnection);
            database.setDatabaseName(databasePath);
            QVERIFY(database.open());
            QSqlQuery query(database);
            QVERIFY(query.exec(QStringLiteral(
                "CREATE TABLE login_history (id INTEGER PRIMARY KEY AUTOINCREMENT,"
                "server_id TEXT NOT NULL,connected_at TEXT NOT NULL)")));
            const auto insertLogin = [&](const QString &serverId, const QString &connectedAt) {
                QSqlQuery insert(database);
                insert.prepare(QStringLiteral("INSERT INTO login_history(server_id,connected_at) VALUES(?,?)"));
                insert.addBindValue(serverId);
                insert.addBindValue(connectedAt);
                return insert.exec();
            };
            QVERIFY(insertLogin(QStringLiteral("server-a"), QStringLiteral("2026-08-15T10:00:00.000Z")));
            QVERIFY(insertLogin(QStringLiteral("server-a"), QStringLiteral("2026-08-15T12:00:00.000Z")));
            QVERIFY(insertLogin(QStringLiteral("server-a"), QStringLiteral("2026-08-15T11:00:00.000Z")));
            QVERIFY(insertLogin(QStringLiteral("server-b"), QStringLiteral("2026-08-15T09:00:00.000Z")));
            database.close();
        }
        QSqlDatabase::removeDatabase(seedConnection);

        {
            noxshell::ServerRepository repository(databasePath, false);
            QVERIFY2(repository.initialize(), qPrintable(repository.lastError()));
        }

        const auto verifyConnection = QStringLiteral("legacy-history-verify");
        {
            auto database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), verifyConnection);
            database.setDatabaseName(databasePath);
            QVERIFY(database.open());
            QSqlQuery query(database);
            QVERIFY(query.exec(QStringLiteral(
                "SELECT server_id,connected_at FROM login_history ORDER BY server_id")));
            QVERIFY(query.next());
            QCOMPARE(query.value(0).toString(), QStringLiteral("server-a"));
            QCOMPARE(query.value(1).toString(), QStringLiteral("2026-08-15T12:00:00.000Z"));
            QVERIFY(query.next());
            QCOMPARE(query.value(0).toString(), QStringLiteral("server-b"));
            QVERIFY(!query.next());

            QSqlQuery duplicate(database);
            duplicate.prepare(QStringLiteral("INSERT INTO login_history(server_id,connected_at) VALUES(?,?)"));
            duplicate.addBindValue(QStringLiteral("server-a"));
            duplicate.addBindValue(QStringLiteral("2026-08-15T13:00:00.000Z"));
            QVERIFY(!duplicate.exec());
            database.close();
        }
        QSqlDatabase::removeDatabase(verifyConnection);
    }

    void commandHistoryPersistsFavoritesNotesAndManagement()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        noxshell::ServerRepository repository(directory.filePath(QStringLiteral("command-history.sqlite3")), false);
        QVERIFY2(repository.initialize(), qPrintable(repository.lastError()));
        noxshell::ServerProfile profile;
        profile.name = QStringLiteral("history-host");
        profile.host = QStringLiteral("192.0.2.20");
        profile.user = QStringLiteral("root");
        QVERIFY(repository.saveServer(profile));
        noxshell::ServerProfile secondProfile;
        secondProfile.name = QStringLiteral("other-host");
        secondProfile.host = QStringLiteral("192.0.2.21");
        secondProfile.user = QStringLiteral("ops");
        QVERIFY(repository.saveServer(secondProfile));

        const auto older = QDateTime::currentDateTime().addSecs(-60);
        const auto newer = QDateTime::currentDateTime();
        QVERIFY(repository.recordCommand(profile.id, QStringLiteral("  pwd  "), older));
        QVERIFY(repository.recordCommand(profile.id, QStringLiteral("ls -la"), older));
        QVERIFY(repository.recordCommand(profile.id, QStringLiteral("pwd"), newer));
        auto entries = repository.loadCommandHistory();
        QCOMPARE(entries.size(), 2);
        QCOMPARE(entries.first().command, QStringLiteral("pwd"));
        QCOMPARE(entries.first().serverName, QStringLiteral("history-host"));
        const auto pwdId = entries.first().id;
        QVERIFY(repository.setCommandFavorite(pwdId, true));
        QVERIFY(repository.setCommandNote(pwdId, QStringLiteral("查看当前目录")));
        // The same command remains one device-wide favorite when executed on
        // another host; only its latest source context is updated.
        QVERIFY(repository.recordCommand(secondProfile.id, QStringLiteral("pwd"), newer.addSecs(1)));
        entries = repository.loadCommandHistory(true);
        QCOMPARE(entries.size(), 1);
        QCOMPARE(entries.first().note, QStringLiteral("查看当前目录"));
        QVERIFY(entries.first().favorite);
        QCOMPARE(entries.first().serverName, QStringLiteral("other-host"));
        QVERIFY(repository.clearCommandHistory());
        entries = repository.loadCommandHistory();
        QCOMPARE(entries.size(), 1);
        QCOMPARE(entries.first().command, QStringLiteral("pwd"));
        QCOMPARE(entries.first().note, QStringLiteral("查看当前目录"));
        QVERIFY(entries.first().favorite);
        QCOMPARE(repository.loadCommandHistory(true).size(), 1);

        QVERIFY(repository.clearCommandFavorites());
        QVERIFY(repository.loadCommandHistory(true).isEmpty());
        entries = repository.loadCommandHistory();
        QCOMPARE(entries.size(), 1);
        QVERIFY(!entries.first().favorite);
        QVERIFY(repository.recordCommand(profile.id, QStringLiteral("whoami")));
        entries = repository.loadCommandHistory();
        QCOMPARE(entries.size(), 2);
        QVERIFY(repository.deleteCommandHistory(entries.last().id));
        QCOMPARE(repository.loadCommandHistory().size(), 1);
        QVERIFY(repository.clearCommandHistory());
        QVERIFY(repository.loadCommandHistory().isEmpty());
    }

    void commandHistorySearchFindsOlderRowsAndTreatsKeywordsLiterally()
    {
        QTemporaryDir directory;
        noxshell::ServerRepository repository(directory.filePath(QStringLiteral("command-search.sqlite")), false);
        QVERIFY(repository.initialize());
        noxshell::ServerProfile server;
        server.name = QStringLiteral("search-fixture"); server.host = QStringLiteral("192.0.2.11");
        server.user = QStringLiteral("root");
        QVERIFY(repository.saveServer(server));
        const auto now = QDateTime::currentDateTime();
        QVERIFY(repository.recordCommand(server.id, QStringLiteral("netstat -nt"), now.addSecs(-1000)));
        const auto oldId = repository.loadCommandHistory().first().id;
        QVERIFY(repository.setCommandNote(oldId, QStringLiteral("获取连接数 100%_done")));
        for (int index = 0; index < 305; ++index)
            QVERIFY(repository.recordCommand(server.id, QStringLiteral("echo fixture-%1").arg(index), now.addSecs(index)));
        const auto recent = repository.loadCommandHistory(false, 300);
        QCOMPARE(recent.size(), 300);
        QVERIFY(std::none_of(recent.cbegin(), recent.cend(), [oldId](const auto &entry) { return entry.id == oldId; }));
        const auto older = repository.loadCommandHistory(false, 300, QStringLiteral(" NETSTAT "));
        QCOMPARE(older.size(), 1);
        QCOMPARE(older.first().id, oldId);
        QCOMPARE(repository.loadCommandHistory(false, 300, QStringLiteral("获取连接数")).size(), 1);
        QCOMPARE(repository.loadCommandHistory(false, 300, QStringLiteral("100%_done")).size(), 1);
        QVERIFY(repository.loadCommandHistory(false, 300, QStringLiteral("not_a_%_match")).isEmpty());
        QVERIFY(repository.loadCommandHistory(false, 300, QStringLiteral("' OR 1=1 --")).isEmpty());
        QVERIFY(repository.loadCommandHistory(true, 300, QStringLiteral("netstat")).isEmpty());
        QVERIFY(repository.setCommandFavorite(oldId, true));
        QCOMPARE(repository.loadCommandHistory(true, 300, QStringLiteral("netstat")).size(), 1);
        QCOMPARE(repository.loadCommandHistory(false, 500, QStringLiteral("  ")).size(), 306);
    }

    void commandHistorySearchAndClearWorkAcrossTabs_data()
    {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }

    void commandHistorySearchAndClearWorkAcrossTabs()
    {
        QFETCH(bool, dark);
        const auto previousTheme = noxshell::ui::storedThemeMode();
        const auto restore = qScopeGuard([&] { noxshell::ui::applyApplicationTheme(previousTheme); });
        noxshell::ui::applyApplicationTheme(dark ? noxshell::ui::ThemeMode::Dark : noxshell::ui::ThemeMode::Light);
        QTemporaryDir directory;
        noxshell::ServerRepository repository(directory.filePath(QStringLiteral("search-panel.sqlite")), false);
        QVERIFY(repository.initialize());
        noxshell::ServerProfile server;
        server.name = QStringLiteral("test-host"); server.host = QStringLiteral("192.0.2.11");
        server.user = QStringLiteral("root");
        QVERIFY(repository.saveServer(server));
        QVERIFY(repository.recordCommand(server.id, QStringLiteral("netstat -nt")));
        const auto favoriteId = repository.loadCommandHistory().first().id;
        QVERIFY(repository.setCommandFavorite(favoriteId, true));
        QVERIFY(repository.setCommandNote(favoriteId, QStringLiteral("获取连接数")));
        QVERIFY(repository.recordCommand(server.id, QStringLiteral("ps -fx")));
        QVERIFY(repository.recordCommand(server.id, QStringLiteral("ip addr")));
        noxshell::ui::CommandHistoryPanel panel(&repository);
        panel.setServerId(server.id);
        panel.resize(1000, 240); panel.show();
        auto *search = panel.findChild<QLineEdit *>(QStringLiteral("commandHistorySearch"));
        auto *clear = panel.findChild<QToolButton *>(QStringLiteral("commandHistoryClearSearchButton"));
        auto *tabs = panel.findChild<QTabBar *>(QStringLiteral("commandHistoryTabs"));
        auto *tree = panel.findChild<QTreeWidget *>(QStringLiteral("commandHistoryList"));
        QVERIFY(search && clear && tabs && tree);
        QSignalSpy selected(&panel, &noxshell::ui::CommandHistoryPanel::commandSelected);
        QSignalSpy executed(&panel, &noxshell::ui::CommandHistoryPanel::commandExecutionRequested);
        QCOMPARE(tree->topLevelItemCount(), 3);
        QVERIFY(!clear->isEnabled());
        search->setText(QStringLiteral("PS"));
        QTest::keyClick(search, Qt::Key_Return);
        QCOMPARE(tree->topLevelItemCount(), 1);
        QCOMPARE(tree->topLevelItem(0)->text(1), QStringLiteral("ps -fx"));
        QCOMPARE(executed.count(), 0);
        QCOMPARE(selected.count(), 0);
        tabs->setCurrentIndex(1);
        QCOMPARE(search->text(), QStringLiteral("PS"));
        QCOMPARE(tree->topLevelItemCount(), 0);
        search->setText(QStringLiteral("连接"));
        QTRY_COMPARE_WITH_TIMEOUT(tree->topLevelItemCount(), 1, 1000);
        QCOMPARE(tree->topLevelItem(0)->text(1), QStringLiteral("netstat -nt"));
        panel.refresh();
        QCOMPARE(search->text(), QStringLiteral("连接"));
        QCOMPARE(tree->topLevelItemCount(), 1);
        const auto captureDir = qEnvironmentVariable("NOXSHELL_COMMAND_SEARCH_SCREENSHOT_DIR");
        if (!captureDir.isEmpty()) {
            QApplication::processEvents();
            QVERIFY(panel.grab().save(QDir(captureDir).filePath(dark ? QStringLiteral("search-dark.png") : QStringLiteral("search-light.png"))));
        }
        QTest::mouseClick(clear, Qt::LeftButton);
        QVERIFY(search->text().isEmpty());
        QVERIFY(!clear->isEnabled());
        QCOMPARE(tree->topLevelItemCount(), 1); // Still on favorites.
        tabs->setCurrentIndex(0);
        QCOMPARE(tree->topLevelItemCount(), 3);
        search->setText(QStringLiteral("no-such-command"));
        QTRY_COMPARE_WITH_TIMEOUT(tree->topLevelItemCount(), 0, 1000);
        QTest::mouseClick(clear, Qt::LeftButton);
        QCOMPARE(tree->topLevelItemCount(), 3);
        QCOMPARE(repository.loadCommandHistory().size(), 3);
        QCOMPARE(repository.loadCommandHistory(true).size(), 1);
    }

    void commandHistoryMigratesExistingPerServerDataWithoutLoss()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto databasePath = directory.filePath(QStringLiteral("legacy-command-history.sqlite3"));
        QString firstServerId;
        QString secondServerId;
        {
            noxshell::ServerRepository repository(databasePath, false);
            QVERIFY2(repository.initialize(), qPrintable(repository.lastError()));
            noxshell::ServerProfile first;
            first.name = QStringLiteral("first-host");
            first.host = QStringLiteral("192.0.2.30");
            first.user = QStringLiteral("root");
            QVERIFY(repository.saveServer(first));
            firstServerId = first.id;
            noxshell::ServerProfile second;
            second.name = QStringLiteral("second-host");
            second.host = QStringLiteral("192.0.2.31");
            second.user = QStringLiteral("root");
            QVERIFY(repository.saveServer(second));
            secondServerId = second.id;
        }

        const auto seedConnection = QStringLiteral("legacy-command-history-seed");
        {
            auto database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), seedConnection);
            database.setDatabaseName(databasePath);
            QVERIFY(database.open());
            QSqlQuery query(database);
            QVERIFY(query.exec(QStringLiteral("DROP TABLE command_history")));
            QVERIFY(query.exec(QStringLiteral(
                "CREATE TABLE command_history (id INTEGER PRIMARY KEY AUTOINCREMENT,"
                "server_id TEXT NOT NULL,command TEXT NOT NULL,note TEXT NOT NULL DEFAULT '',"
                "favorite INTEGER NOT NULL DEFAULT 0,executed_at TEXT NOT NULL,"
                "UNIQUE(server_id,command),FOREIGN KEY(server_id) REFERENCES servers(id) ON DELETE CASCADE)")));
            query.prepare(QStringLiteral(
                "INSERT INTO command_history(server_id,command,note,favorite,executed_at) VALUES(?,?,?,?,?)"));
            const auto insert = [&](const QString &serverId, const QString &command, const QString &note,
                                    bool favorite, const QString &time) {
                query.bindValue(0, serverId);
                query.bindValue(1, command);
                query.bindValue(2, note);
                query.bindValue(3, favorite ? 1 : 0);
                query.bindValue(4, time);
                return query.exec();
            };
            QVERIFY(insert(firstServerId, QStringLiteral("systemctl restart app"),
                QStringLiteral("发布后重启"), true, QStringLiteral("2026-08-27T09:00:00.000Z")));
            QVERIFY(insert(secondServerId, QStringLiteral("systemctl restart app"),
                QStringLiteral(""), false, QStringLiteral("2026-08-28T09:00:00.000Z")));
            QVERIFY(insert(firstServerId, QStringLiteral("uptime"),
                QStringLiteral(""), false, QStringLiteral("2026-08-27T08:00:00.000Z")));
            database.close();
        }
        QSqlDatabase::removeDatabase(seedConnection);

        noxshell::ServerRepository migrated(databasePath, false);
        QVERIFY2(migrated.initialize(), qPrintable(migrated.lastError()));
        const auto entries = migrated.loadCommandHistory();
        QCOMPARE(entries.size(), 2);
        const auto restart = std::find_if(entries.cbegin(), entries.cend(), [](const auto &entry) {
            return entry.command == QStringLiteral("systemctl restart app");
        });
        QVERIFY(restart != entries.cend());
        QVERIFY(restart->favorite);
        QCOMPARE(restart->note, QStringLiteral("发布后重启"));
        QCOMPARE(restart->serverName, QStringLiteral("second-host"));
        QVERIFY(migrated.deleteServer(secondServerId));
        QCOMPARE(migrated.loadCommandHistory().size(), 2);
    }

    void realSshFailureIsReportedWithoutBlockingUi()
    {
        noxshell::SshSession session(nullptr, nullptr);
        QSignalSpy statusSpy(&session, &noxshell::SshSession::connectionChanged);
        QSignalSpy outputSpy(&session, &noxshell::SshSession::outputReceived);

        noxshell::ServerProfile profile;
        profile.name = QStringLiteral("unreachable-test");
        profile.host = QStringLiteral("127.0.0.1");
        profile.port = 1;
        profile.user = QStringLiteral("nobody");
        profile.connectionMode = noxshell::ConnectionMode::Ssh;
        profile.authentication = noxshell::AuthenticationMethod::Password;
        profile.password = QStringLiteral("not-a-real-password");

        session.connectTo(profile);
        QTRY_VERIFY_WITH_TIMEOUT(!outputSpy.isEmpty(), 10000);
        const auto output = outputSpy.last().at(0).toString();
        QVERIFY(output.contains(QStringLiteral("TCP失败")) || output.contains(QStringLiteral("SSH 握手失败")));
        QVERIFY(!session.isConnected());
        QVERIFY(statusSpy.count() >= 2);
    }

    void configuredRealSshHandshakeReachesAuthentication()
    {
        const auto endpoint = qEnvironmentVariable("NOXSHELL_SSH_TEST_ENDPOINT");
        if (endpoint.isEmpty()) QSKIP("NOXSHELL_SSH_TEST_ENDPOINT 未配置，跳过真实 SSH 握手测试");
        const auto separator = endpoint.lastIndexOf(QLatin1Char(':'));
        QVERIFY2(separator > 0, "测试地址格式必须为 host:port");
        bool portValid = false;
        const auto port = endpoint.mid(separator + 1).toUShort(&portValid);
        QVERIFY(portValid);

        noxshell::SshSession session(nullptr, nullptr);
        QSignalSpy statusSpy(&session, &noxshell::SshSession::connectionChanged);
        connect(&session, &noxshell::SshSession::hostKeyVerificationRequired, &session,
            [&session](const QString &, const QString &, const QString &) { session.approveHostKey(true); });
        noxshell::ServerProfile profile;
        profile.id = QStringLiteral("configured-real-handshake");
        profile.name = QStringLiteral("configured-real-handshake");
        profile.host = endpoint.left(separator);
        profile.port = port;
        profile.user = QStringLiteral("root");
        profile.connectionMode = noxshell::ConnectionMode::Ssh;
        profile.authentication = noxshell::AuthenticationMethod::Password;
        session.connectTo(profile);

        QTRY_VERIFY_WITH_TIMEOUT([&] {
            for (const auto &arguments : statusSpy) {
                const auto message = arguments.at(1).toString();
                if (message.contains(QStringLiteral("SSH 认证失败"))) return true;
                if (message.contains(QStringLiteral("SSH 握手失败"))) return true;
            }
            return false;
        }(), 12000);
        const auto finalMessage = statusSpy.last().at(1).toString();
        QVERIFY2(finalMessage.contains(QStringLiteral("SSH 认证失败")), qPrintable(finalMessage));
    }

    void demoSessionProducesMetricSamples()
    {
        noxshell::SshSession session(nullptr, nullptr);
        QSignalSpy metricSpy(&session, &noxshell::SshSession::metricSampleReceived);

        noxshell::ServerProfile profile;
        profile.name = QStringLiteral("demo-metrics");
        profile.host = QStringLiteral("10.0.0.11");
        profile.user = QStringLiteral("root");
        profile.connectionMode = noxshell::ConnectionMode::Demo;
        session.connectTo(profile);
        QTRY_VERIFY_WITH_TIMEOUT(session.isConnected(), 1000);
        session.requestMetrics();
        QTRY_COMPARE_WITH_TIMEOUT(metricSpy.count(), 1, 1000);

        const auto sample = qvariant_cast<noxshell::MetricSample>(metricSpy.first().at(0));
        QVERIFY(sample.cpuReady);
        QVERIFY(sample.cpuPercent > 0.0);
        QCOMPARE(sample.cpuCoreCount, 4);
        QCOMPARE(sample.primaryDisk.mountPoint, QStringLiteral("/"));
    }

    void demoRemoteFileCanBeCreatedEditedAndRead()
    {
        noxshell::SshSession session(nullptr, nullptr);
        noxshell::ServerProfile profile;
        profile.id = QStringLiteral("demo-file-content");
        profile.name = QStringLiteral("demo-file-content");
        profile.user = QStringLiteral("root");
        profile.connectionMode = noxshell::ConnectionMode::Demo;
        session.connectTo(profile);
        QTRY_VERIFY_WITH_TIMEOUT(session.isConnected(), 1000);

        const auto path = QStringLiteral("/var/www/app/created.conf");
        QSignalSpy writeSpy(&session, &noxshell::SshSession::remoteFileWritten);
        QSignalSpy writeFailureSpy(&session, &noxshell::SshSession::remoteFileWriteFailed);
        QSignalSpy readSpy(&session, &noxshell::SshSession::remoteFileRead);

        const auto createId = session.writeFile(path, QByteArray("enabled=true\n"), false);
        QTRY_COMPARE_WITH_TIMEOUT(writeSpy.count(), 1, 1000);
        QCOMPARE(writeSpy.last().at(0).toULongLong(), createId);
        QCOMPARE(writeSpy.last().at(1).toString(), path);

        session.readFile(path);
        QTRY_COMPARE_WITH_TIMEOUT(readSpy.count(), 1, 1000);
        QCOMPARE(readSpy.last().at(2).toByteArray(), QByteArray("enabled=true\n"));

        session.writeFile(path, QByteArray("must-not-overwrite"), false);
        QTRY_COMPARE_WITH_TIMEOUT(writeFailureSpy.count(), 1, 1000);
        QVERIFY(writeFailureSpy.last().at(2).toString().contains(QStringLiteral("已存在")));

        session.writeFile(path, QByteArray("enabled=false\n"), true);
        QTRY_COMPARE_WITH_TIMEOUT(writeSpy.count(), 2, 1000);
        session.readFile(path);
        QTRY_COMPARE_WITH_TIMEOUT(readSpy.count(), 2, 1000);
        QCOMPARE(readSpy.last().at(2).toByteArray(), QByteArray("enabled=false\n"));
    }

    void remoteEditorInitialLoadKeepsTextOutsideGutter_data()
    {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }

    void remoteEditorInitialLoadKeepsTextOutsideGutter()
    {
        QFETCH(bool, dark);
        SettingsGuard settingsGuard;
        noxshell::AppSettings::instance()->setValue(QStringLiteral("terminal/fontSize"), 10);
        noxshell::ui::applyApplicationTheme(dark ? noxshell::ui::ThemeMode::Dark : noxshell::ui::ThemeMode::Light);
        const auto themeReset = qScopeGuard([] { noxshell::ui::applyApplicationTheme(noxshell::ui::ThemeMode::Light); });
        noxshell::SshSession session(nullptr, nullptr);
        noxshell::ServerProfile profile;
        profile.name = QStringLiteral("演示服务器");
        profile.connectionMode = noxshell::ConnectionMode::Demo;
        session.connectTo(profile);
        QTRY_VERIFY_WITH_TIMEOUT(session.isConnected(), 1000);
        const QString path = QStringLiteral("/var/www/app/config.yml");
        QByteArray content("services:\n  - name: proxy.8001\n    addr: \"127.0.0.1:8001\"\n    enabled: true\n    # Local display fixture only\n");
        for (int line = 0; line < 1000; ++line) content += "    item_" + QByteArray::number(line) + ": 42\n";
        QSignalSpy written(&session, &noxshell::SshSession::remoteFileWritten);
        session.writeFile(path, content, false);
        QTRY_COMPARE_WITH_TIMEOUT(written.count(), 1, 1000);
        noxshell::ui::RemoteFileEditor window(&session, profile.name, path);
        window.setAttribute(Qt::WA_DeleteOnClose, false);
        auto *editor = window.findChild<QPlainTextEdit *>(QStringLiteral("remoteFileEditorText"));
        auto *gutter = window.findChild<QWidget *>(QStringLiteral("remoteFileEditorLineNumbers"));
        QVERIFY(editor);
        QVERIFY(gutter);
        bool initialGeometryChecked = false;
        bool initialGeometryCorrect = false;
        connect(&session, &noxshell::SshSession::remoteFileRead, &window, [&](quint64, const QString &readPath, const QByteArray &) {
            if (readPath != path) return;
            initialGeometryChecked = true;
            // Check synchronously after the real load callback, BEFORE scrolling,
            // resizing, grabbing, or another event can accidentally repair it.
            const int minimumGutter = 14 + editor->fontMetrics().horizontalAdvance(QString::number(editor->blockCount()));
            initialGeometryCorrect = editor->viewport()->geometry().left() > gutter->geometry().right()
                && gutter->width() >= minimumGutter;
            qInfo() << "initial editor viewport/gutter" << editor->viewport()->geometry() << gutter->geometry();
        });
        window.show();
        QTRY_VERIFY_WITH_TIMEOUT(initialGeometryChecked, 1000);
        QCOMPARE(editor->toPlainText().toUtf8(), content);
        QCOMPARE(editor->verticalScrollBar()->value(), 0);
        QCOMPARE(editor->horizontalScrollBar()->value(), 0);
        QVERIFY2(initialGeometryCorrect, "The line-number gutter overlaps the first characters on initial load");
        QCoreApplication::processEvents();
        QVERIFY(editor->viewport()->geometry().left() > gutter->geometry().right());
        QVERIFY(editor->cursorRect().left() >= 0);
        QVERIFY(editor->cursorRect().top() >= 0);
        QCOMPARE(editor->fontMetrics().horizontalAdvance(QLatin1Char('i')),
            editor->fontMetrics().horizontalAdvance(QLatin1Char('W')));
        auto *tabs = window.findChild<QTabBar *>(QStringLiteral("remoteFileEditorTabs"));
        auto *position = window.findChild<QLabel *>(QStringLiteral("remoteFileEditorPosition"));
        auto *status = window.findChild<QLabel *>(QStringLiteral("remoteFileEditorStatus"));
        auto *findPanel = window.findChild<QWidget *>(QStringLiteral("remoteFileFindPanel"));
        QVERIFY(tabs && position && status && findPanel);
        QCOMPARE(tabs->tabText(0), QStringLiteral("config.yml"));
        QCOMPARE(tabs->tabToolTip(0), path);
        QCOMPARE(editor->font().pointSize(), 10);
        QCOMPARE(editor->document()->defaultFont().pointSize(), 10);
        const int originalLineHeight = editor->fontMetrics().height();
        noxshell::AppSettings::instance()->setValue(QStringLiteral("terminal/fontSize"), 16);
        QCOMPARE(editor->font().pointSize(), 16);
        QCOMPARE(editor->document()->defaultFont().pointSize(), 16);
        QVERIFY(editor->fontMetrics().height() > originalLineHeight);
        QVERIFY(editor->viewport()->geometry().left() > gutter->geometry().right());
        QCOMPARE(editor->toPlainText().toUtf8(), content);
        QVERIFY(tabs->tabIcon(0).isNull());
        noxshell::AppSettings::instance()->setValue(QStringLiteral("terminal/fontSize"), 10);
        QVERIFY(!window.findChild<QFrame *>(QStringLiteral("remoteFileEditorToolbar")));
        QVERIFY(!findPanel->isVisible());
        QCOMPARE(editor->mapTo(&window, QPoint()).y(), tabs->height());
        QVERIFY(tabs->tabIcon(0).isNull());
        QVERIFY(position->text().contains(QStringLiteral("行 1，列 1")));
        QVERIFY(!editor->document()->firstBlock().layout()->formats().isEmpty());
        const auto captureDir = qEnvironmentVariable("NOXSHELL_EDITOR_CAPTURE_DIR");
        if (!captureDir.isEmpty()) {
            QVERIFY(QDir().mkpath(captureDir));
            QVERIFY(window.grab().save(captureDir + (dark ? QStringLiteral("/dark.png") : QStringLiteral("/light.png"))));
        }
        // A live theme change must update the gutter/highlight without editing
        // content, scrolling the document, or showing an unsaved marker.
        noxshell::ui::applyApplicationTheme(dark ? noxshell::ui::ThemeMode::Light : noxshell::ui::ThemeMode::Dark);
        QCoreApplication::processEvents();
        QCOMPARE(editor->toPlainText().toUtf8(), content);
        QVERIFY(tabs->tabIcon(0).isNull());
        QVERIFY(editor->viewport()->geometry().left() > gutter->geometry().right());
        noxshell::ui::applyApplicationTheme(dark ? noxshell::ui::ThemeMode::Dark : noxshell::ui::ThemeMode::Light);
        window.resize(600, 420);
        QCoreApplication::processEvents();
        QVERIFY(editor->viewport()->geometry().left() > gutter->geometry().right());
        QCOMPARE(editor->mapTo(&window, QPoint()).y(), tabs->height());
        bool wrapActionFound = false;
        QTimer::singleShot(0, &window, [&] {
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            if (!menu) return;
            auto *wrap = menu->findChild<QAction *>(QStringLiteral("remoteFileEditorWrapAction"));
            wrapActionFound = wrap && wrap->isCheckable() && !wrap->isChecked();
            if (wrapActionFound) wrap->trigger();
            menu->close();
        });
        const QPoint menuPoint(20, 20);
        QContextMenuEvent menuEvent(QContextMenuEvent::Mouse, menuPoint, editor->viewport()->mapToGlobal(menuPoint));
        QApplication::sendEvent(editor->viewport(), &menuEvent);
        QVERIFY(wrapActionFound);
        QCOMPARE(editor->lineWrapMode(), QPlainTextEdit::WidgetWidth);
        QCOMPARE(editor->toPlainText().toUtf8(), content);
        QVERIFY(tabs->tabIcon(0).isNull());
        editor->setFocus();
        QTest::keyClick(editor, Qt::Key_F, Qt::ControlModifier);
        QVERIFY(findPanel->isVisible());
        QCOMPARE(findPanel->mapTo(&window, QPoint()).y(), tabs->height());
        QTest::mouseClick(window.findChild<QToolButton *>(QStringLiteral("remoteFileFindClose")), Qt::LeftButton);
        QVERIFY(!findPanel->isVisible());
        editor->insertPlainText(QStringLiteral("# edited\n"));
        QVERIFY(!tabs->tabIcon(0).isNull());
        QVERIFY(status->text().contains(QStringLiteral("未保存")));
        QTest::keyClick(editor, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(editor->toPlainText().toUtf8(), content);
        QTest::keyClick(editor, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        QVERIFY(editor->toPlainText().startsWith(QStringLiteral("# edited\n")));
        QSignalSpy saved(&session, &noxshell::SshSession::remoteFileWritten);
        QTest::keyClick(editor, Qt::Key_S, Qt::ControlModifier);
        QTRY_COMPARE_WITH_TIMEOUT(saved.count(), 1, 1000);
        QVERIFY(tabs->tabIcon(0).isNull());
        QVERIFY(status->text().contains(QStringLiteral("已保存")));
        // Crossing line-number digit boundaries must stay aligned immediately.
        for (const int lines : {9, 10, 99, 100, 999, 1000}) {
            editor->setPlainText(QStringLiteral("key: value\n").repeated(lines - 1) + QStringLiteral("last: true"));
            QCOMPARE(editor->blockCount(), lines);
            QVERIFY(editor->viewport()->geometry().left() > gutter->geometry().right());
            QVERIFY(gutter->width() >= 14 + editor->fontMetrics().horizontalAdvance(QString::number(lines)));
        }
    }

    void remoteEditorHighlightingIsBoundedAndDoesNotRewriteFiles()
    {
        noxshell::SshSession session(nullptr, nullptr);
        noxshell::ServerProfile profile;
        profile.name = QStringLiteral("syntax-fixture");
        profile.connectionMode = noxshell::ConnectionMode::Demo;
        session.connectTo(profile);
        QTRY_VERIFY_WITH_TIMEOUT(session.isConnected(), 1000);
        const QList<QPair<QString, QByteArray>> fixtures{
            {QStringLiteral("/var/www/app/sample.json"), QByteArray("{\"url\": \"https://example.invalid/#keep\", \"enabled\": true, \"limit\": 42}\n")},
            {QStringLiteral("/var/www/app/sample.ini"), QByteArray("[network]\nport = 8001\npassword = \"not#comment\"\n# comment\n")},
            {QStringLiteral("/var/www/app/sample.log"), QByteArray("plain text: no syntax modifications\n")},
            {QStringLiteral("/var/www/app/long-line.yml"), QByteArray("key: ") + QByteArray(9000, 'a')},
            {QStringLiteral("/var/www/app/large.yml"), QByteArray("key: true\n").repeated(60000)}
        };
        QSignalSpy writes(&session, &noxshell::SshSession::remoteFileWritten);
        for (const auto &fixture : fixtures) {
            const int before = writes.count();
            session.writeFile(fixture.first, fixture.second, false);
            QTRY_COMPARE_WITH_TIMEOUT(writes.count(), before + 1, 1000);
        }
        for (int index = 0; index < fixtures.size(); ++index) {
            const auto &fixture = fixtures.at(index);
            noxshell::ui::RemoteFileEditor window(&session, profile.name, fixture.first);
            window.setAttribute(Qt::WA_DeleteOnClose, false);
            window.show();
            auto *editor = window.findChild<QPlainTextEdit *>(QStringLiteral("remoteFileEditorText"));
            auto *tabs = window.findChild<QTabBar *>(QStringLiteral("remoteFileEditorTabs"));
            QTRY_VERIFY_WITH_TIMEOUT(editor->isEnabled(), 3000);
            QCoreApplication::processEvents();
            QCOMPARE(editor->toPlainText().toUtf8(), fixture.second);
            QVERIFY(tabs->tabIcon(0).isNull());
            const auto formats = editor->document()->firstBlock().layout()->formats();
            if (index < 2) QVERIFY(!formats.isEmpty());
            else QVERIFY(formats.isEmpty()); // Logs, huge lines and huge files stay cheap.
            editor->setLineWrapMode(QPlainTextEdit::WidgetWidth);
            QCOMPARE(editor->toPlainText().toUtf8(), fixture.second);
            QVERIFY(tabs->tabIcon(0).isNull());
        }
        QCOMPARE(writes.count(), fixtures.size()); // Viewing/styling never writes to the server.
    }

    void directorySizeCommandQuotesPathsAndParsesSafely()
    {
        quint64 bytes = 99;
        QVERIFY(noxshell::detail::parseDirectorySize("123\t/path\nwith newline\n", bytes));
        QCOMPARE(bytes, quint64(123 * 1024));
        QVERIFY(noxshell::detail::parseDirectorySize("0\t/empty\n", bytes));
        QCOMPARE(bytes, quint64(0));
        for (const auto &invalid : {QByteArray("-1\t/path"), QByteArray("oops\n12\t/path"),
                 QByteArray("18446744073709551615\t/path"), QByteArray("123"), QByteArray("12 MB")})
            QVERIFY(!noxshell::detail::parseDirectorySize(invalid, bytes));
        QVERIFY(noxshell::detail::directorySizeCommand(QStringLiteral("relative")).isEmpty());
        QVERIFY(noxshell::detail::directorySizeCommand(QStringLiteral("/null") + QChar::Null).isEmpty());
        const auto command = noxshell::detail::directorySizeCommand(QStringLiteral("/a'b $();\n目录"));
        QVERIFY(command.contains("p='/a'\\''b $();\n"));
        QVERIFY(command.contains("du -skx --"));
        QVERIFY(command.contains("nice -n 19"));
        QVERIFY(command.contains("ionice -c 3"));
        QVERIFY(command.contains("timeout -k 2 60"));
        QVERIFY(command.contains("set -- sh -c")); // Probing is bounded along with du itself.
        QVERIFY(command.contains("read -r cancel <&3"));
        QVERIFY(!command.contains("sudo"));
    }

    void directorySizeRemoteWrapperStopsChildOnCancel()
    {
#ifdef Q_OS_WIN
        QSKIP("POSIX remote wrapper tested on Unix hosts");
#else
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto bin = directory.filePath(QStringLiteral("bin"));
        QVERIFY(QDir().mkpath(bin));
        const auto script = [&](const QString &name, const QByteArray &body) {
            QFile file(bin + QLatin1Char('/') + name);
            if (!file.open(QIODevice::WriteOnly) || file.write("#!/bin/sh\n" + body) < 0) return false;
            file.close();
            return file.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        };
        // Test supervision and exact argument boundaries without Linux tools,
        // real mounts, a filesystem scan, root privileges or remote credentials.
        QVERIFY(script(QStringLiteral("timeout"), "shift 3\nexec \"$@\"\n"));
        QVERIFY(script(QStringLiteral("nice"), "shift 2\nexec \"$@\"\n"));
        QVERIFY(script(QStringLiteral("ionice"), "shift 2\nexec \"$@\"\n"));
        QVERIFY(script(QStringLiteral("stat"), "echo ext4\n"));
        QVERIFY(script(QStringLiteral("du"),
            "printf '%s' \"$3\" > \"$SCAN_CAPTURE\"\n"
            "if [ \"$SCAN_MODE\" = wait ]; then\n"
            " trap 'echo stopped > \"$SCAN_STOP\"; exit 130' TERM\n"
            " echo started > \"$SCAN_START\"\n"
            " while :; do sleep 0.05; done\n"
            "fi\nprintf '42\\t%s\\n' \"$3\"\n"));
        const auto target = directory.filePath(QStringLiteral("a'b;$(false)\n目录"));
        QVERIFY(QDir().mkpath(target));
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.insert(QStringLiteral("PATH"), bin + QStringLiteral(":/usr/bin:/bin"));
        environment.insert(QStringLiteral("SCAN_CAPTURE"), directory.filePath(QStringLiteral("capture")));
        environment.insert(QStringLiteral("SCAN_START"), directory.filePath(QStringLiteral("started")));
        environment.insert(QStringLiteral("SCAN_STOP"), directory.filePath(QStringLiteral("stopped")));
        QProcess process;
        const auto cleanup = qScopeGuard([&] {
            process.closeWriteChannel();
            if (!process.waitForFinished(2000)) { process.kill(); process.waitForFinished(2000); }
        });
        process.setProcessEnvironment(environment);
        const QStringList arguments{QStringLiteral("-c"), QString::fromUtf8(noxshell::detail::directorySizeCommand(target))};
        process.start(QStringLiteral("/bin/sh"), arguments);
        QVERIFY(process.waitForFinished(3000));
        QCOMPARE(process.exitCode(), 0);
        QVERIFY(process.readAllStandardError().isEmpty());
        quint64 bytes = 0;
        QVERIFY(noxshell::detail::parseDirectorySize(process.readAllStandardOutput(), bytes));
        QCOMPARE(bytes, quint64(42 * 1024));
        QFile capture(directory.filePath(QStringLiteral("capture")));
        QVERIFY(capture.open(QIODevice::ReadOnly));
        QCOMPARE(capture.readAll(), target.toUtf8());
        capture.close();

        environment.insert(QStringLiteral("SCAN_MODE"), QStringLiteral("wait"));
        process.setProcessEnvironment(environment);
        process.start(QStringLiteral("/bin/sh"), arguments);
        QVERIFY(process.waitForStarted(1000));
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(directory.filePath(QStringLiteral("started"))), 2000);
        process.closeWriteChannel();
        QVERIFY(process.waitForFinished(3000));
        QVERIFY(QFileInfo::exists(directory.filePath(QStringLiteral("stopped"))));
        QVERIFY(process.exitCode() != 0);
#endif
    }

    void fileDirectorySizesQueueCancelAndSort_data()
    {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }

    void fileDirectorySizesQueueCancelAndSort()
    {
        QFETCH(bool, dark);
        noxshell::ui::applyApplicationTheme(dark ? noxshell::ui::ThemeMode::Dark : noxshell::ui::ThemeMode::Light);
        const auto restoreTheme = qScopeGuard([] { noxshell::ui::applyApplicationTheme(noxshell::ui::ThemeMode::Light); });
        MemoryCredentialStore credentials;
        noxshell::SshSession session(nullptr, &credentials);
        QObject::disconnect(&session, &noxshell::SshSession::connectRequested, nullptr, nullptr);
        QObject::disconnect(&session, &noxshell::SshSession::homeDirectoryRequested, nullptr, nullptr);
        QObject::disconnect(&session, &noxshell::SshSession::listDirectoryRequested, nullptr, nullptr);
        QObject::disconnect(&session, &noxshell::SshSession::directorySizeRequested, nullptr, nullptr);
        QSignalSpy connectRequests(&session, &noxshell::SshSession::connectRequested);
        QSignalSpy homeRequests(&session, &noxshell::SshSession::homeDirectoryRequested);
        QSignalSpy sizeRequests(&session, &noxshell::SshSession::directorySizeRequested);
        QSignalSpy cancels(&session, &noxshell::SshSession::directorySizeCanceled);
        noxshell::ui::FilePanel panel(&session);
        panel.resize(1100, 440);
        panel.show();
        noxshell::ServerProfile profile;
        profile.id = profile.name = QStringLiteral("directory-size-test");
        profile.host = QStringLiteral("192.0.2.20");
        profile.user = QStringLiteral("fixture");
        profile.password = QStringLiteral("synthetic-only");
        profile.connectionMode = noxshell::ConnectionMode::Ssh;
        panel.setServer(profile);
        session.connectTo(profile);
        QCOMPARE(connectRequests.size(), 1);
        QVERIFY(QMetaObject::invokeMethod(&session, "handleConnectionChanged", Qt::DirectConnection,
            Q_ARG(bool, true), Q_ARG(QString, QStringLiteral("fixture connected")),
            Q_ARG(quint64, connectRequests.first().at(1).toULongLong())));
        QTRY_COMPARE(homeRequests.size(), 1);
        session.homeDirectoryResolved(QStringLiteral("/fixture"));
        noxshell::RemoteFileEntries entries;
        const auto entry = [](const QString &name, quint64 size, bool directory) {
            noxshell::RemoteFileEntry value;
            value.name = name;
            value.path = QStringLiteral("/fixture/") + name;
            value.directory = directory;
            value.size = size;
            return value;
        };
        entries << entry(QStringLiteral("b-dir"), 0, true) << entry(QStringLiteral("a-dir"), 0, true)
                << entry(QStringLiteral("small"), 900, false) << entry(QStringLiteral("large"), 2048, false);
        session.directoryListed(QStringLiteral("/fixture"), entries);
        auto *tree = panel.findChild<QTreeWidget *>(QStringLiteral("remoteFileTree"));
        auto *automatic = panel.findChild<QCheckBox *>(QStringLiteral("fileAutoDirectorySize"));
        auto *pathEdit = panel.findChild<QLineEdit *>(QStringLiteral("remotePathEdit"));
        QVERIFY(tree && automatic && pathEdit);
        QVERIFY(!panel.findChild<QComboBox *>(QStringLiteral("fileSortMode")));
        QCOMPARE(tree->header()->objectName(), QStringLiteral("remoteFileHeader"));
        QCOMPARE(automatic->parentWidget(), tree->header()->viewport());
        QVERIFY(automatic->text().isEmpty());
        QVERIFY(automatic->isVisible());
        QVERIFY(automatic->toolTip().contains(QStringLiteral("点击开关")));
        const auto switchX = automatic->x();
        const auto nameWidth = tree->columnWidth(0);
        tree->setColumnWidth(0, nameWidth + 20);
        QTRY_COMPARE(automatic->x(), switchX + 20);
        tree->setColumnWidth(0, tree->header()->viewport()->width() + 80);
        QTRY_VERIFY(!automatic->isVisible());
        QTRY_VERIFY(tree->horizontalScrollBar()->maximum() >= 200);
        tree->horizontalScrollBar()->setValue(200);
        QTRY_VERIFY(automatic->isVisible());
        QCOMPARE(automatic->x(), tree->header()->sectionViewportPosition(1) + 35);
        tree->setColumnWidth(0, nameWidth);
        tree->horizontalScrollBar()->setValue(0);
        const auto clickHeader = [tree](int column) {
            QTest::mouseClick(tree->header()->viewport(), Qt::LeftButton, Qt::NoModifier,
                QPoint(tree->header()->sectionViewportPosition(column) + 17,
                    tree->header()->height() / 2));
        };
        const auto arrowPixels = [tree](int column) {
            auto *header = tree->header();
            const auto image = header->viewport()->grab().toImage().scaled(header->viewport()->size());
            const int right = header->sectionViewportPosition(column) + header->sectionSize(column) - 1;
            int count = 0;
            for (int y = header->height() / 2 - 6; y <= header->height() / 2 + 6; ++y) {
                const auto background = image.pixelColor(right - 3, y);
                for (int x = right - 25; x < right - 5; ++x) {
                    const auto color = image.pixelColor(x, y);
                    if (qAbs(color.red() - background.red()) + qAbs(color.green() - background.green())
                        + qAbs(color.blue() - background.blue()) > 70) ++count;
                }
            }
            return count;
        };
        const auto sizePoint = [tree](QTreeWidgetItem *item, bool action) {
            return QPoint(tree->header()->sectionViewportPosition(1) + (action ? 16 : tree->columnWidth(1) - 16),
                tree->visualItemRect(item).center().y());
        };
        const auto clickSizeAction = [tree, &sizePoint](QTreeWidgetItem *item) {
            QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier, sizePoint(item, true));
        };
        QVERIFY(!automatic->isChecked());
        QVERIFY(arrowPixels(0) > 8);
        QCOMPARE(arrowPixels(1), 0);
        QCOMPARE(sizeRequests.size(), 0);
        QCOMPARE(tree->topLevelItem(0)->text(0), QStringLiteral("a-dir"));
        auto *a = tree->topLevelItem(0);
        auto *b = tree->topLevelItem(1);
        QCOMPARE(a->text(1), QStringLiteral("—"));
        QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier, sizePoint(a, false));
        QCoreApplication::processEvents();
        QCOMPARE(sizeRequests.size(), 0); // Selecting the value does not start a scan.
        QTest::mousePress(tree->viewport(), Qt::LeftButton, Qt::NoModifier, sizePoint(a, false));
        QTest::mouseRelease(tree->viewport(), Qt::LeftButton, Qt::NoModifier, sizePoint(a, true));
        QCoreApplication::processEvents();
        QCOMPARE(sizeRequests.size(), 0); // Dragging into the icon is not a click.
        clickSizeAction(a);
        QTRY_COMPARE(sizeRequests.size(), 1);
        QCOMPARE(sizeRequests.last().at(1).toString(), QStringLiteral("/fixture/a-dir"));
        QCOMPARE(a->text(1), QStringLiteral("计算中…"));
        const auto first = sizeRequests.last().at(0).toULongLong();
        session.directorySizeCalculated(first, QStringLiteral("/fixture/a-dir"), 1024, {});
        QCOMPARE(a->text(1), QStringLiteral("1.0 KB"));
        clickHeader(1);
        QCOMPARE(tree->header()->sortIndicatorSection(), 1);
        QCOMPARE(arrowPixels(0), 0);
        QVERIFY(arrowPixels(1) > 8);
        QCOMPARE(tree->header()->sortIndicatorOrder(), Qt::AscendingOrder);
        QCOMPARE(tree->topLevelItem(0)->text(0), QStringLiteral("small"));
        QCOMPARE(tree->topLevelItem(1), a);
        QCOMPARE(tree->topLevelItem(3), b);
        clickHeader(1);
        QCOMPARE(tree->header()->sortIndicatorOrder(), Qt::DescendingOrder);
        QCOMPARE(tree->topLevelItem(0)->text(0), QStringLiteral("large"));
        QCOMPARE(tree->topLevelItem(3), b);
        clickHeader(2);
        QCOMPARE(tree->sortColumn(), 2);
        QCOMPARE(tree->header()->sortIndicatorOrder(), Qt::AscendingOrder);
        clickHeader(2);
        QCOMPARE(tree->header()->sortIndicatorOrder(), Qt::DescendingOrder);
        clickHeader(0);
        QCOMPARE(tree->sortColumn(), 0);
        QCOMPARE(tree->header()->sortIndicatorOrder(), Qt::AscendingOrder);
        clickHeader(0);
        QCOMPARE(tree->header()->sortIndicatorOrder(), Qt::DescendingOrder);
        QCOMPARE(tree->topLevelItem(0), b);
        clickHeader(0);
        QSignalSpy headerClicks(tree->header(), &QHeaderView::sectionClicked);
        const int sortSection = tree->header()->sortIndicatorSection();
        const auto sortOrder = tree->header()->sortIndicatorOrder();
        QTest::mouseClick(automatic, Qt::LeftButton);
        QVERIFY(automatic->isChecked());
        QVERIFY(headerClicks.isEmpty());
        QCOMPARE(tree->header()->sortIndicatorSection(), sortSection);
        QCOMPARE(tree->header()->sortIndicatorOrder(), sortOrder);
        QTRY_COMPARE(sizeRequests.size(), 2);
        QCOMPARE(sizeRequests.last().at(1).toString(), QStringLiteral("/fixture/b-dir"));
        const auto obsolete = sizeRequests.last().at(0).toULongLong();
        const int cancelCount = cancels.size();
        pathEdit->setText(QStringLiteral("/new"));
        QTest::keyClick(pathEdit, Qt::Key_Return);
        QVERIFY(cancels.size() > cancelCount);
        noxshell::RemoteFileEntries next{entry(QStringLiteral("d-dir"), 0, true), entry(QStringLiteral("c-dir"), 0, true)};
        for (auto &value : next) value.path = QStringLiteral("/new/") + value.name;
        session.directoryListed(QStringLiteral("/new"), next);
        QTRY_COMPARE(sizeRequests.size(), 3);
        QCOMPARE(sizeRequests.last().at(1).toString(), QStringLiteral("/new/c-dir"));
        QCOMPARE(tree->topLevelItem(1)->text(1), QStringLiteral("等待计算…"));
        session.directorySizeCalculated(obsolete, QStringLiteral("/fixture/b-dir"), 99999999, {});
        QCOMPARE(tree->topLevelItem(0)->text(1), QStringLiteral("计算中…"));
        QCOMPARE(sizeRequests.size(), 3);
        const auto current = sizeRequests.last().at(0).toULongLong();
        session.directorySizeCalculated(current, QStringLiteral("/new/c-dir"), 0, QStringLiteral("Permission denied"));
        QCOMPARE(tree->topLevelItem(0)->text(1), QStringLiteral("未完成"));
        QTRY_COMPARE(sizeRequests.size(), 4);
        QCOMPARE(sizeRequests.last().at(1).toString(), QStringLiteral("/new/d-dir"));
        automatic->setChecked(false);
        QCOMPARE(tree->topLevelItem(1)->text(1), QStringLiteral("—"));
        session.directorySizeCalculated(sizeRequests.last().at(0).toULongLong(), QStringLiteral("/new/d-dir"), 4096, {});
        QCOMPARE(tree->topLevelItem(1)->text(1), QStringLiteral("—"));
        QTest::qWait(230);
        QCOMPARE(sizeRequests.size(), 4);
        auto *recalculated = tree->topLevelItem(0);
        clickSizeAction(recalculated);
        QTRY_COMPARE(sizeRequests.size(), 5);
        session.directorySizeCalculated(sizeRequests.last().at(0).toULongLong(), QStringLiteral("/new/c-dir"), 2048, {});
        QCOMPARE(recalculated->text(1), QStringLiteral("2.0 KB"));
        clickSizeAction(recalculated);
        clickSizeAction(recalculated); // Rapid repeated clicks do not create duplicate scans.
        QTRY_COMPARE(sizeRequests.size(), 6);
        tree->itemDoubleClicked(recalculated, 1);
        QCOMPARE(panel.currentPath(), QStringLiteral("/new"));
        session.directorySizeCalculated(sizeRequests.last().at(0).toULongLong(), QStringLiteral("/new/c-dir"), 8192, {});
        QCOMPARE(recalculated->text(1), QStringLiteral("8.0 KB"));
        QCOMPARE(recalculated->textAlignment(1), Qt::AlignRight | Qt::AlignVCenter);
        QVERIFY(recalculated->toolTip(1).contains(QStringLiteral("左侧图标")));
        tree->setColumnWidth(1, 96);
        QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier, sizePoint(recalculated, false));
        QCoreApplication::processEvents();
        QCOMPARE(sizeRequests.size(), 6);
        tree->setColumnWidth(1, 132);
        noxshell::ui::applyApplicationTheme(dark ? noxshell::ui::ThemeMode::Light : noxshell::ui::ThemeMode::Dark);
        QCoreApplication::processEvents();
        QCOMPARE(recalculated->text(1), QStringLiteral("8.0 KB"));
        noxshell::ui::applyApplicationTheme(dark ? noxshell::ui::ThemeMode::Dark : noxshell::ui::ThemeMode::Light);
        QCoreApplication::processEvents();
        tree->clearSelection();
        const auto captureDir = qEnvironmentVariable("NOXSHELL_SIZE_CAPTURE_DIR");
        if (!captureDir.isEmpty()) {
            QVERIFY(QDir().mkpath(captureDir));
            QVERIFY(panel.grab().save(captureDir + (dark ? QStringLiteral("/dark.png") : QStringLiteral("/light.png"))));
            recalculated->setSelected(true);
            QVERIFY(panel.grab().save(captureDir + (dark ? QStringLiteral("/dark-selected.png") : QStringLiteral("/light-selected.png"))));
        }
    }

    void remotePathBreadcrumbs_data()
    {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }

    void remotePathBreadcrumbs()
    {
        QFETCH(bool, dark);
        noxshell::ui::applyApplicationTheme(dark ? noxshell::ui::ThemeMode::Dark : noxshell::ui::ThemeMode::Light);
        const auto restoreTheme = qScopeGuard([] { noxshell::ui::applyApplicationTheme(noxshell::ui::ThemeMode::Light); });
        QWidget window;
        auto *layout = new QVBoxLayout(&window);
        auto *outside = new QLineEdit;
        auto *path = new noxshell::ui::RemotePathEdit;
        layout->addWidget(outside);
        layout->addWidget(path);
        window.resize(760, 140);
        window.show();
        window.activateWindow();
        outside->setFocus();
        QTRY_VERIFY(outside->hasFocus());
        const QString initial = QStringLiteral("/var/lib/docker/volumes/zyb_logs/_data");
        path->setPath(initial);
        QSignalSpy activated(path, &noxshell::ui::RemotePathEdit::pathActivated);
        QSignalSpy submitted(path, &QLineEdit::returnPressed);
        const auto segment = [path](const QString &destination) -> QToolButton * {
            for (auto *button : path->findChildren<QToolButton *>(QStringLiteral("remotePathSegment"))) {
                if (button->isVisible() && button->property("remotePath").toString() == destination) return button;
            }
            return nullptr;
        };
        QTRY_VERIFY(!path->isEditing());
        auto *lib = segment(QStringLiteral("/var/lib"));
        QVERIFY(lib);
        QTest::mouseClick(lib, Qt::LeftButton);
        QCOMPARE(activated.size(), 1);
        QCOMPARE(activated.last().first().toString(), QStringLiteral("/var/lib"));
        QVERIFY(!path->isEditing());
        // Selecting a breadcrumb submits exactly once, not a text edit/Enter.
        QCOMPARE(submitted.size(), 0);
        path->setPath(QStringLiteral("/var/lib"));
        QTest::mouseClick(segment(QStringLiteral("/var/lib")), Qt::LeftButton);
        QCOMPARE(activated.size(), 1); // Clicking the current directory is a no-op.
        QTest::mouseClick(segment(QStringLiteral("/")), Qt::LeftButton);
        QCOMPARE(activated.last().first().toString(), QStringLiteral("/"));

        path->setPath(initial);
        QTest::mouseClick(path, Qt::LeftButton, Qt::NoModifier, QPoint(path->width() - 45, 13));
        QVERIFY(path->isEditing());
        QTRY_VERIFY(path->hasFocus());
        QCOMPARE(path->text(), initial);
        QVERIFY(!segment(QStringLiteral("/var/lib")));
        path->setText(QStringLiteral("/not-submitted"));
        QTest::mouseClick(outside, Qt::LeftButton);
        QTRY_VERIFY(outside->hasFocus());
        QTRY_VERIFY(!path->isEditing());
        QCOMPARE(path->text(), initial);
        QCOMPARE(submitted.size(), 0);

        auto *editButton = path->findChild<QToolButton *>(QStringLiteral("remotePathEditButton"));
        QVERIFY(editButton && !editButton->icon().isNull());
        QTest::mouseClick(editButton, Qt::LeftButton);
        QVERIFY(path->isEditing());
        path->setText(QStringLiteral("/also-not-submitted"));
        QFocusEvent popupFocusOut(QEvent::FocusOut, Qt::PopupFocusReason);
        QApplication::sendEvent(path, &popupFocusOut);
        QVERIFY(path->isEditing());
        QCOMPARE(path->text(), QStringLiteral("/also-not-submitted"));
        QTest::keyClick(path, Qt::Key_Escape);
        QVERIFY(!path->isEditing());
        QCOMPARE(path->text(), initial);
        QCOMPARE(submitted.size(), 0);

        path->beginEditing();
        const QString unusual = QStringLiteral("/目录/my files/a&b/100%/#data;$(literal)");
        path->setText(unusual);
        connect(path, &QLineEdit::returnPressed, path, [path] { path->setPath(path->text()); });
        QTest::keyClick(path, Qt::Key_Return);
        QCOMPARE(submitted.size(), 1);
        QCOMPARE(path->text(), unusual);
        QVERIFY(!path->isEditing());
        auto *ampersand = segment(QStringLiteral("/目录/my files/a&b"));
        QVERIFY(ampersand);
        QCOMPARE(ampersand->text(), QStringLiteral("a&&b"));
        QTest::mouseClick(ampersand, Qt::LeftButton);
        QCOMPARE(activated.last().first().toString(), QStringLiteral("/目录/my files/a&b"));

        const QString longPath = QStringLiteral("/var/lib/docker/volumes/") + QString(180, QLatin1Char('x')) + QStringLiteral("/_data");
        path->setPath(longPath);
        window.resize(260, 140);
        QCoreApplication::processEvents();
        auto *overflow = path->findChild<QToolButton *>(QStringLiteral("remotePathOverflow"));
        QVERIFY(overflow && overflow->isVisible());
        QVERIFY(overflow->menu() && !overflow->menu()->actions().isEmpty());
        QVERIFY(segment(QStringLiteral("/")));
        QVERIFY(segment(longPath));
        for (auto *button : path->findChildren<QToolButton *>()) {
            if (button->isVisible()) QVERIFY(path->rect().contains(button->geometry()));
        }
        const auto action = overflow->menu()->actions().first();
        QCOMPARE(action->data().toString(), QStringLiteral("/var"));
        bool menuOpened = false;
        QTimer::singleShot(0, overflow->menu(), [menu = overflow->menu(), &menuOpened] {
            menuOpened = menu->isVisible();
            menu->setActiveAction(menu->actions().first());
            QTest::keyClick(menu, Qt::Key_Return);
            menu->close();
        });
        QTest::mouseClick(overflow, Qt::LeftButton);
        QTRY_VERIFY(menuOpened);
        QCOMPARE(activated.last().first().toString(), QStringLiteral("/var"));
        path->beginEditing();
        QCOMPARE(path->text(), longPath); // Never copy an ellipsis into the path.
        QTest::keyClick(path, Qt::Key_Escape);
        const auto longLeaf = QStringLiteral("/") + QString(240, QLatin1Char('z'));
        path->setPath(longLeaf);
        QVERIFY(segment(longLeaf));
        QVERIFY(segment(longLeaf)->text().contains(QChar(0x2026)));
        QCOMPARE(segment(longLeaf)->toolTip(), longLeaf);
        QVERIFY(path->rect().contains(segment(longLeaf)->geometry()));
        path->setPath(QStringLiteral("/"));
        QVERIFY(segment(QStringLiteral("/")));
        QVERIFY(!overflow->isVisible());

        path->setPath(initial);
        window.resize(760, 140);
        QCoreApplication::processEvents();
        const auto capture = qEnvironmentVariable("NOXSHELL_BREADCRUMB_CAPTURE_DIR");
        if (!capture.isEmpty()) {
            QDir().mkpath(capture);
            QVERIFY(window.grab().save(capture + (dark ? QStringLiteral("/dark.png") : QStringLiteral("/light.png"))));
        }
        noxshell::ui::applyApplicationTheme(dark ? noxshell::ui::ThemeMode::Light : noxshell::ui::ThemeMode::Dark);
        QCoreApplication::processEvents();
        QVERIFY(!path->isEditing());
        QVERIFY(segment(QStringLiteral("/var/lib")));
        QCOMPARE(path->text(), initial);
    }

    void remotePathBreadcrumbNavigation_data() { remotePathBreadcrumbs_data(); }

    void remotePathBreadcrumbNavigation()
    {
        QFETCH(bool, dark);
        noxshell::ui::applyApplicationTheme(dark ? noxshell::ui::ThemeMode::Dark : noxshell::ui::ThemeMode::Light);
        const auto restoreTheme = qScopeGuard([] { noxshell::ui::applyApplicationTheme(noxshell::ui::ThemeMode::Light); });
        MemoryCredentialStore credentials;
        noxshell::SshSession session(nullptr, &credentials);
        QObject::disconnect(&session, &noxshell::SshSession::connectRequested, nullptr, nullptr);
        QObject::disconnect(&session, &noxshell::SshSession::homeDirectoryRequested, nullptr, nullptr);
        QObject::disconnect(&session, &noxshell::SshSession::listDirectoryRequested, nullptr, nullptr);
        QSignalSpy connections(&session, &noxshell::SshSession::connectRequested);
        QSignalSpy homes(&session, &noxshell::SshSession::homeDirectoryRequested);
        QSignalSpy listings(&session, &noxshell::SshSession::listDirectoryRequested);
        noxshell::ui::FilePanel panel(&session);
        panel.resize(1200, 430);
        panel.show();
        panel.activateWindow();
        noxshell::ServerProfile profile;
        profile.id = profile.name = QStringLiteral("breadcrumb-fixture");
        profile.host = QStringLiteral("192.0.2.20");
        profile.user = QStringLiteral("fixture");
        profile.password = QStringLiteral("synthetic-only");
        profile.connectionMode = noxshell::ConnectionMode::Ssh;
        panel.setServer(profile);
        session.connectTo(profile);
        QCOMPARE(connections.size(), 1);
        QVERIFY(QMetaObject::invokeMethod(&session, "handleConnectionChanged", Qt::DirectConnection,
            Q_ARG(bool, true), Q_ARG(QString, QStringLiteral("fixture connected")),
            Q_ARG(quint64, connections.first().at(1).toULongLong())));
        QTRY_COMPARE(homes.size(), 1);
        const QString initial = QStringLiteral("/var/lib/docker/volumes/zyb_logs/_data");
        session.homeDirectoryResolved(initial);
        session.directoryListed(initial, {});
        auto *path = panel.findChild<noxshell::ui::RemotePathEdit *>();
        QVERIFY(path);
        QVERIFY(!path->isEditing());
        const auto clickSegment = [path](const QString &destination) {
            for (auto *button : path->findChildren<QToolButton *>(QStringLiteral("remotePathSegment"))) {
                if (button->isVisible() && button->property("remotePath").toString() == destination) {
                    QTest::mouseClick(button, Qt::LeftButton);
                    return true;
                }
            }
            return false;
        };
        QVERIFY(clickSegment(QStringLiteral("/var/lib")));
        QCOMPARE(panel.currentPath(), QStringLiteral("/var/lib"));
        QCOMPARE(path->text(), panel.currentPath());
        QVERIFY(!path->isEditing());
        session.directoryListed(panel.currentPath(), {});
        auto *back = panel.findChild<QToolButton *>(QStringLiteral("fileBackButton"));
        QVERIFY(back && back->isEnabled());
        QTest::mouseClick(back, Qt::LeftButton);
        QCOMPARE(panel.currentPath(), initial);
        session.directoryListed(initial, {});
        auto *tree = panel.findChild<QTreeWidget *>(QStringLiteral("remoteFileTree"));
        QVERIFY(tree);
        tree->setFocus();
        QTest::keyClick(tree, Qt::Key_L, Qt::ControlModifier);
        QTRY_VERIFY(path->isEditing());
        QCOMPARE(path->selectedText(), initial);
        path->setText(QStringLiteral("/var"));
        QTest::keyClick(path, Qt::Key_Return);
        QCOMPARE(panel.currentPath(), QStringLiteral("/var"));
        QVERIFY(!path->isEditing());
        session.directoryListed(panel.currentPath(), {});
        const int count = listings.size();
        path->beginEditing();
        path->setText(QStringLiteral("/unsubmitted"));
        QTest::mouseClick(tree->viewport(), Qt::LeftButton);
        QTRY_VERIFY(!path->isEditing());
        QCOMPARE(panel.currentPath(), QStringLiteral("/var"));
        QCOMPARE(path->text(), panel.currentPath());
        QCOMPARE(listings.size(), count);
        QVERIFY(clickSegment(QStringLiteral("/")));
        QCOMPARE(panel.currentPath(), QStringLiteral("/"));
        session.directoryListed(panel.currentPath(), {});
        QVERIFY(!panel.findChild<QToolButton *>(QStringLiteral("fileUpButton"))->isEnabled());

        session.homeDirectoryResolved(initial);
        noxshell::RemoteFileEntries entries;
        for (const auto &name : {QStringLiteral("archive"), QStringLiteral("config.yml"), QStringLiteral("server.log")}) {
            noxshell::RemoteFileEntry entry;
            entry.name = name;
            entry.path = initial + QLatin1Char('/') + name;
            entry.directory = name == QStringLiteral("archive");
            entry.size = 4096;
            entries.append(entry);
        }
        session.directoryListed(initial, entries);
        QCoreApplication::processEvents();
        QVERIFY(!path->isEditing()); // Deferred deletion/focus changes must not reopen editing.
        const auto capture = qEnvironmentVariable("NOXSHELL_BREADCRUMB_CAPTURE_DIR");
        if (!capture.isEmpty()) {
            QDir().mkpath(capture);
            QVERIFY(panel.grab().save(capture + (dark ? QStringLiteral("/panel-dark.png") : QStringLiteral("/panel-light.png"))));
        }
    }

    void fileEditorSpansWholePane_data()
    {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }

    void fileEditorSpansWholePane()
    {
        QFETCH(bool, dark);
        using namespace noxshell;
        using namespace noxshell::ui;
        SettingsGuard settingsGuard;
        AppSettings::instance()->setValue("files/autoSave", false);
        AppSettings::instance()->setValue("tabs/confirmClose", true);
        const auto previous = isApplicationDarkTheme() ? ThemeMode::Dark : ThemeMode::Light;
        const auto restoreTheme = qScopeGuard([previous] { applyApplicationTheme(previous); });
        applyApplicationTheme(dark ? ThemeMode::Dark : ThemeMode::Light);
        QTemporaryDir directory;
        MemoryCredentialStore credentials;
        ServerRepository repository(directory.filePath("fullheight-editor.sqlite"), false);
        QVERIFY(repository.initialize());
        TerminalWorkspace workspace(&repository, &credentials);
        workspace.resize(1440, 900);
        workspace.show();
        ServerProfile profile;
        profile.id = "fullheight-demo"; profile.name = QStringLiteral("演示会话");
        profile.user = "root"; profile.host = "demo.example"; profile.connectionMode = ConnectionMode::Demo;
        workspace.openOrActivate(profile, true);
        auto *pane = workspace.findChild<QStackedWidget *>("terminalSessionStack")->currentWidget()
            ->property("activeTerminalPane").value<QWidget *>();
        auto *session = pane->findChild<SshSession *>();
        QTRY_VERIFY(session->isConnected());
        if (!workspace.fileWorkspaceVisible()) workspace.setFileWorkspaceVisible(true);
        auto *files = pane->findChild<FilePanel *>();
        auto *tree = files->findChild<QTreeWidget *>("remoteFileTree");
        QTRY_COMPARE(tree->topLevelItemCount(), 8);
        QTreeWidgetItem *readme = nullptr;
        for (int i = 0; i < tree->topLevelItemCount(); ++i)
            if (tree->topLevelItem(i)->text(0) == "README.md") readme = tree->topLevelItem(i);
        QVERIFY(readme);
        QSignalSpy connections(session, &SshSession::connectionChanged);
        tree->itemDoubleClicked(readme, 0);
        auto *editor = pane->findChild<RemoteFileEditor *>();
        QVERIFY(editor && !editor->isWindow());
        auto *text = editor->findChild<QPlainTextEdit *>("remoteFileEditorText");
        QTRY_VERIFY(text->isEnabled());
        auto *outer = pane->findChild<QSplitter *>("paneEditorSplitter");
        auto *left = pane->findChild<QSplitter *>("terminalFileSplitter");
        auto *commandColumn = pane->findChild<QWidget *>("terminalCommandColumn");
        auto *header = pane->findChild<QFrame *>("terminalPaneHeader");
        QVERIFY(outer && left && commandColumn && header);
        QVERIFY(commandColumn->isAncestorOf(left));
        QCOMPARE(header->parentWidget(), commandColumn);
        QCOMPARE(outer->widget(0), commandColumn); QCOMPARE(outer->widget(1), editor);
        QVERIFY(!files->isAncestorOf(editor));
        auto *modes = pane->findChild<QTabBar *>("terminalModeTabs");
        for (int mode : {1, 0}) {
            modes->setCurrentIndex(mode);
            QVERIFY(editor->isVisible());
            QCOMPARE(editor->height(), commandColumn->height());
        }
        for (int width : {1440, 1000}) {
            workspace.resize(width, 900);
            QCoreApplication::processEvents();
            QCOMPARE(editor->y(), commandColumn->y());
            QCOMPARE(editor->mapTo(pane, QPoint()).y(), header->mapTo(pane, QPoint()).y());
            QCOMPARE(editor->height(), commandColumn->height());
            QCOMPARE(editor->height(), left->height() + header->height());
            QVERIFY(editor->height() > files->height());
            QVERIFY(editor->x() > commandColumn->geometry().right());
            for (const auto &name : {"terminalPaneMoreButton", "terminalPaneCloseButton"}) {
                auto *control = header->findChild<QToolButton *>(name);
                QVERIFY(control && control->isVisible());
                QVERIFY(header->rect().contains(control->geometry()));
                QVERIFY(control->mapTo(pane, control->rect().topRight()).x() < editor->mapTo(pane, QPoint()).x());
            }
            const auto captureDir = qEnvironmentVariable("NOXSHELL_EMBEDDED_EDITOR_SCREENSHOT_DIR");
            if (!captureDir.isEmpty()) {
                QDir().mkpath(captureDir);
                const auto path = QDir(captureDir).filePath(QStringLiteral("fullheight-%1-%2.png")
                    .arg(dark ? "dark" : "light").arg(width));
                QTest::qWait(120);
#ifdef Q_OS_MACOS
                if (QApplication::platformName() == "cocoa") QVERIFY(nativeProbeCaptureWindow(&workspace, path));
                else
#endif
                    QVERIFY(workspace.grab().save(path));
            }
        }
        text->insertPlainText("# retained draft\n");
        const auto draft = text->toPlainText();
        {
            CloseDialogResponder cancel(QMessageBox::Cancel);
            QTest::mouseClick(header->findChild<QToolButton *>("terminalPaneCloseButton"), Qt::LeftButton);
            QCOMPARE(cancel.count, 1);
            QCOMPARE(cancel.names, QStringList{QStringLiteral("terminalCloseConfirmation")});
        }
        QCOMPARE(workspace.sessionCount(), 1);
        QVERIFY(editor->isVisible());
        QCOMPARE(text->toPlainText(), draft);
        workspace.setFileWorkspaceVisible(false);
        QVERIFY(!files->isVisible()); QVERIFY(editor->isVisible());
        QCOMPARE(editor->height(), commandColumn->height());
        workspace.setFileWorkspaceVisible(true);
        QCOMPARE(text->toPlainText(), draft);
        QCOMPARE(connections.count(), 0); QCOMPARE(credentials.loadCalls, 0);
    }

    void embeddedFileEditorsRemainIsolatedAndRestoreExpansion_data()
    {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }

    void embeddedFileEditorsRemainIsolatedAndRestoreExpansion()
    {
        QFETCH(bool, dark);
        using namespace noxshell::ui;
        const auto previousTheme = isApplicationDarkTheme() ? ThemeMode::Dark : ThemeMode::Light;
        const auto restoreTheme = qScopeGuard([previousTheme] { applyApplicationTheme(previousTheme); });
        QTemporaryDir directory;
        MemoryCredentialStore credentials;
        MainWindow window(directory.filePath(QStringLiteral("embedded-editor.sqlite")), nullptr, &credentials);
        window.resize(1900, 1000);
        window.show();
        applyApplicationTheme(dark ? ThemeMode::Dark : ThemeMode::Light);
        auto *workspace = window.findChild<TerminalWorkspace *>();
        noxshell::ServerProfile profile;
        profile.id = QStringLiteral("embedded-editor-demo");
        profile.name = QStringLiteral("文件编辑测试");
        profile.user = QStringLiteral("root");
        profile.host = QStringLiteral("demo.example");
        profile.connectionMode = noxshell::ConnectionMode::Demo;
        workspace->openOrActivate(profile, true);
        auto *stack = window.findChild<QStackedWidget *>(QStringLiteral("terminalSessionStack"));
        auto *group = stack->currentWidget();
        auto *first = group->property("activeTerminalPane").value<QWidget *>();
        QTRY_VERIFY(first->findChild<noxshell::SshSession *>()->isConnected());
        workspace->splitActivePane(Qt::Horizontal);
        auto *second = group->property("activeTerminalPane").value<QWidget *>();
        auto *firstSession = first->findChild<noxshell::SshSession *>();
        auto *secondSession = second->findChild<noxshell::SshSession *>();
        QTRY_VERIFY(secondSession->isConnected());
        for (auto *pane : {first, second})
            QTest::mouseClick(pane->findChild<QToolButton *>(QStringLiteral("fileWorkspaceToggleButton")), Qt::LeftButton);
        auto *firstFiles = first->findChild<FilePanel *>();
        auto *secondFiles = second->findChild<FilePanel *>();
        auto *firstTree = firstFiles->findChild<QTreeWidget *>(QStringLiteral("remoteFileTree"));
        auto *secondTree = secondFiles->findChild<QTreeWidget *>(QStringLiteral("remoteFileTree"));
        QTRY_COMPARE(firstTree->topLevelItemCount(), 8);
        QTRY_COMPARE(secondTree->topLevelItemCount(), 8);
        const auto fileItem = [](QTreeWidget *tree, const QString &name) -> QTreeWidgetItem * {
            for (int index = 0; index < tree->topLevelItemCount(); ++index)
                if (tree->topLevelItem(index)->text(0) == name) return tree->topLevelItem(index);
            return nullptr;
        };
        auto *readme = fileItem(firstTree, QStringLiteral("README.md"));
        QVERIFY(readme);
        firstTree->scrollToItem(readme);
        QCoreApplication::processEvents();
        const QPoint filePoint(50, firstTree->visualItemRect(readme).center().y());
        QTest::mouseClick(firstTree->viewport(), Qt::LeftButton, Qt::NoModifier, filePoint);
        QTest::mouseDClick(firstTree->viewport(), Qt::LeftButton, Qt::NoModifier, filePoint);
        QTRY_VERIFY(first->findChild<RemoteFileEditor *>());
        QPointer<RemoteFileEditor> firstEditor = first->findChild<RemoteFileEditor *>();
        auto *firstText = firstEditor->findChild<QPlainTextEdit *>(QStringLiteral("remoteFileEditorText"));
        auto *firstTabs = firstEditor->findChild<QTabBar *>(QStringLiteral("remoteFileEditorTabs"));
        QTRY_VERIFY(firstText->isEnabled());
        QVERIFY(!firstEditor->isWindow());
        QCOMPARE(firstEditor->window(), &window);
        auto *editorSplit = first->findChild<QSplitter *>(QStringLiteral("paneEditorSplitter"));
        auto *leftWorkspace = first->findChild<QWidget *>(QStringLiteral("terminalCommandColumn"));
        QVERIFY(editorSplit && leftWorkspace);
        QCOMPARE(editorSplit->widget(0), leftWorkspace);
        QCOMPARE(editorSplit->widget(1), firstEditor.data());
        QCOMPARE(editorSplit->orientation(), Qt::Horizontal);
        QVERIFY(!firstFiles->isAncestorOf(firstEditor));
        // The editor is the full-height sibling of BOTH terminal and browser.
        QTRY_COMPARE(firstEditor->y(), leftWorkspace->y());
        QTRY_COMPARE(firstEditor->height(), leftWorkspace->height());
        QVERIFY(firstEditor->height() > firstFiles->height());
        QVERIFY(firstEditor->x() >= leftWorkspace->geometry().right());
        firstText->setPlainText(QStringLiteral("# unsaved first-pane draft\nvalue: 42\n"));
        const auto draft = firstText->toPlainText();
        auto *handle = editorSplit->handle(1);
        const auto originalEditorSizes = editorSplit->sizes();
        QTest::mousePress(handle, Qt::LeftButton, Qt::NoModifier, handle->rect().center());
        QTest::mouseMove(handle, handle->rect().center() - QPoint(35, 0));
        QTest::mouseRelease(handle, Qt::LeftButton, Qt::NoModifier, handle->rect().center());
        QTRY_VERIFY2(editorSplit->sizes() != originalEditorSizes,
            qPrintable(QStringLiteral("split width %1, left %2, editor %3; minimums %4 / %5")
                .arg(editorSplit->width()).arg(originalEditorSizes.value(0)).arg(originalEditorSizes.value(1))
                .arg(leftWorkspace->minimumSizeHint().width()).arg(firstEditor->minimumSizeHint().width())));
        QCOMPARE(firstText->toPlainText(), draft);
        firstTree->itemDoubleClicked(fileItem(firstTree, QStringLiteral("deploy.sh")), 0);
        QTRY_COMPARE(firstTabs->count(), 2);
        QCOMPARE(first->findChildren<RemoteFileEditor *>().size(), 1);
        firstTabs->setCurrentIndex(0);
        secondTree->itemDoubleClicked(fileItem(secondTree, QStringLiteral("README.md")), 0);
        QTRY_VERIFY(second->findChild<RemoteFileEditor *>());
        auto *secondEditor = second->findChild<RemoteFileEditor *>();
        auto *secondText = secondEditor->findChild<QPlainTextEdit *>(QStringLiteral("remoteFileEditorText"));
        QTRY_VERIFY(secondText->isEnabled());
        QVERIFY(secondEditor != firstEditor);
        QVERIFY(secondText->toPlainText() != draft);
        secondText->setPlainText(QStringLiteral("# independent second-pane draft\n"));
        auto *firstTerminal = first->findChild<TerminalView *>();
        auto *secondTerminal = second->findChild<TerminalView *>();
        const auto firstBuffer = firstTerminal->plainText();
        const auto secondBuffer = secondTerminal->plainText();
        auto *rootSplit = group->findChild<QSplitter *>(QStringLiteral("terminalPaneSplitter"));
        auto *terminalFileSplit = first->findChild<QSplitter *>(QStringLiteral("terminalFileSplitter"));
        const auto rootSizes = rootSplit->sizes();
        const auto fileSizes = terminalFileSplit->sizes();
        const auto editorSizes = editorSplit->sizes();
        QSignalSpy firstGrid(firstTerminal, &TerminalView::terminalSizeChanged);
        QSignalSpy secondGrid(secondTerminal, &TerminalView::terminalSizeChanged);
        QSignalSpy firstConnection(firstSession, &noxshell::SshSession::connectionChanged);
        QSignalSpy secondConnection(secondSession, &noxshell::SshSession::connectionChanged);
        auto *expand = firstFiles->findChild<QToolButton *>(QStringLiteral("fileWorkspaceExpandButton"));
        auto *closeFiles = firstFiles->findChild<QToolButton *>(QStringLiteral("fileWorkspaceCloseButton"));
        QVERIFY(expand && closeFiles);
        QTest::mouseClick(expand, Qt::LeftButton);
        QTRY_VERIFY(expand->isChecked());
        QVERIFY(second->isHidden());
        QVERIFY(first->findChild<QStackedWidget *>("terminalModeStack")->isHidden());
        QTRY_VERIFY(editorSplit->width() > window.width() * 0.85);
        QTRY_VERIFY(firstFiles->height() > window.height() * 0.8);
        QCOMPARE(firstEditor->height(), leftWorkspace->height());
        QCOMPARE(firstGrid.count(), 0);
        QCOMPARE(secondGrid.count(), 0);
        const auto captureDir = qEnvironmentVariable("NOXSHELL_EMBEDDED_EDITOR_SCREENSHOT_DIR");
        const auto capture = [&](const QString &state) {
            if (captureDir.isEmpty()) return true;
            QDir().mkpath(captureDir);
            QTest::qWait(120);
            const auto path = QDir(captureDir).filePath(QStringLiteral("editor-%1-%2.png")
                .arg(dark ? QStringLiteral("dark") : QStringLiteral("light"), state));
#ifdef Q_OS_MACOS
            if (QApplication::platformName() == QStringLiteral("cocoa")) return nativeProbeCaptureWindow(&window, path);
#endif
            return window.grab().save(path);
        };
        QVERIFY(capture(QStringLiteral("expanded")));
        QTest::mouseClick(expand, Qt::LeftButton);
        QTRY_VERIFY(!second->isHidden());
        QTRY_COMPARE(rootSplit->sizes(), rootSizes);
        QTRY_COMPARE(terminalFileSplit->sizes(), fileSizes);
        QTRY_COMPARE(editorSplit->sizes(), editorSizes);
        QCOMPARE(firstText->toPlainText(), draft);
        QCOMPARE(firstTerminal->plainText(), firstBuffer);
        QCOMPARE(secondTerminal->plainText(), secondBuffer);
        QCOMPARE(firstGrid.count(), 0);
        QCOMPARE(secondGrid.count(), 0);
        QVERIFY(capture(QStringLiteral("restored")));
        // Terminal and editor zoom share the same reversible group layout.
        auto *terminalExpand = first->findChild<QToolButton *>("terminalPaneExpandButton");
        auto *editorExpand = firstEditor->findChild<QToolButton *>("remoteFileEditorExpandButton");
        QVERIFY(terminalExpand && editorExpand);
        QTest::mouseClick(terminalExpand, Qt::LeftButton);
        QTRY_VERIFY(terminalExpand->isChecked());
        QVERIFY(second->isHidden()); QVERIFY(firstEditor->isHidden());
        QVERIFY(firstFiles->parentWidget()->isHidden());
        QTRY_VERIFY(firstTerminal->width() > window.width() * 0.8);
        QVERIFY(capture(QStringLiteral("terminal-zoom")));
        QTest::mouseClick(terminalExpand, Qt::LeftButton);
        QTRY_VERIFY(firstEditor->isVisible()); QVERIFY(second->isVisible());
        QTRY_COMPARE(rootSplit->sizes(), rootSizes);
        QTRY_COMPARE(editorSplit->sizes(), editorSizes);
        QTest::mouseClick(editorExpand, Qt::LeftButton);
        QTRY_VERIFY(editorExpand->isChecked());
        QVERIFY(second->isHidden()); QVERIFY(leftWorkspace->isHidden());
        QTRY_VERIFY(firstEditor->width() > window.width() * 0.85);
        QCOMPARE(firstText->toPlainText(), draft); QCOMPARE(firstTabs->count(), 2);
        QVERIFY(capture(QStringLiteral("editor-zoom")));
        QTest::mouseClick(editorExpand, Qt::LeftButton);
        QTRY_VERIFY(leftWorkspace->isVisible()); QVERIFY(second->isVisible());
        QTRY_COMPARE(rootSplit->sizes(), rootSizes);
        QTRY_COMPARE(editorSplit->sizes(), editorSizes);
        QTRY_COMPARE(terminalFileSplit->sizes(), fileSizes);
        QCOMPARE(firstText->toPlainText(), draft);
        QCOMPARE(firstConnection.count(), 0); QCOMPARE(secondConnection.count(), 0);
        QTest::mouseClick(expand, Qt::LeftButton);
        QTest::mouseClick(closeFiles, Qt::LeftButton);
        QTRY_VERIFY(firstFiles->isHidden() || !firstFiles->isVisible());
        QVERIFY(!second->isHidden());
        QVERIFY(!expand->isChecked());
        QVERIFY(firstEditor->isVisible());
        QCOMPARE(firstEditor->height(), leftWorkspace->height());
        QTest::mouseClick(first->findChild<QToolButton *>(QStringLiteral("fileWorkspaceToggleButton")), Qt::LeftButton);
        QTRY_VERIFY(firstEditor->isVisible());
        QCOMPARE(firstText->toPlainText(), draft);
        QCOMPARE(firstTabs->count(), 2);
        // Cancelling a dirty tab close must keep the draft in this pane.
        QTimer::singleShot(0, [] {
            auto *message = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (message) message->button(QMessageBox::Cancel)->click();
        });
        firstTabs->tabCloseRequested(0);
        QCOMPARE(firstTabs->count(), 2);
        QCOMPARE(firstText->toPlainText(), draft);
        QSignalSpy firstWrites(firstSession, &noxshell::SshSession::remoteFileWritten);
        QSignalSpy secondWrites(secondSession, &noxshell::SshSession::remoteFileWritten);
        QTest::keyClick(firstText, Qt::Key_S, Qt::ControlModifier);
        QTRY_COMPARE(firstWrites.count(), 1);
        QCOMPARE(secondWrites.count(), 0);
        firstTabs->tabCloseRequested(0);
        QCOMPARE(firstTabs->count(), 1);
        QTest::mouseClick(editorExpand, Qt::LeftButton);
        QVERIFY(editorExpand->isChecked()); QVERIFY(second->isHidden());
        firstTabs->tabCloseRequested(0);
        QTRY_VERIFY(firstEditor.isNull());
        QTRY_VERIFY(second->isVisible()); QVERIFY(leftWorkspace->isVisible());
        QTRY_COMPARE(editorSplit->count(), 1);
        QTRY_COMPARE(leftWorkspace->width(), editorSplit->width());
        // Reopen restores the user's horizontal ratio, without new windows.
        // Saving refreshes the directory asynchronously and clears its items.
        QTRY_VERIFY(fileItem(firstTree, QStringLiteral("README.md")));
        firstTree->itemDoubleClicked(fileItem(firstTree, QStringLiteral("README.md")), 0);
        QTRY_VERIFY(first->findChild<RemoteFileEditor *>());
        QTRY_COMPARE(editorSplit->sizes(), editorSizes);
        QVERIFY(secondEditor->isVisible());
        QCOMPARE(secondText->toPlainText(), QStringLiteral("# independent second-pane draft\n"));
        QCOMPARE(firstConnection.count(), 0);
        QCOMPARE(secondConnection.count(), 0);
    }

    void directoryFavoritesPersistAndNavigateInTheirOwnConnection()
    {
        using namespace noxshell;
        SshSession session(nullptr, nullptr);
        ui::FilePanel panel(&session);
        panel.resize(900, 550);
        panel.show();

        auto *tree = panel.findChild<QTreeWidget *>(QStringLiteral("remoteDirectoryTree"));
        auto *button = panel.findChild<QToolButton *>(QStringLiteral("directoryFavoritesButton"));
        auto *menu = panel.findChild<QMenu *>(QStringLiteral("directoryFavoritesMenu"));
        QVERIFY(tree);
        QVERIFY(button);
        QVERIFY(menu);
        QVERIFY(!button->isEnabled());

        ServerProfile profile;
        profile.id = QStringLiteral("directory-favorites-one");
        profile.name = profile.id;
        profile.connectionMode = ConnectionMode::Demo;
        panel.setServer(profile);
        session.connectTo(profile);

        QTRY_COMPARE(panel.currentPath(), QStringLiteral("/var/www/app"));
        QTRY_VERIFY(button->isEnabled());
        const auto findVar = [tree]() -> QTreeWidgetItem * {
            auto *root = tree->topLevelItem(0);
            if (!root) return nullptr;
            for (int index = 0; index < root->childCount(); ++index) {
                auto *item = root->child(index);
                if (item->toolTip(0) == QStringLiteral("/var")) return item;
            }
            return nullptr;
        };
        QTRY_VERIFY(findVar());
        const auto clickStar = [tree](QTreeWidgetItem *item) {
            tree->scrollToItem(item);
            const auto y = tree->visualItemRect(item).center().y();
            const auto x = tree->header()->sectionViewportPosition(1) + tree->columnWidth(1) / 2;
            QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier, QPoint(x, y));
        };
        auto *var = findVar();
        QCOMPARE(var->text(1), QStringLiteral("☆"));
        clickStar(var);
        QCOMPARE(var->text(1), QStringLiteral("★"));
        QCOMPARE(panel.currentPath(), QStringLiteral("/var/www/app"));

        ui::FilePanel reopened(&session);
        reopened.setServer(profile);
        auto *reopenedButton = reopened.findChild<QToolButton *>(QStringLiteral("directoryFavoritesButton"));
        QVERIFY(reopenedButton);
        QCOMPARE(reopenedButton->text(), QStringLiteral("★"));
        auto other = profile;
        other.id = QStringLiteral("directory-favorites-two");
        reopened.setServer(other);
        QCOMPARE(reopenedButton->text(), QStringLiteral("☆"));

        QTest::mouseClick(button, Qt::LeftButton);
        QTRY_VERIFY(menu->isVisible());
        QCOMPARE(menu->actions().size(), 1);
        QCOMPARE(menu->actions().first()->toolTip(), QStringLiteral("/var"));
        QTest::mouseClick(menu, Qt::LeftButton, Qt::NoModifier,
            menu->actionGeometry(menu->actions().first()).center());
        QTRY_COMPARE(panel.currentPath(), QStringLiteral("/var"));
        QTRY_VERIFY(findVar());
        clickStar(findVar());
        QCOMPARE(findVar()->text(1), QStringLiteral("☆"));

        QTest::mouseClick(button, Qt::LeftButton);
        QTRY_VERIFY(menu->isVisible());
        QCOMPARE(menu->actions().size(), 1);
        QVERIFY(!menu->actions().first()->isEnabled());
        menu->hide();
    }

    void demoSftpListsAndNavigatesDirectories()
    {
        noxshell::SshSession session(nullptr, nullptr);
        QSignalSpy failureSpy(&session, &noxshell::SshSession::directoryListingFailed);
        QSignalSpy operationSpy(&session, &noxshell::SshSession::fileOperationFinished);
        session.listDirectory(QStringLiteral("/var/www/app"));
        QCOMPARE(failureSpy.count(), 1);
        QCOMPARE(failureSpy.first().at(0).toString(), QStringLiteral("/var/www/app"));
        QVERIFY(failureSpy.first().at(1).toString().contains(QStringLiteral("未连接")));

        noxshell::ui::FilePanel panel(&session);
        panel.resize(1000, 700);
        panel.show();

        noxshell::ServerProfile profile;
        profile.id = QStringLiteral("demo-sftp");
        profile.name = QStringLiteral("demo-sftp");
        profile.host = QStringLiteral("10.0.0.11");
        profile.user = QStringLiteral("root");
        profile.connectionMode = noxshell::ConnectionMode::Demo;
        panel.setServer(profile);
        session.connectTo(profile);

        auto *tree = panel.findChild<QTreeWidget *>(QStringLiteral("remoteFileTree"));
        auto *directoryTree = panel.findChild<QTreeWidget *>(QStringLiteral("remoteDirectoryTree"));
        auto *browserSplitter = panel.findChild<QSplitter *>(QStringLiteral("fileBrowserSplitter"));
        auto *pathEdit = panel.findChild<QLineEdit *>(QStringLiteral("remotePathEdit"));
        auto *backButton = panel.findChild<QToolButton *>(QStringLiteral("fileBackButton"));
        auto *upButton = panel.findChild<QToolButton *>(QStringLiteral("fileUpButton"));
        auto *refreshButton = panel.findChild<QToolButton *>(QStringLiteral("fileRefreshButton"));
        auto *contextDownload = panel.findChild<QAction *>(QStringLiteral("fileContextDownloadAction"));
        auto *newFileAction = panel.findChild<QAction *>(QStringLiteral("fileNewFileAction"));
        auto *newDirectoryAction = panel.findChild<QAction *>(QStringLiteral("fileNewDirectoryAction"));
        auto *queueButton = panel.findChild<QToolButton *>(QStringLiteral("transferQueueButton"));
        auto *queueMenu = panel.findChild<QMenu *>(QStringLiteral("transferQueueMenu"));
        auto *transferPanel = panel.findChild<noxshell::ui::TransferQueuePanel *>(QStringLiteral("transferQueuePanel"));
        auto *fileToolbar = panel.findChild<QWidget *>(QStringLiteral("fileToolbar"));
        auto *fileStatus = panel.findChild<QLabel *>(QStringLiteral("fileStatusLabel"));
        auto *fileLoadingOverlay = panel.findChild<QWidget *>(QStringLiteral("fileLoadingOverlay"));
        auto *fileLoadingTitle = panel.findChild<QLabel *>(QStringLiteral("fileLoadingTitle"));
        auto *fileLoadingDetail = panel.findChild<QLabel *>(QStringLiteral("fileLoadingDetail"));
        auto *fileLoadingProgress = panel.findChild<QProgressBar *>(QStringLiteral("fileLoadingProgress"));
        QVERIFY(tree);
        QVERIFY(directoryTree);
        QVERIFY(browserSplitter);
        QVERIFY(pathEdit);
        QVERIFY(backButton);
        QVERIFY(upButton);
        QVERIFY(refreshButton);
        QVERIFY(contextDownload);
        QVERIFY(newFileAction);
        QVERIFY(newDirectoryAction);
        QVERIFY(queueButton);
        QVERIFY(queueMenu);
        QVERIFY(transferPanel);
        auto *transferList = transferPanel->findChild<QListWidget *>(QStringLiteral("transferQueueList"));
        auto *transferEmpty = transferPanel->findChild<QLabel *>(QStringLiteral("transferQueueEmpty"));
        QVERIFY(transferList);
        QVERIFY(transferEmpty);
        QVERIFY(transferPanel->minimumHeight() >= 220);
        QVERIFY(transferList->isHidden());
        QVERIFY(!transferEmpty->isHidden());
        QVERIFY(fileToolbar);
        QVERIFY(fileStatus);
        QVERIFY(fileLoadingOverlay);
        QVERIFY(fileLoadingTitle);
        QVERIFY(fileLoadingDetail);
        QVERIFY(fileLoadingProgress);
        QCOMPARE(fileLoadingTitle->text(), QStringLiteral("正在加载文件"));
        QCOMPARE(fileLoadingProgress->minimum(), 0);
        QCOMPARE(fileLoadingProgress->maximum(), 0);
        QVERIFY(!queueButton->icon().isNull());
        for (auto *button : {backButton, upButton, refreshButton, queueButton}) {
            QCOMPARE(button->size(), QSize(26, 26));
            QCOMPARE(button->iconSize(), QSize(16, 16));
            QVERIFY(!button->icon().isNull());
        }
        QCOMPARE(fileStatus->parentWidget(), fileToolbar);
        QCOMPARE(pathEdit->parentWidget(), fileToolbar);
        QCOMPARE(fileToolbar->height(), 40);
        QCOMPARE(pathEdit->height(), 26);
        QVERIFY(std::abs(pathEdit->geometry().center().y() - fileToolbar->rect().center().y()) <= 1);
        QVERIFY(pathEdit->geometry().top() > fileToolbar->rect().top());
        QVERIFY(pathEdit->geometry().bottom() < fileToolbar->rect().bottom());
        QVERIFY(!panel.findChild<QPushButton *>(QStringLiteral("fileUploadButton")));
        QVERIFY(!panel.findChild<QPushButton *>(QStringLiteral("fileDownloadButton")));
        QVERIFY(!panel.findChild<QPushButton *>(QStringLiteral("fileNewDirectoryButton")));
        QVERIFY(!panel.findChild<QToolButton *>(QStringLiteral("fileMoreButton")));
        QCOMPARE(newDirectoryAction->text(), QStringLiteral("新建目录"));
        QVERIFY(panel.layout()->indexOf(transferPanel) < 0);
        QVERIFY(!transferPanel->isVisible());
        queueMenu->popup(queueButton->mapToGlobal(QPoint(0, queueButton->height())));
        QTRY_VERIFY_WITH_TIMEOUT(queueMenu->isVisible(), 1000);
        QVERIFY(transferPanel->isVisible());
        queueMenu->hide();
        QCOMPARE(browserSplitter->orientation(), Qt::Horizontal);
        QCOMPARE(browserSplitter->count(), 2);
        QCOMPARE(tree->selectionMode(), QAbstractItemView::ExtendedSelection);
        QTRY_COMPARE_WITH_TIMEOUT(tree->topLevelItemCount(), 8, 1000);
        QVERIFY(!fileLoadingOverlay->isVisible());
        QTRY_COMPARE_WITH_TIMEOUT(directoryTree->topLevelItemCount(), 1, 1000);
        QCOMPARE(directoryTree->topLevelItem(0)->text(0), QStringLiteral("/"));
        QTRY_VERIFY_WITH_TIMEOUT(directoryTree->currentItem() != nullptr, 1000);
        QTRY_COMPARE_WITH_TIMEOUT(directoryTree->currentItem()->toolTip(0), QStringLiteral("/var/www/app"), 1000);
        QCOMPARE(pathEdit->text(), QStringLiteral("/var/www/app"));
        QCOMPARE(tree->columnCount(), 6);
        QCOMPARE(tree->headerItem()->text(0), QStringLiteral("文件名"));
        QCOMPARE(tree->headerItem()->text(4), QStringLiteral("权限"));
        QCOMPARE(tree->headerItem()->text(5), QStringLiteral("用户/用户组"));
        QCOMPARE(tree->topLevelItem(0)->text(2), QStringLiteral("文件夹"));
        QCOMPARE(tree->topLevelItem(0)->text(4), QStringLiteral("drwxr-xr-x"));
        QCOMPARE(tree->topLevelItem(0)->text(5), QStringLiteral("root/root"));
        QVERIFY(!tree->topLevelItem(0)->icon(0).isNull());

        QTreeWidgetItem *firstFile = nullptr;
        QTreeWidgetItem *secondFile = nullptr;
        for (int row = 0; row < tree->topLevelItemCount(); ++row) {
            auto *item = tree->topLevelItem(row);
            if (item->text(2) != QStringLiteral("文件")) continue;
            if (!firstFile) firstFile = item;
            else if (!secondFile) secondFile = item;
        }
        QVERIFY(firstFile);
        QVERIFY(secondFile);
        const auto firstFileName = firstFile->text(0);
        const auto secondFileName = secondFile->text(0);
        tree->clearSelection();
        firstFile->setSelected(true);
        secondFile->setSelected(true);
        QCOMPARE(tree->selectedItems().size(), 2);
        QVERIFY(contextDownload->isEnabled());
        QVERIFY(newFileAction->isEnabled());

        // A standalone browser emits intent; only its workspace owns editors.
        QWidget editorHost;
        editorHost.resize(1000, 720);
        auto *editorLayout = new QVBoxLayout(&editorHost);
        QPointer<noxshell::ui::RemoteFileEditor> fileEditor;
        QObject::connect(&panel, &noxshell::ui::FilePanel::fileOpenRequested, &editorHost, [&](const QString &path) {
            if (!fileEditor) {
                fileEditor = new noxshell::ui::RemoteFileEditor(&session, profile.name, path, &editorHost);
                editorLayout->addWidget(fileEditor);
            } else fileEditor->openFile(path);
            editorHost.show();
        });
        QSignalSpy openRequests(&panel, &noxshell::ui::FilePanel::fileOpenRequested);
        tree->itemDoubleClicked(firstFile, 0);
        QCOMPARE(openRequests.count(), 1);
        QVERIFY(fileEditor);
        QVERIFY(!panel.findChild<noxshell::ui::RemoteFileEditor *>());
        auto *editorText = fileEditor->findChild<QPlainTextEdit *>(QStringLiteral("remoteFileEditorText"));
        auto *editorStatus = fileEditor->findChild<QLabel *>(QStringLiteral("remoteFileEditorStatus"));
        auto *editorTabs = fileEditor->findChild<QTabBar *>(QStringLiteral("remoteFileEditorTabs"));
        auto *lineNumbers = fileEditor->findChild<QWidget *>(QStringLiteral("remoteFileEditorLineNumbers"));
        auto *findPanel = fileEditor->findChild<QWidget *>(QStringLiteral("remoteFileFindPanel"));
        auto *findEdit = fileEditor->findChild<QLineEdit *>(QStringLiteral("remoteFileFindEdit"));
        auto *replaceEdit = fileEditor->findChild<QLineEdit *>(QStringLiteral("remoteFileReplaceEdit"));
        auto *replaceRow = fileEditor->findChild<QWidget *>(QStringLiteral("remoteFileReplaceRow"));
        auto *findStatus = fileEditor->findChild<QLabel *>(QStringLiteral("remoteFileFindStatus"));
        auto *findNext = fileEditor->findChild<QToolButton *>(QStringLiteral("remoteFileFindNext"));
        auto *replaceToggle = fileEditor->findChild<QToolButton *>(QStringLiteral("remoteFileReplaceToggle"));
        auto *replaceOne = fileEditor->findChild<QPushButton *>(QStringLiteral("remoteFileReplaceOne"));
        auto *replaceAll = fileEditor->findChild<QPushButton *>(QStringLiteral("remoteFileReplaceAll"));
        auto *findClose = fileEditor->findChild<QToolButton *>(QStringLiteral("remoteFileFindClose"));
        auto *fileSearchMarkers = fileEditor->findChild<noxshell::ui::SearchMarkerScrollBar *>(
            QStringLiteral("remoteFileSearchMarkerBar"));
        QVERIFY(editorText);
        QVERIFY(editorStatus);
        QVERIFY(editorTabs);
        QVERIFY(lineNumbers);
        QVERIFY(findPanel);
        QVERIFY(findEdit);
        QVERIFY(replaceEdit);
        QVERIFY(replaceRow);
        QVERIFY(findStatus);
        QVERIFY(findNext);
        QVERIFY(replaceToggle);
        QVERIFY(replaceOne);
        QVERIFY(replaceAll);
        QVERIFY(findClose);
        QVERIFY(fileSearchMarkers);
        QVERIFY(!fileEditor->findChild<QFrame *>(QStringLiteral("remoteFileEditorToolbar")));
        QVERIFY(!fileEditor->findChild<QPushButton *>(QStringLiteral("remoteFileEditorClose")));
        QCOMPARE(editorTabs->count(), 1);
        QCOMPARE(editorTabs->tabText(0), firstFileName);
        QCOMPARE(editorTabs->height(), 38);
        QVERIFY(!editorTabs->tabButton(0, QTabBar::LeftSide));
        auto *firstEditorCloseContainer = editorTabs->tabButton(0, QTabBar::RightSide);
        QVERIFY(firstEditorCloseContainer);
        auto *firstEditorCloseButton = firstEditorCloseContainer->findChild<QToolButton *>(
            QStringLiteral("remoteFileTabCloseButton"));
        QVERIFY(firstEditorCloseButton);
        QVERIFY(firstEditorCloseButton->mapTo(editorTabs, firstEditorCloseButton->rect().center()).x()
            > editorTabs->tabRect(0).center().x());
        QTRY_VERIFY_WITH_TIMEOUT(editorText->isEnabled(), 1000);
        QVERIFY(!editorText->toPlainText().isEmpty());
        QVERIFY(!findPanel->isVisible());

        editorText->setPlainText(QStringLiteral("alpha beta\nother line\nalpha\n"));
        editorText->setFocus();
        QTest::keyClick(editorText, Qt::Key_F, Qt::MetaModifier);
        QTRY_VERIFY_WITH_TIMEOUT(findPanel->isVisible(), 1000);
        QVERIFY(!replaceRow->isVisible());
        QVERIFY(replaceToggle->isVisible());
        QCOMPARE(replaceToggle->text(), QStringLiteral("替换"));
        QTest::mouseClick(replaceToggle, Qt::LeftButton);
        QVERIFY(replaceRow->isVisible());
        QVERIFY(replaceToggle->isChecked());
        QCOMPARE(replaceToggle->text(), QStringLiteral("收起替换"));
        QTest::mouseClick(replaceToggle, Qt::LeftButton);
        QVERIFY(!replaceRow->isVisible());
        findEdit->setText(QStringLiteral("alpha"));
        QTRY_COMPARE_WITH_TIMEOUT(findStatus->text(), QStringLiteral("1 / 2"), 1000);
        QTRY_COMPARE_WITH_TIMEOUT(fileSearchMarkers->searchMarkerCount(), 2, 1000);
        QCOMPARE(fileSearchMarkers->currentSearchMarker(), 0);
        QTRY_COMPARE_WITH_TIMEOUT(editorText->extraSelections().size(), 3, 1000);
        int allMatchHighlights = 0;
        int currentMatchHighlights = 0;
        for (const auto &selection : editorText->extraSelections()) {
            const auto background = selection.format.background().color();
            if (background == QColor(QStringLiteral("#FFF36A"))) ++allMatchHighlights;
            if (background == QColor(QStringLiteral("#FFB938"))) ++currentMatchHighlights;
        }
        QCOMPARE(allMatchHighlights, 1);
        QCOMPARE(currentMatchHighlights, 1);
        QTest::mouseClick(fileSearchMarkers, Qt::LeftButton, Qt::NoModifier,
            fileSearchMarkers->searchMarkerRect(1).center());
        QCOMPARE(findStatus->text(), QStringLiteral("2 / 2"));
        QCOMPARE(fileSearchMarkers->currentSearchMarker(), 1);
        QTest::mouseClick(fileSearchMarkers, Qt::LeftButton, Qt::NoModifier,
            fileSearchMarkers->searchMarkerRect(0).center());
        QCOMPARE(findStatus->text(), QStringLiteral("1 / 2"));
        QTest::mouseClick(findNext, Qt::LeftButton);
        QCOMPARE(findStatus->text(), QStringLiteral("2 / 2"));
        QTest::keyClick(findEdit, Qt::Key_F, Qt::MetaModifier | Qt::AltModifier);
        QTRY_VERIFY_WITH_TIMEOUT(replaceRow->isVisible(), 1000);
        QVERIFY(replaceToggle->isChecked());
        replaceEdit->setText(QStringLiteral("omega"));
        QTest::mouseClick(replaceOne, Qt::LeftButton);
        QCOMPARE(editorText->toPlainText().count(QStringLiteral("omega")), 1);
        QCOMPARE(editorText->toPlainText().count(QStringLiteral("alpha")), 1);
        QTest::mouseClick(replaceAll, Qt::LeftButton);
        QCOMPARE(editorText->toPlainText().count(QStringLiteral("omega")), 2);
        QCOMPARE(editorText->toPlainText().count(QStringLiteral("alpha")), 0);
        QVERIFY(findStatus->text().contains(QStringLiteral("已替换 1 处")));
        QVERIFY(!editorTabs->tabIcon(0).isNull());
        QTest::mouseClick(findClose, Qt::LeftButton);
        QVERIFY(!findPanel->isVisible());
        QCOMPARE(editorText->extraSelections().size(), 1);
        QCOMPARE(fileSearchMarkers->searchMarkerCount(), 0);

        editorText->setPlainText(QStringLiteral("edited from standalone editor\n"));
        QVERIFY(!editorTabs->tabIcon(0).isNull());
        editorText->selectAll();
        QTest::keyClick(editorText, Qt::Key_Slash, Qt::ControlModifier);
        QCOMPARE(editorText->toPlainText(), QStringLiteral("# edited from standalone editor\n"));
        QTest::keyClick(editorText, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(editorText->toPlainText(), QStringLiteral("edited from standalone editor\n"));
        QTest::keyClick(editorText, Qt::Key_S, Qt::MetaModifier);
        QTRY_VERIFY_WITH_TIMEOUT(editorStatus->text().contains(QStringLiteral("已保存")), 1000);
        QVERIFY(editorTabs->tabIcon(0).isNull());

        editorText->setPlainText(QStringLiteral("edited with mac control save\n"));
        QTest::keyClick(editorText, Qt::Key_S, Qt::ControlModifier);
        QTRY_VERIFY_WITH_TIMEOUT(editorStatus->text().contains(QStringLiteral("已保存")), 1000);
        QVERIFY(editorTabs->tabIcon(0).isNull());
        const auto editedPath = fileEditor->remotePath();
        QSignalSpy editedReadSpy(&session, &noxshell::SshSession::remoteFileRead);
        session.readFile(editedPath);
        QTRY_COMPARE_WITH_TIMEOUT(editedReadSpy.count(), 1, 1000);
        QCOMPARE(editedReadSpy.last().at(2).toByteArray(), QByteArray("edited with mac control save\n"));

        QTreeWidgetItem *secondFileAfterRefresh = nullptr;
        for (int row = 0; row < tree->topLevelItemCount(); ++row) {
            if (tree->topLevelItem(row)->text(0) == secondFileName) secondFileAfterRefresh = tree->topLevelItem(row);
        }
        QVERIFY(secondFileAfterRefresh);
        tree->itemDoubleClicked(secondFileAfterRefresh, 0);
        QTRY_COMPARE_WITH_TIMEOUT(editorTabs->count(), 2, 1000);
        QCOMPARE(openRequests.count(), 2);
        QCOMPARE(editorHost.findChildren<noxshell::ui::RemoteFileEditor *>().size(), 1);
        QCOMPARE(editorTabs->tabText(1), secondFileName);
        QVERIFY(!editorTabs->tabButton(1, QTabBar::LeftSide));
        QVERIFY(editorTabs->tabButton(1, QTabBar::RightSide));
        fileEditor->close();

        QTreeWidgetItem *varDirectory = nullptr;
        for (int row = 0; row < directoryTree->topLevelItem(0)->childCount(); ++row) {
            auto *item = directoryTree->topLevelItem(0)->child(row);
            if (item->text(0) == QStringLiteral("var")) varDirectory = item;
        }
        QVERIFY(varDirectory);
        directoryTree->itemClicked(varDirectory, 0);
        QTRY_COMPARE_WITH_TIMEOUT(pathEdit->text(), QStringLiteral("/var"), 1000);
        QTRY_COMPARE_WITH_TIMEOUT(tree->topLevelItemCount(), 3, 1000);

        panel.syncDirectoryFromTerminalCommand(QStringLiteral("cd /var"));
        QCOMPARE(pathEdit->text(), QStringLiteral("/var"));
        panel.syncDirectoryFromTerminalCommand(QStringLiteral("cd www"));
        QCOMPARE(pathEdit->text(), QStringLiteral("/var/www"));
        panel.syncDirectoryFromTerminalCommand(QStringLiteral("cd ~"));
        QTRY_COMPARE_WITH_TIMEOUT(pathEdit->text(), QStringLiteral("/var/www/app"), 1000);
        QTRY_COMPARE_WITH_TIMEOUT(tree->topLevelItemCount(), 8, 1000);

        tree->itemDoubleClicked(tree->topLevelItem(0), 0);
        QTRY_COMPARE_WITH_TIMEOUT(pathEdit->text(), QStringLiteral("/var/www/app/app"), 1000);
        QTRY_COMPARE_WITH_TIMEOUT(tree->topLevelItemCount(), 2, 1000);
        QVERIFY(backButton->isEnabled());
        QTest::mouseClick(backButton, Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(pathEdit->text(), QStringLiteral("/var/www/app"), 1000);
        QTRY_COMPARE_WITH_TIMEOUT(tree->topLevelItemCount(), 8, 1000);

        QTemporaryDir uploadDirectory;
        QVERIFY(uploadDirectory.isValid());
        const auto draggedPath = uploadDirectory.filePath(QStringLiteral("dragged.txt"));
        QFile draggedFile(draggedPath);
        QVERIFY(draggedFile.open(QIODevice::WriteOnly));
        QCOMPARE(draggedFile.write("dragged upload"), qint64{14});
        draggedFile.close();
        QMimeData mimeData;
        mimeData.setUrls({QUrl::fromLocalFile(draggedPath)});
        QDragEnterEvent dragEnter(QPoint(10, 10), Qt::CopyAction, &mimeData, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(tree->viewport(), &dragEnter);
        QVERIFY(dragEnter.isAccepted());
        QDropEvent drop(QPointF(tree->viewport()->width() - 4, tree->viewport()->height() - 4),
            Qt::CopyAction, &mimeData, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(tree->viewport(), &drop);
        QVERIFY(drop.isAccepted());
        QTRY_COMPARE_WITH_TIMEOUT(operationSpy.count(), 1, 1000);
        QTRY_COMPARE_WITH_TIMEOUT(transferList->count(), 1, 1000);
        QVERIFY(!transferList->isHidden());
        QVERIFY(transferEmpty->isHidden());
        QVERIFY(transferList->item(0)->sizeHint().height() >= 78);
        auto *transferRow = transferList->itemWidget(transferList->item(0));
        QVERIFY(transferRow);
        auto *transferName = transferRow->findChild<QLabel *>(QStringLiteral("transferName"));
        auto *transferAmount = transferRow->findChild<QLabel *>(QStringLiteral("transferAmount"));
        auto *transferPath = transferRow->findChild<QLabel *>(QStringLiteral("transferPath"));
        auto *transferState = transferRow->findChild<QLabel *>(QStringLiteral("transferState"));
        auto *transferProgress = transferRow->findChild<QProgressBar *>(QStringLiteral("transferProgress"));
        QVERIFY(transferName);
        QVERIFY(transferAmount);
        QVERIFY(transferPath);
        QVERIFY(transferState);
        QVERIFY(transferProgress);
        QCOMPARE(transferName->text(), QStringLiteral("dragged.txt"));
        QVERIFY(transferAmount->text().contains(QStringLiteral("14 B / 14 B")));
        QVERIFY(transferPath->text().contains(QStringLiteral("/var/www/app/dragged.txt")));
        QCOMPARE(transferState->text(), QStringLiteral("已完成"));
        QCOMPARE(transferProgress->value(), 100);
        QTRY_VERIFY_WITH_TIMEOUT(queueMenu->isVisible(), 1000);
        queueMenu->hide();

        QTimer::singleShot(0, [] {
            auto *dialog = QApplication::activeModalWidget();
            QVERIFY(dialog);
            auto *nameEdit = dialog->findChild<QLineEdit *>();
            QVERIFY(nameEdit);
            nameEdit->setText(QStringLiteral("created-from-menu.txt"));
            QTest::keyClick(nameEdit, Qt::Key_Return);
        });
        newFileAction->trigger();
        QTRY_VERIFY_WITH_TIMEOUT([tree] {
            for (int row = 0; row < tree->topLevelItemCount(); ++row) {
                if (tree->topLevelItem(row)->text(0) == QStringLiteral("created-from-menu.txt")) return true;
            }
            return false;
        }(), 1000);
    }

    void filePanelRenamesInlineAndCancelsWithEscape()
    {
        noxshell::SshSession session(nullptr, nullptr);
        QSignalSpy operationSpy(&session, &noxshell::SshSession::fileOperationFinished);
        noxshell::ui::FilePanel panel(&session);
        panel.resize(920, 640);
        panel.show();

        noxshell::ServerProfile profile;
        profile.id = QStringLiteral("demo-inline-rename");
        profile.name = QStringLiteral("demo-inline-rename");
        profile.user = QStringLiteral("root");
        profile.connectionMode = noxshell::ConnectionMode::Demo;
        panel.setServer(profile);
        session.connectTo(profile);

        auto *tree = panel.findChild<QTreeWidget *>(QStringLiteral("remoteFileTree"));
        auto *renameAction = panel.findChild<QAction *>(QStringLiteral("fileRenameAction"));
        QVERIFY(tree);
        QVERIFY(renameAction);
        QTRY_COMPARE_WITH_TIMEOUT(tree->topLevelItemCount(), 8, 1000);

        QTreeWidgetItem *target = nullptr;
        for (int row = 0; row < tree->topLevelItemCount(); ++row) {
            if (tree->topLevelItem(row)->text(0) == QStringLiteral("deploy.sh")) target = tree->topLevelItem(row);
        }
        QVERIFY(target);
        tree->setCurrentItem(target);
        renameAction->trigger();
        auto *editor = panel.findChild<QLineEdit *>(QStringLiteral("inlineRenameEditor"));
        QVERIFY(editor);
        QCOMPARE(editor->text(), QStringLiteral("deploy.sh"));
        editor->setText(QStringLiteral("deploy-canceled.sh"));
        QTest::keyClick(editor, Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(panel.findChild<QLineEdit *>(QStringLiteral("inlineRenameEditor")) == nullptr, 1000);
        QCOMPARE(target->text(0), QStringLiteral("deploy.sh"));
        QCOMPARE(operationSpy.count(), 0);

        tree->setCurrentItem(target);
        renameAction->trigger();
        editor = panel.findChild<QLineEdit *>(QStringLiteral("inlineRenameEditor"));
        QVERIFY(editor);
        editor->setText(QStringLiteral("deploy-renamed.sh"));
        QTest::keyClick(editor, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(operationSpy.count(), 1, 1000);
        QTRY_VERIFY_WITH_TIMEOUT([tree] {
            for (int row = 0; row < tree->topLevelItemCount(); ++row) {
                if (tree->topLevelItem(row)->text(0) == QStringLiteral("deploy-renamed.sh")) return true;
            }
            return false;
        }(), 1000);
    }

    void filePermissionDialogMapsModesAndRecursiveScope()
    {
        noxshell::RemoteFileEntry file;
        file.name = QStringLiteral("deploy.sh");
        file.path = QStringLiteral("/var/www/app/deploy.sh");
        file.permissions = 0100640;
        noxshell::ui::FilePermissionDialog fileDialog(file);
        QCOMPARE(fileDialog.permissions(), quint32{0640});
        auto *ownerExecute = fileDialog.findChild<QCheckBox *>(QStringLiteral("permissionCheck_0_2"));
        auto *otherRead = fileDialog.findChild<QCheckBox *>(QStringLiteral("permissionCheck_2_0"));
        QVERIFY(ownerExecute);
        QVERIFY(otherRead);
        ownerExecute->setChecked(true);
        otherRead->setChecked(true);
        QCOMPARE(fileDialog.permissions(), quint32{0744});
        QVERIFY(!fileDialog.recursive());

        noxshell::RemoteFileEntry directory = file;
        directory.name = QStringLiteral("app");
        directory.path = QStringLiteral("/var/www/app");
        directory.directory = true;
        directory.permissions = 0040755;
        noxshell::ui::FilePermissionDialog directoryDialog(directory);
        auto *recursive = directoryDialog.findChild<QCheckBox *>(QStringLiteral("recursivePermissionCheck"));
        auto *filesOnly = directoryDialog.findChild<QRadioButton *>(QStringLiteral("permissionScopeFiles"));
        QVERIFY(recursive);
        QVERIFY(filesOnly);
        QVERIFY(!filesOnly->isEnabled());
        recursive->setChecked(true);
        QVERIFY(filesOnly->isEnabled());
        filesOnly->setChecked(true);
        QVERIFY(directoryDialog.recursive());
        QCOMPARE(directoryDialog.scope(), noxshell::PermissionScope::FilesOnly);
    }

    void filePanelChangesPermissionsFromContextAction()
    {
        noxshell::SshSession session(nullptr, nullptr);
        noxshell::ui::FilePanel panel(&session);
        panel.resize(920, 640);
        panel.show();
        noxshell::ServerProfile profile;
        profile.id = QStringLiteral("demo-permission-panel");
        profile.name = QStringLiteral("demo-permission-panel");
        profile.user = QStringLiteral("root");
        profile.connectionMode = noxshell::ConnectionMode::Demo;
        panel.setServer(profile);
        session.connectTo(profile);

        auto *tree = panel.findChild<QTreeWidget *>(QStringLiteral("remoteFileTree"));
        auto *action = panel.findChild<QAction *>(QStringLiteral("filePermissionsAction"));
        QVERIFY(tree);
        QVERIFY(action);
        QTRY_COMPARE_WITH_TIMEOUT(tree->topLevelItemCount(), 8, 1000);
        QTreeWidgetItem *target = nullptr;
        for (int row = 0; row < tree->topLevelItemCount(); ++row) {
            if (tree->topLevelItem(row)->text(0) == QStringLiteral("deploy.sh")) target = tree->topLevelItem(row);
        }
        QVERIFY(target);
        tree->setCurrentItem(target);
        QVERIFY(action->isEnabled());

        QTimer::singleShot(0, [] {
            auto *dialog = qobject_cast<noxshell::ui::FilePermissionDialog *>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            auto *ownerExecute = dialog->findChild<QCheckBox *>(QStringLiteral("permissionCheck_0_2"));
            QVERIFY(ownerExecute);
            ownerExecute->setChecked(true);
            dialog->accept();
        });
        action->trigger();
        QTRY_VERIFY_WITH_TIMEOUT([tree] {
            for (int row = 0; row < tree->topLevelItemCount(); ++row) {
                auto *item = tree->topLevelItem(row);
                if (item->text(0) == QStringLiteral("deploy.sh")) return item->text(4) == QStringLiteral("-rwxr--r--");
            }
            return false;
        }(), 1000);
    }

    void recursiveDeletionIsBoundedAndDoesNotFollowLinks()
    {
        using namespace noxshell::removal;
        for (const auto &path : {QString{}, QString("/"), QString("/root"), QString("/var"), QString("/Users/person"),
                                 QString("/home/person"), QString("/var/www/../www"), QString("relative")}) QVERIFY(!allowedPath(path));
        QVERIFY(allowedPath("/var/www/.stage"));
        Backend io; bool canceled = false; QStringList deleted;
        io.canceled = [&] {return canceled;};
        io.stat = [](const QString &path, Node &node) -> QString {
            node.directory = path != "/safe/tree/hidden" && path != "/safe/tree/link";
            node.link = path == "/safe/tree/link"; node.identity = path; node.volume = "one"; return {};
        };
        io.list = [](const QString &path, QStringList &names, int) -> QString {
            if (path == "/safe/tree") names = {"hidden", "link", "empty"};
            return {};
        };
        io.erase = [&](const Node &node) -> QString {deleted.append(node.path); return {};};
        QVERIFY(run("/safe/tree", true, io).isEmpty());
        QCOMPARE(deleted, QStringList({"/safe/tree/hidden", "/safe/tree/link", "/safe/tree/empty", "/safe/tree"}));
        deleted.clear();
        QVERIFY(run("/safe/tree", true, io, 2).contains(QStringLiteral("限制"))); QVERIFY(deleted.isEmpty());
        QVERIFY(run("/safe/tree", true, io, 100, 0).contains(QStringLiteral("限制"))); QVERIFY(deleted.isEmpty());
        canceled = true; QVERIFY(run("/safe/tree", true, io).contains(QStringLiteral("取消"))); QVERIFY(deleted.isEmpty());
        canceled = false;
        io.erase = [&](const Node &node) -> QString {deleted.append(node.path); canceled = true; return {};};
        QVERIFY(run("/safe/tree", true, io).contains(QStringLiteral("已删除 1 项"))); QCOMPARE(deleted.size(), 1);
        deleted.clear(); canceled = false;
        io.stat = [](const QString &path, Node &node) -> QString {node.directory = true; node.link = path == "/safe"; return {};};
        QVERIFY(run("/safe/tree", true, io).contains(QStringLiteral("父路径"))); QVERIFY(deleted.isEmpty());
    }

    void localRecursiveDeleteKeepsExternalSymlinkTarget()
    {
#ifdef Q_OS_WIN
        QSKIP("POSIX symlink fixture");
#else
        QTemporaryDir temporary; QVERIFY(temporary.isValid());
        const auto base = QFileInfo(temporary.path()).canonicalFilePath();
        const auto root = base + "/.stage";
        QVERIFY(QDir().mkpath(root + "/nested/empty"));
        QFile outside(base + "/keep"); QVERIFY(outside.open(QIODevice::WriteOnly)); outside.write("keep"); outside.close();
        QFile inside(root + "/nested/.hidden"); QVERIFY(inside.open(QIODevice::WriteOnly)); inside.write("delete"); inside.close();
        QVERIFY(QFile::link(outside.fileName(), root + "/link"));
        QVERIFY(QFile::link(base, root + "/directory-link"));
        auto active = std::make_shared<std::atomic_bool>(true);
        auto cancel = std::make_shared<std::atomic_bool>(true);
        cancel->store(false);
        QVERIFY(noxshell::local::remove(root, true, active, cancel).error.contains(QStringLiteral("取消")));
        QVERIFY(QFileInfo::exists(inside.fileName()));
        cancel->store(true);
        const auto result = noxshell::local::remove(root, true, active, cancel);
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        QVERIFY(!QFileInfo::exists(root)); QVERIFY(outside.open(QIODevice::ReadOnly)); QCOMPARE(outside.readAll(), QByteArray("keep"));
#endif
    }

    void filePanelDeletesMultipleSelectedEntries()
    {
        noxshell::SshSession session(nullptr, nullptr);
        QSignalSpy operationSpy(&session, &noxshell::SshSession::fileOperationFinished);
        noxshell::ui::FilePanel panel(&session);
        panel.resize(920, 640);
        panel.show();
        noxshell::ServerProfile profile;
        profile.id = QStringLiteral("demo-batch-delete-panel");
        profile.name = QStringLiteral("demo-batch-delete-panel");
        profile.user = QStringLiteral("root");
        profile.connectionMode = noxshell::ConnectionMode::Demo;
        panel.setServer(profile);
        session.connectTo(profile);

        auto *tree = panel.findChild<QTreeWidget *>(QStringLiteral("remoteFileTree"));
        auto *removeAction = panel.findChild<QAction *>(QStringLiteral("fileRemoveAction"));
        QVERIFY(tree);
        QVERIFY(removeAction);
        QTRY_COMPARE_WITH_TIMEOUT(tree->topLevelItemCount(), 8, 1000);
        const QStringList names{QStringLiteral(".env.production"), QStringLiteral("deploy.sh"), QStringLiteral("README.md")};
        for (int row = 0; row < tree->topLevelItemCount(); ++row) {
            auto *item = tree->topLevelItem(row);
            if (names.contains(item->text(0))) item->setSelected(true);
        }
        QCOMPARE(tree->selectedItems().size(), 3);
        QVERIFY(removeAction->isEnabled());

        QTimer::singleShot(0, [] {
            auto *dialog = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            QVERIFY(dialog->text().contains(QStringLiteral("3 个项目")));
            auto *yesButton = dialog->button(QMessageBox::Yes);
            QVERIFY(yesButton);
            yesButton->click();
        });
        removeAction->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(operationSpy.count(), 3, 1500);
        QTRY_COMPARE_WITH_TIMEOUT(tree->topLevelItemCount(), 5, 1500);
        for (int row = 0; row < tree->topLevelItemCount(); ++row) {
            QVERIFY(!names.contains(tree->topLevelItem(row)->text(0)));
        }
        QTreeWidgetItem *folder = nullptr;
        for (int row = 0; row < tree->topLevelItemCount(); ++row)
            if (tree->topLevelItem(row)->text(0) == QStringLiteral("config")) folder = tree->topLevelItem(row);
        QVERIFY(folder); folder->setSelected(true);
        const auto confirmFolder = [](bool yes) {
            auto *dialog = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            QVERIFY(dialog); QVERIFY(dialog->text().contains(QStringLiteral("/var/www/app/config")));
            QVERIFY(dialog->text().contains(QStringLiteral("全部内容")));
            dialog->button(yes ? QMessageBox::Yes : QMessageBox::No)->click();
        };
        QTimer::singleShot(0, [&] {confirmFolder(false);}); removeAction->trigger();
        QCOMPARE(operationSpy.count(), 3); QCOMPARE(tree->topLevelItemCount(), 5);
        QTimer::singleShot(0, [&] {confirmFolder(true);}); removeAction->trigger();
        QTRY_COMPARE(operationSpy.count(), 4); QTRY_COMPARE(tree->topLevelItemCount(), 4);
        QTRY_VERIFY(!panel.findChild<QProgressDialog *>("fileRemovalProgress"));
    }

    void demoSftpOperationsMutateAndTransferFiles()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto uploadSource = directory.filePath(QStringLiteral("release.txt"));
        {
            QFile source(uploadSource);
            QVERIFY(source.open(QIODevice::WriteOnly));
            QCOMPARE(source.write("release payload"), qint64{15});
        }

        noxshell::SshSession session(nullptr, nullptr);
        QSignalSpy operationSpy(&session, &noxshell::SshSession::fileOperationFinished);
        QSignalSpy failureSpy(&session, &noxshell::SshSession::fileOperationFailed);
        QSignalSpy directorySpy(&session, &noxshell::SshSession::directoryListed);
        noxshell::ServerProfile profile;
        profile.id = QStringLiteral("demo-sftp-operations");
        profile.name = QStringLiteral("demo-sftp-operations");
        profile.host = QStringLiteral("10.0.0.12");
        profile.user = QStringLiteral("root");
        profile.connectionMode = noxshell::ConnectionMode::Demo;
        session.connectTo(profile);
        QTRY_VERIFY_WITH_TIMEOUT(session.isConnected(), 1000);

        const QString base = QStringLiteral("/var/www/app");
        const QString created = base + QStringLiteral("/releases");
        const QString renamed = base + QStringLiteral("/archives");
        session.createDirectory(created);
        QTRY_COMPARE_WITH_TIMEOUT(operationSpy.count(), 1, 1000);
        QCOMPARE(qvariant_cast<noxshell::RemoteFileOperation>(operationSpy.last().at(0)), noxshell::RemoteFileOperation::MakeDirectory);

        session.changePermissions(created, 0700);
        QTRY_COMPARE_WITH_TIMEOUT(operationSpy.count(), 2, 1000);
        QCOMPARE(qvariant_cast<noxshell::RemoteFileOperation>(operationSpy.last().at(0)), noxshell::RemoteFileOperation::ChangePermissions);
        const auto permissionListingCount = directorySpy.count();
        session.listDirectory(base);
        QTRY_COMPARE_WITH_TIMEOUT(directorySpy.count(), permissionListingCount + 1, 1000);
        auto permissionEntries = qvariant_cast<noxshell::RemoteFileEntries>(directorySpy.last().at(1));
        auto permissionEntry = std::find_if(permissionEntries.cbegin(), permissionEntries.cend(), [&created](const noxshell::RemoteFileEntry &entry) {
            return entry.path == created;
        });
        QVERIFY(permissionEntry != permissionEntries.cend());
        QCOMPARE(permissionEntry->permissions & 0777U, quint32{0700});

        session.renamePath(created, renamed);
        QTRY_COMPARE_WITH_TIMEOUT(operationSpy.count(), 3, 1000);
        session.removePath(renamed, true);
        QTRY_COMPARE_WITH_TIMEOUT(operationSpy.count(), 4, 1000);

        const auto remoteFile = base + QStringLiteral("/release.txt");
        session.uploadFile(uploadSource, remoteFile);
        QTRY_COMPARE_WITH_TIMEOUT(operationSpy.count(), 5, 1000);
        const auto uploadListingCount = directorySpy.count();
        session.listDirectory(base);
        QTRY_COMPARE_WITH_TIMEOUT(directorySpy.count(), uploadListingCount + 1, 1000);
        const auto entries = qvariant_cast<noxshell::RemoteFileEntries>(directorySpy.last().at(1));
        const auto uploaded = std::find_if(entries.cbegin(), entries.cend(), [&remoteFile](const noxshell::RemoteFileEntry &entry) {
            return entry.path == remoteFile;
        });
        QVERIFY(uploaded != entries.cend());
        QCOMPARE(uploaded->size, quint64{15});

        const auto downloadTarget = directory.filePath(QStringLiteral("downloaded.txt"));
        session.downloadFile(remoteFile, downloadTarget);
        QTRY_COMPARE_WITH_TIMEOUT(operationSpy.count(), 6, 1000);
        QFile downloaded(downloadTarget);
        QVERIFY(downloaded.open(QIODevice::ReadOnly));
        QCOMPARE(downloaded.readAll(), QByteArray("release payload"));

        session.removePath(remoteFile, false);
        QTRY_COMPARE_WITH_TIMEOUT(operationSpy.count(), 7, 1000);
        QVERIFY(failureSpy.isEmpty());

        session.removePath(base + QStringLiteral("/config"), true);
        QTRY_COMPARE_WITH_TIMEOUT(operationSpy.count(), 8, 1000);
        QVERIFY(failureSpy.isEmpty());
    }

    void demoSftpRejectsRepeatedDeleteOfTheSameEntry()
    {
        noxshell::SshSession session(nullptr, nullptr);
        QSignalSpy operationSpy(&session, &noxshell::SshSession::fileOperationFinished);
        QSignalSpy failureSpy(&session, &noxshell::SshSession::fileOperationFailed);
        QSignalSpy directorySpy(&session, &noxshell::SshSession::directoryListed);
        noxshell::ServerProfile profile;
        profile.id = QStringLiteral("demo-repeat-delete");
        profile.name = QStringLiteral("demo-repeat-delete");
        profile.connectionMode = noxshell::ConnectionMode::Demo;
        session.connectTo(profile);
        QTRY_VERIFY_WITH_TIMEOUT(session.isConnected(), 1000);

        const auto target = QStringLiteral("/README.txt");
        session.removePath(target, false);
        QTRY_COMPARE_WITH_TIMEOUT(operationSpy.count(), 1, 1000);
        session.removePath(target, false);
        QCOMPARE(failureSpy.count(), 1);
        QVERIFY(failureSpy.last().at(2).toString().contains(QStringLiteral("不存在")));

        session.listDirectory(QStringLiteral("/"));
        QTRY_COMPARE_WITH_TIMEOUT(directorySpy.count(), 1, 1000);
        const auto entries = qvariant_cast<noxshell::RemoteFileEntries>(directorySpy.last().at(1));
        QCOMPARE(entries.size(), 3);
        QVERIFY(std::none_of(entries.cbegin(), entries.cend(), [&target](const noxshell::RemoteFileEntry &entry) {
            return entry.path == target;
        }));
    }

    void localOverwritePreservesPermissionsAndOwnership()
    {
#ifdef Q_OS_WIN
        QSKIP("POSIX uid/gid/mode fixture; Windows ACLs are not covered");
#else
        using namespace noxshell;
        QTemporaryDir directory; QVERIFY(directory.isValid());
        const auto sourcePath = directory.filePath("source"), targetPath = directory.filePath("target");
        QFile source(sourcePath); QVERIFY(source.open(QIODevice::WriteOnly)); source.write("replacement"); source.close();
        QFile target(targetPath); QVERIFY(target.open(QIODevice::WriteOnly)); target.write("old"); target.close();
        QVERIFY(target.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner | QFile::ReadGroup | QFile::ExeGroup | QFile::ExeOther));
        const QFileInfo before(targetPath); const auto mode = before.permissions(); const auto uid = before.ownerId(), gid = before.groupId();
        auto active = std::make_shared<std::atomic_bool>(true);
        QVERIFY(local::copy(sourcePath, targetPath, active, active, 0).error.isEmpty());
        QCOMPARE(QFileInfo(targetPath).permissions(), mode);
        QCOMPARE(QFileInfo(targetPath).ownerId(), uid); QCOMPARE(QFileInfo(targetPath).groupId(), gid);
        QVERIFY(local::write(targetPath, "edited", true).error.isEmpty());
        QCOMPARE(QFileInfo(targetPath).permissions(), mode);
        QCOMPARE(QFileInfo(targetPath).ownerId(), uid); QCOMPARE(QFileInfo(targetPath).groupId(), gid);
        QVERIFY(target.open(QIODevice::ReadOnly)); QCOMPARE(target.readAll(), QByteArray("edited"));
#endif
    }

    void executableFilesHaveDistinctIconsAndNeverRunOnDoubleClick_data()
    {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false; QTest::newRow("dark") << true;
    }
    void executableFilesHaveDistinctIconsAndNeverRunOnDoubleClick()
    {
        using namespace noxshell; using namespace noxshell::ui;
        QFETCH(bool, dark);
        const auto restore = qScopeGuard([] {applyApplicationTheme(ThemeMode::Light);});
        applyApplicationTheme(dark ? ThemeMode::Dark : ThemeMode::Light);
        SshSession session; FilePanel panel(&session); panel.resize(980, 500); panel.show();
        ServerProfile profile; profile.id = "demo-executable-icons"; profile.connectionMode = ConnectionMode::Demo;
        panel.setServer(profile); session.connectTo(profile);
        auto *tree = panel.findChild<QTreeWidget *>("remoteFileTree"); QVERIFY(tree);
        auto *refresh = panel.findChild<QToolButton *>("fileRefreshButton"); QVERIFY(refresh);
        QTRY_COMPARE(tree->topLevelItemCount(), 8);
        RemoteFileEntries entries;
        for (const auto &name : {QStringLiteral("ipfox"), QStringLiteral("config.json"), QStringLiteral("link"), QStringLiteral("folder")}) {
            RemoteFileEntry entry; entry.name = name; entry.path = panel.currentPath() + '/' + name;
            entry.permissions = name == "ipfox" ? 0100751 : name == "link" ? 0120777 : name == "folder" ? 0040755 : 0100644;
            entry.directory = name == "folder"; entry.symbolicLink = name == "link"; entries.append(entry);
        }
        const auto show = [&] {refresh->click(); session.directoryListed(panel.currentPath(), entries);};
        const auto item = [tree](const QString &name) -> QTreeWidgetItem * {
            for (int i = 0; i < tree->topLevelItemCount(); ++i) if (tree->topLevelItem(i)->text(0) == name) return tree->topLevelItem(i);
            return nullptr;
        };
        show(); QCOMPARE(tree->topLevelItemCount(), 4);
        auto *executable = item("ipfox"); QVERIFY(executable);
        QCOMPARE(executable->text(2), QStringLiteral("可执行文件"));
        QVERIFY(executable->toolTip(0).contains(QStringLiteral("双击不会执行")));
        const auto executableImage = executable->icon(0).pixmap(16, 16).toImage();
        QVERIFY(!executableImage.isNull());
        QVERIFY(executableImage != item("config.json")->icon(0).pixmap(16, 16).toImage());
        QCOMPARE(item("link")->text(2), QStringLiteral("符号链接"));
        QCOMPARE(item("folder")->text(2), QStringLiteral("文件夹"));
        QSignalSpy opened(&panel, &FilePanel::fileOpenRequested), executed(&session, &SshSession::executeRequested);
        tree->itemDoubleClicked(executable, 0);
        QCOMPARE(opened.count(), 1); QCOMPARE(opened.last()[0].toString(), entries.first().path);
        QCOMPARE(executed.count(), 0);
        entries[0].permissions = 0100644; show();
        QCOMPARE(item("ipfox")->text(2), QStringLiteral("文件"));
        QVERIFY(item("ipfox")->icon(0).pixmap(16, 16).toImage() != executableImage);
    }

    void droppedFoldersPreserveStructureAndSkipLinks()
    {
        QTemporaryDir local;
        QVERIFY(local.isValid());
        const auto root = local.filePath(QStringLiteral("项目 空格"));
        QVERIFY(QDir().mkpath(root + QStringLiteral("/子目录/空目录")));
        const QStringList relativeFiles{QStringLiteral("first.txt"), QStringLiteral(".hidden"), QStringLiteral("子目录/中文.txt")};
        for (const auto &relative : relativeFiles) {
            QFile file(root + QLatin1Char('/') + relative);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QCOMPARE(file.write("folder upload"), qint64{13});
        }
        QVERIFY(QFile::link(root, root + QStringLiteral("/cycle")));
        QVERIFY(QFile::link(root + QStringLiteral("/first.txt"), root + QStringLiteral("/file-link")));
        noxshell::SshSession session(nullptr, nullptr);
        noxshell::ui::FilePanel panel(&session);
        panel.resize(1000, 700);
        panel.show();
        noxshell::ServerProfile profile;
        profile.id = QStringLiteral("demo-folder-drop");
        profile.connectionMode = noxshell::ConnectionMode::Demo;
        panel.setServer(profile);
        session.connectTo(profile);
        auto *tree = panel.findChild<QTreeWidget *>(QStringLiteral("remoteFileTree"));
        QVERIFY(tree);
        QTRY_VERIFY(session.isConnected());
        QTRY_COMPARE(tree->topLevelItemCount(), 8);
        QSignalSpy finished(&session, &noxshell::SshSession::fileOperationFinished);
        QSignalSpy tasks(&session, &noxshell::SshSession::transferTaskChanged);
        const auto drop = [tree](const QString &path) {
            QTRY_VERIFY(tree->isEnabled());
            if (auto *popup = QApplication::activePopupWidget()) popup->hide();
            QMimeData mime;
            mime.setUrls({QUrl::fromLocalFile(path)});
            QDragEnterEvent enter(QPoint(10, 10), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(tree->viewport(), &enter);
            QVERIFY(enter.isAccepted());
            QDropEvent event(QPointF(tree->viewport()->width() - 4, tree->viewport()->height() - 4),
                Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(tree->viewport(), &event);
            QVERIFY(event.isAccepted());
        };
        drop(root + QLatin1Char('/'));
        const auto base = QStringLiteral("/var/www/app/项目 空格");
        QTRY_VERIFY_WITH_TIMEOUT([&] {
            return std::any_of(finished.cbegin(), finished.cend(), [&](const auto &args) {
                return qvariant_cast<noxshell::RemoteFileOperation>(args[0]) == noxshell::RemoteFileOperation::MakeDirectory
                    && args[1].toString() == base + QStringLiteral("/子目录/空目录");
            });
        }(), 4000);
        QTRY_VERIFY_WITH_TIMEOUT(panel.findChild<QProgressDialog *>(QStringLiteral("directoryUploadPreparation")) == nullptr, 4000);
        QSet<QString> uploaded;
        for (const auto &args : tasks) {
            const auto task = qvariant_cast<noxshell::FileTransferTask>(args[0]);
            uploaded.insert(task.remotePath);
        }
        QSet<QString> expected;
        for (const auto &relative : relativeFiles) expected.insert(base + QLatin1Char('/') + relative);
        QCOMPARE(uploaded, expected);
        QTRY_VERIFY_WITH_TIMEOUT([&] {
            QSet<QString> complete;
            for (const auto &args : tasks) {
                const auto task = qvariant_cast<noxshell::FileTransferTask>(args[0]);
                if (task.state == noxshell::TransferState::Completed) complete.insert(task.remotePath);
            }
            return complete == expected;
        }(), 4000);
        // Merge existing directories but respect the existing skip policy for files.
        const auto oldPolicy = noxshell::AppSettings::value(QStringLiteral("files/overwrite"));
        const auto restorePolicy = qScopeGuard([&] { noxshell::AppSettings::instance()->setValue(QStringLiteral("files/overwrite"), oldPolicy); });
        noxshell::AppSettings::instance()->setValue(QStringLiteral("files/overwrite"), QStringLiteral("skip"));
        tasks.clear();
        drop(root);
        QTRY_VERIFY(panel.findChild<QProgressDialog *>(QStringLiteral("directoryUploadPreparation")) == nullptr);
        QCOMPARE(tasks.count(), 0);
        // "No to all" applies to the entire folder tree, not just one scan slice.
        noxshell::AppSettings::instance()->setValue(QStringLiteral("files/overwrite"), QStringLiteral("ask"));
        int prompts = 0;
        QTimer answer;
        connect(&answer, &QTimer::timeout, &panel, [&] {
            if (auto *dialog = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                ++prompts;
                dialog->button(QMessageBox::NoToAll)->click();
            }
        });
        answer.start(5);
        drop(root);
        QTRY_VERIFY(panel.findChild<QProgressDialog *>(QStringLiteral("directoryUploadPreparation")) == nullptr);
        answer.stop();
        QCOMPARE(prompts, 1);
        QCOMPARE(tasks.count(), 0);
        // A remote file with the same root name must not be replaced by a directory.
        const auto conflict = local.filePath(QStringLiteral("README.md"));
        QVERIFY(QDir().mkpath(conflict));
        drop(conflict);
        QTRY_VERIFY(panel.findChild<QProgressDialog *>(QStringLiteral("directoryUploadPreparation")) == nullptr);
        QCOMPARE(tasks.count(), 0);
        // Cancel before the first listing completes: no child files are queued.
        drop(root);
        auto *preparation = panel.findChild<QProgressDialog *>(QStringLiteral("directoryUploadPreparation"));
        QVERIFY(preparation);
        preparation->canceled();
        QTest::qWait(120);
        QCOMPARE(tasks.count(), 0);
        // Connection loss also invalidates late callbacks and pending slices.
        drop(root);
        session.disconnectFromHost();
        QTest::qWait(120);
        QCOMPARE(tasks.count(), 0);
    }

    void transferQueueShowsNewestFirstWithoutReorderingUpdates()
    {
        MemoryCredentialStore credentials;
        noxshell::SshSession session(nullptr, &credentials);
        noxshell::ui::TransferQueuePanel panel(&session);
        panel.resize(520, 250);
        panel.show();
        auto *list = panel.findChild<QListWidget *>(QStringLiteral("transferQueueList"));
        QVERIFY(list);
        QSignalSpy added(&panel, &noxshell::ui::TransferQueuePanel::taskAdded);
        // Submission order, not filename, direction or ID, determines the rows.
        QList<noxshell::FileTransferTask> tasks;
        for (int index = 0; index < 12; ++index) {
            noxshell::FileTransferTask task;
            task.id = 100 - index;
            task.operation = index % 2 ? noxshell::RemoteFileOperation::Download
                                       : noxshell::RemoteFileOperation::Upload;
            task.remotePath = QStringLiteral("/remote/file-%1.txt").arg(index);
            task.total = 1000;
            tasks.append(task);
            session.transferTaskChanged(task);
            QCOMPARE(list->item(0)->data(Qt::UserRole).toULongLong(), task.id);
        }
        QCOMPARE(added.count(), tasks.size());
        QCOMPARE(panel.taskCount(), tasks.size());
        QCoreApplication::processEvents();
        QVERIFY(list->verticalScrollBar()->maximum() > 0);
        QCOMPARE(list->verticalScrollBar()->value(), 0);
        list->scrollToBottom();
        const int previousScroll = list->verticalScrollBar()->value();
        QVERIFY(previousScroll > 0);
        auto *oldestItem = list->item(list->count() - 1);
        auto *oldestRow = list->itemWidget(oldestItem);
        for (const auto state : {noxshell::TransferState::Running, noxshell::TransferState::Completed,
                 noxshell::TransferState::Failed, noxshell::TransferState::Canceled,
                 noxshell::TransferState::Queued}) {
            tasks[0].state = state;
            tasks[0].completed = 500;
            session.transferTaskChanged(tasks[0]);
            QCoreApplication::processEvents();
            QCOMPARE(list->item(list->count() - 1), oldestItem);
            QCOMPARE(list->itemWidget(oldestItem), oldestRow);
            QCOMPARE(list->verticalScrollBar()->value(), previousScroll);
            QCOMPARE(added.count(), tasks.size());
        }
        for (int row = 0; row < tasks.size(); ++row)
            QCOMPARE(list->item(row)->data(Qt::UserRole).toULongLong(), tasks[tasks.size() - 1 - row].id);
        auto newest = tasks.last();
        newest.id = 200;
        session.transferTaskChanged(newest);
        QCoreApplication::processEvents();
        QCOMPARE(list->item(0)->data(Qt::UserRole).toULongLong(), newest.id);
        QCOMPARE(list->verticalScrollBar()->value(), 0);
        session.transferQueueReset();
        QCOMPARE(list->count(), 0);
        QCOMPARE(panel.taskCount(), 0);
        session.transferTaskChanged(tasks.first());
        QCOMPARE(list->count(), 1);
        QCOMPARE(list->item(0)->data(Qt::UserRole).toULongLong(), tasks.first().id);
        QCOMPARE(credentials.loadCalls, 0);
    }

    void completedDownloadOpensOnlyItsLocalDirectory_data()
    {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }

    void completedDownloadOpensOnlyItsLocalDirectory()
    {
        QFETCH(bool, dark);
        noxshell::ui::applyApplicationTheme(dark ? noxshell::ui::ThemeMode::Dark : noxshell::ui::ThemeMode::Light);
        const auto restoreTheme = qScopeGuard([] { noxshell::ui::applyApplicationTheme(noxshell::ui::ThemeMode::Light); });
        // Intercept desktop requests: this test must not launch Finder or open a
        // real download. Include characters that must remain part of a file URL.
        LocalDirectoryUrlCapture capture;
        QDesktopServices::setUrlHandler(QStringLiteral("file"), &capture, "capture");
        const auto resetHandler = qScopeGuard([] { QDesktopServices::unsetUrlHandler(QStringLiteral("file")); });
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto destination = directory.filePath(QStringLiteral("下载 ' # & 空格"));
        QVERIFY(QDir().mkpath(destination));
        MemoryCredentialStore credentials;
        noxshell::SshSession session(nullptr, &credentials);
        noxshell::ui::TransferQueuePanel panel(&session);
        panel.resize(520, 250);
        panel.show();
        noxshell::FileTransferTask task;
        task.id = 81;
        task.operation = noxshell::RemoteFileOperation::Download;
        task.localPath = destination + QStringLiteral("/test.command");
        task.remotePath = QStringLiteral("/remote/test.command");
        task.total = 4096;
        session.transferTaskChanged(task);
        auto *list = panel.findChild<QListWidget *>(QStringLiteral("transferQueueList"));
        QVERIFY(list);
        QCOMPARE(list->count(), 1);
        auto *row = list->itemWidget(list->item(0));
        auto *open = row->findChild<QToolButton *>(QStringLiteral("transferOpenDirectory"));
        auto *cancel = row->findChild<QPushButton *>(QStringLiteral("transferCancel"));
        QVERIFY(open && cancel);
        for (const auto state : {noxshell::TransferState::Queued, noxshell::TransferState::Running,
                 noxshell::TransferState::Failed, noxshell::TransferState::Canceled}) {
            task.state = state;
            session.transferTaskChanged(task);
            QVERIFY(open->isHidden());
            QVERIFY(!open->isEnabled());
        }
        task.state = noxshell::TransferState::Completed;
        task.completed = task.total;
        session.transferTaskChanged(task);
        QTRY_VERIFY(open->isVisible());
        QVERIFY(open->isEnabled());
        QVERIFY(cancel->isHidden());
        QVERIFY(!open->icon().isNull());
        QCOMPARE(open->accessibleName(), QStringLiteral("打开所在目录"));
        QVERIFY(open->toolTip().contains(destination));
        QVERIFY(capture.urls.isEmpty()); // Completion alone never opens a folder.
        QTest::mouseClick(open, Qt::LeftButton);
        QCOMPARE(capture.urls.size(), 1);
        QVERIFY(capture.urls.last().isLocalFile());
        QCOMPARE(capture.urls.last().toLocalFile(), destination); // Never the .command file.
        QCoreApplication::processEvents();
        QVERIFY(row->findChild<QLabel *>(QStringLiteral("transferState"))->geometry().right() < open->geometry().left());
        const auto captureDir = qEnvironmentVariable("NOXSHELL_TRANSFER_CAPTURE_DIR");
        if (!captureDir.isEmpty()) {
            QVERIFY(QDir().mkpath(captureDir));
            QVERIFY(panel.grab().save(captureDir + (dark ? QStringLiteral("/dark.png") : QStringLiteral("/light.png"))));
        }
        auto upload = task;
        upload.id = 82;
        upload.operation = noxshell::RemoteFileOperation::Upload;
        session.transferTaskChanged(upload);
        QCOMPARE(list->item(0)->data(Qt::UserRole).toULongLong(), upload.id);
        auto *uploadButton = list->itemWidget(list->item(0))->findChild<QToolButton *>(QStringLiteral("transferOpenDirectory"));
        QVERIFY(uploadButton && uploadButton->isHidden() && !uploadButton->isEnabled());
        const auto updatedDestination = directory.filePath(QStringLiteral("new destination"));
        QVERIFY(QDir().mkpath(updatedDestination));
        task.localPath = updatedDestination + QStringLiteral("/new.txt");
        session.transferTaskChanged(task);
        QTest::mouseClick(open, Qt::LeftButton);
        QCOMPARE(capture.urls.size(), 2);
        QCOMPARE(capture.urls.last().toLocalFile(), updatedDestination); // Resolve current task, not a stale path.
        task.localPath = directory.filePath(QStringLiteral("missing-directory/gone.txt"));
        session.transferTaskChanged(task);
        QTest::mouseClick(open, Qt::LeftButton);
        QCOMPARE(capture.urls.size(), 2);
        QVERIFY(row->findChild<QLabel *>(QStringLiteral("transferPath"))->text().contains(QStringLiteral("不存在")));
        for (const auto &invalidPath : {QString{}, QStringLiteral("relative.txt"), QStringLiteral("https://example.invalid/file")}) {
            task.localPath = invalidPath;
            session.transferTaskChanged(task);
            QVERIFY(open->isHidden());
            QVERIFY(!open->isEnabled());
        }
        session.transferQueueReset();
        QCOMPARE(list->count(), 0);
        QCOMPARE(credentials.loadCalls, 0);
    }

    void transferQueueSerializesCancelsAndContinues()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto firstLocal = directory.filePath(QStringLiteral("first.bin"));
        const auto secondLocal = directory.filePath(QStringLiteral("second.bin"));
        for (const auto &path : {firstLocal, secondLocal}) {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QCOMPARE(file.write(QByteArray(4096, 'x')), qint64{4096});
        }

        noxshell::SshSession session(nullptr, nullptr);
        QSignalSpy taskSpy(&session, &noxshell::SshSession::transferTaskChanged);
        noxshell::ServerProfile profile;
        profile.id = QStringLiteral("demo-transfer-queue");
        profile.name = QStringLiteral("demo-transfer-queue");
        profile.connectionMode = noxshell::ConnectionMode::Demo;
        session.connectTo(profile);
        QTRY_VERIFY_WITH_TIMEOUT(session.isConnected(), 1000);

        const auto firstRemote = QStringLiteral("/var/www/app/first.bin");
        const auto secondRemote = QStringLiteral("/var/www/app/second.bin");
        session.uploadFile(firstLocal, firstRemote);
        session.uploadFile(secondLocal, secondRemote);
        QTRY_VERIFY_WITH_TIMEOUT(taskSpy.count() >= 3, 1000);

        quint64 firstId = 0;
        quint64 secondId = 0;
        noxshell::TransferState firstState = noxshell::TransferState::Queued;
        noxshell::TransferState secondState = noxshell::TransferState::Queued;
        for (const auto &arguments : taskSpy) {
            const auto task = qvariant_cast<noxshell::FileTransferTask>(arguments.at(0));
            if (task.remotePath == firstRemote) {
                firstId = task.id;
                firstState = task.state;
            } else if (task.remotePath == secondRemote) {
                secondId = task.id;
                secondState = task.state;
            }
        }
        QVERIFY(firstId != 0);
        QVERIFY(secondId != 0);
        QCOMPARE(firstState, noxshell::TransferState::Running);
        QCOMPARE(secondState, noxshell::TransferState::Queued);

        session.cancelTransfer(secondId);
        QTRY_VERIFY_WITH_TIMEOUT([&] {
            for (auto iterator = taskSpy.crbegin(); iterator != taskSpy.crend(); ++iterator) {
                const auto task = qvariant_cast<noxshell::FileTransferTask>(iterator->at(0));
                if (task.id == secondId) return task.state == noxshell::TransferState::Canceled;
            }
            return false;
        }(), 1000);
        session.retryTransfer(secondId);
        QTRY_VERIFY_WITH_TIMEOUT([&] {
            for (auto iterator = taskSpy.crbegin(); iterator != taskSpy.crend(); ++iterator) {
                const auto task = qvariant_cast<noxshell::FileTransferTask>(iterator->at(0));
                if (task.id == secondId) return task.state == noxshell::TransferState::Completed;
            }
            return false;
        }(), 1000);

        session.uploadFile(firstLocal, firstRemote);
        quint64 retryId = 0;
        QTRY_VERIFY_WITH_TIMEOUT([&] {
            for (auto iterator = taskSpy.crbegin(); iterator != taskSpy.crend(); ++iterator) {
                const auto task = qvariant_cast<noxshell::FileTransferTask>(iterator->at(0));
                if (task.remotePath == firstRemote && task.id != firstId) {
                    retryId = task.id;
                    return task.state == noxshell::TransferState::Running;
                }
            }
            return false;
        }(), 1000);
        session.cancelTransfer(retryId);
        QTRY_VERIFY_WITH_TIMEOUT([&] {
            for (auto iterator = taskSpy.crbegin(); iterator != taskSpy.crend(); ++iterator) {
                const auto task = qvariant_cast<noxshell::FileTransferTask>(iterator->at(0));
                if (task.id == retryId) return task.state == noxshell::TransferState::Canceled;
            }
            return false;
        }(), 1000);

        session.retryTransfer(retryId);
        QTRY_VERIFY_WITH_TIMEOUT([&] {
            for (auto iterator = taskSpy.crbegin(); iterator != taskSpy.crend(); ++iterator) {
                const auto task = qvariant_cast<noxshell::FileTransferTask>(iterator->at(0));
                if (task.id == retryId) return task.state == noxshell::TransferState::Completed;
            }
            return false;
        }(), 1000);
    }

    void titlebarConnectionShortcutsPreserveSessions()
    {
        if (QApplication::platformName() == QStringLiteral("cocoa"))
            QSKIP("Qt titlebar fallback; Cocoa titlebar is tested separately");
        QTemporaryDir directory;
        MemoryCredentialStore credentials;
        noxshell::ui::MainWindow window(directory.filePath(QStringLiteral("shortcuts.sqlite")), nullptr, &credentials);
        window.show();
        QTest::qWait(30);
        auto *workspace = window.findChild<noxshell::ui::TerminalWorkspace *>();
        auto *home = window.findChild<QTabWidget *>(QStringLiteral("connectionHomeTabs"));
        auto *plus = window.findChild<QToolButton *>(QStringLiteral("terminalNewTabButton"));
        QVERIFY(workspace && home && plus);
        QVERIFY(!window.findChild<QToolButton *>(QStringLiteral("connectionManagerTab")));
        QVERIFY(!plus->menu());
        QCOMPARE(plus->accessibleName(), QStringLiteral("服务器列表"));
        QTest::mouseClick(plus, Qt::LeftButton);
        QVERIFY(workspace->isHomePageVisible());
        QCOMPARE(workspace->sessionCount(), 0);
        QVERIFY(!window.findChild<noxshell::SshSession *>());
        QVERIFY(!window.findChild<QInputDialog *>());

        noxshell::ServerProfile profile;
        profile.id = QStringLiteral("shortcut-session");
        profile.name = QStringLiteral("保留会话");
        profile.connectionMode = noxshell::ConnectionMode::Demo;
        workspace->openOrActivate(profile, false);
        auto *session = workspace->findChild<noxshell::SshSession *>();
        auto *terminal = workspace->findChild<noxshell::ui::TerminalView *>();
        QVERIFY(session && terminal);
        terminal->feedText(QStringLiteral("preserved-through-management"));
        QSignalSpy closed(workspace, &noxshell::ui::TerminalWorkspace::sessionClosed);
        QTest::mouseClick(plus, Qt::LeftButton);
        QVERIFY(workspace->isHomePageVisible());
        QVERIFY(workspace->sessionTabs()->property("managementActive").toBool());
        QCOMPARE(home->currentIndex(), 0);
        QTest::mouseClick(plus, Qt::LeftButton);
        QVERIFY(workspace->isHomePageVisible());
        workspace->showCredentialManager();
        QCOMPARE(home->currentIndex(), 1);
        QVERIFY(workspace->activateExisting(profile.id));
        QVERIFY(!workspace->sessionTabs()->property("managementActive").toBool());
        QCOMPARE(workspace->sessionCount(), 1);
        QVERIFY(closed.isEmpty());
        QCOMPARE(workspace->findChild<noxshell::SshSession *>(), session);
        QVERIFY(terminal->plainText().contains(QStringLiteral("preserved-through-management")));

        bool opened = false;
        QTimer responder;
        connect(&responder, &QTimer::timeout, &window, [&] {
            auto *dialog = window.findChild<QInputDialog *>();
            if (dialog && dialog->isVisible()) { opened = true; dialog->reject(); }
        });
        responder.start(10);
        QTest::mouseClick(plus, Qt::LeftButton);
        QTest::qWait(25);
        QVERIFY(!opened);
        QVERIFY(!window.findChild<QInputDialog *>());
        QVERIFY(workspace->isHomePageVisible());
        QCOMPARE(home->currentIndex(), 0);
        QCOMPARE(workspace->sessionCount(), 1);
        QCOMPARE(credentials.loadCalls, 0);
        QCOMPARE(credentials.saveCalls, 0);
        auto *local = window.findChild<QPushButton *>(QStringLiteral("hostLocalTerminalButton"));
        auto *remote = window.findChild<QPushButton *>(QStringLiteral("hostAddButton"));
        QVERIFY(local && remote && local->isVisible());
        QVERIFY(local->geometry().right() < remote->geometry().left());
        QTest::mouseClick(local, Qt::LeftButton);
        QCOMPARE(workspace->sessionCount(), 2);
        auto *stack = workspace->findChild<QStackedWidget *>(QStringLiteral("terminalSessionStack"));
        QVERIFY(stack && stack->currentWidget());
        auto *localSession = stack->currentWidget()->findChild<noxshell::SshSession *>();
        QVERIFY(localSession);
        QCOMPARE(localSession->profile().connectionMode, noxshell::ConnectionMode::Local);
        QVERIFY(!workspace->isHomePageVisible());
    }

    void nativeTitlebarConnectionShortcuts()
    {
#ifndef Q_OS_MACOS
        QSKIP("Cocoa-only titlebar");
#else
        if (QApplication::platformName() != QStringLiteral("cocoa")) QSKIP("Requires Cocoa");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        MemoryCredentialStore credentials;
        noxshell::ui::MainWindow window(directory.filePath(QStringLiteral("native-shortcuts.sqlite")), nullptr, &credentials);
        window.show();
        window.activateWindow();
        QTest::qWait(100);
        auto *workspace = window.findChild<noxshell::ui::TerminalWorkspace *>();
        auto *home = window.findChild<QTabWidget *>(QStringLiteral("connectionHomeTabs"));
        auto *monitor = window.findChild<QWidget *>(QStringLiteral("monitorRail"));
        QVERIFY(workspace && home && monitor);
        QVERIFY(!nativeProbeTitlebarControlExists(&window, QStringLiteral("connectionManagerTab")));
        QVERIFY(!window.findChild<QToolButton *>(QStringLiteral("connectionManagerTab")));
        QVERIFY(monitor->isHidden());
        QVERIFY(!nativeProbeTitlebarControlExists(&window, QStringLiteral("monitorToggleButton")));
        auto *monitorToggle = workspace->findChild<QToolButton *>(QStringLiteral("monitorToggleButton"));
        QVERIFY(monitorToggle && !monitorToggle->isVisible());

        noxshell::ServerProfile profile;
        profile.id = QStringLiteral("native-shortcut-session");
        profile.connectionMode = noxshell::ConnectionMode::Demo;
        workspace->openOrActivate(profile, false);
        auto *session = workspace->findChild<noxshell::SshSession *>();
        QVERIFY(session);
        QVERIFY(monitorToggle->isVisible());
        QTest::mouseClick(monitorToggle, Qt::LeftButton);
        QVERIFY(monitor->isVisible());
        QTest::mouseClick(monitorToggle, Qt::LeftButton);
        QVERIFY(monitor->isHidden());
        QVERIFY(nativeProbeTitlebarClick(&window, QStringLiteral("newConnectionButton")));
        QVERIFY(workspace->isHomePageVisible());
        workspace->showCredentialManager();
        QVERIFY(workspace->isHomePageVisible());
        QCOMPARE(home->currentIndex(), 1);
        QVERIFY(workspace->activateExisting(profile.id));
        QVERIFY(nativeProbeTitlebarClick(&window, QStringLiteral("newConnectionButton")));
        QCOMPARE(home->currentIndex(), 0);
        QVERIFY(workspace->isHomePageVisible());
        QCOMPARE(workspace->sessionCount(), 1);
        QCOMPARE(workspace->findChild<noxshell::SshSession *>(), session);

        bool opened = false;
        QTimer responder;
        connect(&responder, &QTimer::timeout, &window, [&] {
            auto *dialog = window.findChild<QInputDialog *>();
            if (dialog && dialog->isVisible()) { opened = true; dialog->reject(); }
        });
        responder.start(10);
        QVERIFY(nativeProbeTitlebarClick(&window, QStringLiteral("newConnectionButton")));
        QTest::qWait(25);
        QVERIFY(!opened);
        QVERIFY(!window.findChild<QInputDialog *>());
        QVERIFY(monitor->isHidden());
        QCOMPARE(credentials.loadCalls, 0);
        QCOMPARE(credentials.saveCalls, 0);
#endif
    }

    void compactPaneHeadersMatchReference_data()
    {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false; QTest::newRow("dark") << true;
    }

    void compactPaneHeadersMatchReference()
    {
        QFETCH(bool, dark);
        using namespace noxshell; using namespace noxshell::ui;
        SettingsGuard guard; AppSettings::instance()->setValue("general/openTerminal", false);
        AppSettings::instance()->setValue("general/showLatency", false);
        AppSettings::instance()->setValue("tabs/confirmClose", false);
        const auto previous = isApplicationDarkTheme() ? ThemeMode::Dark : ThemeMode::Light;
        const auto restore = qScopeGuard([&] { applyApplicationTheme(previous); });
        applyApplicationTheme(dark ? ThemeMode::Dark : ThemeMode::Light);
        MemoryCredentialStore credentials;
        TerminalWorkspace workspace(nullptr, &credentials); workspace.resize(1440, 600); workspace.show();
        ServerProfile p; p.id = p.name = "compact-header-fixture"; p.user = "root";
        p.host = "server-name-with-a-very-long-hostname.example.internal"; p.connectionMode = ConnectionMode::Demo;
        workspace.openOrActivate(p, true);
        auto *stack = workspace.findChild<QStackedWidget *>("terminalSessionStack");
        auto *group = stack->currentWidget();
        auto *first = group->property("activeTerminalPane").value<QWidget *>();
        auto *shell = first->findChild<SshSession *>(); QTRY_VERIFY(shell->isConnected());
        workspace.splitActivePane(Qt::Horizontal);
        auto *second = group->property("activeTerminalPane").value<QWidget *>();
        QTRY_VERIFY(second->findChild<SshSession *>()->isConnected());
        QPointer<QToolButton> monitor = workspace.findChild<QToolButton *>("monitorToggleButton");
        QVERIFY(monitor && monitor->isVisible() && !monitor->icon().isNull());
        QCOMPARE(workspace.findChildren<QToolButton *>("monitorToggleButton").size(), 1);
        QVERIFY(first->isAncestorOf(monitor));
        QVERIFY(!second->isAncestorOf(monitor));
        QSignalSpy monitorRequest(&workspace, &TerminalWorkspace::monitorVisibilityRequested);
        QTest::mouseClick(monitor, Qt::LeftButton);
        QCOMPARE(monitorRequest.count(), 1);
        QCOMPARE(group->property("activeTerminalPane").value<QWidget *>(), second);
        QSignalSpy firstChanges(shell, &SshSession::connectionChanged);
        QSignalSpy secondChanges(second->findChild<SshSession *>(), &SshSession::connectionChanged);
        for (auto *pane : {first, second}) {
            auto *view = pane->findChild<TerminalPanel *>()->findChild<TerminalView *>();
            view->clear(); view->feedText("root@fixture:~# echo compact-header\r\ncompact-header\r\n");
        }
        for (int width : {1440, 800, 460}) {
            workspace.resize(width, 600); QCoreApplication::processEvents();
            const int titleX = first->findChild<QLabel *>("terminalPaneTitle")->x();
            for (auto *pane : {first, second}) {
                auto *header = pane->findChild<QFrame *>("terminalPaneHeader");
                auto *identity = pane->findChild<QLabel *>("terminalPaneIdentity");
                auto *modes = pane->findChild<QTabBar *>("terminalModeTabs");
                auto *more = pane->findChild<QToolButton *>("terminalPaneMoreButton");
                auto *close = pane->findChild<QToolButton *>("terminalPaneCloseButton");
                QCOMPARE(header->height(), 36); QCOMPARE(modes->height(), 28);
                auto *title = header->findChild<QLabel *>("terminalPaneTitle");
                QVERIFY(title);
                QCOMPARE(title->text(), QStringLiteral("终端"));
                QCOMPARE(title->x(), titleX);
                QCOMPARE(modes->tabText(0), QStringLiteral("Shell"));
                QCOMPARE(modes->tabText(1), QStringLiteral("Agent"));
                QVERIFY(modes->tabRect(1).right() < modes->width());
                QVERIFY(identity->toolTip().contains(p.host));
                QVERIFY(identity->width() <= 240);
                QVERIFY(title->geometry().right() < modes->x());
                if (identity->width() > 0)
                    QVERIFY(modes->geometry().right() < identity->x());
                QVERIFY(header->rect().contains(modes->geometry()));
                QVERIFY(header->rect().contains(more->geometry()));
                QVERIFY(header->rect().contains(close->geometry()));
                QVERIFY(modes->geometry().right() < more->geometry().left());
                QCOMPARE(more->size(), QSize(22, 22)); QCOMPARE(close->size(), QSize(22, 22));
            }
            auto *firstHeader = first->findChild<QFrame *>("terminalPaneHeader");
            QVERIFY(monitor->mapTo(firstHeader, monitor->rect().topRight()).x() < titleX);
            const auto directory = qEnvironmentVariable("NOXSHELL_COMPACT_HEADER_SCREENSHOT_DIR");
            if (!directory.isEmpty()) {
                QDir().mkpath(directory);
                QVERIFY(workspace.grab().save(QDir(directory).filePath(QStringLiteral("compact-%1-%2.png").arg(dark ? "dark" : "light").arg(width))));
            }
        }
        auto *modes = first->findChild<QTabBar *>("terminalModeTabs");
        modes->setCurrentIndex(1); auto *agent = first->findChild<AgentPanel *>();
        QVERIFY(agent && !agent->taskRunning() && !agent->localProcess()->isRunning());
        QCOMPARE(first->findChild<QStackedWidget *>("terminalModeStack")->currentWidget(), agent);
        modes->setCurrentIndex(0);
        QCOMPARE(first->findChild<AgentPanel *>(), agent);
        QVERIFY(first->findChild<TerminalPanel *>()->findChild<TerminalView *>()->plainText().contains("compact-header"));
        QCOMPARE(firstChanges.count(), 0); QCOMPARE(secondChanges.count(), 0);
        QCOMPARE(credentials.loadCalls, 0);
        first->findChild<QToolButton *>("terminalPaneCloseButton")->click();
        QCOMPARE(workspace.activePaneCount(), 1);
        QVERIFY(second->isAncestorOf(monitor));
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(monitor && monitor->isVisible());
        QCOMPARE(second->findChild<QLabel *>("terminalPaneTitle")->x(),
            monitor->mapTo(second->findChild<QFrame *>("terminalPaneHeader"), QPoint{}).x() + monitor->width() + 3);
    }

    void mergedSessionsKeepConnectionsDraftsAndRestoreTabs_data()
    {
        QTest::addColumn<int>("count"); QTest::addColumn<bool>("dark");
        QTest::newRow("two-light") << 2 << false;
        QTest::newRow("three-light") << 3 << false;
        QTest::newRow("three-dark") << 3 << true;
        QTest::newRow("four-dark") << 4 << true;
    }

    void mergedSessionsKeepConnectionsDraftsAndRestoreTabs()
    {
        QFETCH(int, count); QFETCH(bool, dark);
        using namespace noxshell; using namespace noxshell::ui;
        SettingsGuard settingsGuard;
        AppSettings::instance()->setValue("general/openTerminal", false);
        AppSettings::instance()->setValue("files/autoSave", false);
        const auto previous = isApplicationDarkTheme() ? ThemeMode::Dark : ThemeMode::Light;
        const auto restoreTheme = qScopeGuard([&] { applyApplicationTheme(previous); });
        applyApplicationTheme(dark ? ThemeMode::Dark : ThemeMode::Light);
        QTemporaryDir directory; MemoryCredentialStore credentials;
        ServerRepository repository(directory.filePath("merge.sqlite"), false); QVERIFY(repository.initialize());
        TerminalWorkspace workspace(&repository, &credentials);
        workspace.resize(1440, 930); workspace.show();
        auto *tabs = workspace.sessionTabs();
        auto *stack = workspace.findChild<QStackedWidget *>("terminalSessionStack");
        QList<ServerProfile> profiles; QList<QWidget *> original;
        QList<std::shared_ptr<QSignalSpy>> connectionChanges;
        QSignalSpy closed(&workspace, &TerminalWorkspace::sessionClosed);
        for (int i = 0; i < count; ++i) {
            ServerProfile p; p.id = QStringLiteral("merge-%1").arg(i); p.name = QStringLiteral("演示服务器 %1").arg(i + 1);
            p.host = QStringLiteral("192.0.2.%1").arg(i + 10); p.user = "fixture"; p.connectionMode = ConnectionMode::Demo;
            QVERIFY(repository.saveServer(p)); profiles.append(p); workspace.openOrActivate(p, true);
            auto *pane = stack->currentWidget()->property("activeTerminalPane").value<QWidget *>(); original.append(pane);
            auto *session = pane->findChild<SshSession *>(); QTRY_VERIFY(session->isConnected());
            pane->findChild<TerminalView *>()->feedText(QStringLiteral("merge-buffer-%1\r\n").arg(i));
            connectionChanges.append(std::make_shared<QSignalSpy>(session, &SshSession::connectionChanged));
        }
        auto *firstFiles = original.first()->findChild<FilePanel *>();
        auto *tree = firstFiles->findChild<QTreeWidget *>("remoteFileTree");
        QTRY_COMPARE(tree->topLevelItemCount(), 8);
        QTreeWidgetItem *readme = nullptr;
        for (int i = 0; i < tree->topLevelItemCount(); ++i) if (tree->topLevelItem(i)->text(0) == "README.md") readme = tree->topLevelItem(i);
        QVERIFY(readme); tree->itemDoubleClicked(readme, 0);
        auto *editor = original.first()->findChild<RemoteFileEditor *>(); QVERIFY(editor && !editor->isWindow());
        auto *text = editor->findChild<QPlainTextEdit *>("remoteFileEditorText"); QTRY_VERIFY(text->isEnabled());
        text->selectAll(); text->insertPlainText("# unsaved merge draft\nkeep: true\n");
        const auto draft = text->toPlainText();
        auto *modes = original.first()->findChild<QTabBar *>("terminalModeTabs"); modes->setCurrentIndex(1);
        auto *agent = original.first()->findChild<AgentPanel *>(); QVERIFY(agent); modes->setCurrentIndex(0);
        workspace.showSettings(new QWidget); // settings must never enter the merge selection
        workspace.selectSessionTab(0);
        QTest::mouseClick(tabs, Qt::LeftButton, Qt::ControlModifier, tabs->tabRect(1).center());
        QCOMPARE(tabs->property("multiSelectedTabs").toList().size(), 2);
        if (count > 2) {
            workspace.selectSessionTab(0);
            QTest::mouseClick(tabs, Qt::LeftButton, Qt::ShiftModifier, tabs->tabRect(count - 1).center());
        }
        QCOMPARE(tabs->property("multiSelectedTabs").toList().size(), count);
        bool prepared = false;
        QVERIFY(QMetaObject::invokeMethod(&workspace, "prepareTabContextMenu", Qt::DirectConnection,
            Q_RETURN_ARG(bool, prepared), Q_ARG(int, count - 1))); QVERIFY(prepared);
        auto *merge = workspace.findChild<QAction *>("terminalMergeSelectedAction"); QVERIFY(merge->isEnabled()); merge->trigger();
        QCOMPARE(workspace.sessionCount(), 1); QCOMPARE(tabs->count(), 2); QCOMPARE(workspace.activePaneCount(), count);
        auto *group = stack->currentWidget();
        QTRY_VERIFY(original.first()->isVisible()); QTest::qWait(40);
        const auto rect = [group](QWidget *pane) { return QRect(pane->mapTo(group, QPoint{}), pane->size()); };
        QVERIFY(rect(original[0]).right() < rect(original[1]).left());
        QCOMPARE(rect(original[0]).top(), rect(original[1]).top());
        if (count >= 3) {
            QVERIFY(rect(original[2]).top() > rect(original[0]).bottom());
            if (count == 3) QVERIFY(original[2]->width() > original[0]->width() * 1.8);
        }
        for (int i = 0; i < count; ++i) {
            QCOMPARE(original[i]->property("terminalGroupPage").value<QWidget *>(), group);
            QVERIFY(original[i]->property("showSplitBorders").toBool());
            QVERIFY(original[i]->findChild<QWidget *>("fileWorkspacePane")->isHidden());
            QVERIFY(original[i]->findChild<SshSession *>()->isConnected());
            const auto buffer = original[i]->findChild<TerminalPanel *>()->findChild<TerminalView *>()->plainText();
            QVERIFY2(QString(buffer).remove('\n').contains(QStringLiteral("merge-buffer-%1").arg(i)), qPrintable(buffer));
            QCOMPARE(connectionChanges[i]->count(), 0);
        }
        QCOMPARE(repository.loadTerminalState().serverIds.size(), count);
        QCOMPARE(original.first()->findChild<AgentPanel *>(), agent);
        QCOMPARE(text->toPlainText(), draft); QVERIFY(text->document()->isModified());
        QCOMPARE(closed.count(), 0); QCOMPARE(credentials.loadCalls, 0);
        QVERIFY(workspace.activateExisting(profiles.first().id));
        workspace.openOrActivate(profiles.last(), true); QCOMPARE(workspace.sessionCount(), 1);
        for (int mode : {1, 2, 0}) { workspace.arrangeActivePanes(mode); QCoreApplication::processEvents(); QCOMPARE(text->toPlainText(), draft); }
        auto *root = qobject_cast<QSplitter *>(group->layout()->itemAt(0)->widget()); QVERIFY(root);
        const auto oldSizes = root->sizes();
        auto *handle = root->handle(1);
        const auto move = root->orientation() == Qt::Horizontal ? QPoint(40, 0) : QPoint(0, 40);
        QTest::mousePress(handle, Qt::LeftButton, Qt::NoModifier, handle->rect().center());
        QTest::mouseMove(handle, handle->rect().center() + move);
        QTest::mouseRelease(handle, Qt::LeftButton, Qt::NoModifier, handle->rect().center() + move);
        QTRY_VERIFY(root->sizes() != oldSizes);
        const auto capture = qEnvironmentVariable("NOXSHELL_MERGE_SCREENSHOT_DIR");
        if (!capture.isEmpty()) {
            QDir().mkpath(capture);
            QVERIFY(workspace.grab().save(QDir(capture).filePath(QStringLiteral("merge-%1-%2.png").arg(count).arg(dark ? "dark" : "light"))));
        }
        original.first()->findChild<QToolButton *>("fileWorkspaceToggleButton")->click();
        QVERIFY(!original.first()->findChild<QWidget *>("fileWorkspacePane")->isHidden());
        for (auto *pane : original.mid(1)) QVERIFY(pane->findChild<QWidget *>("fileWorkspacePane")->isHidden());
        QVERIFY(workspace.activateExisting(profiles.last().id));
        workspace.unmergeActiveSession(); QCoreApplication::processEvents();
        QCOMPARE(workspace.sessionCount(), count); QCOMPARE(tabs->count(), count + 1); QCOMPARE(workspace.activePaneCount(), 1);
        QCOMPARE(stack->currentWidget()->property("activeTerminalPane").value<QWidget *>(), original.last());
        for (auto *pane : original) QVERIFY(!pane->property("showSplitBorders").toBool());
        for (int i = 0; i < count; ++i) { QVERIFY(original[i]->findChild<SshSession *>()->isConnected()); QCOMPARE(connectionChanges[i]->count(), 0); }
        QCOMPARE(text->toPlainText(), draft); QCOMPARE(closed.count(), 0);
        auto changed = profiles.first(); changed.host = "new.example.invalid"; workspace.updateServer(changed);
        QVERIFY(!original.first()->property("serverConfigurationCurrent").toBool());
        for (auto *pane : original.mid(1)) QVERIFY(pane->property("serverConfigurationCurrent").toBool());
        const int firstIndex = stack->indexOf(original.first()->property("terminalGroupPage").value<QWidget *>());
        const int lastIndex = stack->indexOf(original.last()->property("terminalGroupPage").value<QWidget *>());
        workspace.selectSessionTab(firstIndex); workspace.selectSessionTab(lastIndex, 1); workspace.mergeSelectedSessions();
        workspace.closeServer(profiles.last().id); // close only this host, never its merged sibling
        QCOMPARE(closed.count(), 1); QVERIFY(workspace.hasConnectedSession(profiles.first().id));
        QCOMPARE(text->toPlainText(), draft);
    }

    void mergeSelectionExcludesSettingsAndCapsPaneCount()
    {
        using namespace noxshell; using namespace noxshell::ui;
        SettingsGuard guard; AppSettings::instance()->setValue("general/openTerminal", false);
        TerminalWorkspace workspace(nullptr, nullptr);
        for (int i = 0; i < 9; ++i) {
            ServerProfile p; p.id = QString::number(i); p.name = p.id; p.connectionMode = ConnectionMode::Demo;
            workspace.openOrActivate(p, false);
        }
        workspace.showSettings(new QWidget);
        workspace.selectSessionTab(0); workspace.selectSessionTab(9, 2);
        // Selecting settings clears multi-selection; range across it only includes session pages.
        QVERIFY(workspace.sessionTabs()->property("multiSelectedTabs").toList().isEmpty());
        workspace.selectSessionTab(0); workspace.selectSessionTab(8, 2); workspace.mergeSelectedSessions();
        QCOMPARE(workspace.sessionCount(), 9); QCOMPARE(workspace.activePaneCount(), 1);
        workspace.selectSessionTab(0); workspace.selectSessionTab(7, 2); workspace.mergeSelectedSessions();
        QCOMPARE(workspace.sessionCount(), 2); QCOMPARE(workspace.activePaneCount(), 8);
        workspace.splitActivePane(Qt::Horizontal); QCOMPARE(workspace.activePaneCount(), 8);
    }

    void tcpLatencyProbeIsSingleFlightAndCancelsSafely()
    {
        using noxshell::TcpLatencyProbe;
        QTcpServer listener, stalledProxy;
        if (!listener.listen(QHostAddress::LocalHost, 0))
            QSKIP(qPrintable(QStringLiteral("Loopback TCP unavailable: ") + listener.errorString()));
        if (!stalledProxy.listen(QHostAddress::LocalHost, 0))
            QSKIP(qPrintable(QStringLiteral("Loopback TCP unavailable: ") + stalledProxy.errorString()));
        TcpLatencyProbe probe;
        QSignalSpy starts(&probe, &TcpLatencyProbe::probeStarted);
        const QNetworkProxy direct(QNetworkProxy::NoProxy);
        probe.setTarget("127.0.0.1", listener.serverPort(), direct);
        probe.setActive(true);
        QCOMPARE(starts.count(), 1);
        for (int index = 0; index < 20; ++index) {
            probe.setTarget("127.0.0.1", listener.serverPort(), direct);
            probe.setActive(true);
        }
        QCOMPARE(starts.count(), 1);
        QTRY_VERIFY_WITH_TIMEOUT(!probe.isRunning(), 2000);
        QVERIFY(QRegularExpression("^\\d+ms$").match(probe.text()).hasMatch());
        probe.setActive(false);
        QVERIFY(!probe.isRunning());

        // A local proxy that accepts TCP but never answers SOCKS negotiation.
        const QNetworkProxy proxy(QNetworkProxy::Socks5Proxy, "127.0.0.1", stalledProxy.serverPort());
        probe.setTarget("127.0.0.1", listener.serverPort(), proxy);
        probe.setActive(true);
        QTRY_VERIFY_WITH_TIMEOUT(stalledProxy.hasPendingConnections(), 2000);
        QVERIFY(probe.isRunning());
        probe.setActive(false);
        QVERIFY(!probe.isRunning());
        probe.setTarget("127.0.0.1", listener.serverPort(), direct);
        probe.setActive(true);
        QTRY_VERIFY_WITH_TIMEOUT(!probe.isRunning(), 2000);
        QVERIFY(QRegularExpression("^\\d+ms$").match(probe.text()).hasMatch());
        const auto successful = probe.text();
        QTest::qWait(30);
        QCOMPARE(probe.text(), successful); // Cancelled proxy errors cannot overwrite it.
        probe.setActive(false);

        probe.setTarget("127.0.0.1", listener.serverPort(), proxy);
        probe.setActive(true);
        QTRY_VERIFY_WITH_TIMEOUT(!probe.isRunning(), 5000);
        QCOMPARE(probe.text(), QStringLiteral("—"));
        QCOMPARE(starts.count(), 4);
        probe.setActive(false);
    }

    void latencyBelongsToTopLevelTabsAndOnlyAppearsInInfo_data()
    {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }

    void latencyBelongsToTopLevelTabsAndOnlyAppearsInInfo()
    {
        using namespace noxshell;
        using namespace noxshell::ui;
        QFETCH(bool, dark);
        const auto executable = qEnvironmentVariable("NOXSHELL_AUTH_TEST_SERVER");
        if (executable.isEmpty()) QSKIP("Requires the loopback-only synthetic SSH fixture");
        // The existing auth fixture accepts exactly one SSH client. Give
        // each test session its own listener rather than changing that fixture.
        QProcess server, siblingServer, otherServer;
        const auto cleanup = qScopeGuard([&] {
            for (auto *fixture : {&server, &siblingServer, &otherServer})
                if (fixture->state() != QProcess::NotRunning) { fixture->kill(); fixture->waitForFinished(2000); }
        });
        const auto launch = [&](QProcess &fixture) {
            fixture.start(executable, {});
            if (!fixture.waitForStarted(3000)) return QJsonObject{};
            if (!fixture.canReadLine() && !fixture.waitForReadyRead(5000)) return QJsonObject{};
            return QJsonDocument::fromJson(fixture.readLine()).object();
        };
        const auto endpoint = launch(server);
        const auto siblingEndpoint = launch(siblingServer);
        const auto otherEndpoint = launch(otherServer);
        QVERIFY(endpoint.value("port").toInt() > 0);
        QVERIFY(siblingEndpoint.value("port").toInt() > 0);
        QVERIFY(otherEndpoint.value("port").toInt() > 0);
        SettingsGuard settings;
        AppSettings::instance()->setValue("general/openTerminal", false);
        AppSettings::instance()->setValue("general/serverStatus", false);
        AppSettings::instance()->setValue("general/showLatency", true);
        AppSettings::instance()->setValue("proxy/mode", "none");
        AppSettings::instance()->setValue("ui/themeMode", dark ? "dark" : "light");
        QTemporaryDir directory; MemoryCredentialStore credentials;
        MainWindow window(directory.filePath("tab-latency.sqlite"), nullptr, &credentials);
        window.resize(1440, 850); window.show();
        auto *workspace = window.findChild<TerminalWorkspace *>();
        workspace->setFileWorkspaceVisible(false);
        auto *stack = workspace->findChild<QStackedWidget *>("terminalSessionStack");
        auto *label = window.findChild<QLabel *>("serverLatency");
        auto *rail = window.findChild<QWidget *>("monitorRail");
        QVERIFY(label && rail);
        ServerProfile profile;
        profile.id = profile.name = "latency-a";
        profile.host = "127.0.0.1";
        profile.port = quint16(endpoint.value("port").toInt());
        profile.user = "fixture-user";
        profile.credentialRef = "latency-fixture-secret";
        credentials.secrets.insert(profile.credentialRef, {QStringLiteral("noxshell-integration-test-only"), {}});
        profile.expectedFingerprint = endpoint.value("fingerprint").toString();
        profile.connectionMode = ConnectionMode::Ssh;
        workspace->openOrActivate(profile, true);
        auto *a = stack->currentWidget();
        auto *first = a->property("activeTerminalPane").value<QWidget *>();
        QTRY_VERIFY_WITH_TIMEOUT(first->findChild<SshSession *>()->isConnected(), 8000);
        auto *probeA = a->findChild<TcpLatencyProbe *>(QString{}, Qt::FindDirectChildrenOnly);
        QVERIFY(probeA);
        QTRY_VERIFY_WITH_TIMEOUT(probeA->text().endsWith("ms"), 2000);
        rail->show();
        QVERIFY(label->isVisible());
        QCOMPARE(label->text(), probeA->text());
        QCOMPARE(window.findChildren<QLabel *>("serverLatency").size(), 1);
        QSignalSpy startsA(probeA, &TcpLatencyProbe::probeStarted);
        auto siblingProfile = profile;
        siblingProfile.port = quint16(siblingEndpoint.value("port").toInt());
        siblingProfile.expectedFingerprint = siblingEndpoint.value("fingerprint").toString();
        first->setProperty("nextConnectionProfile", QVariant::fromValue(siblingProfile));
        workspace->splitActivePane(Qt::Horizontal);
        auto *second = a->property("activeTerminalPane").value<QWidget *>();
        QTRY_VERIFY_WITH_TIMEOUT(second->findChild<SshSession *>()->isConnected(), 8000);
        const int credentialReads = credentials.loadCalls;
        for (auto *pane : {first, second, first, second}) {
            QTest::mouseClick(pane->findChild<TerminalView *>(), Qt::LeftButton);
            QVERIFY(!pane->findChild<QLabel *>("terminalLatency"));
            QVERIFY(pane->findChildren<TcpLatencyProbe *>().isEmpty());
            QVERIFY(pane->findChildren<QTcpSocket *>().isEmpty());
        }
        QCOMPARE(a->findChildren<TcpLatencyProbe *>().size(), 1);
        QCOMPARE(startsA.count(), 0);
        QCOMPARE(credentials.loadCalls, credentialReads);
        const auto identity = label->parentWidget();
        auto *address = window.findChild<QLabel *>("serverAddress");
        auto *badge = window.findChild<QLabel *>("onlineBadge");
        const auto originalAddress = address->text(), originalLatency = label->text();
        const int originalWidth = rail->width();
        address->setText("255.255.255.255");
        label->setText("3999ms");
        for (const int width : {236, 252, 360}) {
            rail->setFixedWidth(width);
            QCoreApplication::processEvents();
            QCOMPARE(rail->width(), width);
            QVERIFY(identity->rect().contains(label->geometry()));
            QVERIFY(identity->rect().contains(badge->geometry()));
            QVERIFY(label->geometry().right() < badge->geometry().left());
            QVERIFY2(address->fontMetrics().horizontalAdvance(address->text()) <= address->width(),
                qPrintable(QString("rail %1: address needs %2, has %3").arg(width)
                    .arg(address->fontMetrics().horizontalAdvance(address->text())).arg(address->width())));
            QVERIFY(label->fontMetrics().horizontalAdvance(label->text()) <= label->width());
        }
        rail->setFixedWidth(originalWidth);
        address->setText(originalAddress); label->setText(originalLatency);
        QCoreApplication::processEvents();
        const auto capture = qEnvironmentVariable("NOXSHELL_LATENCY_SCREENSHOT_DIR");
        if (!capture.isEmpty()) {
            QDir().mkpath(capture);
            QVERIFY(window.grab().save(QDir(capture).filePath(dark ? "latency-dark.png" : "latency-light.png")));
        }
        auto other = profile; other.id = other.name = "latency-b";
        other.port = quint16(otherEndpoint.value("port").toInt());
        other.expectedFingerprint = otherEndpoint.value("fingerprint").toString();
        workspace->openOrActivate(other, true);
        auto *b = stack->currentWidget();
        QTRY_VERIFY_WITH_TIMEOUT(b->findChild<SshSession *>()->isConnected(), 8000);
        QPointer<TcpLatencyProbe> probeB = b->findChild<TcpLatencyProbe *>(QString{}, Qt::FindDirectChildrenOnly);
        QVERIFY(probeB);
        QTRY_VERIFY_WITH_TIMEOUT(probeB->text().endsWith("ms"), 2000);
        QVERIFY(!probeA->isActive());
        QVERIFY(probeB->isActive());
        QCOMPARE(label->text(), probeB->text());
        workspace->selectSessionTab(0);
        QVERIFY(probeA->isActive()); QVERIFY(!probeB->isActive());
        QCOMPARE(startsA.count(), 1);
        AppSettings::instance()->setValue("general/showLatency", false);
        QVERIFY(!probeA->isActive()); QVERIFY(label->isHidden());
        AppSettings::instance()->setValue("general/showLatency", true);
        QVERIFY(probeA->isActive()); QCOMPARE(startsA.count(), 2);
        workspace->showServerManager();
        QVERIFY(!probeA->isActive()); QVERIFY(label->isHidden());
        workspace->selectSessionTab(0);
        QVERIFY(probeA->isActive()); QCOMPARE(startsA.count(), 3);
        workspace->selectSessionTab(1, 1);
        workspace->mergeSelectedSessions();
        QCOMPARE(workspace->sessionCount(), 1);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(probeB.isNull());
        QCOMPARE(workspace->findChildren<TcpLatencyProbe *>().size(), 1);
        QPointer<TcpLatencyProbe> closing = probeA;
        QCOMPARE(answerClose([&] { workspace->sessionTabs()->tabCloseRequested(0); }), 1);
        QVERIFY(!closing->isActive());
        QVERIFY(label->isHidden());
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(closing.isNull());
        QVERIFY(workspace->findChildren<TcpLatencyProbe *>().isEmpty());
    }

    void monitoringBelongsToTheTopLevelTab_data()
    {
        QTest::addColumn<bool>("dark");QTest::newRow("light")<<false;QTest::newRow("dark")<<true;
    }

    void monitoringBelongsToTheTopLevelTab()
    {
        QFETCH(bool,dark);
        using namespace noxshell;using namespace noxshell::ui;
        SettingsGuard guard;
        AppSettings::instance()->setValue("general/openTerminal",false);
        AppSettings::instance()->setValue("general/serverStatus",false); // No timer-driven samples in this fixture.
        AppSettings::instance()->setValue("ui/themeMode",dark?"dark":"light");
        QTemporaryDir directory;MemoryCredentialStore credentials;
        MainWindow window(directory.filePath("tab-monitor.sqlite"),nullptr,&credentials);
        window.resize(1500,950);window.show();applyApplicationTheme(dark?ThemeMode::Dark:ThemeMode::Light);
        auto *workspace=window.findChild<TerminalWorkspace *>();
        auto *stack=workspace->findChild<QStackedWidget *>("terminalSessionStack");
        auto *detail=window.findChild<SystemDetailPanel *>();
        auto *combo=detail->findChild<QComboBox *>("networkInterfaceCombo");
        auto *tabs=detail->findChild<QTabBar *>("processMetricTabs");
        auto *chart=static_cast<NetworkRateChart *>(detail->findChild<QWidget *>("networkRateChart"));
        ServerProfile profile;profile.id="tab-monitor-a";profile.name="演示 A";profile.host="192.0.2.10";
        profile.user="root";profile.connectionMode=ConnectionMode::Demo;
        workspace->openOrActivate(profile,true);
        auto *group=stack->currentWidget();auto *first=group->property("activeTerminalPane").value<QWidget *>();
        auto *source=first->findChild<SshSession *>();QTRY_VERIFY(source->isConnected());
        window.findChild<QWidget *>("monitorRail")->show();
        MetricSample sample;sample.cpuReady=true;sample.cpuPercent=12.5;sample.cpuCoreCount=2;
        sample.uptimeSeconds=12345;sample.memoryPercent=25;
        sample.memoryUsedBytes=1ULL<<30;sample.memoryTotalBytes=4ULL<<30;
        sample.processes={{42,"root",12.5,2.0,1024,"worker"}};
        sample.disks={{"ext4","/",40ULL<<30,10ULL<<30,30ULL<<30,25}};
        for(int i=0;i<=60;++i){
            sample.capturedAt=QDateTime::fromMSecsSinceEpoch(100000+i*1000);
            sample.networkRates={{"eth0",5500.0+(i%7)*70,5200.0+(i%5)*80},{"lo",0,0}};
            source->metricSampleReceived(sample);
        }
        combo->setCurrentIndex(combo->findData("eth0"));tabs->setCurrentIndex(1);
        QCOMPARE(chart->rates().size(),61);const auto firstStamp=chart->rates().first().timestampMs;
        const auto lastStamp=chart->rates().last().timestampMs;
        const auto upload=chart->rates().last().upload;
        QSignalSpy connections(source,&SshSession::connectionChanged);
        QSignalSpy firstRequests(source,&SshSession::collectMetricsRequested);
        workspace->splitActivePane(Qt::Horizontal);
        auto *second=group->property("activeTerminalPane").value<QWidget *>();
        auto *other=second->findChild<SshSession *>();QTRY_VERIFY(other->isConnected());
        QSignalSpy secondRequests(other,&SshSession::collectMetricsRequested);
        for(auto *pane:{first,second,first,second}){
            QTest::mouseClick(pane->findChild<TerminalPanel *>()->findChild<TerminalView *>(),Qt::LeftButton);
            QCOMPARE(group->property("activeTerminalPane").value<QWidget *>(),pane);
            QCOMPARE(group->property("monitorTerminalPane").value<QWidget *>(),first);
            QCOMPARE(chart->rates().size(),61);QCOMPARE(chart->rates().first().timestampMs,firstStamp);
            QCOMPARE(chart->rates().last().timestampMs,lastStamp);
            QCOMPARE(combo->currentData().toString(),QString("eth0"));QCOMPARE(tabs->currentIndex(),1);
        }
        auto unrelated=sample;unrelated.networkRates={{"wrong-interface",99999,99999}};
        other->metricSampleReceived(unrelated);
        QCOMPARE(chart->rates().last().upload,upload);QVERIFY(combo->findData("wrong-interface")<0);
        sample.capturedAt=sample.capturedAt.addSecs(1);source->metricSampleReceived(sample);
        const int aCount=chart->rates().size();const auto aLast=chart->rates().last().timestampMs;
        const auto capture=qEnvironmentVariable("NOXSHELL_TAB_MONITOR_SCREENSHOT_DIR");
        if(!capture.isEmpty()){
            QDir().mkpath(capture);QTest::qWait(120);
            const auto file=QDir(capture).filePath(QStringLiteral("tab-monitor-%1.png").arg(dark?"dark":"light"));
#ifdef Q_OS_MACOS
            if(QApplication::platformName()=="cocoa")QVERIFY(nativeProbeCaptureWindow(&window,file));
            else
#endif
                QVERIFY(window.grab().save(file));
        }
        auto b=profile;b.id="tab-monitor-b";b.host="192.0.2.20";b.name="演示 B";
        workspace->openOrActivate(b,true);
        QPointer<QWidget> bPage=stack->currentWidget();
        auto *bPane=bPage->property("activeTerminalPane").value<QWidget *>();
        auto *bSource=bPane->findChild<SshSession *>();
        QTRY_VERIFY(bSource->isConnected());
        auto bSample=sample;bSample.capturedAt=QDateTime::fromMSecsSinceEpoch(300000);
        bSample.networkRates={{"ens3",400,800},{"lo",10,20}};bSource->metricSampleReceived(bSample);
        combo->setCurrentIndex(combo->findData("lo"));tabs->setCurrentIndex(2);
        workspace->selectSessionTab(0);
        QCOMPARE(chart->rates().size(),aCount);QCOMPARE(chart->rates().last().timestampMs,aLast);
        QCOMPARE(combo->currentData().toString(),QString("eth0"));QCOMPARE(tabs->currentIndex(),1);
        workspace->selectSessionTab(1);
        QCOMPARE(chart->rates().size(),1);QCOMPARE(chart->rates().last().timestampMs,qint64(300000));
        QCOMPARE(combo->currentData().toString(),QString("lo"));QCOMPARE(tabs->currentIndex(),2);
        workspace->selectSessionTab(0);
        // Close the pinned pane while its sibling is focused: hand over once
        // to the same host without throwing away the tab's chart or filters.
        {CloseDialogResponder responder;
            first->findChild<QToolButton *>("terminalPaneCloseButton")->click();}
        QCOMPARE(group->property("monitorTerminalPane").value<QWidget *>(),second);
        QCOMPARE(chart->rates().size(),aCount);QCOMPARE(chart->rates().last().timestampMs,aLast);
        QCOMPARE(combo->currentData().toString(),QString("eth0"));
        sample.capturedAt=sample.capturedAt.addSecs(1);other->metricSampleReceived(sample);
        QCOMPARE(chart->rates().last().timestampMs,sample.capturedAt.toMSecsSinceEpoch());
        // Mixed-host merge keeps the destination tab's monitor. Destroying the
        // old source tab must release its cached view without stale callbacks.
        workspace->selectSessionTab(0);workspace->selectSessionTab(1,1);workspace->mergeSelectedSessions();
        QTRY_VERIFY(bPage.isNull());
        QCOMPARE(group->property("monitorTerminalPane").value<QWidget *>(),second);
        QTest::mouseClick(bPane->findChild<TerminalPanel *>()->findChild<TerminalView *>(),Qt::LeftButton);
        QCOMPARE(group->property("activeTerminalPane").value<QWidget *>(),bPane);
        QCOMPARE(group->property("monitorTerminalPane").value<QWidget *>(),second);
        QCOMPARE(window.findChild<QLabel *>("serverAddress")->text(),profile.host);
        QCOMPARE(chart->rates().last().timestampMs,sample.capturedAt.toMSecsSinceEpoch());
        QCOMPARE(firstRequests.count(),0);QCOMPARE(secondRequests.count(),0);
        QCOMPARE(credentials.loadCalls,0);
    }

    void finalSessionCloseHidesAndClearsMonitor_data()
    {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }

    void finalSessionCloseHidesAndClearsMonitor()
    {
        using namespace noxshell;
        using namespace noxshell::ui;
        QFETCH(bool, dark);
        SettingsGuard guard;
        AppSettings::instance()->setValue("general/openTerminal", false);
        AppSettings::instance()->setValue("general/serverStatus", false);
        AppSettings::instance()->setValue("ui/themeMode", dark ? "dark" : "light");
        QTemporaryDir directory;
        MemoryCredentialStore credentials;
        MainWindow window(directory.filePath("close-monitor.sqlite"), nullptr, &credentials);
        window.resize(1100, 800);
        window.show();
        auto *workspace = window.findChild<TerminalWorkspace *>();
        auto *rail = window.findChild<QWidget *>("monitorRail");
        auto *address = window.findChild<QLabel *>("serverAddress");
        auto *panel = window.findChild<SystemDetailPanel *>();
        auto *chart = static_cast<NetworkRateChart *>(panel->findChild<QWidget *>("networkRateChart"));
        ServerProfile profile;
        profile.id = "close-monitor-a";
        profile.name = "演示 A";
        profile.host = "192.0.2.10";
        profile.user = "root";
        profile.connectionMode = ConnectionMode::Demo;
        workspace->openOrActivate(profile, true);
        auto *source = workspace->findChild<SshSession *>();
        QVERIFY(source);
        QTRY_VERIFY(source->isConnected());
        rail->show();
        MetricSample sample;
        sample.capturedAt = QDateTime::fromMSecsSinceEpoch(100000);
        sample.cpuReady = true;
        sample.cpuPercent = 25;
        sample.networkRates = {{"eth0", 1000, 2000}};
        source->metricSampleReceived(sample);
        QCOMPARE(chart->rates().size(), 1);
        QCOMPARE(address->text(), profile.host);
        {
            CloseDialogResponder cancel(QMessageBox::Cancel);
            workspace->sessionTabs()->tabCloseRequested(0);
            QCOMPARE(cancel.count, 1);
        }
        QCOMPARE(workspace->sessionCount(), 1);
        QVERIFY(rail->isVisible());
        QCOMPARE(chart->rates().size(), 1);
        auto other = profile;
        other.id = "close-monitor-b";
        other.host = "192.0.2.20";
        workspace->openOrActivate(other, false);
        QCOMPARE(workspace->sessionCount(), 2);
        QCOMPARE(answerClose([&] { workspace->sessionTabs()->tabCloseRequested(1); }), 0);
        QCOMPARE(workspace->sessionCount(), 1);
        QVERIFY(rail->isVisible());
        QCOMPARE(address->text(), profile.host);
        QCOMPARE(chart->rates().size(), 1);
        QCOMPARE(answerClose([&] { workspace->sessionTabs()->tabCloseRequested(0); }), 1);
        QCOMPARE(workspace->sessionCount(), 0);
        QVERIFY(workspace->isHomePageVisible());
        QVERIFY(rail->isHidden());
        QVERIFY(address->text().isEmpty());
        QVERIFY(address->toolTip().isEmpty());
        QVERIFY(chart->rates().isEmpty());
        QVERIFY(panel->viewState().networkHistory.isEmpty());
        for (auto *row : rail->findChildren<MetricCard *>("metricRow")) {
            QCOMPARE(row->findChild<QLabel *>("metricValue")->text(), QString("--"));
            QCOMPARE(row->findChild<QProgressBar *>("metricProgress")->value(), 0);
        }
        // The deleted-later source can still send queued results during close.
        source->metricSampleReceived(sample);
        QVERIFY(chart->rates().isEmpty());
        QVERIFY(address->text().isEmpty());
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        workspace->openOrActivate(other, false);
        QCOMPARE(address->text(), other.host);
        QVERIFY(chart->rates().isEmpty());
        rail->show();
        QVERIFY(rail->isVisible());
        QCOMPARE(credentials.loadCalls, 0);
    }

    void splitWorkspaceTracksFocusedPaneAndFiles()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        MemoryCredentialStore credentials;
        noxshell::ui::MainWindow window(directory.filePath(QStringLiteral("split.sqlite")), nullptr, &credentials);
        window.resize(1440, 1000);
        window.show();
        QTest::qWait(50);
        auto *workspace = window.findChild<noxshell::ui::TerminalWorkspace *>();
        auto *tabs = window.findChild<QTabBar *>(QStringLiteral("terminalSessionTabs"));
        auto *stack = window.findChild<QStackedWidget *>(QStringLiteral("terminalSessionStack"));
        QVERIFY(workspace && tabs && stack);
        QVERIFY(!window.findChild<QWidget *>(QStringLiteral("fileWorkspacePane")));
        if (QApplication::platformName() != QStringLiteral("cocoa")) {
            auto *titlebar = window.findChild<QWidget *>(QStringLiteral("titlebarTabsHost"));
            QVERIFY(titlebar && titlebar->isAncestorOf(tabs));
            QVERIFY(!workspace->isAncestorOf(tabs));
        }
        noxshell::ServerProfile profile;
        profile.id = QStringLiteral("split-demo");
        profile.name = QStringLiteral("北京");
        profile.host = QStringLiteral("10.0.0.20");
        profile.user = QStringLiteral("root");
        profile.connectionMode = noxshell::ConnectionMode::Demo;
        workspace->openOrActivate(profile, true);
        auto *group = stack->currentWidget();
        auto *first = group->property("activeTerminalPane").value<QWidget *>();
        QVERIFY(first);
        auto *firstSession = first->findChild<noxshell::SshSession *>();
        auto *firstTerminal = first->findChild<noxshell::ui::TerminalView *>();
        auto *firstFiles = first->findChild<noxshell::ui::FilePanel *>();
        auto *firstDrawer = first->findChild<QWidget *>(QStringLiteral("fileWorkspacePane"));
        auto *firstSplit = first->findChild<QSplitter *>(QStringLiteral("terminalFileSplitter"));
        QVERIFY(firstFiles && firstDrawer && firstSplit);
        QTRY_VERIFY_WITH_TIMEOUT(firstSession->isConnected(), 1000);
        QTRY_VERIFY_WITH_TIMEOUT(firstDrawer->isVisible(), 1000);
        QTRY_COMPARE_WITH_TIMEOUT(firstFiles->currentPath(), QStringLiteral("/var/www/app"), 1000);
        firstTerminal->feedText(QStringLiteral("first-pane-buffer\r\n"));
        first->findChild<QAction *>(QStringLiteral("terminalSplitVerticalAction"))->trigger();
        QCOMPARE(workspace->sessionCount(), 1);
        QCOMPARE(workspace->activePaneCount(), 2);
        QVERIFY(firstDrawer->isHidden());
        auto *second = group->property("activeTerminalPane").value<QWidget *>();
        QVERIFY(second && second != first);
        auto *secondSession = second->findChild<noxshell::SshSession *>();
        auto *secondTerminal = second->findChild<noxshell::ui::TerminalView *>();
        auto *secondFiles = second->findChild<noxshell::ui::FilePanel *>();
        auto *secondDrawer = second->findChild<QWidget *>(QStringLiteral("fileWorkspacePane"));
        QVERIFY(secondFiles && secondDrawer && secondFiles != firstFiles);
        QVERIFY(secondSession != firstSession);
        QVERIFY(secondDrawer->isHidden());
        QTRY_VERIFY_WITH_TIMEOUT(secondSession->isConnected(), 1000);
        QTRY_COMPARE_WITH_TIMEOUT(secondFiles->currentPath(), QStringLiteral("/var/www/app"), 1000);
        QCOMPARE(window.findChildren<noxshell::ui::FilePanel *>().size(), 2);
        QVERIFY(firstFiles->findChild<noxshell::ui::TransferQueuePanel *>()
            != secondFiles->findChild<noxshell::ui::TransferQueuePanel *>());
        auto toggleFiles = [](QWidget *pane) {
            pane->findChild<QToolButton *>(QStringLiteral("fileWorkspaceToggleButton"))->click();
        };
        toggleFiles(first);
        QVERIFY(firstDrawer->isVisible());
        QVERIFY(secondDrawer->isHidden());
        toggleFiles(second);
        QVERIFY(firstDrawer->isVisible() && secondDrawer->isVisible());
        QTest::qWait(50);
        const auto firstFileRect = QRect(firstFiles->mapTo(group, QPoint{}), firstFiles->size());
        const auto secondFileRect = QRect(secondFiles->mapTo(group, QPoint{}), secondFiles->size());
        QVERIFY(firstFileRect.right() < secondFileRect.left());
        QVERIFY(firstFiles->mapTo(first, QPoint{}).y() > firstTerminal->mapTo(first, QPoint{}).y());
        QVERIFY(secondFiles->mapTo(second, QPoint{}).y() > secondTerminal->mapTo(second, QPoint{}).y());
        // Both drawers stay visible while their independent directory histories change.
        auto *firstPath = firstFiles->findChild<QLineEdit *>(QStringLiteral("remotePathEdit"));
        auto *secondPath = secondFiles->findChild<QLineEdit *>(QStringLiteral("remotePathEdit"));
        QVERIFY(firstPath && secondPath);
        firstPath->setText(QStringLiteral("/var"));
        QTest::keyClick(firstPath, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(firstFiles->currentPath(), QStringLiteral("/var"), 1000);
        secondPath->setText(QStringLiteral("/etc"));
        QTest::keyClick(secondPath, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(secondFiles->currentPath(), QStringLiteral("/etc"), 1000);
        QCOMPARE(firstFiles->currentPath(), QStringLiteral("/var"));
        QSignalSpy active(workspace, &noxshell::ui::TerminalWorkspace::activeSessionChanged);
        QTest::mouseClick(firstPath, Qt::LeftButton);
        QCOMPARE(group->property("activeTerminalPane").value<QWidget *>(), first);
        QCOMPARE(activeFilePanel(&window), firstFiles);
        QVERIFY(!active.isEmpty());
        QCOMPARE(active.last().at(1).value<noxshell::SshSession *>(), firstSession);
        QTest::mouseClick(secondPath, Qt::LeftButton);
        QCOMPARE(activeFilePanel(&window), secondFiles);
        QVERIFY(firstDrawer->isVisible() && secondDrawer->isVisible());
        first->findChild<noxshell::ui::TerminalPanel *>()->commandSubmitted(QStringLiteral("cd /tmp"));
        QTRY_COMPARE_WITH_TIMEOUT(firstFiles->currentPath(), QStringLiteral("/tmp"), 1000);
        QCOMPARE(secondFiles->currentPath(), QStringLiteral("/etc"));
        QCOMPARE(activeFilePanel(&window), secondFiles);
        secondFiles->findChild<QToolButton *>(QStringLiteral("fileBackButton"))->click();
        QTRY_COMPARE_WITH_TIMEOUT(secondFiles->currentPath(), QStringLiteral("/var/www/app"), 1000);
        QCOMPARE(firstFiles->currentPath(), QStringLiteral("/tmp"));
        firstSplit->setSizes({480, 300});
        const auto savedSizes = firstSplit->sizes();
        toggleFiles(first);
        QVERIFY(firstDrawer->isHidden() && secondDrawer->isVisible());
        toggleFiles(first);
        QTRY_VERIFY(firstDrawer->isVisible() && secondDrawer->isVisible());
        QTRY_VERIFY(qAbs(firstSplit->sizes().at(0) - savedSizes.at(0)) <= 2);
        auto *firstLoading = firstFiles->findChild<QWidget *>(QStringLiteral("fileLoadingOverlay"));
        auto *secondLoading = secondFiles->findChild<QWidget *>(QStringLiteral("fileLoadingOverlay"));
        QVERIFY(firstLoading && secondLoading);
        QTRY_VERIFY_WITH_TIMEOUT(!firstLoading->isVisible() && !secondLoading->isVisible(), 2000);
        QVERIFY(secondFiles->findChild<QTreeWidget *>(QStringLiteral("remoteFileTree"))->topLevelItemCount() > 0);
        // Cocoa's cached native window image needs a paint cycle after the
        // asynchronous directory replies remove their loading overlays.
        QTest::qWait(120);
        const auto captureDir = qEnvironmentVariable("NOXSHELL_SPLIT_SCREENSHOT_DIR");
        if (!captureDir.isEmpty()) {
#ifdef Q_OS_MACOS
            if (QApplication::platformName() == QStringLiteral("cocoa"))
                QVERIFY(nativeProbeCaptureWindow(&window, QDir(captureDir).filePath(QStringLiteral("pane-files-native.png"))));
            else
#endif
                QVERIFY(window.grab().save(QDir(captureDir).filePath(QStringLiteral("pane-files.png"))));
        }
        QTest::mouseClick(secondTerminal, Qt::LeftButton);
        second->findChild<QAction *>(QStringLiteral("terminalSplitHorizontalAction"))->trigger();
        QCOMPARE(workspace->activePaneCount(), 3);
        QVERIFY(firstDrawer->isHidden() && secondDrawer->isHidden());
        auto *third = group->property("activeTerminalPane").value<QWidget *>();
        auto *thirdSession = third->findChild<noxshell::SshSession *>();
        auto *thirdFiles = third->findChild<noxshell::ui::FilePanel *>();
        auto *thirdDrawer = third->findChild<QWidget *>(QStringLiteral("fileWorkspacePane"));
        QVERIFY(thirdFiles && thirdDrawer && thirdFiles != secondFiles);
        QTRY_VERIFY_WITH_TIMEOUT(thirdSession->isConnected(), 1000);
        QTRY_COMPARE_WITH_TIMEOUT(thirdFiles->currentPath(), QStringLiteral("/var/www/app"), 1000);
        toggleFiles(first);
        toggleFiles(third);
        QVERIFY(firstDrawer->isVisible() && thirdDrawer->isVisible() && secondDrawer->isHidden());
        QTest::qWait(50);
        QVERIFY(second->mapTo(group, QPoint{}).y() + second->height() <= third->mapTo(group, QPoint{}).y());
        QVERIFY(thirdFiles->mapTo(group, QPoint{}).x() > firstFiles->mapTo(group, QPoint{}).x());
        QCOMPARE(firstFiles->currentPath(), QStringLiteral("/tmp"));
        auto other = profile;
        other.id = QStringLiteral("other-demo"); other.name = QStringLiteral("localhost");
        other.host = QStringLiteral("127.0.0.1");
        workspace->openOrActivate(other, true);
        QCOMPARE(workspace->activePaneCount(), 1);
        QVERIFY(activeFilePanel(&window)->isVisible());
        tabs->setCurrentIndex(0);
        QCOMPARE(workspace->activePaneCount(), 3);
        QVERIFY(firstDrawer->isVisible() && thirdDrawer->isVisible() && secondDrawer->isHidden());
        QSignalSpy closed(workspace, &noxshell::ui::TerminalWorkspace::sessionClosed);
        {
            CloseDialogResponder responder(QMessageBox::Cancel);
            third->findChild<QToolButton *>(QStringLiteral("terminalPaneCloseButton"))->click();
            QCOMPARE(responder.count, 1);
        }
        QCOMPARE(workspace->activePaneCount(), 3);
        QVERIFY(thirdSession->isConnected());
        QPointer<noxshell::ui::FilePanel> closedFiles(thirdFiles);
        {
            CloseDialogResponder responder;
            third->findChild<QToolButton *>(QStringLiteral("terminalPaneCloseButton"))->click();
            QCOMPARE(responder.count, 1);
        }
        QCOMPARE(workspace->activePaneCount(), 2);
        QCOMPARE(closed.size(), 1);
        QTRY_VERIFY(closedFiles.isNull());
        QVERIFY(firstSession->isConnected() && secondSession->isConnected());
        QVERIFY(firstDrawer->isVisible());
        QCOMPARE(firstFiles->currentPath(), QStringLiteral("/tmp"));
        QVERIFY(QString(firstTerminal->plainText()).remove(QLatin1Char('\n')).contains(QStringLiteral("first-pane-buffer")));
        {
            CloseDialogResponder responder;
            tabs->tabCloseRequested(0);
            QCOMPARE(responder.count, 1);
        }
        QCOMPARE(workspace->sessionCount(), 1);
        QCOMPARE(workspace->activePaneCount(), 1);
        QCOMPARE(closed.size(), 3);
        QTRY_COMPARE(window.findChildren<noxshell::ui::FilePanel *>().size(), 1);
        QCOMPARE(credentials.loadCalls, 0);
        QCOMPARE(credentials.saveCalls, 0);
    }

    void nativeSessionTabsLiveInTitlebar()
    {
#ifndef Q_OS_MACOS
        QSKIP("Cocoa-only titlebar");
#else
        if (QApplication::platformName() != QStringLiteral("cocoa")) QSKIP("Requires Cocoa");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        MemoryCredentialStore credentials;
        noxshell::ui::MainWindow window(directory.filePath(QStringLiteral("native-tabs.sqlite")), nullptr, &credentials);
        window.show();
        window.activateWindow();
        QTest::qWait(100);
        auto *workspace = window.findChild<noxshell::ui::TerminalWorkspace *>();
        auto *tabs = window.findChild<QTabBar *>(QStringLiteral("terminalSessionTabs"));
        QVERIFY(workspace && tabs);
        noxshell::ServerProfile profile;
        profile.id = QStringLiteral("native-tabs-first"); profile.name = QStringLiteral("localhost");
        profile.host = QStringLiteral("127.0.0.1"); profile.user = QStringLiteral("root");
        profile.connectionMode = noxshell::ConnectionMode::Demo;
        workspace->openOrActivate(profile, true);
        QTRY_VERIFY(workspace->hasConnectedSession(profile.id));
        profile.id = QStringLiteral("native-tabs-second"); profile.name = QStringLiteral("北京");
        workspace->openOrActivate(profile, false);
        QVERIFY(workspace->tabToolbar()->isHidden());
        QCOMPARE(tabs->currentIndex(), 1);
        QVERIFY(nativeProbeTitlebarClick(&window, QStringLiteral("sessionTab-0")));
        QCOMPARE(tabs->currentIndex(), 0);
        QVERIFY(nativeProbeTitlebarClick(&window, QStringLiteral("sessionTab-1")));
        QCOMPARE(tabs->currentIndex(), 1);
        QVERIFY(nativeProbeTitlebarClick(&window, QStringLiteral("sessionTab-0")));
        QVERIFY(nativeProbeTitlebarSelect(&window, 1, 1));
        QCOMPARE(tabs->property("multiSelectedTabs").toList().size(), 2);
        QVERIFY(nativeProbeTitlebarTabMenu(&window, 1, QStringLiteral("terminalMergeSelectedAction")));
        QCOMPARE(workspace->sessionCount(), 1); QCOMPARE(workspace->activePaneCount(), 2);
        QVERIFY(nativeProbeTitlebarTabMenu(&window, 0, QStringLiteral("terminalUnmergeAction")));
        QCOMPARE(workspace->sessionCount(), 2); QCOMPARE(workspace->activePaneCount(), 1);
        QCOMPARE(tabs->currentIndex(), 1);
        workspace->showServerManager();
        QVERIFY(workspace->isHomePageVisible());
        QVERIFY(nativeProbeTitlebarClick(&window, QStringLiteral("sessionTab-1")));
        QVERIFY(!workspace->isHomePageVisible());
        {
            CloseDialogResponder responder(QMessageBox::Cancel);
            QVERIFY(nativeProbeTitlebarClick(&window, QStringLiteral("sessionTabClose-0")));
            QCOMPARE(responder.count, 1);
        }
        QCOMPARE(workspace->sessionCount(), 2);
        {
            CloseDialogResponder responder;
            QVERIFY(nativeProbeTitlebarClick(&window, QStringLiteral("sessionTabClose-1")));
            QCOMPARE(responder.count, 0);
        }
        QCOMPARE(workspace->sessionCount(), 1);
        window.resize(1180, 720);
        for (int index = 0; index < 10; ++index) {
            profile.id = QStringLiteral("overflow-%1").arg(index);
            profile.name = QStringLiteral("服务器 %1").arg(index);
            workspace->openOrActivate(profile, false);
        }
        QVERIFY(nativeProbeTitlebarClick(&window, QStringLiteral("sessionTab-0")));
        QCOMPARE(tabs->currentIndex(), 0);
        QVERIFY(nativeProbeTitlebarClick(&window, QStringLiteral("sessionTab-10")));
        QCOMPARE(tabs->currentIndex(), 10);
        QCOMPARE(credentials.loadCalls, 0);
#endif
    }

    void mainWindowStartsAndCoreInteractionsWork()
    {
        SettingsGuard settingsGuard;
        noxshell::AppSettings::instance()->setValue("tabs/showUser", false);
        noxshell::AppSettings::instance()->setValue("tabs/showHost", false);
        noxshell::AppSettings::instance()->setValue("tabs/maxTitleLength", 10);
        const auto restore=QSettings().value("general/openTerminal");
        QSettings().setValue("general/openTerminal",false);
        const auto cleanupRestore=qScopeGuard([&]{if(restore.isValid())QSettings().setValue("general/openTerminal",restore);else QSettings().remove("general/openTerminal");});
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto databasePath = directory.filePath(QStringLiteral("ui-test.sqlite3"));
        {
            noxshell::ServerRepository repository(databasePath, true);
            QVERIFY(repository.initialize());
            const auto servers = repository.loadServers();
            QCOMPARE(servers.size(), 5);
            QVERIFY(repository.saveTerminalState({servers.at(0).id, servers.at(2).id}, 1));
            QVERIFY(repository.recordSuccessfulLogin(servers.at(0).id, QDateTime::currentDateTime().addSecs(-120)));
            QVERIFY(repository.recordSuccessfulLogin(servers.at(2).id, QDateTime::currentDateTime().addSecs(-30)));
        }
        MemoryCredentialStore credentials;
        noxshell::ui::MainWindow window(databasePath, nullptr, &credentials);
        window.show();
        QTest::qWait(50);
        QVERIFY(window.isVisible());

        auto *hosts = window.findChild<QTreeWidget *>(QStringLiteral("hostList"));
        QVERIFY(hosts);
        QCOMPARE(hosts->topLevelItemCount(), 2);
        QCOMPARE(hosts->topLevelItem(0)->childCount() + hosts->topLevelItem(1)->childCount(), 5);
        QVERIFY(hosts->currentItem() == nullptr); // Startup must not select a remote host.

        auto *sidebar = window.findChild<noxshell::ui::HostSidebar *>(QStringLiteral("hostSidebar"));
        auto *sidebarToggle = window.findChild<QToolButton *>(QStringLiteral("sidebarToggleButton"));
        auto *monitorToggle = window.findChild<QToolButton *>(QStringLiteral("monitorToggleButton"));
        auto *settingsButton = window.findChild<QToolButton *>(QStringLiteral("terminalSettingsButton"));
        auto *themeButton = window.findChild<QToolButton *>(QStringLiteral("themeModeButton"));
        auto *windowToolbar = window.findChild<QToolBar *>(QStringLiteral("windowControlsToolbar"));
        QVERIFY(sidebar);
        sidebar->selectFirstServer(); // Explicit management selection still works.
        QVERIFY(hosts->currentItem() && hosts->currentItem()->parent());
        QVERIFY(!sidebarToggle);
        QVERIFY(monitorToggle);
        QVERIFY(settingsButton);
        QVERIFY(themeButton);
        QVERIFY(windowToolbar);
        QVERIFY(!windowToolbar->isAncestorOf(monitorToggle));
        QCOMPARE(themeButton->parentWidget(), settingsButton->parentWidget());
        QVERIFY(themeButton->menu());
        auto *systemTheme = themeButton->menu()->findChild<QAction *>(QStringLiteral("themeSystemAction"));
        auto *lightTheme = themeButton->menu()->findChild<QAction *>(QStringLiteral("themeLightAction"));
        auto *darkTheme = themeButton->menu()->findChild<QAction *>(QStringLiteral("themeDarkAction"));
        QVERIFY(systemTheme);
        QVERIFY(lightTheme);
        QVERIFY(darkTheme);
        QCOMPARE(static_cast<int>(systemTheme->isChecked()) + static_cast<int>(lightTheme->isChecked())
                + static_cast<int>(darkTheme->isChecked()), 1);
        QSettings themeSettings;
        const bool hadStoredTheme = themeSettings.contains(QStringLiteral("ui/themeMode"));
        const auto previousStoredTheme = themeSettings.value(QStringLiteral("ui/themeMode"));
        darkTheme->trigger();
        QVERIFY(QApplication::instance()->property("noxshellDarkTheme").toBool());
        QCOMPARE(themeSettings.value(QStringLiteral("ui/themeMode")).toString(), QStringLiteral("dark"));
        QVERIFY(themeButton->toolTip().contains(QStringLiteral("暗色")));
        lightTheme->trigger();
        QVERIFY(!QApplication::instance()->property("noxshellDarkTheme").toBool());
        QCOMPARE(themeSettings.value(QStringLiteral("ui/themeMode")).toString(), QStringLiteral("light"));
        if (hadStoredTheme) {
            themeSettings.setValue(QStringLiteral("ui/themeMode"), previousStoredTheme);
            const auto restored = noxshell::ui::themeModeFromSetting(previousStoredTheme.toString());
            (restored == noxshell::ui::ThemeMode::Dark ? darkTheme
                : restored == noxshell::ui::ThemeMode::Light ? lightTheme : systemTheme)->trigger();
        } else {
            systemTheme->trigger();
            themeSettings.remove(QStringLiteral("ui/themeMode"));
        }
#ifdef Q_OS_WIN
        QVERIFY(window.windowFlags().testFlag(Qt::FramelessWindowHint));
        QVERIFY(window.findChild<QToolButton *>(QStringLiteral("windowMinimizeButton")));
        QVERIFY(window.findChild<QToolButton *>(QStringLiteral("windowMaximizeButton")));
        QVERIFY(window.findChild<QToolButton *>(QStringLiteral("windowCloseButton")));
#endif
        const auto hostItemForName = [hosts](const QString &name) -> QTreeWidgetItem * {
            for (QTreeWidgetItemIterator iterator(hosts); *iterator; ++iterator) {
                auto *item = *iterator;
                if (item->text(0) == name) return item;
            }
            return nullptr;
        };
        const auto currentHostName = [hosts] {
            return hosts->currentItem() ? hosts->currentItem()->text(0) : QString{};
        };
        QCOMPARE(window.toolBarArea(windowToolbar), Qt::TopToolBarArea);
        QVERIFY(!window.findChild<QWidget *>(QStringLiteral("topBar")));
        QVERIFY(!window.findChild<QLineEdit *>(QStringLiteral("globalSearch")));
        QVERIFY(sidebar->isVisible());
        QVERIFY(!monitorToggle->icon().isNull());
        auto *homeTabs = window.findChild<QTabWidget *>(QStringLiteral("connectionHomeTabs"));
        QVERIFY(homeTabs);
        QCOMPARE(homeTabs->count(), 3);
        QVERIFY(homeTabs->tabText(0).startsWith(QStringLiteral("服务器")));
        QCOMPARE(homeTabs->tabText(1), QStringLiteral("凭据"));
        QCOMPARE(homeTabs->tabText(2), QStringLiteral("访问历史"));
        homeTabs->setCurrentIndex(0);
        QVERIFY(sidebar->isVisible());

        auto *mainSplitter = window.findChild<QSplitter *>(QStringLiteral("mainWorkspaceSplitter"));
        QVERIFY(mainSplitter);
        QCOMPARE(mainSplitter->orientation(), Qt::Horizontal);
        QCOMPARE(mainSplitter->count(), 2);
        auto *monitorRail = window.findChild<QWidget *>(QStringLiteral("monitorRail"));
        auto *terminalPane = window.findChild<QWidget *>(QStringLiteral("terminalWorkspacePane"));
        QVERIFY(!window.findChild<QWidget *>(QStringLiteral("fileWorkspacePane")));
        QVERIFY(monitorRail);
        QVERIFY(monitorRail->isHidden());
        QVERIFY(!monitorToggle->isVisible());
        QVERIFY(monitorRail->isHidden());
        QVERIFY(terminalPane);
        QVERIFY(homeTabs->isAncestorOf(sidebar));
        QVERIFY(sidebar->width() > 700);
        const auto verifyMonitorToggle = [&] {
            QVERIFY(monitorToggle->isVisible());
            QVERIFY(monitorRail->isVisible());
            QVERIFY(monitorToggle->toolTip().contains(QStringLiteral("隐藏")));
            auto *toggleSlot = terminalPane->findChild<QWidget *>(QStringLiteral("terminalMonitorToggleSlot"));
            QVERIFY(toggleSlot && toggleSlot->isAncestorOf(monitorToggle));
            QTest::mouseClick(monitorToggle, Qt::LeftButton);
            QTRY_VERIFY(monitorRail->isHidden());
            QVERIFY(monitorToggle->isVisible());
            QVERIFY(monitorToggle->toolTip().contains(QStringLiteral("显示")));
            QTest::mouseClick(monitorToggle, Qt::LeftButton);
            QTRY_VERIFY(monitorRail->isVisible());
            QVERIFY(monitorToggle->toolTip().contains(QStringLiteral("隐藏")));
            QTRY_VERIFY(monitorRail->mapTo(&window, QPoint{}).x() < terminalPane->mapTo(&window, QPoint{}).x());
            const auto monitorPosition = monitorRail->mapTo(&window, QPoint{});
            const auto terminalPosition = terminalPane->mapTo(&window, QPoint{});
            QCOMPARE(monitorPosition.x(), 0);
            QVERIFY(monitorPosition.x() < terminalPosition.x());
        };

        QVERIFY(!window.findChild<QWidget *>(QStringLiteral("serverHeader")));
        QVERIFY(!window.findChild<QWidget *>(QStringLiteral("terminalHeader")));
        QVERIFY(!window.findChild<QPushButton *>(QStringLiteral("testConnectionButton")));
        QVERIFY(!window.findChild<QPushButton *>(QStringLiteral("editServerButton")));
        QVERIFY(!window.findChild<QPushButton *>(QStringLiteral("deleteServerButton")));

        auto *tabs = window.findChild<QTabBar *>(QStringLiteral("terminalSessionTabs"));
        auto *recentPage = window.findChild<QWidget *>(QStringLiteral("terminalRecentPage"));
        auto *sessionsPage = window.findChild<QWidget *>(QStringLiteral("terminalSessionsPage"));
        auto *recentLogins = window.findChild<QTreeWidget *>(QStringLiteral("recentLoginList"));
        QVERIFY(tabs);
        QVERIFY(recentPage);
        QVERIFY(sessionsPage);
        QVERIFY(recentLogins);
        QCOMPARE(tabs->count(), 0);
        QCOMPARE(tabs->currentIndex(), -1);
        QVERIFY(recentPage->isVisible());
        QVERIFY(!sessionsPage->isVisible());
        QCOMPARE(recentLogins->topLevelItemCount(), 2);
        QCOMPARE(recentLogins->topLevelItem(0)->text(0), QStringLiteral("db-master-01"));
        QCOMPARE(recentLogins->topLevelItem(1)->text(0), QStringLiteral("prod-web-01"));
        auto *hostSearch = sidebar->findChild<QLineEdit *>(QStringLiteral("hostSearch"));
        auto *hostAdd = window.findChild<QPushButton *>(QStringLiteral("hostAddButton"));
        QVERIFY(hostSearch);
        QVERIFY(hostAdd);
        QVERIFY(hostAdd->mapTo(&window, QPoint{}).y() < hostSearch->mapTo(&window, QPoint{}).y());
        QVERIFY(hostAdd->mapTo(&window, QPoint{}).x() > hostSearch->mapTo(&window, QPoint{}).x());

        auto *systemDetails = window.findChild<noxshell::ui::SystemDetailPanel *>(QStringLiteral("systemDetailPanel"));
        auto *detailProcesses = window.findChild<QTreeWidget *>(QStringLiteral("realtimeProcessList"));
        auto *metricSummary = window.findChild<QFrame *>(QStringLiteral("monitorMetricSummary"));
        auto *monitorDetails = window.findChild<QWidget *>(QStringLiteral("monitorDetails"));
        QVERIFY(systemDetails);
        QVERIFY(detailProcesses);
        QVERIFY(metricSummary);
        QVERIFY(monitorDetails);
        QVERIFY(!window.findChild<QWidget *>(QStringLiteral("monitorHeading")));
        QVERIFY(!window.findChild<QToolButton *>(QStringLiteral("monitorTrendToggle")));
        const auto metricRows = metricSummary->findChildren<noxshell::ui::MetricCard *>(
            QStringLiteral("metricRow"));
        QCOMPARE(metricRows.size(), 3);
        const auto verifyMetricLayout = [&] {
            for (int rowIndex = 0; rowIndex < metricRows.size(); ++rowIndex) {
                auto *metricRow = metricRows.at(rowIndex);
                auto *progress = metricRow->findChild<QProgressBar *>(QStringLiteral("metricProgress"));
                QVERIFY(progress);
                QCOMPARE(metricRow->height(), 76);
                auto *circle = metricRow->findChild<QWidget *>(QStringLiteral("metricCircularProgress"));
                QVERIFY(circle && circle->isVisible());
                QVERIFY(!progress->isVisible());
            }
            metricRows.at(0)->setCoreValues({12.0, 34.0, 56.0, 78.0});
            auto *monitorScroll = window.findChild<QScrollArea *>(QStringLiteral("monitorScrollArea"));
            QVERIFY(monitorScroll);
            const int monitorHeight = monitorScroll->widget()->height();
            const int monitorScrollMaximum = monitorScroll->verticalScrollBar()->maximum();
            const int monitorScrollValue = monitorScroll->verticalScrollBar()->value();
            const auto memoryGeometry = metricRows.at(1)->geometry();
            QEnterEvent metricEnterEvent(QPointF(10, 10), QPointF(10, 10), QPointF(10, 10));
            QApplication::sendEvent(metricRows.at(0), &metricEnterEvent);
            QCoreApplication::processEvents();
            QCOMPARE(metricRows.at(0)->height(), 76);
            auto *corePopover = metricRows.at(0)->findChild<QFrame *>(QStringLiteral("metricCorePanel"));
            if (corePopover && corePopover->isVisible()) QVERIFY(corePopover->isWindow());
            QCOMPARE(metricRows.at(1)->geometry().y(), memoryGeometry.y());
            QCOMPARE(metricRows.at(1)->geometry().height(), memoryGeometry.height());
            QVERIFY(monitorScroll->widget()->height() >= monitorHeight);
            QVERIFY(monitorScroll->verticalScrollBar()->maximum() >= monitorScrollMaximum);
            QVERIFY(monitorScroll->verticalScrollBar()->value() >= monitorScrollValue);
            auto *cards = metricSummary->findChild<QWidget *>(QStringLiteral("monitorMetricCards"));
            QVERIFY(cards);
            QCOMPARE(metricRows.at(0)->mapTo(cards, QPoint{}).y(), metricRows.at(1)->mapTo(cards, QPoint{}).y());
            QCOMPARE(metricRows.at(1)->mapTo(cards, QPoint{}).y(), metricRows.at(2)->mapTo(cards, QPoint{}).y());
            QEvent metricLeaveEvent(QEvent::Leave);
            QApplication::sendEvent(metricRows.at(0), &metricLeaveEvent);
            if (corePopover) {
                QApplication::sendEvent(corePopover, &metricLeaveEvent);
                QTRY_VERIFY(!corePopover->isVisible());
            }
            QCOMPARE(metricRows.at(0)->height(), 76);
            QVERIFY(monitorDetails->isVisible());
        };
        QCOMPARE(window.findChildren<noxshell::ui::TransferQueuePanel *>().size(), 0);
        QVERIFY(!window.findChild<QComboBox *>(QStringLiteral("historyRange")));
        QVERIFY(!window.findChild<QWidget *>(QStringLiteral("monitorAlerts")));
        QVERIFY(!window.findChild<QWidget *>(QStringLiteral("cpuTrendChart")));

        QTest::qWait(350);
        QVERIFY(!window.findChild<QLineEdit *>(QStringLiteral("terminalInput")));
        QVERIFY(!window.findChild<noxshell::ui::TerminalView *>(QStringLiteral("terminalOutput")));

        auto *address = window.findChild<QLabel *>(QStringLiteral("serverAddress"));
        auto *onlineBadge = window.findChild<QLabel *>(QStringLiteral("onlineBadge"));
        auto *copyAddress = window.findChild<QToolButton *>(QStringLiteral("copyHostAddressButton"));
        auto *clearTerminal = window.findChild<QAction *>(QStringLiteral("terminalClearAction"));
        QVERIFY(address);
        QVERIFY(onlineBadge);
        QVERIFY(copyAddress);
        QVERIFY(clearTerminal);
        QVERIFY(!window.findChild<QPushButton *>(QStringLiteral("clearTerminalButton")));
        QCOMPARE(address->text(), QStringLiteral("未选择主机"));
        QVERIFY(onlineBadge->text().contains(QStringLiteral("待连接")));
        QApplication::clipboard()->clear();
        QTest::mouseClick(copyAddress, Qt::LeftButton);
        QVERIFY(QApplication::clipboard()->text().isEmpty());

        QVERIFY(hostItemForName(QStringLiteral("prod-web-01")));
        hosts->itemDoubleClicked(hostItemForName(QStringLiteral("prod-web-01")), 0);
        QTRY_COMPARE_WITH_TIMEOUT(tabs->count(), 1, 1000);
        QTRY_VERIFY_WITH_TIMEOUT(!sidebar->isVisible(), 1000);
        QCOMPARE(tabs->tabText(0), QStringLiteral("prod-web-…"));
        QVERIFY(!tabs->tabText(0).contains(QLatin1Char('@')));
        QVERIFY(!recentPage->isVisible());
        QVERIFY(sessionsPage->isVisible());
        auto *input = window.findChild<QLineEdit *>(QStringLiteral("terminalInput"));
        auto *output = window.findChild<noxshell::ui::TerminalView *>(QStringLiteral("terminalOutput"));
        auto *outputContainer = window.findChild<QWidget *>(QStringLiteral("terminalOutputContainer"));
        auto *loadingOverlay = window.findChild<QWidget *>(QStringLiteral("terminalLoadingOverlay"));
        auto *fileToggleButton = window.findChild<QToolButton *>(QStringLiteral("fileWorkspaceToggleButton"));
        auto *filePane = window.findChild<QWidget *>(QStringLiteral("fileWorkspacePane"));
        auto *terminalFileSplitter = window.findChild<QSplitter *>(QStringLiteral("terminalFileSplitter"));
        QVERIFY(filePane && terminalFileSplitter);
        QCOMPARE(terminalFileSplitter->count(), 2);
        QCOMPARE(terminalFileSplitter->orientation(), Qt::Vertical);
        auto *historyPanel = window.findChild<noxshell::ui::CommandHistoryPanel *>(
            QStringLiteral("commandHistoryPanel"));
        QVERIFY(input);
        QVERIFY(output);
        QVERIFY(!window.findChild<QToolButton *>(QStringLiteral("commandHistoryButton")));
        QVERIFY(fileToggleButton);
        QVERIFY(historyPanel);
        QVERIFY(!fileToggleButton->icon().isNull());
        QVERIFY(!historyPanel->isVisible());
        QVERIFY(outputContainer);
        QVERIFY(outputContainer->layout());
        QCOMPARE(outputContainer->layout()->contentsMargins(), QMargins(0, 0, 0, 0));
        QCOMPARE(output->contentOrigin(), QPointF(14, 10));
        QVERIFY(!window.findChild<QWidget *>(QStringLiteral("terminalStatus")));
        QVERIFY(loadingOverlay);
        QVERIFY(loadingOverlay->isVisible());
        QVERIFY(onlineBadge->text().contains(QStringLiteral("连接中")));
        QTRY_VERIFY_WITH_TIMEOUT(input->isEnabled(), 1000);
        QTRY_VERIFY_WITH_TIMEOUT(!loadingOverlay->isVisible(), 1000);
        QVERIFY(onlineBadge->text().contains(QStringLiteral("在线")));
        if (auto *metricsTimer = window.findChild<QTimer *>(QStringLiteral("metricsPollTimer")))
            metricsTimer->stop();
        if (auto *metricsSession = window.findChild<noxshell::SshSession *>()) {
            noxshell::MetricSample sample;
            sample.processes = {{1, QStringLiteral("fixture"), 1.0, 2.0, 1024, QStringLiteral("demo")}};
            metricsSession->metricSampleReceived(sample);
        }
        verifyMonitorToggle();
        verifyMetricLayout();
        QTRY_VERIFY_WITH_TIMEOUT(detailProcesses->topLevelItemCount() > 0, 3000);
        QCOMPARE(window.findChildren<noxshell::ui::TransferQueuePanel *>().size(), 1);

        auto *newTabButton = window.findChild<QToolButton *>(QStringLiteral("terminalNewTabButton"));
        QVERIFY(newTabButton);
        newTabButton->click();
        QVERIFY(recentPage->isVisible());
        QVERIFY(sidebar->isVisible());
        homeTabs->setCurrentIndex(2);
        QTreeWidgetItem *currentServerLogin = nullptr;
        for (int index = 0; index < recentLogins->topLevelItemCount(); ++index) {
            if (recentLogins->topLevelItem(index)->text(0) == QStringLiteral("prod-web-01")) {
                currentServerLogin = recentLogins->topLevelItem(index);
                break;
            }
        }
        QVERIFY(currentServerLogin);
        recentLogins->itemDoubleClicked(currentServerLogin, 0);
        QTRY_VERIFY_WITH_TIMEOUT(sessionsPage->isVisible(), 1000);
        QTRY_VERIFY_WITH_TIMEOUT(!sidebar->isVisible(), 1000);
        QCOMPARE(tabs->count(), 1);

        const QSize terminalGrid(output->columns(), output->rows());
        input->setFocus();
        QTRY_VERIFY(historyPanel->isVisible());
        QCOMPARE(QSize(output->columns(), output->rows()), terminalGrid);
        QTest::keyClicks(input, QStringLiteral("pwd"));
        QTest::keyClick(input, Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(output->hasFocus(), 1000);
        QTRY_VERIFY(!historyPanel->isVisible());
        QTRY_VERIFY_WITH_TIMEOUT(output->plainText().contains(QStringLiteral("/var/www/app")), 1000);
        QTest::mouseClick(input, Qt::LeftButton);
        QTRY_VERIFY(historyPanel->isVisible());
        if (const auto preview = qEnvironmentVariable("NOXSHELL_WORKSPACE_HISTORY_PREVIEW"); !preview.isEmpty())
            QVERIFY(window.grab().save(preview));
        auto *commandHistory = historyPanel->findChild<QTreeWidget *>(QStringLiteral("commandHistoryList"));
        auto *commandHistoryTabs = historyPanel->findChild<QTabBar *>(QStringLiteral("commandHistoryTabs"));
        auto *commandHistoryClear = historyPanel->findChild<QToolButton *>(QStringLiteral("commandHistoryClearButton"));
        auto *favoriteAction = historyPanel->findChild<QAction *>(QStringLiteral("commandHistoryFavoriteAction"));
        QVERIFY(commandHistory);
        QVERIFY(commandHistoryTabs);
        QVERIFY(commandHistoryClear);
        QVERIFY(favoriteAction);
        QCOMPARE(commandHistoryClear->text(), QStringLiteral("清空历史"));
        QVERIFY(commandHistoryClear->toolTip().contains(QStringLiteral("已收藏命令保持不变")));
        QTRY_COMPARE_WITH_TIMEOUT(commandHistory->topLevelItemCount(), 1, 1000);
        QCOMPARE(commandHistory->topLevelItem(0)->text(1), QStringLiteral("pwd"));
        auto *historySearch = historyPanel->findChild<QLineEdit *>(QStringLiteral("commandHistorySearch"));
        QVERIFY(historySearch);
        QTest::mouseClick(historySearch, Qt::LeftButton);
        QTRY_VERIFY(historySearch->hasFocus());
        QCoreApplication::processEvents();
        QVERIFY(historyPanel->isVisible());
        input->setText(QStringLiteral("draft command to replace"));
        commandHistory->itemDoubleClicked(commandHistory->topLevelItem(0), 1);
        QCOMPARE(input->text(), QStringLiteral("pwd"));
        QVERIFY(!historyPanel->isVisible());
        output->setFocus();
        input->setFocus();
        QTRY_VERIFY(historyPanel->isVisible());
        bool historyPrepared = false;
        QVERIFY(QMetaObject::invokeMethod(historyPanel, "prepareItemActions", Qt::DirectConnection,
            Q_RETURN_ARG(bool, historyPrepared), Q_ARG(int, 0)));
        QVERIFY(historyPrepared);
        favoriteAction->trigger();
        input->setText(QStringLiteral("draft command"));
        input->setCursorPosition(5);
        const auto clickHistoryTab = [&](int index) {
            const auto click = commandHistoryTabs->mapTo(&window, commandHistoryTabs->tabRect(index).center());
            QTest::mouseClick(window.windowHandle(), Qt::LeftButton, Qt::NoModifier, click);
            QCOMPARE(commandHistoryTabs->currentIndex(), index);
            QVERIFY(input->hasFocus());
            QCOMPARE(input->text(), QStringLiteral("draft command"));
            QCOMPARE(input->cursorPosition(), 5);
            QVERIFY(historyPanel->isVisible());
        };
        clickHistoryTab(1);
        clickHistoryTab(0);
        clickHistoryTab(1);
        QTRY_COMPARE_WITH_TIMEOUT(commandHistory->topLevelItemCount(), 1, 1000);
        QCOMPARE(commandHistoryClear->text(), QStringLiteral("清空收藏"));
        QVERIFY(commandHistoryClear->toolTip().contains(QStringLiteral("保留在历史")));
        QSignalSpy escapeInputSpy(output, &noxshell::ui::TerminalView::inputGenerated);
        QTest::keyClick(input, Qt::Key_Escape);
        QVERIFY(!historyPanel->isVisible());
        QCOMPARE(escapeInputSpy.count(), 0);
        output->setFocus();
        QTest::keyClick(output, Qt::Key_Escape);
        QCOMPARE(escapeInputSpy.count(), 1);
        QCOMPARE(escapeInputSpy.first().at(0).toByteArray(), QByteArray("\x1b"));

        QVERIFY(filePane->isVisible());
        QTest::mouseClick(fileToggleButton, Qt::LeftButton);
        QVERIFY(!filePane->isVisible());
        QVERIFY(fileToggleButton->toolTip().contains(QStringLiteral("显示")));
        QTest::mouseClick(fileToggleButton, Qt::LeftButton);
        QVERIFY(filePane->isVisible());
        QVERIFY(fileToggleButton->toolTip().contains(QStringLiteral("隐藏")));
        tabs->customContextMenuRequested(tabs->tabRect(0).center());
        clearTerminal->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(output->plainText().contains(QStringLiteral("root@prod-web-01:/var/www/app#")), 1000);
        QVERIFY(!output->plainText().contains(QStringLiteral("Last login")));

        input->setFocus();
        QTest::keyClick(input, Qt::Key_C, Qt::ControlModifier);
        QTRY_VERIFY_WITH_TIMEOUT(output->plainText().contains(QStringLiteral("^C")), 1000);
        QVERIFY(output->hasFocus());
        input->setFocus();
        QTest::keyClick(input, Qt::Key_C, Qt::MetaModifier);
        QTRY_VERIFY_WITH_TIMEOUT(output->plainText().count(QStringLiteral("^C")) >= 2, 1000);
        QVERIFY(output->hasFocus());

        // 主机列表只负责选择连接：单击另一台主机不得切换当前终端或监控对象。
        newTabButton->click();
        QVERIFY(sidebar->isVisible());
        QVERIFY(hostItemForName(QStringLiteral("db-master-01")));
        hosts->setCurrentItem(hostItemForName(QStringLiteral("db-master-01")));
        QCOMPARE(address->text(), QStringLiteral("10.0.0.11"));
        QVERIFY(onlineBadge->text().contains(QStringLiteral("在线")));
        QCOMPARE(tabs->count(), 1);
        QCOMPARE(tabs->currentIndex(), 0);
        const auto terminalInputs = window.findChildren<QLineEdit *>(QStringLiteral("terminalInput"));
        QCOMPARE(std::count_if(terminalInputs.cbegin(), terminalInputs.cend(),
                     [](const QLineEdit *editor) { return editor->isEnabled(); }),
            1);

        hosts->itemDoubleClicked(hostItemForName(QStringLiteral("db-master-01")), 0);
        QTRY_VERIFY_WITH_TIMEOUT(!sidebar->isVisible(), 1000);
        QTRY_COMPARE_WITH_TIMEOUT([&window] {
            const auto inputs = window.findChildren<QLineEdit *>(QStringLiteral("terminalInput"));
            return std::count_if(inputs.cbegin(), inputs.cend(), [](const auto *editor) {
                return editor->isEnabled();
            });
        }(), 2, 5000);
        QCOMPARE(tabs->tabText(1), QStringLiteral("db-master…"));
        auto *terminalWorkspace = window.findChild<noxshell::ui::TerminalWorkspace *>();
        QVERIFY(terminalWorkspace);
        const auto terminalSessions = terminalWorkspace->findChildren<noxshell::SshSession *>();
        QCOMPARE(terminalSessions.size(), 2);
        noxshell::SshSession *firstSession = nullptr;
        noxshell::SshSession *secondSession = nullptr;
        for (auto *session : terminalSessions) {
            if (session->profile().id == sidebar->servers().at(0).id) firstSession = session;
            if (session->profile().id == sidebar->servers().at(2).id) secondSession = session;
        }
        QVERIFY(firstSession);
        QVERIFY(secondSession);
        QSignalSpy firstReconnectSpy(firstSession, &noxshell::SshSession::connectionChanged);
        QSignalSpy secondReconnectSpy(secondSession, &noxshell::SshSession::connectionChanged);

        QVERIFY(activeFilePanel(&window));
        tabs->setCurrentIndex(0);
        QTRY_COMPARE_WITH_TIMEOUT(currentHostName(), QStringLiteral("prod-web-01"), 1000);
        QCOMPARE(address->text(), QStringLiteral("10.0.0.11"));
        QTRY_VERIFY_WITH_TIMEOUT(detailProcesses->topLevelItemCount() > 0, 1000);
        QVERIFY(!activeFilePanel(&window)->findChild<QLabel *>(QStringLiteral("fileServerLabel")));
        auto *firstFilePanel = activeFilePanel(&window);
        auto *firstPath = activeFilePanel(&window)->findChild<QLineEdit *>(QStringLiteral("remotePathEdit"));
        QVERIFY(firstPath);
        firstPath->setText(QStringLiteral("/var/www/app"));
        QTest::keyClick(firstPath, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(firstPath->text(), QStringLiteral("/var/www/app"), 1000);

        tabs->setCurrentIndex(1);
        QTRY_COMPARE_WITH_TIMEOUT(currentHostName(), QStringLiteral("db-master-01"), 1000);
        QCOMPARE(address->text(), QStringLiteral("10.0.0.21"));
        QTRY_VERIFY_WITH_TIMEOUT(detailProcesses->topLevelItemCount() > 0, 1000);
        auto *secondFilePanel = activeFilePanel(&window);
        QVERIFY(secondFilePanel != firstFilePanel);

        // 左侧主机列表不再兼任标签导航，单击只保留列表选中项。
        hosts->setCurrentItem(hostItemForName(QStringLiteral("prod-web-01")));
        QCOMPARE(tabs->currentIndex(), 1);
        QCOMPARE(activeFilePanel(&window), secondFilePanel);

        // 终端、监控和 SFTP 只通过终端标签联动，切换不得再次握手或重置文件目录。
        tabs->setCurrentIndex(0);
        QTRY_COMPARE_WITH_TIMEOUT(tabs->currentIndex(), 0, 1000);
        QVERIFY(firstSession->isConnected());
        QVERIFY(secondSession->isConnected());
        QCOMPARE(firstReconnectSpy.count(), 0);
        QCOMPARE(secondReconnectSpy.count(), 0);
        QTRY_VERIFY_WITH_TIMEOUT(detailProcesses->topLevelItemCount() > 0, 1000);
        QCOMPARE(activeFilePanel(&window), firstFilePanel);
        QCOMPARE(activeFilePanel(&window)->findChild<QLineEdit *>(QStringLiteral("remotePathEdit"))->text(),
            QStringLiteral("/var/www/app"));
        auto *remoteFiles = activeFilePanel(&window)->findChild<QTreeWidget *>(QStringLiteral("remoteFileTree"));
        QVERIFY(remoteFiles);
        QTRY_VERIFY_WITH_TIMEOUT(remoteFiles->topLevelItemCount() > 0, 1000);
        QVERIFY(window.findChildren<noxshell::SshSession *>(QString{}, Qt::FindDirectChildrenOnly).isEmpty());

        // 左侧不展示会话状态，关闭标签只改变终端工作区。
        QCOMPARE(answerClose([&] { tabs->tabCloseRequested(1); }), 1);
        QTRY_COMPARE_WITH_TIMEOUT(tabs->count(), 1, 1000);
        auto *closedHostRow = hostItemForName(QStringLiteral("db-master-01"));
        QVERIFY(closedHostRow);
        QVERIFY(!closedHostRow->toolTip(0).contains(QStringLiteral("离线")));

        auto *duplicate = window.findChild<QAction *>(QStringLiteral("terminalDuplicateAction"));
        QVERIFY(duplicate);
        QVERIFY(!window.findChild<QPushButton *>(QStringLiteral("duplicateTerminalButton")));
        tabs->customContextMenuRequested(tabs->tabRect(0).center());
        duplicate->trigger();
        QCOMPARE(tabs->count(), 2);
        QCOMPARE(answerClose([&] { tabs->tabCloseRequested(tabs->currentIndex()); }), 1);
        QTRY_COMPARE_WITH_TIMEOUT(tabs->count(), 1, 1000);
        QTRY_COMPARE_WITH_TIMEOUT(window.findChildren<noxshell::ui::TransferQueuePanel *>().size(), 1, 1000);
#ifndef Q_OS_MACOS
        window.setQuitInProgress(true); // macOS alone uses close-to-hide.
#endif
        window.close();
        QTRY_VERIFY_WITH_TIMEOUT(!window.isVisible(), 1000);
    }

    void connectionHomeCombinesHistoryAndServerManagement_data()
    {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }

    void connectionHomeCombinesHistoryAndServerManagement()
    {
        QFETCH(bool, dark);
        const auto previousTheme = noxshell::ui::storedThemeMode();
        const auto restoreTheme = qScopeGuard([previousTheme] {
            noxshell::ui::applyApplicationTheme(previousTheme);
        });
        QTemporaryDir directory;
        const auto database = directory.filePath(QStringLiteral("connection-home.sqlite3"));
        noxshell::ServerRepository repository(database, true);
        QVERIFY(repository.initialize());
        auto servers = repository.loadServers();
        QVERIFY(!servers.isEmpty());
        QVERIFY(repository.recordSuccessfulLogin(servers.first().id));
        MemoryCredentialStore credentials;
        noxshell::ui::MainWindow window(database, nullptr, &credentials);
        noxshell::ui::applyApplicationTheme(dark ? noxshell::ui::ThemeMode::Dark : noxshell::ui::ThemeMode::Light);
        window.resize(1440, 900);
        window.show();
        QTest::qWait(80);

        auto *workspace = window.findChild<noxshell::ui::TerminalWorkspace *>();
        auto *home = window.findChild<QTabWidget *>(QStringLiteral("connectionHomeTabs"));
        auto *manager = window.findChild<noxshell::ui::HostSidebar *>();
        auto *hosts = window.findChild<QTreeWidget *>(QStringLiteral("hostList"));
        auto *history = window.findChild<QTreeWidget *>(QStringLiteral("recentLoginList"));
        auto *monitor = window.findChild<QWidget *>(QStringLiteral("monitorRail"));
        auto *search = window.findChild<QLineEdit *>(QStringLiteral("hostSearch"));
        QSplitter *splitter = nullptr;
        QWidget *filePane = nullptr;
        auto *terminalPane = window.findChild<QWidget *>(QStringLiteral("terminalWorkspacePane"));
        QVERIFY(workspace && home && manager && hosts && history && monitor && search);
        QVERIFY(terminalPane);
        QVERIFY(!window.findChild<QWidget *>(QStringLiteral("fileWorkspacePane")));
        QVERIFY(!window.findChild<QToolButton *>(QStringLiteral("sidebarToggleButton")));
        QVERIFY(home->isAncestorOf(manager));
        QVERIFY(monitor->isHidden());
        QCOMPARE(home->currentIndex(), 0);
        QVERIFY(manager->isVisible());
        home->setCurrentIndex(2);
        QVERIFY(history->isVisible());
        QVERIFY(!manager->isVisible());
        const auto terminalWidth = workspace->width();
        const auto screenshotDir = qEnvironmentVariable("NOXSHELL_HOME_SCREENSHOT_DIR");
        const auto capture = [&](const QString &page) {
            if (screenshotDir.isEmpty()) return true;
            QTest::qWait(40);
#ifdef Q_OS_MACOS
            if (QApplication::platformName() == QStringLiteral("cocoa"))
                return nativeProbeCaptureWindow(&window, QDir(screenshotDir).filePath(
                    QStringLiteral("home-%1-%2.png").arg(dark ? QStringLiteral("dark") : QStringLiteral("light"), page)));
#endif
            return window.grab().save(QDir(screenshotDir).filePath(
                QStringLiteral("home-%1-%2.png").arg(dark ? QStringLiteral("dark") : QStringLiteral("light"), page)));
        };
        QVERIFY(capture(QStringLiteral("history")));
        QTest::mouseClick(home->tabBar(), Qt::LeftButton, Qt::NoModifier, home->tabBar()->tabRect(0).center());
        QVERIFY(manager->isVisible());
        QCOMPARE(workspace->width(), terminalWidth);
        QVERIFY(manager->width() > 1000);
        QCOMPARE(hosts->columnCount(), 7);
        QVERIFY(!hosts->isHeaderHidden());
        QCOMPARE(hosts->palette().color(QPalette::Base), noxshell::ui::workspaceColors(dark).surface);
        QCOMPARE(hosts->palette().color(QPalette::Text), noxshell::ui::workspaceColors(dark).text);
        QVERIFY(capture(QStringLiteral("servers")));

        // Filtering and selecting records only read local configuration.
        search->setText(QStringLiteral("does-not-match-any-host"));
        for (int index = 0; index < hosts->topLevelItemCount(); ++index)
            QVERIFY(hosts->topLevelItem(index)->isHidden());
        search->setText(servers.first().group);
        QVERIFY(manager->selectServerById(servers.first().id));
        auto *first = hosts->currentItem();
        QVERIFY(first && !first->isHidden());
        QCOMPARE(first->text(1), servers.first().host);
        QCOMPARE(first->text(2), QString::number(servers.first().port));
        QCOMPARE(first->text(3), servers.first().user);
        search->clear();
        QCOMPARE(credentials.loadCalls, 0);
        QCOMPARE(credentials.saveCalls, 0);
        QCOMPARE(workspace->sessionCount(), 0);
        QVERIFY(!window.findChild<noxshell::SshSession *>());

        window.resize(1180, 720);
        QTest::qWait(50);
        QVERIFY(manager->width() > 700);
        QVERIFY(hosts->header()->sectionViewportPosition(6) + hosts->columnWidth(6) <= hosts->viewport()->width());
        QVERIFY(capture(QStringLiteral("compact")));
        hosts->itemDoubleClicked(first, 1);
        QTRY_COMPARE_WITH_TIMEOUT(workspace->sessionCount(), 1, 1000);
        auto *session = workspace->findChild<noxshell::SshSession *>();
        QVERIFY(session);
        QTRY_VERIFY_WITH_TIMEOUT(session->isConnected(), 1000);
        splitter = window.findChild<QSplitter *>(QStringLiteral("terminalFileSplitter"));
        filePane = window.findChild<QWidget *>(QStringLiteral("fileWorkspacePane"));
        QVERIFY(splitter && filePane);
        QVERIFY(filePane->isVisible());
        QVERIFY(splitter->handle(1)->isVisible());
        window.resize(1440, 900);
        QTest::qWait(50);
        splitter->setSizes({450, 410});
        const auto previousSplit = splitter->sizes();
        const auto splitRestored = [&] {
            const auto sizes = splitter->sizes();
            return sizes.size() == 2 && qAbs(sizes.at(0) - previousSplit.at(0)) <= 2
                && qAbs(sizes.at(1) - previousSplit.at(1)) <= 2;
        };
        QVERIFY(activeFilePanel(&window));
        auto *originalFilePanel = activeFilePanel(&window);
        QSignalSpy connectionChanges(session, &noxshell::SshSession::connectionChanged);
        auto *terminal = workspace->findChild<noxshell::ui::TerminalView *>();
        QVERIFY(terminal);
        const auto buffer = terminal->plainText();
        auto *newTab = window.findChild<QToolButton *>(QStringLiteral("terminalNewTabButton"));
        auto *sessions = window.findChild<QTabBar *>(QStringLiteral("terminalSessionTabs"));
        QVERIFY(newTab && sessions);
        newTab->click();
        QVERIFY(!filePane->isVisible());
        QCOMPARE(home->currentIndex(), 0);
        QVERIFY(manager->isVisible());
        QVERIFY(monitor->isHidden());
        QVERIFY(capture(QStringLiteral("with-active-connection")));
        home->setCurrentIndex(2);
        QVERIFY(history->isVisible());
        sessions->tabBarClicked(0);
        QVERIFY(terminal->isVisible());
        QVERIFY(filePane->isVisible());
        QTRY_VERIFY(splitRestored());
        QCOMPARE(activeFilePanel(&window), originalFilePanel);
        QCOMPARE(terminal->plainText(), buffer);
        QVERIFY(session->isConnected());
        QCOMPARE(connectionChanges.count(), 0);
        QCOMPARE(credentials.loadCalls, 0);

        // Repeated navigation must not accumulate splitter-rounding drift.
        for (int index = 0; index < 4; ++index) {
            newTab->click();
            sessions->tabBarClicked(0);
            QTRY_VERIFY(splitRestored());
        }

        // Explicitly hiding files must remain in effect after visiting home.
        auto *fileToggle = workspace->findChild<QToolButton *>(QStringLiteral("fileWorkspaceToggleButton"));
        QVERIFY(fileToggle);
        fileToggle->click();
        QVERIFY(filePane->isHidden());
        newTab->click();
        sessions->tabBarClicked(0);
        QVERIFY(filePane->isHidden());
        fileToggle->click();
        QVERIFY(filePane->isVisible());
        QTRY_VERIFY(splitRestored());
        QPointer<QWidget> closedFilePane(filePane);
        QCOMPARE(answerClose([&] { sessions->tabCloseRequested(0); }), 1);
        QTRY_COMPARE(workspace->sessionCount(), 0);
        QVERIFY(workspace->isHomePageVisible());
        QTRY_VERIFY(closedFilePane.isNull());
    }

    void quickConnectSearchesRecentSshProfiles()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto database = directory.filePath(QStringLiteral("quick-connect.sqlite3"));
        noxshell::ServerRepository repository(database, false);
        QVERIFY(repository.initialize());
        for (const auto &entry : {QPair<QString, QString>{QStringLiteral("api-primary"), QStringLiteral("api.example.test")},
                                  QPair<QString, QString>{QStringLiteral("db-primary"), QStringLiteral("db.example.test")}}) {
            noxshell::ServerProfile profile;
            profile.id = entry.first;
            profile.name = entry.first;
            profile.host = entry.second;
            profile.user = QStringLiteral("ops");
            profile.connectionMode = noxshell::ConnectionMode::Ssh;
            QVERIFY(repository.saveServer(profile));
            QVERIFY(repository.recordSuccessfulLogin(profile.id));
        }

        MemoryCredentialStore credentials;
        noxshell::ui::MainWindow window(database, nullptr, &credentials);
        window.show();
        QTest::qWait(50);
        auto *workspace = window.findChild<noxshell::ui::TerminalWorkspace *>();
        QVERIFY(workspace);

        bool dialogSeen = false;
        bool filtered = false;
        QTimer::singleShot(0, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog) return;
            auto *search = dialog->findChild<QLineEdit *>(QStringLiteral("quickConnectSearch"));
            auto *list = dialog->findChild<QListWidget *>(QStringLiteral("quickConnectList"));
            if (!search || !list) return;
            dialogSeen = true;
            search->setText(QStringLiteral("db.example.test"));
            filtered = list->count() == 1 && list->item(0)->text().contains(QStringLiteral("db-primary"));
            dialog->reject();
        });
        workspace->showQuickConnect();
        QVERIFY(dialogSeen);
        QVERIFY(filtered);
        QCOMPARE(workspace->sessionCount(), 0);
    }

    void startupAndHostBrowsingNeverReadCredentials()
    {
        QTemporaryDir directory;
        const auto database = directory.filePath(QStringLiteral("silent-startup.sqlite3"));
        noxshell::ServerRepository repository(database, false);
        QVERIFY(repository.initialize());
        noxshell::ServerProfile profile;
        profile.id = QStringLiteral("silent-startup");
        profile.name = QStringLiteral("silent-startup");
        profile.host = QStringLiteral("192.0.2.10");
        profile.user = QStringLiteral("test");
        profile.connectionMode = noxshell::ConnectionMode::Ssh;
        profile.credentialRef = QStringLiteral("server/silent-startup");
        QVERIFY(repository.saveServer(profile));
        QVERIFY(repository.recordSuccessfulLogin(profile.id));
        MemoryCredentialStore credentials;
        credentials.failLoads = true;
        for (int startup = 0; startup < 3; ++startup) {
            noxshell::ui::MainWindow window(database, nullptr, &credentials);
            window.show();
            QTest::qWait(80);
            auto *sidebar = window.findChild<noxshell::ui::HostSidebar *>();
            QVERIFY(sidebar);
            sidebar->selectFirstServer();
            QVERIFY(sidebar->selectServerById(profile.id));
            auto *recent = window.findChild<QTreeWidget *>(QStringLiteral("recentLoginList"));
            QVERIFY(recent);
            QCOMPARE(recent->topLevelItemCount(), 1);
            QCOMPARE(credentials.loadCalls, 0);
            QCOMPARE(credentials.saveCalls, 0);
        }
    }

    void unreadableCredentialUsesSshPasswordWithoutAuthorization()
    {
        QTemporaryDir directory;
        noxshell::ServerRepository repository(directory.filePath(QStringLiteral("password-entry.sqlite3")), false);
        QVERIFY(repository.initialize());
        MemoryCredentialStore credentials;
        credentials.failLoads = true;
        noxshell::ServerProfile profile;
        profile.id = QStringLiteral("password-entry");
        profile.name = profile.id;
        profile.host = QStringLiteral("192.0.2.10");
        profile.user = QStringLiteral("test");
        profile.connectionMode = noxshell::ConnectionMode::Ssh;
        profile.credentialRef = QStringLiteral("server/old-entry");
        QVERIFY(repository.saveServer(profile));
        credentials.secrets.insert(profile.credentialRef, {QStringLiteral("old-synthetic-only"), {}});
        noxshell::ui::TerminalWorkspace workspace(&repository, &credentials);
        workspace.openOrActivate(profile, false);
        workspace.show();
        auto *session = workspace.findChild<noxshell::SshSession *>();
        QVERIFY(session);
        QObject::disconnect(session, &noxshell::SshSession::connectRequested, nullptr, nullptr);
        QSignalSpy requests(session, &noxshell::SshSession::connectRequested);
        QSignalSpy saved(session, &noxshell::SshSession::credentialReferenceChanged);
        auto *password = workspace.findChild<QLineEdit *>(QStringLiteral("terminalConnectionPassword"));
        auto *submit = workspace.findChild<QPushButton *>(QStringLiteral("terminalPasswordConnectButton"));
        auto *remember = workspace.findChild<QCheckBox *>(QStringLiteral("terminalRememberPassword"));
        QVERIFY(password && submit && remember);
        QVERIFY(!workspace.findChild<QPushButton *>(QStringLiteral("terminalAuthorizeCredentialsButton")));
        for (int attempt = 0; attempt < 3; ++attempt) workspace.openOrActivate(profile, true);
        QCOMPARE(requests.size(), 0);
        QVERIFY(password->isVisible());
        QCOMPARE(password->echoMode(), QLineEdit::Password);
        const auto screenshot = qEnvironmentVariable("NOXSHELL_AUTH_UI_SCREENSHOT");
        if (!screenshot.isEmpty()) {
            workspace.resize(900, 480);
            QTest::qWait(50);
            QVERIFY(workspace.grab().save(screenshot));
        }
        submit->click(); // Do not try an empty password.
        QCOMPARE(requests.size(), 0);
        const auto reads = credentials.loadCalls;
        const auto exact = QStringLiteral("  SSH.password $();  ");
        password->insert(QStringLiteral("  ＳＳＨ。password $();  "));
        QCOMPARE(password->text(), exact);
        submit->click();
        submit->click(); // Duplicate submit cannot enqueue another handshake.
        QCOMPARE(credentials.loadCalls, reads);
        QCOMPARE(credentials.saveCalls, 0); // Not remembered before authentication.
        QCOMPARE(requests.size(), 1);
        QCOMPARE(qvariant_cast<noxshell::ServerProfile>(requests.first().at(0)).password, exact);
        QVERIFY(password->text().isEmpty());
        QVERIFY(session->profile().password.isEmpty());
        QVERIFY(!password->isVisible());
        const auto generation = requests.first().at(1).toULongLong();
        QVERIFY(QMetaObject::invokeMethod(session, "handleConnectionChanged", Qt::DirectConnection,
            Q_ARG(bool, true), Q_ARG(QString, QStringLiteral("SSH 已连接")), Q_ARG(quint64, generation)));
        QCOMPARE(saved.size(), 1);
        QCOMPARE(credentials.saveCalls, 1);
        const auto current = repository.loadServers().first();
        QVERIFY(current.credentialRef != profile.credentialRef);
        QCOMPARE(credentials.secrets.value(profile.credentialRef).password, QStringLiteral("old-synthetic-only"));
        QCOMPARE(credentials.secrets.value(current.credentialRef).password, exact);
        QCOMPARE(session->profile().credentialRef, current.credentialRef);

        // A new session reads the new reference; no additional password entry.
        credentials.failLoads = false;
        noxshell::SshSession restarted(&repository, &credentials);
        QObject::disconnect(&restarted, &noxshell::SshSession::connectRequested, nullptr, nullptr);
        QSignalSpy restartedRequests(&restarted, &noxshell::SshSession::connectRequested);
        restarted.connectTo(current);
        QCOMPARE(restartedRequests.size(), 1);
        QCOMPARE(qvariant_cast<noxshell::ServerProfile>(restartedRequests.first().at(0)).password, exact);
    }

    void credentialReferenceUpdatePreservesEditsAndNeverResurrectsDeletedHost()
    {
        QTemporaryDir directory;
        noxshell::ServerRepository repository(directory.filePath(QStringLiteral("reference-cas.sqlite3")), false);
        QVERIFY(repository.initialize());
        noxshell::ServerProfile original;
        original.id = QStringLiteral("reference-cas");
        original.host = QStringLiteral("192.0.2.10");
        original.user = QStringLiteral("test");
        original.credentialRef = QStringLiteral("old-reference");
        QVERIFY(repository.saveServer(original));
        auto edited = original;
        edited.name = QStringLiteral("renamed-during-login");
        QVERIFY(repository.saveServer(edited));
        QVERIFY(repository.replaceCredentialReference(original, QStringLiteral("new-reference")));
        QCOMPARE(repository.loadServers().first().name, edited.name);
        QCOMPARE(repository.loadServers().first().credentialRef, QStringLiteral("new-reference"));
        QVERIFY(!repository.replaceCredentialReference(original, QStringLiteral("stale-reference")));
        edited.credentialRef = QStringLiteral("new-reference");
        QVERIFY(repository.deleteServer(original.id));
        QVERIFY(!repository.replaceCredentialReference(edited, QStringLiteral("deleted-reference")));
        QVERIFY(repository.loadServers().isEmpty());
    }

    void privateKeyRecoveryCanExplicitlyUseEmptyPassphrase()
    {
        MemoryCredentialStore credentials;
        credentials.failLoads = true;
        noxshell::SshSession session(nullptr, &credentials);
        QObject::disconnect(&session, &noxshell::SshSession::connectRequested, nullptr, nullptr);
        QSignalSpy requests(&session, &noxshell::SshSession::connectRequested);
        QSignalSpy passwordRequired(&session, &noxshell::SshSession::passwordRequired);
        noxshell::ServerProfile profile;
        profile.connectionMode = noxshell::ConnectionMode::Ssh;
        profile.authentication = noxshell::AuthenticationMethod::PrivateKey;
        profile.privateKeyPath = QStringLiteral("/synthetic/key");
        profile.credentialRef = QStringLiteral("unreadable-old-key");
        session.connectTo(profile);
        QCOMPARE(passwordRequired.size(), 1);
        QCOMPARE(requests.size(), 0);
        session.connectWithPassword({}, false);
        QCOMPARE(credentials.loadCalls, 1);
        QCOMPARE(requests.size(), 1);
        const auto requested = qvariant_cast<noxshell::ServerProfile>(requests.first().at(0));
        QVERIFY(requested.keyPassphrase.isEmpty());
        QCOMPARE(requested.privateKeyPath, profile.privateKeyPath);
    }

    void normalizedPasswordReachesLocalSshServer()
    {
        const auto executable = qEnvironmentVariable("NOXSHELL_AUTH_TEST_SERVER");
        if (executable.isEmpty()) QSKIP("Requires the optional loopback-only synthetic SSH fixture");
        QProcess server;
        server.start(executable, {});
        const auto cleanup = qScopeGuard([&] {
            if (server.state() != QProcess::NotRunning) { server.kill(); server.waitForFinished(2000); }
        });
        QVERIFY(server.waitForStarted(3000));
        QTRY_VERIFY_WITH_TIMEOUT(server.canReadLine(), 5000);
        const auto endpoint = QJsonDocument::fromJson(server.readLine()).object();
        QCOMPARE(endpoint.value(QStringLiteral("event")).toString(), QStringLiteral("listening"));
        const auto port = endpoint.value(QStringLiteral("port")).toInt();
        QVERIFY(port > 0 && port <= 65535);
        QTemporaryDir directory;
        noxshell::ServerRepository repository(directory.filePath(QStringLiteral("ui-ssh.sqlite3")), false);
        QVERIFY(repository.initialize());
        MemoryCredentialStore credentials;
        credentials.failLoads = true;
        noxshell::ServerProfile profile;
        profile.id = QStringLiteral("ui-ssh-synthetic");
        profile.name = profile.id;
        profile.host = QStringLiteral("127.0.0.1");
        profile.port = static_cast<quint16>(port);
        profile.user = QStringLiteral("fixture-user");
        profile.connectionMode = noxshell::ConnectionMode::Ssh;
        profile.credentialRef = QStringLiteral("old-unreadable-test-entry");
        profile.expectedFingerprint = endpoint.value(QStringLiteral("fingerprint")).toString();
        QVERIFY(profile.expectedFingerprint.startsWith(QStringLiteral("SHA256:")));
        QVERIFY(repository.saveServer(profile));
        noxshell::ui::TerminalWorkspace workspace(&repository, &credentials);
        workspace.show();
        workspace.openOrActivate(profile, true);
        auto *session = workspace.findChild<noxshell::SshSession *>();
        auto *password = workspace.findChild<QLineEdit *>(QStringLiteral("terminalConnectionPassword"));
        QVERIFY(session && password && password->isVisible());
        QSignalSpy requests(session, &noxshell::SshSession::connectRequested);
        const auto exact = QStringLiteral("noxshell-integration-test-only");
        password->insert(QStringLiteral("ｎｏｘｓｈｅｌｌ－ｉｎｔｅｇｒａｔｉｏｎ－ｔｅｓｔ－ｏｎｌｙ"));
        QCOMPARE(password->text(), exact);
        QTest::keyClick(password, Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(session->isConnected(), 8000);
        QCOMPARE(requests.size(), 1);
        QCOMPARE(credentials.loadCalls, 1);
        QCOMPARE(credentials.saveCalls, 1);
        const auto saved = repository.loadServers().first();
        QVERIFY(saved.credentialRef != profile.credentialRef);
        QCOMPARE(credentials.secrets.value(saved.credentialRef).password, exact);
        QVERIFY(session->profile().password.isEmpty());
        QVERIFY(password->text().isEmpty());
        session->disconnectFromHost();
    }

    void rejectedStoredPasswordCanBeReplacedWithoutRereadingIt()
    {
        MemoryCredentialStore credentials;
        noxshell::ServerProfile profile;
        profile.id = QStringLiteral("rejected-stored-password");
        profile.host = QStringLiteral("192.0.2.10");
        profile.port = 2222;
        profile.user = QStringLiteral("test");
        profile.connectionMode = noxshell::ConnectionMode::Ssh;
        profile.credentialRef = QStringLiteral("readable-but-rejected");
        credentials.secrets.insert(profile.credentialRef, {QStringLiteral("old-test-password"), {}});
        noxshell::ui::TerminalWorkspace workspace(nullptr, &credentials);
        workspace.openOrActivate(profile, false);
        workspace.show();
        auto *session = workspace.findChild<noxshell::SshSession *>();
        QVERIFY(session);
        QObject::disconnect(session, &noxshell::SshSession::connectRequested, nullptr, nullptr);
        QSignalSpy requests(session, &noxshell::SshSession::connectRequested);
        workspace.openOrActivate(profile, true);
        QCOMPARE(requests.size(), 1);
        const auto generation = requests.last().at(1).toULongLong();
        QVERIFY(QMetaObject::invokeMethod(session, "handleConnectionChanged", Qt::DirectConnection,
            Q_ARG(bool, false), Q_ARG(QString, QStringLiteral("SSH 认证失败")), Q_ARG(quint64, generation)));
        QVERIFY(QMetaObject::invokeMethod(session, "handlePasswordRejected", Qt::DirectConnection, Q_ARG(quint64, generation)));
        auto *password = workspace.findChild<QLineEdit *>(QStringLiteral("terminalConnectionPassword"));
        auto *button = workspace.findChild<QPushButton *>(QStringLiteral("terminalPasswordConnectButton"));
        auto *detail = workspace.findChild<QLabel *>(QStringLiteral("terminalLoadingDetail"));
        QVERIFY(password && button && detail && password->isVisible());
        QVERIFY(detail->text().contains(QStringLiteral("test@192.0.2.10:2222")));
        QCOMPARE(requests.size(), 1); // No automatic network retry.
        password->setText(QStringLiteral("corrected-test-password"));
        button->click();
        QCOMPARE(requests.size(), 2);
        QCOMPARE(credentials.loadCalls, 1);
        QCOMPARE(qvariant_cast<noxshell::ServerProfile>(requests.last().at(0)).password, QStringLiteral("corrected-test-password"));
        QVERIFY(!password->isVisible());
        QVERIFY(QMetaObject::invokeMethod(session, "handlePasswordRejected", Qt::DirectConnection, Q_ARG(quint64, generation)));
        QVERIFY(!password->isVisible()); // Late rejection from the previous attempt is discarded.
        session->disconnectFromHost();
    }

    void passwordRecoveryDoesNotSaveFailuresOrCanceledAttempts()
    {
        QTemporaryDir directory;
        noxshell::ServerRepository repository(directory.filePath(QStringLiteral("password-failure.sqlite3")), false);
        QVERIFY(repository.initialize());
        MemoryCredentialStore credentials;
        credentials.failLoads = true;
        noxshell::ServerProfile profile;
        profile.id = QStringLiteral("password-failure");
        profile.name = profile.id;
        profile.host = QStringLiteral("192.0.2.10");
        profile.user = QStringLiteral("test");
        profile.connectionMode = noxshell::ConnectionMode::Ssh;
        profile.credentialRef = QStringLiteral("server/old-failure");
        QVERIFY(repository.saveServer(profile));
        noxshell::SshSession session(&repository, &credentials);
        QObject::disconnect(&session, &noxshell::SshSession::connectRequested, nullptr, nullptr);
        QSignalSpy requests(&session, &noxshell::SshSession::connectRequested);
        QSignalSpy notices(&session, &noxshell::SshSession::credentialSaveNotice);
        const auto begin = [&] {
            session.connectTo(profile);
            session.connectWithPassword(QStringLiteral("synthetic-only"), true);
            return requests.last().at(1).toULongLong();
        };
        auto generation = begin();
        QVERIFY(QMetaObject::invokeMethod(&session, "handleConnectionChanged", Qt::DirectConnection,
            Q_ARG(bool, false), Q_ARG(QString, QStringLiteral("SSH 认证失败")), Q_ARG(quint64, generation)));
        QCOMPARE(credentials.saveCalls, 0);
        generation = begin();
        session.disconnectFromHost();
        QVERIFY(QMetaObject::invokeMethod(&session, "handleConnectionChanged", Qt::DirectConnection,
            Q_ARG(bool, true), Q_ARG(QString, QStringLiteral("SSH 已连接")), Q_ARG(quint64, generation)));
        QCOMPARE(credentials.saveCalls, 0);
        const auto count = requests.size();
        session.connectWithPassword(QStringLiteral("stale-password"), true);
        QCOMPARE(requests.size(), count);
        generation = begin();
        credentials.failSaves = true;
        QVERIFY(QMetaObject::invokeMethod(&session, "handleConnectionChanged", Qt::DirectConnection,
            Q_ARG(bool, true), Q_ARG(QString, QStringLiteral("SSH 已连接")), Q_ARG(quint64, generation)));
        QVERIFY(session.isConnected()); // Remembering is optional, login is not blocked.
        QCOMPARE(notices.size(), 1);
        QCOMPARE(repository.loadServers().first().credentialRef, profile.credentialRef);
        credentials.failSaves = false;
        session.connectTo(profile);
        session.connectWithPassword(QStringLiteral("session-only"), false);
        generation = requests.last().at(1).toULongLong();
        const auto saves = credentials.saveCalls;
        QVERIFY(QMetaObject::invokeMethod(&session, "handleConnectionChanged", Qt::DirectConnection,
            Q_ARG(bool, true), Q_ARG(QString, QStringLiteral("SSH 已连接")), Q_ARG(quint64, generation)));
        QCOMPARE(credentials.saveCalls, saves);
        generation = begin();
        profile.host = QStringLiteral("192.0.2.20");
        QVERIFY(repository.saveServer(profile)); // Host edited while authentication was in flight.
        QVERIFY(QMetaObject::invokeMethod(&session, "handleConnectionChanged", Qt::DirectConnection,
            Q_ARG(bool, true), Q_ARG(QString, QStringLiteral("SSH 已连接")), Q_ARG(quint64, generation)));
        QCOMPARE(credentials.saveCalls, saves);
        QCOMPARE(repository.loadServers().first().host, profile.host);
    }

    void connectionTestRequestsSshPasswordInline()
    {
        QTemporaryDir directory;
        noxshell::ServerRepository repository(directory.filePath(QStringLiteral("silent-test.sqlite3")), false);
        QVERIFY(repository.initialize());
        MemoryCredentialStore credentials;
        credentials.failLoads = true;
        noxshell::ServerProfile profile;
        profile.id = QStringLiteral("silent-dialog");
        profile.name = profile.id;
        profile.host = QStringLiteral("192.0.2.10");
        profile.user = QStringLiteral("test");
        profile.connectionMode = noxshell::ConnectionMode::Ssh;
        profile.credentialRef = QStringLiteral("server/silent-dialog");
        noxshell::ui::ServerDialog dialog(profile);
        dialog.setConnectionServices(&repository, &credentials);
        dialog.show();
        auto *test = dialog.findChild<QPushButton *>(QStringLiteral("dialogTestConnectionButton"));
        auto *password = dialog.findChild<QLineEdit *>(QStringLiteral("passwordEditor"));
        QVERIFY(test && password);
        QVERIFY(!dialog.findChild<QPushButton *>(QStringLiteral("dialogAuthorizeCredentialsButton")));
        QCOMPARE(credentials.loadCalls, 0);
        test->click();
        QCOMPARE(credentials.loadCalls, 1);
        QVERIFY(test->isEnabled());
        QVERIFY(!dialog.findChild<QProgressDialog *>());
        QVERIFY(!dialog.findChild<QMessageBox *>());
        QVERIFY(password->text().isEmpty());
    }

    void rdpUnreadableCredentialOffersRemotePasswordEditor()
    {
        QTemporaryDir directory;
        MemoryCredentialStore credentials;
        credentials.failLoads = true;
        noxshell::ui::MainWindow window(directory.filePath(QStringLiteral("silent-rdp.sqlite3")), nullptr, &credentials);
        window.show();
        auto *sidebar = window.findChild<noxshell::ui::HostSidebar *>();
        QVERIFY(sidebar);
        noxshell::ServerProfile profile;
        profile.id = QStringLiteral("silent-rdp");
        profile.name = profile.id;
        profile.host = QStringLiteral("192.0.2.10");
        profile.user = QStringLiteral("test");
        profile.connectionMode = noxshell::ConnectionMode::Rdp;
        profile.credentialRef = QStringLiteral("rdp/silent-rdp");
        auto *enter = window.findChild<QPushButton *>(QStringLiteral("rdpEnterPasswordButton"));
        QVERIFY(enter);
        sidebar->serverConnectRequested(profile);
        QCOMPARE(credentials.loadCalls, 1);
        QVERIFY(enter->isVisible());
        bool edited = false;
        QTimer::singleShot(0, &window, [&] {
            if (auto *dialog = window.findChild<noxshell::ui::RdpDialog *>()) {
                edited = true;
                dialog->reject(); // Never launch an actual RDP client.
            }
        });
        enter->click();
        QVERIFY(edited);
        QCOMPARE(credentials.loadCalls, 1);
        QCOMPARE(credentials.saveCalls, 0);
    }

    void repeatedConnectDuringCredentialAuthorizationUsesOneRequest()
    {
        MemoryCredentialStore credentials;
        noxshell::ServerProfile profile;
        profile.id = QStringLiteral("authorization-test");
        profile.name = QStringLiteral("授权测试");
        profile.host = QStringLiteral("192.0.2.10");
        profile.user = QStringLiteral("test-user");
        profile.connectionMode = noxshell::ConnectionMode::Ssh;
        profile.credentialRef = QStringLiteral("server/authorization-test");
        credentials.secrets.insert(profile.credentialRef, {QStringLiteral("synthetic-only"), {}});
        noxshell::ui::TerminalWorkspace workspace(nullptr, &credentials);
        workspace.openOrActivate(profile, false);
        workspace.show();
        auto *session = workspace.findChild<noxshell::SshSession *>();
        QVERIFY(session);
        QObject::disconnect(session, &noxshell::SshSession::connectRequested, nullptr, nullptr);
        QSignalSpy requests(session, &noxshell::SshSession::connectRequested);
        bool connectingDuringAuthorization = false;
        credentials.onLoad = [&] {
            auto *stack = workspace.findChild<QStackedWidget *>(QStringLiteral("terminalSessionStack"));
            connectingDuringAuthorization = stack && stack->currentWidget()
                && stack->currentWidget()->property("terminalConnectionPhase").toInt() == 1;
            QEventLoop authorization;
            QTimer::singleShot(0, &authorization, [&] {
                workspace.openOrActivate(profile, true);
                authorization.quit();
            });
            authorization.exec();
        };
        workspace.openOrActivate(profile, true);
        QCOMPARE(credentials.loadCalls, 1);
        QCOMPARE(requests.size(), 1);
        QVERIFY(connectingDuringAuthorization);
        QVERIFY(workspace.hasConnectingSession(profile.id));
        // Repeated clicks during TCP/authentication must not restart the attempt.
        workspace.openOrActivate(profile, true);
        QCOMPARE(credentials.loadCalls, 1);
        QCOMPARE(requests.size(), 1);
    }

    void canceledCredentialAuthorizationCannotStartSshLater()
    {
        MemoryCredentialStore credentials;
        noxshell::SshSession session(nullptr, &credentials);
        QObject::disconnect(&session, &noxshell::SshSession::connectRequested, nullptr, nullptr);
        QSignalSpy requests(&session, &noxshell::SshSession::connectRequested);
        noxshell::ServerProfile profile;
        profile.connectionMode = noxshell::ConnectionMode::Ssh;
        profile.host = QStringLiteral("192.0.2.10");
        profile.user = QStringLiteral("test-user");
        profile.credentialRef = QStringLiteral("server/canceled-authorization");
        credentials.secrets.insert(profile.credentialRef, {QStringLiteral("synthetic-only"), {}});
        credentials.onLoad = [&] { session.disconnectFromHost(); };
        session.connectTo(profile);
        QCOMPARE(requests.size(), 0);
        session.connectTo(profile);
        QCOMPARE(requests.size(), 1);
        QCOMPARE(credentials.loadCalls, 2);
    }

    void closingTabDuringAuthorizationDiscardsItsResult()
    {
        MemoryCredentialStore credentials;
        noxshell::ServerProfile profile;
        profile.id = QStringLiteral("closed-authorization");
        profile.host = QStringLiteral("192.0.2.10");
        profile.user = QStringLiteral("test-user");
        profile.connectionMode = noxshell::ConnectionMode::Ssh;
        profile.credentialRef = QStringLiteral("server/closed-authorization");
        credentials.secrets.insert(profile.credentialRef, {QStringLiteral("synthetic-only"), {}});
        noxshell::ui::TerminalWorkspace workspace(nullptr, &credentials);
        workspace.openOrActivate(profile, false);
        auto *session = workspace.findChild<noxshell::SshSession *>();
        QVERIFY(session);
        QObject::disconnect(session, &noxshell::SshSession::connectRequested, nullptr, nullptr);
        QSignalSpy requests(session, &noxshell::SshSession::connectRequested);
        credentials.onLoad = [&] {
            workspace.closeServer(profile.id);
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        };
        workspace.openOrActivate(profile, true);
        QCOMPARE(requests.size(), 0);
        QCOMPARE(workspace.sessionCount(), 0);
    }

    void localRememberedCredentialSurvivesRepositoryAndSessionRestart()
    {
#ifdef Q_OS_MACOS
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto database = directory.filePath(QStringLiteral("local-restart.sqlite3"));
        const auto vault = directory.filePath(QStringLiteral("vault"));
        const auto password = QStringLiteral("synthetic-upgrade-once");
        QString savedReference;
        {
            noxshell::ServerRepository repository(database, false);
            QVERIFY(repository.initialize());
            noxshell::CredentialStore credentials(vault, noxshell::CredentialStore::LegacyReader{}, nullptr);
            noxshell::ServerProfile profile;
            profile.id = QStringLiteral("local-restart");
            profile.name = profile.id;
            profile.host = QStringLiteral("192.0.2.10");
            profile.user = QStringLiteral("test");
            profile.connectionMode = noxshell::ConnectionMode::Ssh;
            profile.credentialRef = QStringLiteral("old-unreadable-reference");
            QVERIFY(repository.saveServer(profile));
            noxshell::SshSession session(&repository, &credentials);
            QObject::disconnect(&session, &noxshell::SshSession::connectRequested, nullptr, nullptr);
            QSignalSpy requests(&session, &noxshell::SshSession::connectRequested);
            QSignalSpy prompts(&session, &noxshell::SshSession::passwordRequired);
            QSignalSpy notices(&session, &noxshell::SshSession::credentialSaveNotice);
            session.connectTo(profile);
            QCOMPARE(prompts.size(), 1);
            session.connectWithPassword(password, true);
            QCOMPARE(requests.size(), 1);
            // Simulated authentication result; transport is disconnected above.
            const auto generation = requests.last().at(1).toULongLong();
            QVERIFY(QMetaObject::invokeMethod(&session, "handleConnectionChanged", Qt::DirectConnection,
                Q_ARG(bool, true), Q_ARG(QString, QStringLiteral("SSH 已连接")), Q_ARG(quint64, generation)));
            QCOMPARE(notices.size(), 0);
            savedReference = repository.loadServers().first().credentialRef;
            QVERIFY(savedReference != profile.credentialRef);
            QCOMPARE(credentials.load(savedReference).password, password);
        }
        // No shared store/session/repository objects and no cached password.
        for (int restart = 0; restart < 2; ++restart) {
            noxshell::ServerRepository repository(database, false);
            QVERIFY(repository.initialize());
            int legacyCalls = 0;
            noxshell::CredentialStore credentials(vault, [&](const QString &, QByteArray &, QString &, bool &) { ++legacyCalls; return false; });
            const auto profile = repository.loadServers().first();
            QCOMPARE(profile.credentialRef, savedReference);
            QVERIFY(profile.password.isEmpty());
            noxshell::SshSession session(&repository, &credentials);
            QObject::disconnect(&session, &noxshell::SshSession::connectRequested, nullptr, nullptr);
            QSignalSpy requests(&session, &noxshell::SshSession::connectRequested);
            QSignalSpy prompts(&session, &noxshell::SshSession::passwordRequired);
            session.connectTo(profile);
            QCOMPARE(prompts.size(), 0);
            QCOMPARE(legacyCalls, 0);
            QCOMPARE(requests.size(), 1);
            QCOMPARE(qvariant_cast<noxshell::ServerProfile>(requests.first().at(0)).password, password);
        }
        QFile databaseFile(database);
        QVERIFY(databaseFile.open(QIODevice::ReadOnly));
        QVERIFY(!databaseFile.readAll().contains(password.toUtf8()));
#else
        QSKIP("macOS-only local credential backend");
#endif
    }

    void credentialFailureIsVisibleAndCanBeRetried()
    {
        MemoryCredentialStore credentials;
        credentials.failLoads = true;
        noxshell::ServerProfile profile;
        profile.id = QStringLiteral("denied-authorization");
        profile.host = QStringLiteral("192.0.2.10");
        profile.user = QStringLiteral("test-user");
        profile.connectionMode = noxshell::ConnectionMode::Ssh;
        profile.credentialRef = QStringLiteral("server/denied-authorization");
        noxshell::ui::TerminalWorkspace workspace(nullptr, &credentials);
        workspace.openOrActivate(profile, false);
        auto *session = workspace.findChild<noxshell::SshSession *>();
        auto *output = workspace.findChild<noxshell::ui::TerminalView *>();
        QVERIFY(session);
        QVERIFY(output);
        QObject::disconnect(session, &noxshell::SshSession::connectRequested, nullptr, nullptr);
        QSignalSpy requests(session, &noxshell::SshSession::connectRequested);
        workspace.openOrActivate(profile, true);
        QCOMPARE(requests.size(), 0);
        QVERIFY(workspace.findChild<QLineEdit *>(QStringLiteral("terminalConnectionPassword")));
        credentials.failLoads = false;
        credentials.secrets.insert(profile.credentialRef, {QStringLiteral("synthetic-only"), {}});
        workspace.openOrActivate(profile, true);
        QCOMPARE(requests.size(), 1);
        QCOMPARE(credentials.loadCalls, 2);
    }

    void sshCredentialLoadingPreservesExplicitInputAndStopsOnFailure()
    {
        MemoryCredentialStore credentials;
        const auto exactPassword = QStringLiteral("  pass。中文é！‘’\u00a0🔑  ");
        const auto reference = QStringLiteral("server/credential-regression");
        credentials.secrets.insert(reference, {exactPassword, QStringLiteral("密钥。口令 ")});
        noxshell::SshSession session(nullptr, &credentials);
        // Observe the request before the transport without opening any socket.
        QObject::disconnect(&session, &noxshell::SshSession::connectRequested, nullptr, nullptr);
        QSignalSpy requests(&session, &noxshell::SshSession::connectRequested);
        QSignalSpy states(&session, &noxshell::SshSession::connectionChanged);
        noxshell::ServerProfile profile;
        profile.connectionMode = noxshell::ConnectionMode::Ssh;
        profile.authentication = noxshell::AuthenticationMethod::Password;
        profile.host = QStringLiteral("192.0.2.10");
        profile.user = QStringLiteral("root");
        profile.credentialRef = reference;
        profile.password = QStringLiteral("explicit。新密码 ");
        credentials.failLoads = true;
        session.connectTo(profile);
        QCOMPARE(credentials.loadCalls, 0);
        QCOMPARE(requests.count(), 1);
        QCOMPARE(qvariant_cast<noxshell::ServerProfile>(requests.takeFirst().at(0)).password.toUtf8(), profile.password.toUtf8());

        profile.password.clear();
        credentials.failLoads = false;
        session.connectTo(profile);
        QCOMPARE(credentials.loadCalls, 1);
        QCOMPARE(requests.count(), 1);
        QCOMPARE(qvariant_cast<noxshell::ServerProfile>(requests.takeFirst().at(0)).password.toUtf8(), exactPassword.toUtf8());

        credentials.failLoads = true;
        session.connectTo(profile);
        QCOMPARE(requests.count(), 0);
        QVERIFY(states.last().at(1).toString().contains(QStringLiteral("SSH 密码")));

        profile.authentication = noxshell::AuthenticationMethod::PrivateKey;
        profile.keyPassphrase = QStringLiteral("explicit。私钥 ");
        const auto loadsBeforeExplicitKey = credentials.loadCalls;
        session.connectTo(profile);
        QCOMPARE(credentials.loadCalls, loadsBeforeExplicitKey);
        QCOMPARE(qvariant_cast<noxshell::ServerProfile>(requests.takeFirst().at(0)).keyPassphrase, profile.keyPassphrase);

        profile.keyPassphrase.clear();
        credentials.failLoads = false;
        session.connectTo(profile);
        QCOMPARE(qvariant_cast<noxshell::ServerProfile>(requests.takeFirst().at(0)).keyPassphrase,
            QStringLiteral("密钥。口令 "));

        credentials.failLoads = true;
        profile.authentication = noxshell::AuthenticationMethod::SshAgent;
        const auto loadsBeforeAgent = credentials.loadCalls;
        session.connectTo(profile);
        QCOMPARE(credentials.loadCalls, loadsBeforeAgent);
        QCOMPARE(requests.count(), 1);
    }

    void newServerCredentialsRoundTripAndFailedEditDoesNotOverwrite()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        MemoryCredentialStore credentials;
        noxshell::ui::MainWindow window(directory.filePath(QStringLiteral("credentials.sqlite3")), nullptr, &credentials);
        auto *sidebar = window.findChild<noxshell::ui::HostSidebar *>();
        auto *repository = window.findChild<noxshell::ServerRepository *>();
        QVERIFY(sidebar);
        QVERIFY(repository);
        const auto typedPassword = QStringLiteral("  ＳＳＨ。password！‘’\u00a0  ");
        const auto exactPassword = QStringLiteral("  SSH.password!''   ");
        bool populated = false;
        QTimer::singleShot(0, &window, [&] {
            auto *dialog = window.findChild<noxshell::ui::ServerDialog *>();
            if (!dialog) return;
            dialog->findChild<QLineEdit *>(QStringLiteral("nameEditor"))->setText(QStringLiteral("credential-round-trip"));
            dialog->findChild<QLineEdit *>(QStringLiteral("hostEditor"))->setText(QStringLiteral("192.0.2.11"));
            dialog->findChild<QLineEdit *>(QStringLiteral("userEditor"))->setText(QStringLiteral("root"));
            dialog->findChild<QLineEdit *>(QStringLiteral("passwordEditor"))->insert(typedPassword);
            populated = true;
            dialog->findChild<QPushButton *>(QStringLiteral("primaryButton"))->click();
        });
        sidebar->addServerRequested();
        QVERIFY(populated);
        QCOMPARE(credentials.saveCalls, 1);
        const auto profiles = repository->loadServers();
        const auto found = std::find_if(profiles.cbegin(), profiles.cend(), [](const auto &profile) {
            return profile.name == QStringLiteral("credential-round-trip");
        });
        QVERIFY(found != profiles.cend());
        const auto saved = *found;
        QVERIFY(!saved.id.isEmpty());
        QVERIFY(!saved.credentialRef.isEmpty());
        QVERIFY(saved.password.isEmpty());
        QCOMPARE(credentials.secrets.value(saved.credentialRef).password.toUtf8(), exactPassword.toUtf8());

        noxshell::SshSession session(repository, &credentials);
        QObject::disconnect(&session, &noxshell::SshSession::connectRequested, nullptr, nullptr);
        QSignalSpy requests(&session, &noxshell::SshSession::connectRequested);
        session.connectTo(saved);
        QCOMPARE(requests.count(), 1);
        QCOMPARE(qvariant_cast<noxshell::ServerProfile>(requests.takeFirst().at(0)).password.toUtf8(), exactPassword.toUtf8());

        credentials.failLoads = true;
        bool sawFailure = false;
        const auto readsBeforeMetadataEdit = credentials.loadCalls;
        QTimer::singleShot(0, &window, [&] {
            auto *dialog = window.findChild<noxshell::ui::ServerDialog *>();
            if (!dialog) return;
            dialog->findChild<QLineEdit *>(QStringLiteral("nameEditor"))->setText(QStringLiteral("renamed-without-keychain"));
            QTimer::singleShot(0, &window, [&] {
                for (auto *widget : QApplication::topLevelWidgets()) {
                    if (auto *message = qobject_cast<QMessageBox *>(widget)) {
                        sawFailure = message->text().contains(QStringLiteral("未覆盖"));
                        message->accept();
                    }
                }
            });
            dialog->findChild<QPushButton *>(QStringLiteral("primaryButton"))->click();
        });
        sidebar->serverEditRequested(saved);
        QVERIFY(!sawFailure);
        QCOMPARE(credentials.loadCalls, readsBeforeMetadataEdit);
        QCOMPARE(credentials.saveCalls, 1);
        QCOMPARE(credentials.secrets.value(saved.credentialRef).password.toUtf8(), exactPassword.toUtf8());
        for (const auto &profile : repository->loadServers()) {
            if (profile.id == saved.id) {
                QCOMPARE(profile.name, QStringLiteral("renamed-without-keychain"));
                QCOMPARE(profile.credentialRef, saved.credentialRef);
            }
        }
        const auto replacement = QStringLiteral("new synthetic SSH password");
        QTimer::singleShot(0, &window, [&] {
            auto *dialog = window.findChild<noxshell::ui::ServerDialog *>();
            if (!dialog) return;
            dialog->findChild<QLineEdit *>(QStringLiteral("passwordEditor"))->setText(replacement);
            dialog->findChild<QPushButton *>(QStringLiteral("primaryButton"))->click();
        });
        sidebar->serverEditRequested(saved);
        QCOMPARE(credentials.loadCalls, readsBeforeMetadataEdit);
        QCOMPARE(credentials.saveCalls, 2);
        QCOMPARE(credentials.secrets.value(saved.credentialRef).password, exactPassword);
        for (const auto &profile : repository->loadServers()) {
            if (profile.id != saved.id) continue;
            QVERIFY(profile.credentialRef != saved.credentialRef);
            QCOMPARE(credentials.secrets.value(profile.credentialRef).password, replacement);
        }
    }

    void agentCanSwitchToUnencryptedPrivateKeyWithoutLoadingMissingCredentials()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        MemoryCredentialStore credentials;
        credentials.failLoads = true;
        noxshell::ui::MainWindow window(directory.filePath(QStringLiteral("agent-to-key.sqlite3")), nullptr, &credentials);
        auto *sidebar = window.findChild<noxshell::ui::HostSidebar *>();
        auto *repository = window.findChild<noxshell::ServerRepository *>();
        QVERIFY(sidebar);
        QVERIFY(repository);
        noxshell::ServerProfile agent;
        agent.id = QStringLiteral("agent-to-key");
        agent.name = QStringLiteral("agent-to-key");
        agent.host = QStringLiteral("127.0.0.1");
        agent.port = 1;
        agent.user = QStringLiteral("root");
        agent.connectionMode = noxshell::ConnectionMode::Ssh;
        agent.authentication = noxshell::AuthenticationMethod::SshAgent;
        agent.privateKeyPath = directory.filePath(QStringLiteral("unencrypted-key"));
        agent.credentialRef = QStringLiteral("server/agent-to-key");
        QVERIFY(repository->saveServer(agent));
        sidebar->addServer(agent);

        bool unexpectedFailure = false;
        QTimer dismissMessages;
        connect(&dismissMessages, &QTimer::timeout, &window, [&] {
            for (auto *widget : QApplication::topLevelWidgets()) {
                if (auto *message = qobject_cast<QMessageBox *>(widget)) {
                    unexpectedFailure = true;
                    message->accept();
                }
            }
        });
        dismissMessages.start(1);

        noxshell::ui::ServerDialog testDialog(agent);
        testDialog.setConnectionServices(repository, &credentials);
        auto *testAuthentication = testDialog.findChild<QComboBox *>(QStringLiteral("authenticationEditor"));
        testAuthentication->setCurrentIndex(testAuthentication->findData(static_cast<int>(noxshell::AuthenticationMethod::PrivateKey)));
        auto *testButton = testDialog.findChild<QPushButton *>(QStringLiteral("dialogTestConnectionButton"));
        testButton->click();
        QVERIFY(!unexpectedFailure);
        QCOMPARE(credentials.loadCalls, 0);
        auto *progress = testDialog.findChild<QProgressDialog *>();
        QVERIFY(progress);
        auto *session = progress->findChild<noxshell::SshSession *>();
        QVERIFY(session);
        QCOMPARE(session->profile().authentication, noxshell::AuthenticationMethod::PrivateKey);
        QVERIFY(session->profile().keyPassphrase.isEmpty());
        QVERIFY(session->profile().credentialRef.isEmpty());
        QVERIFY(QMetaObject::invokeMethod(progress, "canceled", Qt::DirectConnection));
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

        bool edited = false;
        QTimer::singleShot(0, &window, [&] {
            auto *dialog = window.findChild<noxshell::ui::ServerDialog *>();
            if (!dialog) return;
            auto *authentication = dialog->findChild<QComboBox *>(QStringLiteral("authenticationEditor"));
            authentication->setCurrentIndex(authentication->findData(static_cast<int>(noxshell::AuthenticationMethod::PrivateKey)));
            edited = true;
            dialog->findChild<QPushButton *>(QStringLiteral("primaryButton"))->click();
        });
        sidebar->serverEditRequested(agent);
        QVERIFY(edited);
        QVERIFY(!unexpectedFailure);
        QCOMPARE(credentials.loadCalls, 0);
        QCOMPARE(credentials.saveCalls, 1);
        auto privateKeyProfile = agent;
        for (const auto &profile : repository->loadServers()) {
            if (profile.id == agent.id) privateKeyProfile = profile;
        }
        QCOMPARE(privateKeyProfile.authentication, noxshell::AuthenticationMethod::PrivateKey);
        QVERIFY(privateKeyProfile.credentialRef != agent.credentialRef);
        QVERIFY(credentials.secrets.contains(privateKeyProfile.credentialRef));
        QVERIFY(credentials.secrets.value(privateKeyProfile.credentialRef).keyPassphrase.isEmpty());

        // An existing private key still needs its saved passphrase; a genuine
        // credential-store read error must not be treated as an empty passphrase.
        noxshell::ui::ServerDialog existingKeyDialog(privateKeyProfile);
        existingKeyDialog.setConnectionServices(repository, &credentials);
        existingKeyDialog.findChild<QPushButton *>(QStringLiteral("dialogTestConnectionButton"))->click();
        QVERIFY(!unexpectedFailure); // Inline server-password guidance, no modal authorization.
        QCOMPARE(credentials.loadCalls, 1);
        QVERIFY(!existingKeyDialog.findChild<QProgressDialog *>());
        QCOMPARE(credentials.saveCalls, 1);

        unexpectedFailure = false;
        QTimer::singleShot(0, &window, [&] {
            auto *dialog = window.findChild<noxshell::ui::ServerDialog *>();
            if (!dialog) return;
            dialog->findChild<QLineEdit *>(QStringLiteral("nameEditor"))->setText(QStringLiteral("new-unencrypted-key"));
            dialog->findChild<QLineEdit *>(QStringLiteral("hostEditor"))->setText(QStringLiteral("127.0.0.1"));
            dialog->findChild<QLineEdit *>(QStringLiteral("userEditor"))->setText(QStringLiteral("root"));
            auto *authentication = dialog->findChild<QComboBox *>(QStringLiteral("authenticationEditor"));
            authentication->setCurrentIndex(authentication->findData(static_cast<int>(noxshell::AuthenticationMethod::PrivateKey)));
            dialog->findChild<QPushButton *>(QStringLiteral("primaryButton"))->click();
        });
        sidebar->addServerRequested();
        QVERIFY(!unexpectedFailure);
        QCOMPARE(credentials.loadCalls, 1);
        QCOMPARE(credentials.saveCalls, 2);
        dismissMessages.stop();
    }

    void serverDialogOffersConnectionTestBeforeSave()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        noxshell::ServerRepository repository(directory.filePath(QStringLiteral("dialog-test.sqlite3")), false);
        QVERIFY(repository.initialize());
        MemoryCredentialStore credentialStore;

        noxshell::ui::ServerDialog addDialog;
        auto *addTestButton = addDialog.findChild<QPushButton *>(QStringLiteral("dialogTestConnectionButton"));
        auto *addStatus = addDialog.findChild<QLabel *>(QStringLiteral("connectionTestStatus"));
        auto *passwordEditor = addDialog.findChild<QLineEdit *>(QStringLiteral("passwordEditor"));
        auto *passwordReveal = addDialog.findChild<QAction *>(QStringLiteral("passwordRevealAction"));
        auto *passwordHint = addDialog.findChild<QLabel *>(QStringLiteral("passwordSourceHint"));
        QVERIFY(addTestButton);
        QVERIFY(addStatus);
        QVERIFY(passwordEditor);
        QVERIFY(passwordReveal);
        QVERIFY(passwordHint);
        QCOMPARE(passwordEditor->echoMode(), QLineEdit::Password);
        const auto exactPassword = QStringLiteral("  abc.SSH!'' 123  ");
        passwordEditor->insert(QStringLiteral("  abc。ＳＳＨ！‘’\u00a0１２３  "));
        QCOMPARE(passwordEditor->text(), exactPassword);
        QCOMPARE(addDialog.profile().password.toUtf8(), exactPassword.toUtf8());
        QVERIFY(passwordHint->text().contains(QStringLiteral("半角空格不变")));
        auto *passphraseEditor = addDialog.findChild<QLineEdit *>(QStringLiteral("passphraseEditor"));
        QVERIFY(passphraseEditor);
        passphraseEditor->insert(QStringLiteral("  abc。ＳＳＨ！‘’\u00a0１２３  "));
        QCOMPARE(addDialog.profile().keyPassphrase.toUtf8(), exactPassword.toUtf8());
        passwordEditor->clear();
        passwordEditor->insert(QStringLiteral("temporary-password"));
        QVERIFY(!passwordReveal->icon().isNull());
        passwordReveal->trigger();
        QCOMPARE(passwordEditor->echoMode(), QLineEdit::Normal);
        QVERIFY(passwordHint->text().contains(QStringLiteral("当前输入")));
        QVERIFY(!addTestButton->isEnabled());
        addDialog.setConnectionServices(&repository, &credentialStore);
        addDialog.setAvailableGroups({QStringLiteral("生产环境"), QStringLiteral("测试环境")});
        addDialog.setInitialGroup(QStringLiteral("测试环境"));
        QVERIFY(addTestButton->isEnabled());
        QCOMPARE(addDialog.findChild<QPushButton *>(QStringLiteral("primaryButton"))->text(), QStringLiteral("保存主机"));

        auto *nameEditor = addDialog.findChild<QLineEdit *>(QStringLiteral("nameEditor"));
        auto *hostEditorForAdd = addDialog.findChild<QLineEdit *>(QStringLiteral("hostEditor"));
        auto *portEditorForAdd = addDialog.findChild<QSpinBox *>(QStringLiteral("portEditor"));
        auto *userEditor = addDialog.findChild<QLineEdit *>(QStringLiteral("userEditor"));
        auto *authenticationEditor = addDialog.findChild<QComboBox *>(QStringLiteral("authenticationEditor"));
        auto *groupEditor = addDialog.findChild<QComboBox *>(QStringLiteral("groupEditor"));
        QVERIFY(nameEditor);
        QVERIFY(hostEditorForAdd);
        QVERIFY(portEditorForAdd);
        QVERIFY(userEditor);
        QVERIFY(authenticationEditor);
        QVERIFY(groupEditor);
        QVERIFY(!groupEditor->isEditable());
        QCOMPARE(groupEditor->currentText(), QStringLiteral("测试环境"));
        QCOMPARE(groupEditor->currentData().toString(), QStringLiteral("测试环境"));
        QVERIFY(groupEditor->findText(QStringLiteral("不设置分组（可选）")) >= 0);
        QVERIFY(groupEditor->findText(QStringLiteral("生产环境")) >= 0);
        QVERIFY(groupEditor->findText(QStringLiteral("测试环境")) >= 0);
        addDialog.show();
        QCoreApplication::processEvents();
        auto *endpointRow = addDialog.findChild<QWidget *>(QStringLiteral("endpointEditorRow"));
        QVERIFY(endpointRow);
        QCOMPARE(hostEditorForAdd->mapTo(endpointRow, QPoint{}).y(),
            portEditorForAdd->mapTo(endpointRow, QPoint{}).y());
        QVERIFY(hostEditorForAdd->geometry().right() < portEditorForAdd->geometry().left());
        QCOMPARE(endpointRow->geometry().left(), authenticationEditor->geometry().left());
        QCOMPARE(endpointRow->width(), authenticationEditor->width());

        // 失败完成后测试按钮必须立即恢复，并允许下一次点击继续创建测试会话。
        nameEditor->setText(QStringLiteral("retry-test"));
        hostEditorForAdd->setText(QStringLiteral("127.0.0.1"));
        portEditorForAdd->setValue(1);
        userEditor->setText(QStringLiteral("root"));
        passwordEditor->setText(QStringLiteral("retry-password"));
        QSignalSpy testClicks(addTestButton, &QPushButton::clicked);
        for (int attempt = 1; attempt <= 2; ++attempt) {
            QTest::mouseClick(addTestButton, Qt::LeftButton);
            QCOMPARE(testClicks.count(), attempt);
            QVERIFY(!addTestButton->isEnabled());
            auto *progress = addDialog.findChild<QProgressDialog *>();
            QVERIFY(progress);
            auto *testSession = progress->findChild<noxshell::SshSession *>();
            QVERIFY(testSession);
            QTimer::singleShot(0, [] {
                for (auto *widget : QApplication::topLevelWidgets()) {
                    if (auto *message = qobject_cast<QMessageBox *>(widget)) message->accept();
                }
            });
            QVERIFY(QMetaObject::invokeMethod(testSession, "connectionChanged", Qt::DirectConnection,
                Q_ARG(bool, false), Q_ARG(QString, QStringLiteral("SSH 连接失败：回归测试"))));
            QTRY_VERIFY_WITH_TIMEOUT(addTestButton->isEnabled(), 1000);
            QCOMPARE(addTestButton->text(), QStringLiteral("连接测试"));
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        }
        addDialog.hide();

        noxshell::ServerProfile profile;
        profile.id = QStringLiteral("edit-test");
        profile.name = QStringLiteral("test-host");
        profile.host = QStringLiteral("192.0.2.10");
        profile.port = 22;
        profile.user = QStringLiteral("root");
        profile.authentication = noxshell::AuthenticationMethod::Password;
        profile.credentialRef = QStringLiteral("server/edit-test");
        profile.expectedFingerprint = QStringLiteral("SHA256:old-endpoint-fingerprint");
        noxshell::ui::ServerDialog editDialog(profile);
        editDialog.setConnectionServices(&repository, &credentialStore);
        auto *editTestButton = editDialog.findChild<QPushButton *>(QStringLiteral("dialogTestConnectionButton"));
        QVERIFY(editTestButton);
        QVERIFY(editTestButton->isEnabled());
        auto *hostEditor = editDialog.findChild<QLineEdit *>(QStringLiteral("hostEditor"));
        auto *portEditor = editDialog.findChild<QSpinBox *>(QStringLiteral("portEditor"));
        auto *fingerprintEditor = editDialog.findChild<QLineEdit *>(QStringLiteral("fingerprintEditor"));
        QVERIFY(hostEditor);
        QVERIFY(portEditor);
        QVERIFY(fingerprintEditor);
        QCOMPARE(fingerprintEditor->text(), profile.expectedFingerprint);
        hostEditor->setText(QStringLiteral("198.51.100.25"));
        QVERIFY(fingerprintEditor->text().isEmpty());
        QVERIFY(editDialog.profile().expectedFingerprint.isEmpty());
        QVERIFY(fingerprintEditor->placeholderText().contains(QStringLiteral("重新确认")));
        QVERIFY(editDialog.findChild<QLabel *>(QStringLiteral("passwordSourceHint"))->text().contains(QStringLiteral("已保存")));
        QCOMPARE(editDialog.findChild<QPushButton *>(QStringLiteral("primaryButton"))->text(), QStringLiteral("保存修改"));
    }
};

int main(int argc, char **argv)
{
    if(argc==3 && QString::fromLocal8Bit(argv[1])==QStringLiteral("--agent-mcp"))
        return noxshell::runAgentMcpStdio(argc,argv,QString::fromLocal8Bit(argv[2]));
    // Native probes exercise composition/Esc only; source policy uses a fake
    // backend above, so tests never switch the user's real keyboard layout.
    qputenv("NOXSHELL_DISABLE_TERMINAL_INPUT_SOURCE_SWITCHING", "1");
    noxshell::ui::Application app(argc, argv);
#ifdef Q_OS_MACOS
    if (app.arguments().size() == 4 && app.arguments().at(1) == QStringLiteral("--silent-keychain-probe")) {
        const auto reference = app.arguments().at(2);
        if (!reference.startsWith(QStringLiteral("noxshell-test-legacy-"))
            || QUuid(reference.mid(21)).isNull()) return 2;
        Boolean before = false;
        if (SecKeychainGetUserInteractionAllowed(&before) != errSecSuccess || !before) return 3;
        noxshell::CredentialStore store(app.arguments().at(3), nullptr);
        QElapsedTimer elapsed;
        elapsed.start();
        for (int attempt = 0; attempt < 3; ++attempt) {
            const auto secret = store.load(reference);
            if (!secret.password.isEmpty() || !secret.keyPassphrase.isEmpty() || !store.authorizationRequired()) return 4;
            Boolean after = false;
            if (SecKeychainGetUserInteractionAllowed(&after) != errSecSuccess || after != before) return 5;
        }
        // Writes/deletes must not prompt either, even on an inaccessible item.
        store.save(reference, {QStringLiteral("synthetic-update-only"), {}});
        Boolean after = false;
        if (SecKeychainGetUserInteractionAllowed(&after) != errSecSuccess || after != before) return 7;
        store.remove(reference);
        if (SecKeychainGetUserInteractionAllowed(&after) != errSecSuccess || after != before) return 8;
        return elapsed.elapsed() < 2000 ? 0 : 6;
    }
    if (app.arguments().size() == 5 && app.arguments().at(1) == QStringLiteral("--owned-vault-probe")) {
        const auto reference = app.arguments().at(2);
        if (!reference.startsWith(QStringLiteral("noxshell-test-owned-")) || QUuid(reference.mid(20)).isNull()) return 2;
        Boolean before = false;
        if (SecKeychainGetUserInteractionAllowed(&before) != errSecSuccess || !before) return 3;
        noxshell::CredentialStore store(app.arguments().at(4), noxshell::CredentialStore::LegacyReader{}, nullptr);
        const auto operation = app.arguments().at(3);
        const auto password = QStringLiteral(" synthetic \"你好\" $(); ");
        const auto passphrase = QStringLiteral("synthetic-passphrase");
        bool ok = false;
        if (operation == QStringLiteral("create")) ok = store.save(reference, {password, passphrase});
        else if (operation == QStringLiteral("update")) ok = store.save(reference, {QStringLiteral("updated-synthetic-only"), passphrase});
        else if (operation == QStringLiteral("delete")) ok = store.remove(reference);
        else if (operation == QStringLiteral("read") || operation == QStringLiteral("read-updated")) {
            const auto secret = store.load(reference);
            ok = store.lastError().isEmpty() && secret.keyPassphrase == passphrase
                && secret.password == (operation == QStringLiteral("read") ? password : QStringLiteral("updated-synthetic-only"));
        }
        if (!ok) return 4;
        Boolean after = false;
        if (SecKeychainGetUserInteractionAllowed(&after) != errSecSuccess || after != before) return 5;
        return 0;
    }
#endif
    QApplication::setApplicationName(QStringLiteral("玄壳"));
    QApplication::setOrganizationName(QStringLiteral("NoxShell"));
    QApplication::setApplicationVersion(QString::fromLatin1(NOXSHELL_APP_VERSION));
    QTemporaryDir settingsDirectory;
    if (!settingsDirectory.isValid()) return 2;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDirectory.path());
    QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, settingsDirectory.path());
    noxshell::ui::applyApplicationTheme(noxshell::ui::ThemeMode::Light);
    if (app.arguments().contains(QStringLiteral("--window-lifecycle-probe"))) return runWindowLifecycleProbe(app);
    SmokeTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "SmokeTest.moc"
