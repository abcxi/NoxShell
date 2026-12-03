#include "TerminalPanel.h"
#include "../core/AppSettings.h"
#include <QCompleter>
#include <QStringListModel>
#include <QAbstractItemView>
#include "AppTheme.h"
#include "ServerToolsDialog.h"
#include "SoftwareInstallDialog.h"
#include <QCheckBox>

#include "../core/SshSession.h"
#include "../core/ServerRepository.h"
#include "CommandHistoryPanel.h"
#include "CredentialInput.h"
#include "TerminalView.h"

#include <QHBoxLayout>
#include <QApplication>
#include <QIcon>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QShortcut>
#include <QStackedLayout>
#include <QToolButton>
#include <QShowEvent>
#include <QTimer>
#include <QVBoxLayout>

namespace noxshell::ui {

namespace {
class HistoryCompleter final : public QCompleter {
public:
    using QCompleter::QCompleter;
protected:
    bool eventFilter(QObject *object,QEvent *event) override {
        if(event->type()==QEvent::KeyPress && popup()->isVisible()) {
            auto *key=static_cast<QKeyEvent*>(event);
            const bool tab=AppSettings::value("terminal/completionAccept")=="Tab";
            if(tab && (key->key()==Qt::Key_Return || key->key()==Qt::Key_Enter)) {
                popup()->hide();return false;
            }
            if((tab && key->key()==Qt::Key_Tab) || (!tab && (key->key()==Qt::Key_Return || key->key()==Qt::Key_Enter))) {
                // Do not forward a synthetic Return to QLineEdit: some Qt
                // paths also emit returnPressed and execute the completion.
                const auto index=popup()->currentIndex().isValid()?popup()->currentIndex():completionModel()->index(0,completionColumn());
                if(auto *input=qobject_cast<QLineEdit*>(widget());input && index.isValid()) {
                    input->setText(index.data(completionRole()).toString());input->setCursorPosition(input->text().size());
                }
                popup()->hide();key->accept();return true;
            }
            const bool ctrl=AppSettings::value("terminal/completionCycle")=="ctrl";
#ifdef Q_OS_MACOS
            constexpr auto controlModifier=Qt::MetaModifier;
#else
            constexpr auto controlModifier=Qt::ControlModifier;
#endif
            if(ctrl && key->modifiers()==controlModifier && (key->key()==Qt::Key_N || key->key()==Qt::Key_P)) {
                cycle(key->key()==Qt::Key_N?1:-1);return true;
            }
            if(ctrl && (key->key()==Qt::Key_Up || key->key()==Qt::Key_Down))return true;
            if(!ctrl && key->modifiers()==Qt::NoModifier && (key->key()==Qt::Key_Up || key->key()==Qt::Key_Down)) {
                cycle(key->key()==Qt::Key_Down?1:-1);return true;
            }
        }
        return QCompleter::eventFilter(object,event);
    }
private:
    void cycle(int delta)
    {
        const int count=completionModel()->rowCount();if(count<=0)return;
        int row=popup()->currentIndex().row();
        row=row<0?(delta>0?0:count-1):row+delta;
        if(wrapAround())row=(row+count)%count;else row=qBound(0,row,count-1);
        setCurrentRow(row);popup()->setCurrentIndex(completionModel()->index(row,completionColumn()));
    }
};
bool isConnectionProgress(const QString &message)
{
    return message.startsWith(QStringLiteral("正在"))
        || message.startsWith(QStringLiteral("TCP 连接"))
        || message.startsWith(QStringLiteral("等待确认"));
}
} // namespace

TerminalPanel::TerminalPanel(SshSession *session, ServerRepository *repository, QWidget *parent)
    : QFrame(parent)
    , m_repository(repository)
    , m_session(session)
{
    setObjectName(QStringLiteral("terminalPanel"));

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    m_output = new TerminalView;
    auto *outputContainer = m_outputContainer = new QWidget;
    outputContainer->setObjectName(QStringLiteral("terminalOutputContainer"));
    auto *outputStack = new QStackedLayout(outputContainer);
    // Keep the terminal canvas away from the panel edge without consuming
    // space from the tab bar, command input, or connection status rows.
    outputStack->setContentsMargins(0, 0, 0, 0);
    outputStack->setStackingMode(QStackedLayout::StackAll);
    outputStack->addWidget(m_output);

    m_loadingOverlay = new QWidget;
    m_loadingOverlay->setObjectName(QStringLiteral("terminalLoadingOverlay"));
    auto *overlayLayout = new QVBoxLayout(m_loadingOverlay);
    overlayLayout->setContentsMargins(24, 24, 24, 24);
    overlayLayout->addStretch();
    auto *centerRow = new QHBoxLayout;
    centerRow->addStretch();
    auto *loadingCard = new QFrame;
    loadingCard->setObjectName(QStringLiteral("terminalLoadingCard"));
    loadingCard->setMinimumWidth(330);
    loadingCard->setMaximumWidth(440);
    auto *loadingLayout = new QVBoxLayout(loadingCard);
    loadingLayout->setContentsMargins(22, 17, 22, 17);
    loadingLayout->setSpacing(9);
    auto *loadingTitle = new QLabel(QStringLiteral("正在建立 SSH 连接"));
    loadingTitle->setObjectName(QStringLiteral("terminalLoadingTitle"));
    m_loadingDetail = new QLabel(QStringLiteral("准备连接…"));
    m_loadingDetail->setObjectName(QStringLiteral("terminalLoadingDetail"));
    m_loadingDetail->setAlignment(Qt::AlignCenter);
    m_loadingDetail->setWordWrap(true);
    m_loadingDetail->setTextFormat(Qt::PlainText);
    auto *loadingProgress = new QProgressBar;
    loadingProgress->setObjectName(QStringLiteral("terminalLoadingProgress"));
    loadingProgress->setRange(0, 0);
    loadingProgress->setTextVisible(false);
    loadingProgress->setFixedHeight(4);
    loadingLayout->addWidget(loadingTitle, 0, Qt::AlignCenter);
    loadingLayout->addWidget(m_loadingDetail);
    loadingLayout->addWidget(loadingProgress);
    m_passwordForm = new QWidget;
    auto *passwordLayout = new QVBoxLayout(m_passwordForm);
    passwordLayout->setContentsMargins(0, 0, 0, 0);
    m_connectionPassword = new QLineEdit;
    m_connectionPassword->setObjectName(QStringLiteral("terminalConnectionPassword"));
    m_connectionPassword->setEchoMode(QLineEdit::Password);
    m_rememberPassword = new QCheckBox(QStringLiteral(
#ifdef Q_OS_MACOS
        "记住密码（本地加密，升级保留）"
#else
        "记住密码（系统加密保存）"
#endif
    ));
    m_rememberPassword->setObjectName(QStringLiteral("terminalRememberPassword"));
    m_rememberPassword->setChecked(true);
    m_passwordConnectButton = new QPushButton(QStringLiteral("连接"));
    m_passwordConnectButton->setObjectName(QStringLiteral("terminalPasswordConnectButton"));
    passwordLayout->addWidget(m_connectionPassword);
    auto *passwordInputHint = new QLabel;
    configureAsciiCredentialInput(m_connectionPassword, passwordInputHint);
    passwordLayout->addWidget(passwordInputHint);
    passwordLayout->addWidget(m_rememberPassword);
    passwordLayout->addWidget(m_passwordConnectButton);
    m_passwordForm->hide();
    loadingLayout->addWidget(m_passwordForm);
    connect(m_passwordConnectButton, &QPushButton::clicked, this, [this] {
        if (m_session->profile().authentication == AuthenticationMethod::Password
            && m_connectionPassword->text().isEmpty()) {
            m_connectionPassword->setFocus();
            return;
        }
        const auto password = m_connectionPassword->text();
        m_connectionPassword->clear();
        m_session->connectWithPassword(password, m_rememberPassword->isChecked());
    });
    connect(m_connectionPassword, &QLineEdit::returnPressed, m_passwordConnectButton, &QPushButton::click);
    connect(m_session, &SshSession::passwordRequired, this,
        [this, loadingTitle, loadingProgress](const QString &reason) {
            const auto profile = m_session->profile();
            const bool privateKey = profile.authentication == AuthenticationMethod::PrivateKey;
            loadingTitle->setText(privateKey ? QStringLiteral("输入 SSH 私钥口令") : QStringLiteral("输入 SSH 密码"));
            m_loadingDetail->setText(QStringLiteral("%1@%2:%3\n%4")
                .arg(profile.user, profile.host).arg(profile.port).arg(reason));
            m_connectionPassword->setPlaceholderText(privateKey ? QStringLiteral("私钥口令（无口令可留空）") : QStringLiteral("服务器的 SSH 密码"));
            loadingProgress->hide();
            m_passwordForm->show();
            m_loadingOverlay->show();
            m_loadingOverlay->raise();
            m_connectionPassword->setFocus();
        });
    connect(m_session, &SshSession::connectionChanged, this,
        [this, loadingTitle, loadingProgress](bool, const QString &) {
            m_passwordForm->hide();
            m_connectionPassword->clear();
            loadingTitle->setText(QStringLiteral("正在建立 SSH 连接"));
            loadingProgress->show();
        });
    centerRow->addWidget(loadingCard);
    centerRow->addStretch();
    overlayLayout->addLayout(centerRow);
    overlayLayout->addStretch();
    outputStack->addWidget(m_loadingOverlay);
    m_loadingOverlay->hide();

    m_commandHistory = new CommandHistoryPanel(repository, outputContainer);
    m_commandHistory->setMinimumHeight(0);
    m_commandHistory->hide();
    outputContainer->installEventFilter(this);
    m_closeHistoryShortcut = new QShortcut(QKeySequence(Qt::Key_Escape), this);
    m_closeHistoryShortcut->setObjectName(QStringLiteral("terminalCloseTransientShortcut"));
    m_closeHistoryShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    m_closeHistoryShortcut->setEnabled(false);

    m_inputRow = new QWidget;
    m_inputRow->setObjectName(QStringLiteral("terminalInputRow"));
    auto *inputLayout = new QHBoxLayout(m_inputRow);
    inputLayout->setContentsMargins(0, 0, 5, 0);
    inputLayout->setSpacing(3);
    m_input = new QLineEdit;
    m_input->setObjectName(QStringLiteral("terminalInput"));
    m_input->setAccessibleName(QStringLiteral("命令输入"));
    m_input->setPlaceholderText(QStringLiteral("输入命令…"));
    m_input->setEnabled(false);
    m_output->setEnabled(false);
    m_input->installEventFilter(this);
    // The history tabs accept keyboard focus only. Route mouse focus that
    // bubbles through the history panel back to the command input.
    m_commandHistory->setFocusPolicy(Qt::ClickFocus);
    m_commandHistory->setFocusProxy(m_input);
    m_completionModel=new QStringListModel(this);
    m_completer=new HistoryCompleter(m_completionModel,this);
    m_completer->setCompletionMode(QCompleter::PopupCompletion);
    m_completer->setCaseSensitivity(Qt::CaseInsensitive);
    m_completer->setMaxVisibleItems(8);
    connect(AppSettings::instance(),&AppSettings::changed,this,[this](const QString &key){
        if(key.isEmpty() || key=="terminal/autoComplete" || key=="terminal/prediction"
            || key.startsWith("terminal/completion"))refreshCompletions();
        if (key.isEmpty() || key == "terminal/palette") updateInputRowTheme();
    });
    refreshCompletions();
    m_fileWorkspaceButton = new QToolButton;
    m_fileWorkspaceButton->setObjectName(QStringLiteral("fileWorkspaceToggleButton"));
    m_fileWorkspaceButton->setProperty("terminalFooterButton", true);
    m_fileWorkspaceButton->setProperty("terminalIconResource", QStringLiteral(":/assets/file-panel-hide.svg"));
    m_fileWorkspaceButton->setIconSize(QSize(18, 18));
    m_fileWorkspaceButton->setFixedSize(29, 29);
    m_fileWorkspaceButton->setToolTip(QStringLiteral("隐藏文件管理"));
    inputLayout->addWidget(m_input, 1);
    auto *tools = new QToolButton;
    tools->setObjectName(QStringLiteral("serverToolsButton"));
    tools->setProperty("terminalFooterButton", true);
    tools->setProperty("terminalIconResource", QStringLiteral(":/assets/settings.svg"));
    tools->setIconSize(QSize(18, 18));
    tools->setFixedSize(29, 29);
    tools->setToolTip(QStringLiteral("服务器工具"));
    tools->setAccessibleName(tools->toolTip());
    tools->setToolTipDuration(4000);
    inputLayout->addWidget(tools);
    connect(tools, &QToolButton::clicked, this, [this] {
        if (!m_tools) m_tools = new ServerToolsDialog(m_session, this);
        m_tools->showTools();
    });
    auto *software = new QToolButton;
    software->setObjectName("softwareInstallButton");software->setProperty("terminalFooterButton",true);
    software->setProperty("terminalIconResource",QStringLiteral(":/assets/software-install.svg"));
    software->setIconSize(QSize(18,18));software->setFixedSize(29,29);
    software->setToolTip(QStringLiteral("软件安装"));software->setAccessibleName(QStringLiteral("软件安装"));
    software->setToolTipDuration(4000);inputLayout->addWidget(software);
    connect(software,&QToolButton::clicked,this,[this]{
        if(m_software&&!m_software->belongsToCurrentProfile()){m_software->hide();m_software->deleteLater();m_software=nullptr;}
        if(!m_software)m_software=new SoftwareInstallDialog(m_session,this);
        m_software->showManager();
    });
    inputLayout->addWidget(m_fileWorkspaceButton);

    m_input->setFixedHeight(35);
    m_inputRow->setFixedHeight(35);
    layout->addWidget(outputContainer, 1);
    layout->addWidget(m_inputRow);
    updateInputRowTheme();

    connect(m_input, &QLineEdit::textEdited, m_output, &TerminalView::clearSelection);
    connect(m_input, &QLineEdit::returnPressed, this, &TerminalPanel::submitCommand);
    connect(m_session, &SshSession::outputReceived, this, [this](const QString &text) {
        if (m_session->profile().connectionMode == ConnectionMode::Demo || text.startsWith(QStringLiteral("TCP失败"))
            || text.startsWith(QStringLiteral("SSH")) || text == QStringLiteral("__CLEAR__")) {
            appendOutput(text);
        }
    });
    connect(m_session, &SshSession::rawOutputReceived, m_output, &TerminalView::feedData);
    connect(m_output, &TerminalView::inputGenerated, m_session, &SshSession::sendInput);
    connect(m_output, &TerminalView::fullScreenModeChanged, m_session, &SshSession::setTerminalFullScreen);
    connect(m_output, &TerminalView::commandSubmitted, this, [this](const QString &command) {
        rememberCommand(command);
        emit commandSubmitted(command);
    });
    connect(qApp, &QApplication::focusChanged, this, [this](QWidget *, QWidget *now) {
        if (now == m_input && m_input->isEnabled() && isVisible() && m_commandHistory->isHidden()) {
            m_commandHistory->refresh();
            positionCommandHistory();
            m_commandHistory->show();
            m_commandHistory->raise();
        }
        if (m_commandHistory->isHidden()) return;
        // A menu or dialog opened by the history can briefly take focus before
        // becoming active. Let that transition finish before hiding its owner.
        QTimer::singleShot(0, this, [this] {
            const auto inHistory = [this](const QWidget *widget) {
                for (; widget; widget = widget->parentWidget())
                    if (widget == m_commandHistory) return true;
                return false;
            };
            if (QApplication::focusWidget() == m_input || inHistory(QApplication::focusWidget())
                || inHistory(QApplication::activePopupWidget()) || inHistory(QApplication::activeModalWidget()))
                return;
            m_commandHistory->hide();
        });
    });
    connect(qApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
        if (state != Qt::ApplicationActive) m_commandHistory->hide();
    });
    m_commandHistory->installEventFilter(this);
    connect(m_closeHistoryShortcut, &QShortcut::activated, this, &TerminalPanel::dismissCommandHistory);
    connect(m_commandHistory, &CommandHistoryPanel::closeRequested, this, &TerminalPanel::dismissCommandHistory);
    connect(m_commandHistory, &CommandHistoryPanel::commandSelected, this, [this](const QString &command) {
        // Selecting from history is an editing action, not execution. Replace
        // any draft already in the input, then close the history drawer so the
        // user can review or modify the selected command before pressing Enter.
        m_input->setText(command);
        m_input->setCursorPosition(m_input->text().size());
        dismissCommandHistory();
    });
    connect(m_commandHistory, &CommandHistoryPanel::commandExecutionRequested, this, [this](const QString &command) {
        if (!m_session || !m_session->isConnected()) return;
        m_input->setText(command);
        submitCommand();
    });
    connect(m_fileWorkspaceButton, &QToolButton::clicked, this, &TerminalPanel::fileWorkspaceToggleRequested);
    connect(m_output, &TerminalView::terminalSizeChanged, this,
        [this](int columns, int rows, int pixelWidth, int pixelHeight) {
            m_session->resizeTerminal(columns, rows, pixelWidth, pixelHeight);
        });
    connect(m_session, &SshSession::promptChanged, this, [this](const QString &prompt) {
        m_prompt = prompt;
    });
    connect(m_session, &SshSession::connectionChanged, this, [this](bool connected, const QString &message) {
        if (!connected) m_commandHistory->hide();
        m_input->setEnabled(connected);
        m_output->setEnabled(connected);
        if (connected) {
            hideConnectionLoading();
            m_session->resizeTerminal(m_output->columns(), m_output->rows(), m_output->width(), m_output->height());
            m_output->setFocus();
        } else if (isConnectionProgress(message)) {
            showConnectionLoading(message);
        } else {
            hideConnectionLoading();
        }
    });
}

void TerminalPanel::setServer(const ServerProfile &profile)
{
    m_passwordForm->hide();
    m_connectionPassword->clear();
    m_profile = profile;
    m_commandHistory->setServerId(profile.id);
    refreshCompletions();
    m_output->clear(true);
    m_prompt.clear();
    m_input->clear();
    m_input->setEnabled(false);
    m_output->setEnabled(false);
    hideConnectionLoading();
}

void TerminalPanel::changeEvent(QEvent *event)
{
    QFrame::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange
        || event->type() == QEvent::ApplicationPaletteChange) updateInputRowTheme();
}

void TerminalPanel::updateInputRowTheme()
{
    if (!m_inputRow) return;
    const auto colors = m_output->paletteColors();
    const auto style = terminalInputStyleSheet(colors);
    if (m_inputRow->styleSheet() == style) return;
    m_inputRow->setStyleSheet(style);
    const bool dark = colors.background.lightness() < 128;
    for (auto *button : m_inputRow->findChildren<QToolButton *>()) {
        const auto resource = button->property("terminalIconResource").toString();
        if (!resource.isEmpty()) button->setIcon(terminalToolIcon(resource, dark));
    }
}

void TerminalPanel::setFileWorkspaceVisible(bool visible)
{
    if (!m_fileWorkspaceButton) return;
    const auto resource = visible ? QStringLiteral(":/assets/file-panel-hide.svg")
                                  : QStringLiteral(":/assets/file-panel-show.svg");
    m_fileWorkspaceButton->setProperty("terminalIconResource", resource);
    m_fileWorkspaceButton->setIcon(terminalToolIcon(resource, m_output->paletteColors().background.lightness() < 128));
    m_fileWorkspaceButton->setToolTip(visible ? QStringLiteral("隐藏文件管理")
                                              : QStringLiteral("显示文件管理"));
}

void TerminalPanel::connectToServer(const ServerProfile &profile)
{
    if ((m_session->isConnected() || m_session->isConnecting()) && m_session->profile().id == profile.id) {
        m_output->setFocus();
        return;
    }
    setServer(profile);
    showConnectionLoading(profile.connectionMode == ConnectionMode::Local ? QStringLiteral("正在启动本地连接…")
        : QStringLiteral("正在连接 %1@%2:%3…").arg(profile.user, profile.host).arg(profile.port));
    if (profile.connectionMode == ConnectionMode::Local) {
        QList<QWidget *> ancestors;
        for (auto *widget = static_cast<QWidget *>(m_output); widget; widget = widget->parentWidget()) ancestors.prepend(widget);
        for (auto *widget : ancestors) if (widget->layout()) widget->layout()->activate();
        m_session->resizeTerminal(m_output->columns(), m_output->rows(), m_output->width(), m_output->height());
    }
    m_session->connectTo(profile);
}

void TerminalPanel::updateServer(const ServerProfile &profile)
{
    // Connected sessions retain the profile snapshot used for their SSH
    // handshake. A saved host edit applies only to a newly opened session.
    if (!m_session->isConnected()) setServer(profile);
}

bool TerminalPanel::isConnected() const
{
    return m_session && m_session->isConnected();
}

void TerminalPanel::showEvent(QShowEvent *event)
{
    // Tool dialogs are nonmodal: keep footer names available while they have
    // focus. Qt requires this attribute on the top-level window, not a button.
    window()->setAttribute(Qt::WA_AlwaysShowToolTips);
    QFrame::showEvent(event);
}

void TerminalPanel::hideEvent(QHideEvent *event)
{
    m_commandHistory->hide();
    QFrame::hideEvent(event);
}

void TerminalPanel::positionCommandHistory()
{
    const auto bounds = m_outputContainer->rect();
    const int height = qMin(m_commandHistory->maximumHeight(), qMax(0, bounds.height() - 6));
    m_commandHistory->setGeometry(5, bounds.height() - height, qMax(0, bounds.width() - 10), height);
}

void TerminalPanel::dismissCommandHistory()
{
    m_input->setFocus();
    m_commandHistory->hide();
}

bool TerminalPanel::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_outputContainer && event->type() == QEvent::Resize)
        positionCommandHistory();
    if (watched == m_commandHistory && (event->type() == QEvent::Show || event->type() == QEvent::Hide)) {
        m_closeHistoryShortcut->setEnabled(event->type() == QEvent::Show);
    }
    if (watched == m_input
        && (event->type() == QEvent::ShortcutOverride || event->type() == QEvent::KeyPress)) {
        auto *keyEvent = static_cast<QKeyEvent *>(event);
        const bool interruptShortcut = keyEvent->key() == Qt::Key_C
            && (keyEvent->modifiers().testFlag(Qt::ControlModifier)
                || keyEvent->modifiers().testFlag(Qt::MetaModifier));
        if (interruptShortcut) {
            if (event->type() == QEvent::ShortcutOverride) {
                keyEvent->accept();
                return true;
            }
            if (m_input->hasSelectedText()) {
                m_input->copy();
            } else if (m_session && m_session->isConnected()) {
                m_input->clear();
                m_output->clearSelection();
                m_session->sendInput(QByteArray(1, '\x03'));
                m_output->setFocus();
            }
            keyEvent->accept();
            return true;
        }
    }
    return QFrame::eventFilter(watched, event);
}

void TerminalPanel::clearTerminal()
{
    if (!m_output) return;
    m_output->clear();
    if (m_session && m_session->isConnected()) {
        // 与真实终端 Ctrl+L 一致：本地清除滚屏历史，再由远端 Shell 重绘提示符。
        m_session->sendInput(QByteArray(1, '\x0c'));
    }
}

void TerminalPanel::showConnectionLoading(const QString &message)
{
    if (!m_loadingOverlay || !m_loadingDetail) return;
    m_loadingDetail->setText(message);
    m_loadingOverlay->show();
    m_loadingOverlay->raise();
}

void TerminalPanel::hideConnectionLoading()
{
    if (m_loadingOverlay) m_loadingOverlay->hide();
}

void TerminalPanel::submitCommand()
{
    const auto command = m_input->text();
    m_output->clearSelection();
    m_input->clear();
    rememberCommand(command);
    emit commandSubmitted(command);
    if (m_session->profile().connectionMode == ConnectionMode::Demo) {
        m_output->feedText(m_prompt + command + QLatin1Char('\n'));
    }
    m_session->execute(command);
    // Interactive commands such as top/vim keep running in the PTY. Give the
    // raw terminal focus so Ctrl/Cmd+C and subsequent keys reach that process.
    m_output->setFocus();
}

void TerminalPanel::rememberCommand(const QString &command)
{
    if (m_commandHistory) m_commandHistory->recordCommand(command);
    refreshCompletions();
}

void TerminalPanel::refreshCompletions()
{
    if(!m_completer)return;
    QStringList commands;
    if(m_repository)for(const auto &entry:m_repository->loadCommandHistory(false,500))
        if(entry.serverId==m_profile.id && !entry.command.trimmed().isEmpty() && !commands.contains(entry.command))commands.append(entry.command);
    if(!AppSettings::value("terminal/prediction").toBool())commands.sort(Qt::CaseInsensitive);
    m_completionModel->setStringList(commands);
    m_completer->setWrapAround(AppSettings::value("terminal/completionWrap").toBool());
    m_input->setCompleter(AppSettings::value("terminal/autoComplete").toBool()?m_completer:nullptr);
    if (!m_input->completer()) m_completer->popup()->hide();
}

void TerminalPanel::appendOutput(const QString &text)
{
    if (text == QStringLiteral("__CLEAR__")) {
        m_output->clear();
        return;
    }
    m_output->feedText(text);
}

} // namespace noxshell::ui
