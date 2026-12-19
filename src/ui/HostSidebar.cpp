#include "HostSidebar.h"

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QPainter>
#include <QResizeEvent>
#include <QStyledItemDelegate>
#include <QDropEvent>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStyle>
#include <QTreeWidget>
#include <QToolButton>
#include <QTreeWidgetItemIterator>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <functional>

namespace noxshell::ui {

namespace {
constexpr int kItemKindRole = Qt::UserRole;
constexpr int kServerIndexRole = Qt::UserRole + 1;
constexpr int kGroupNameRole = Qt::UserRole + 2;
constexpr int kServerIdRole = Qt::UserRole + 3;
constexpr int kGroupItem = 1;
constexpr int kServerItem = 2;
const auto kNoGroupLabel = QStringLiteral("不设置分组");

void showConnectionLinkHelp(QWidget *parent)
{
    QDialog dialog(parent);
    dialog.setObjectName(QStringLiteral("connectionLinkHelpDialog"));
    dialog.setWindowTitle(QStringLiteral("SSH 连接链接"));
    dialog.setMinimumWidth(580);
    auto *layout = new QVBoxLayout(&dialog);
    const auto addParagraph = [&](const QString &text) {
        auto *label = new QLabel(text);
        label->setTextFormat(Qt::PlainText);
        label->setWordWrap(true);
        layout->addWidget(label);
    };
    addParagraph(QStringLiteral(
        "在 macOS 上，点击 noxshell:// 链接可以唤起玄壳并打开 SSH 连接。\n\n"
        "1. 在「凭据」页保存用户名、密码和 SSH 端口。\n"
        "2. 把示例中的 host 换成服务器 IP 或域名，cred 换成凭据的完整名称。"
        "name 是连接名称，group 是分组，这两项可省略。\n"
        "3. 在支持自定义链接的工具中点击链接。如果浏览器询问是否打开玄壳，选择打开。"));

    const auto example = QStringLiteral(
        "noxshell://connect?group=动态分组&name=动态·demo&host=192.168.0.1&cred=动态");
    auto *exampleField = new QLineEdit(example);
    exampleField->setObjectName(QStringLiteral("connectionLinkExample"));
    exampleField->setAccessibleName(QStringLiteral("SSH 连接链接示例"));
    exampleField->setReadOnly(true);
    layout->addWidget(exampleField);
    addParagraph(QStringLiteral(
        "按分组和连接名称查找记录。配置相同会直接打开，配置有变化时可确认覆盖，找不到时可确认新增。"));

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    buttons->button(QDialogButtonBox::Close)->setText(QStringLiteral("关闭"));
    auto *copy = buttons->addButton(QStringLiteral("复制示例"), QDialogButtonBox::ActionRole);
    copy->setObjectName(QStringLiteral("copyConnectionLinkExample"));
    copy->setToolTip(QStringLiteral("复制已对中文参数进行 URL 编码的链接"));
    QObject::connect(copy, &QPushButton::clicked, &dialog, [copy, example] {
        QApplication::clipboard()->setText(QString::fromLatin1(QUrl(example).toEncoded()));
        copy->setText(QStringLiteral("已复制"));
    });
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    dialog.exec();
}

// Paint only real rows so the unused viewport stays quiet and unstriped.
class HostRowDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        auto styled = option;
        initStyleOption(&styled, index);
        const auto kind = index.siblingAtColumn(0).data(kItemKindRole).toInt();
        const bool selected = styled.state.testFlag(QStyle::State_Selected);
        const bool dark = styled.palette.color(QPalette::Base).lightness() < 128;
        if (kind == kGroupItem || index.row() % 2)
            painter->fillRect(styled.rect, styled.palette.alternateBase());
        if (selected) {
            painter->fillRect(styled.rect, QColor(dark ? "#293C53" : "#EAF1FC"));
            styled.state &= ~(QStyle::State_Selected | QStyle::State_HasFocus);
            styled.palette.setColor(QPalette::Text,
                index.column() == 0 ? QColor(dark ? "#8DB8EC" : "#0078D4") : styled.palette.color(QPalette::Text));
        }
        QStyledItemDelegate::paint(painter, styled, index);
        if (selected && index.column() == 0) {
            painter->fillRect(QRect(option.rect.left(), option.rect.top(), 3, option.rect.height()),
                QColor(dark ? "#8DB8EC" : "#0078D4"));
        }
    }
};

class HostTreeWidget final : public QTreeWidget {
public:
    using QTreeWidget::QTreeWidget;
    std::function<void(const QString &, const QString &)> hostDropRequested;

protected:
    void resizeEvent(QResizeEvent *event) override
    {
        QTreeWidget::resizeEvent(event);
        // Keep useful space for user/authentication/system even on a wide screen.
        constexpr int minimums[]{160, 170, 68, 92, 68, 90, 80};
        constexpr int weights[]{28, 27, 8, 12, 7, 9, 9};
        const int available = std::max(728, viewport()->width());
        const int extra = available - 728;
        int used = 0;
        for (int column = 0; column < 7; ++column) {
            const int size = column == 6 ? available - used : minimums[column] + extra * weights[column] / 100;
            setColumnWidth(column, size);
            used += size;
        }
    }

    void dropEvent(QDropEvent *event) override
    {
        auto *source = currentItem();
        auto *target = itemAt(event->position().toPoint());
        if (!source || source->data(0, kItemKindRole).toInt() != kServerItem || !target) {
            event->ignore();
            return;
        }
        QTreeWidgetItem *group = nullptr;
        if (target->data(0, kItemKindRole).toInt() == kGroupItem) group = target;
        else if (target->parent()
            && target->parent()->data(0, kItemKindRole).toInt() == kGroupItem) group = target->parent();
        const bool moveToTopLevel = target->data(0, kItemKindRole).toInt() == kServerItem && !target->parent();
        if (!group && !moveToTopLevel) {
            event->ignore();
            return;
        }
        const auto serverId = source->data(0, kServerIdRole).toString();
        const auto groupName = group ? group->data(0, kGroupNameRole).toString() : QString{};
        if (!serverId.isEmpty() && hostDropRequested) hostDropRequested(serverId, groupName);
        event->acceptProposedAction();
    }
};

QString authenticationText(const ServerProfile &server)
{
    if (server.connectionMode == ConnectionMode::Rdp) return QStringLiteral("密码");
    switch (server.authentication) {
    case AuthenticationMethod::Password: return QStringLiteral("密码");
    case AuthenticationMethod::PrivateKey: return QStringLiteral("私钥");
    case AuthenticationMethod::SshAgent: return QStringLiteral("SSH Agent");
    }
    return {};
}
} // namespace

HostSidebar::HostSidebar(QVector<ServerProfile> servers, QStringList groups, QWidget *parent)
    : QFrame(parent)
    , m_servers(std::move(servers))
    , m_groups(std::move(groups))
{
    setObjectName(QStringLiteral("hostSidebar"));
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    for (const auto &server : std::as_const(m_servers)) {
        const auto group = server.group.trimmed();
        if (!group.isEmpty() && !m_groups.contains(group)) m_groups.append(group);
    }
    m_groups.removeDuplicates();

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(12);
    auto *filterRow = new QHBoxLayout;
    filterRow->setContentsMargins(0, 0, 0, 0);
    filterRow->setSpacing(7);
    m_search = new QLineEdit;
    m_search->setObjectName(QStringLiteral("hostSearch"));
    m_search->setPlaceholderText(QStringLiteral("搜索名称、IP 或分组"));
    m_search->setClearButtonEnabled(true);
    m_search->setMaximumWidth(420);
    m_search->setMinimumWidth(220);
    m_search->setFixedHeight(34);
    m_groupFilter = new QComboBox;
    m_groupFilter->setObjectName(QStringLiteral("hostGroupFilter"));
    m_groupFilter->setMinimumWidth(132);
    m_groupFilter->setMaximumWidth(180);
    m_groupFilter->setFixedHeight(34);
    m_headerActions = new QWidget(this);
    m_headerActions->setObjectName(QStringLiteral("hostHeaderActions"));
    auto *headerLayout = new QHBoxLayout(m_headerActions);
    headerLayout->setContentsMargins(0, 0, 0, 0);
    headerLayout->setSpacing(8);
    auto *linkHelp = new QToolButton;
    linkHelp->setObjectName(QStringLiteral("hostConnectionLinkHelpButton"));
    linkHelp->setText(QStringLiteral("?"));
    linkHelp->setAccessibleName(QStringLiteral("SSH 连接链接用法"));
    linkHelp->setToolTip(linkHelp->accessibleName());
    linkHelp->setFixedSize(34, 34);
    headerLayout->addWidget(linkHelp);
    connect(linkHelp, &QToolButton::clicked, this, [this] { showConnectionLinkHelp(window()); });
    auto *localTerminalButton = new QPushButton(QStringLiteral("本地终端"));
    localTerminalButton->setObjectName(QStringLiteral("hostLocalTerminalButton"));
    localTerminalButton->setFixedHeight(34);
    headerLayout->addWidget(localTerminalButton);
    connect(localTerminalButton, &QPushButton::clicked, this, &HostSidebar::localTerminalRequested);
    auto *addButton = new QPushButton(QStringLiteral("+ 新建连接"));
    addButton->setObjectName(QStringLiteral("hostAddButton"));
    addButton->setToolTip(QStringLiteral("新增远程连接"));
    m_addConnectionMenu = new QMenu(addButton);
    m_addConnectionMenu->setObjectName(QStringLiteral("hostAddConnectionMenu"));
    m_addSshAction = m_addConnectionMenu->addAction(QStringLiteral("SSH 终端"));
    m_addRdpAction = m_addConnectionMenu->addAction(QStringLiteral("Windows 远程桌面（RDP）"));
    m_addSshAction->setObjectName(QStringLiteral("hostAddSshAction"));
    m_addRdpAction->setObjectName(QStringLiteral("hostAddRdpAction"));
    addButton->setMenu(m_addConnectionMenu);
    addButton->setFixedHeight(34);
    headerLayout->addWidget(addButton);
    filterRow->addWidget(m_search, 1);
    filterRow->addWidget(m_groupFilter);
    filterRow->addStretch();

    auto *tree = new HostTreeWidget;
    m_list = tree;
    m_list->setObjectName(QStringLiteral("hostList"));
    m_list->setColumnCount(7);
    m_list->setHeaderLabels({QStringLiteral("名称"), QStringLiteral("主机 / IP"), QStringLiteral("端口"),
        QStringLiteral("用户"), QStringLiteral("协议"), QStringLiteral("认证方式"), QStringLiteral("系统")});
    m_list->header()->setStretchLastSection(false);
    m_list->header()->setMinimumSectionSize(68);
    m_list->header()->setSectionResizeMode(QHeaderView::Interactive);
    m_list->setAlternatingRowColors(false);
    m_list->setItemDelegate(new HostRowDelegate(m_list));
    m_list->setUniformRowHeights(true);
    m_list->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_list->setRootIsDecorated(true);
    m_list->setIndentation(14);
    m_list->setAnimated(true);
    m_list->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_list->setContextMenuPolicy(Qt::CustomContextMenu);
    m_list->setDragEnabled(true);
    m_list->setAcceptDrops(true);
    m_list->setDropIndicatorShown(true);
    m_list->setDragDropMode(QAbstractItemView::InternalMove);
    m_list->setDefaultDropAction(Qt::MoveAction);
    tree->hostDropRequested = [this](const QString &serverId, const QString &group) {
        moveServerToGroup(serverId, group);
    };

    m_contextMenu = new QMenu(this);
    m_connectAction = m_contextMenu->addAction(QStringLiteral("连接"));
    m_editAction = m_contextMenu->addAction(QStringLiteral("编辑"));
    m_duplicateAction = m_contextMenu->addAction(QStringLiteral("复制主机配置"));
    m_copyAddressAction = m_contextMenu->addAction(QStringLiteral("复制连接地址"));
    m_moveMenu = m_contextMenu->addMenu(QStringLiteral("移动到分组"));
    m_contextMenu->addSeparator();
    m_newConnectionMenu = m_contextMenu->addMenu(QStringLiteral("新建连接"));
    m_newConnectionAction = m_newConnectionMenu->menuAction();
    m_newSshConnectionAction = m_newConnectionMenu->addAction(QStringLiteral("SSH 终端"));
    m_newRdpConnectionAction = m_newConnectionMenu->addAction(QStringLiteral("Windows 远程桌面（RDP）"));
    m_newGroupAction = m_contextMenu->addAction(QStringLiteral("新建分组"));
    m_renameGroupAction = m_contextMenu->addAction(QStringLiteral("重命名分组"));
    m_deleteGroupAction = m_contextMenu->addAction(QStringLiteral("删除分组"));
    m_contextMenu->addSeparator();
    m_deleteAction = m_contextMenu->addAction(QStringLiteral("删除主机"));
    m_connectAction->setObjectName(QStringLiteral("hostConnectAction"));
    m_editAction->setObjectName(QStringLiteral("hostEditAction"));
    m_duplicateAction->setObjectName(QStringLiteral("hostDuplicateAction"));
    m_copyAddressAction->setObjectName(QStringLiteral("hostCopyAddressAction"));
    m_moveMenu->setObjectName(QStringLiteral("hostMoveGroupMenu"));
    m_newConnectionAction->setObjectName(QStringLiteral("hostNewConnectionAction"));
    m_newConnectionMenu->setObjectName(QStringLiteral("hostNewConnectionMenu"));
    m_newSshConnectionAction->setObjectName(QStringLiteral("hostNewSshConnectionAction"));
    m_newRdpConnectionAction->setObjectName(QStringLiteral("hostNewRdpConnectionAction"));
    m_newGroupAction->setObjectName(QStringLiteral("hostNewGroupAction"));
    m_renameGroupAction->setObjectName(QStringLiteral("hostRenameGroupAction"));
    m_deleteGroupAction->setObjectName(QStringLiteral("hostDeleteGroupAction"));
    m_deleteAction->setObjectName(QStringLiteral("hostDeleteAction"));

    m_addConnectionMenu->addSeparator();
    auto *addGroupAction = m_addConnectionMenu->addAction(QStringLiteral("新建分组"));
    addGroupAction->setObjectName(QStringLiteral("hostAddGroupAction"));
    connect(addGroupAction, &QAction::triggered, m_newGroupAction, &QAction::trigger);
    auto *more = new QToolButton;
    more->setObjectName(QStringLiteral("hostMoreButton"));
    more->setText(QStringLiteral("⋯"));
    more->setToolTip(QStringLiteral("分组操作"));
    more->setAccessibleName(QStringLiteral("分组操作"));
    more->setFixedSize(34, 34);
    more->setPopupMode(QToolButton::InstantPopup);
    auto *moreMenu = new QMenu(more);
    moreMenu->addAction(m_newGroupAction);
    moreMenu->addSeparator();
    auto *expand = moreMenu->addAction(QStringLiteral("展开全部分组"));
    auto *collapse = moreMenu->addAction(QStringLiteral("收起全部分组"));
    connect(expand, &QAction::triggered, m_list, &QTreeWidget::expandAll);
    connect(collapse, &QAction::triggered, m_list, &QTreeWidget::collapseAll);
    more->setMenu(moreMenu);
    filterRow->addWidget(more);
    auto *hint = new QLabel(QStringLiteral("双击连接 · 右键管理"));
    m_summary = new QLabel;
    m_summary->setObjectName(QStringLiteral("hostSummary"));
    auto *footer = new QHBoxLayout;
    footer->addWidget(m_summary);
    footer->addStretch();
    footer->addWidget(hint);
    hint->setObjectName(QStringLiteral("hostManagementHint"));
    layout->addWidget(m_headerActions, 0, Qt::AlignRight);
    layout->addLayout(filterRow);
    layout->addWidget(m_list, 1);
    layout->addLayout(footer);
    populate();

    connect(m_addSshAction, &QAction::triggered, this, &HostSidebar::addServerRequested);
    connect(m_addRdpAction, &QAction::triggered, this, &HostSidebar::addRdpServerRequested);
    connect(m_search, &QLineEdit::textChanged, this, &HostSidebar::applyFilter);
    connect(m_groupFilter, &QComboBox::currentIndexChanged, this, [this] { applyFilter(m_search->text()); });
    connect(m_list, &QTreeWidget::currentItemChanged, this,
        [this](QTreeWidgetItem *current, QTreeWidgetItem *) {
            const auto profile = profileForItem(current);
            if (!profile.id.isEmpty()) emit serverSelected(profile);
        });
    connect(m_list, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem *item) {
        const auto profile = profileForItem(item);
        if (profile.id.isEmpty()) return;
        emit serverConnectRequested(profile);
    });
    connect(m_list, &QTreeWidget::customContextMenuRequested, this, &HostSidebar::showContextMenu);

    const auto contextProfile = [this] {
        return m_contextMenu->property("serverProfile").value<ServerProfile>();
    };
    connect(m_connectAction, &QAction::triggered, this,
        [this, contextProfile] { emit serverConnectRequested(contextProfile()); });
    connect(m_editAction, &QAction::triggered, this,
        [this, contextProfile] { emit serverEditRequested(contextProfile()); });
    connect(m_duplicateAction, &QAction::triggered, this,
        [this, contextProfile] { emit serverDuplicateRequested(contextProfile()); });
    connect(m_copyAddressAction, &QAction::triggered, this, [contextProfile] {
        const auto profile = contextProfile();
        QApplication::clipboard()->setText(profile.connectionMode == ConnectionMode::Rdp
                ? QStringLiteral("%1:%2").arg(profile.host).arg(profile.port)
                : QStringLiteral("%1@%2:%3").arg(profile.user, profile.host).arg(profile.port));
    });
    connect(m_deleteAction, &QAction::triggered, this,
        [this, contextProfile] {
            const auto profiles = selectedServerProfiles();
            if (profiles.size() > 1) emit serversDeleteRequested(profiles);
            else emit serverDeleteRequested(contextProfile());
        });
    connect(m_newSshConnectionAction, &QAction::triggered, this, [this] {
        emit addServerInGroupRequested(m_contextMenu->property("groupName").toString());
    });
    connect(m_newRdpConnectionAction, &QAction::triggered, this, [this] {
        emit addRdpServerInGroupRequested(m_contextMenu->property("groupName").toString());
    });
    connect(m_newGroupAction, &QAction::triggered, this, [this] {
        bool accepted = false;
        const auto name = QInputDialog::getText(this, QStringLiteral("新建分组"), QStringLiteral("分组名称"),
            QLineEdit::Normal, {}, &accepted).trimmed();
        if (!accepted || name.isEmpty() || m_groups.contains(name)) return;
        emit groupCreateRequested(name);
    });
    connect(m_renameGroupAction, &QAction::triggered, this, [this] {
        const auto oldName = m_contextMenu->property("groupName").toString();
        if (oldName.isEmpty()) return;
        bool accepted = false;
        const auto name = QInputDialog::getText(this, QStringLiteral("重命名分组"), QStringLiteral("新名称"),
            QLineEdit::Normal, oldName, &accepted).trimmed();
        if (!accepted || name.isEmpty() || name == oldName || m_groups.contains(name)) return;
        emit groupRenameRequested(oldName, name);
    });
    connect(m_deleteGroupAction, &QAction::triggered, this, [this] {
        const auto group = m_contextMenu->property("groupName").toString();
        if (group.isEmpty()) return;
        const auto answer = QMessageBox::question(this, QStringLiteral("删除分组"),
            QStringLiteral("删除分组“%1”吗？组内主机将改为不设置分组，主机配置不会被删除。").arg(group),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (answer == QMessageBox::Yes) emit groupDeleteRequested(group);
    });
}

ServerProfile HostSidebar::profileForItem(const QTreeWidgetItem *item) const
{
    if (!item || item->data(0, kItemKindRole).toInt() != kServerItem) return {};
    const auto index = item->data(0, kServerIndexRole).toInt();
    return index >= 0 && index < m_servers.size() ? m_servers.at(index) : ServerProfile{};
}

QTreeWidgetItem *HostSidebar::groupItem(const QString &group) const
{
    for (int row = 0; row < m_list->topLevelItemCount(); ++row) {
        auto *item = m_list->topLevelItem(row);
        if (item->data(0, kItemKindRole).toInt() == kGroupItem
            && item->data(0, kGroupNameRole).toString() == group) return item;
    }
    return nullptr;
}

QString HostSidebar::groupForItem(const QTreeWidgetItem *item) const
{
    if (!item) return {};
    const auto *group = item->data(0, kItemKindRole).toInt() == kGroupItem ? item : item->parent();
    return group ? group->data(0, kGroupNameRole).toString() : QString{};
}

QVector<ServerProfile> HostSidebar::selectedServerProfiles() const
{
    QVector<ServerProfile> profiles;
    for (auto *item : m_list->selectedItems()) {
        const auto profile = profileForItem(item);
        if (!profile.id.isEmpty()) profiles.append(profile);
    }
    return profiles;
}

void HostSidebar::selectFirstServer()
{
    for (int row = 0; row < m_list->topLevelItemCount(); ++row) {
        auto *item = m_list->topLevelItem(row);
        if (item->data(0, kItemKindRole).toInt() == kServerItem) {
            m_list->setCurrentItem(item);
            return;
        }
        if (item->data(0, kItemKindRole).toInt() == kGroupItem && item->childCount() > 0) {
            m_list->setCurrentItem(item->child(0));
            return;
        }
    }
}

bool HostSidebar::selectServerById(const QString &serverId)
{
    for (QTreeWidgetItemIterator iterator(m_list); *iterator; ++iterator) {
        auto *item = *iterator;
        if (profileForItem(item).id != serverId) continue;
        const QSignalBlocker blocker(m_list);
        m_list->setCurrentItem(item);
        return true;
    }
    return false;
}

void HostSidebar::addServer(const ServerProfile &profile)
{
    m_servers.append(profile);
    if (!profile.group.trimmed().isEmpty() && !m_groups.contains(profile.group.trimmed()))
        m_groups.append(profile.group.trimmed());
    populate();
    selectServerById(profile.id);
}

bool HostSidebar::updateServer(const ServerProfile &profile)
{
    for (qsizetype index = 0; index < m_servers.size(); ++index) {
        if (m_servers.at(index).id != profile.id) continue;
        m_servers[index] = profile;
        if (!profile.group.trimmed().isEmpty() && !m_groups.contains(profile.group.trimmed()))
            m_groups.append(profile.group.trimmed());
        populate();
        selectServerById(profile.id);
        return true;
    }
    return false;
}

void HostSidebar::refreshServers(const QVector<ServerProfile> &profiles)
{
    const auto selected = profileForItem(m_list->currentItem()).id;
    const QSignalBlocker blocker(m_list);
    m_servers = profiles;
    for (const auto &profile : profiles)
        if (!profile.group.isEmpty() && !m_groups.contains(profile.group)) m_groups.append(profile.group);
    populate();
    if (!selected.isEmpty()) selectServerById(selected);
}

bool HostSidebar::setServerState(const QString &serverId, ServerState state)
{
    for (auto &server : m_servers) {
        if (server.id != serverId) continue;
        server.state = state;
        return true;
    }
    return false;
}

bool HostSidebar::removeServer(const QString &id)
{
    for (qsizetype index = 0; index < m_servers.size(); ++index) {
        if (m_servers.at(index).id != id) continue;
        m_servers.removeAt(index);
        populate();
        selectFirstServer();
        return true;
    }
    return false;
}

void HostSidebar::addGroup(const QString &name)
{
    const auto normalized = name.trimmed();
    if (normalized.isEmpty() || m_groups.contains(normalized)) return;
    m_groups.append(normalized);
    populate();
}

void HostSidebar::renameGroup(const QString &oldName, const QString &newName)
{
    const auto oldNormalized = oldName.trimmed();
    const auto newNormalized = newName.trimmed();
    if (oldNormalized.isEmpty() || newNormalized.isEmpty()) return;
    const auto index = m_groups.indexOf(oldNormalized);
    if (index >= 0) m_groups[index] = newNormalized;
    for (auto &server : m_servers) if (server.group == oldNormalized) server.group = newNormalized;
    m_groups.removeDuplicates();
    populate();
}

void HostSidebar::removeGroup(const QString &name)
{
    const auto normalized = name.trimmed();
    m_groups.removeAll(normalized);
    for (auto &server : m_servers) if (server.group == normalized) server.group.clear();
    populate();
}

bool HostSidebar::moveServerToGroup(const QString &serverId, const QString &group)
{
    for (auto &server : m_servers) {
        if (server.id != serverId) continue;
        const auto normalized = group.trimmed();
        if (server.group == normalized) return true;
        server.group = normalized;
        if (!normalized.isEmpty() && !m_groups.contains(normalized)) m_groups.append(normalized);
        const auto updated = server;
        populate();
        selectServerById(serverId);
        emit serverGroupChanged(updated);
        return true;
    }
    return false;
}

void HostSidebar::populate()
{
    const auto selected = profileForItem(m_list->currentItem()).id;
    m_list->clear();
    const auto selectedGroup = m_groupFilter->currentData().toString();
    {
        const QSignalBlocker blocker(m_groupFilter);
        m_groupFilter->clear();
        m_groupFilter->addItem(QStringLiteral("全部分组"), QString{});
        m_groupFilter->addItem(QStringLiteral("未分组"), QStringLiteral("__ungrouped__"));
        for (const auto &group : std::as_const(m_groups)) m_groupFilter->addItem(group, group);
        const int index = m_groupFilter->findData(selectedGroup);
        m_groupFilter->setCurrentIndex(std::max(0, index));
    }
    m_summary->setText(QStringLiteral("%1 台服务器 · %2 个分组").arg(m_servers.size()).arg(m_groups.size()));
    emit serversChanged(m_servers.size());
    if (m_servers.isEmpty() && m_groups.isEmpty()) {
        auto *item = new QTreeWidgetItem(m_list, {QStringLiteral("暂无远程连接 · 点击 + 新建连接或右键新建分组")});
        item->setFlags(Qt::NoItemFlags);
        item->setForeground(0, QColor(QStringLiteral("#8794A5")));
        item->setTextAlignment(0, Qt::AlignCenter);
        item->setFirstColumnSpanned(true);
        item->setSizeHint(0, QSize(218, 72));
        return;
    }
    const auto addServerItem = [this](QTreeWidgetItem *parent, qsizetype index) {
        const auto &server = m_servers.at(index);
        auto *item = parent ? new QTreeWidgetItem(parent) : new QTreeWidgetItem(m_list);
        item->setData(0, kItemKindRole, kServerItem);
        item->setData(0, kServerIndexRole, static_cast<int>(index));
        item->setData(0, kServerIdRole, server.id);
        const auto groupName = server.group.trimmed();
        const auto target = server.connectionMode == ConnectionMode::Rdp
            ? QStringLiteral("RDP · %1:%2").arg(server.host).arg(server.port)
            : QStringLiteral("SSH · %1@%2:%3").arg(server.user, server.host).arg(server.port);
        item->setToolTip(0, groupName.isEmpty() ? target : QStringLiteral("%1 · %2").arg(target, groupName));
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsDragEnabled);
        const QStringList columns{server.name, server.host, QString::number(server.port), server.user,
            server.connectionMode == ConnectionMode::Rdp ? QStringLiteral("RDP") : QStringLiteral("SSH"),
            authenticationText(server), server.os};
        for (int column = 0; column < columns.size(); ++column) {
            item->setText(column, columns.at(column));
            if (column > 0) item->setToolTip(column, columns.at(column));
        }
        item->setSizeHint(0, QSize(0, 38));
    };

    // 未设置分组的主机直接平铺；只有真实分组才使用目录节点。
    for (qsizetype index = 0; index < m_servers.size(); ++index) {
        if (m_servers.at(index).group.trimmed().isEmpty()) addServerItem(nullptr, index);
    }

    QStringList groups = m_groups;
    groups.removeAll(QString{});
    groups.removeDuplicates();
    for (const auto &groupName : groups) {
        auto *group = new QTreeWidgetItem(m_list);
        group->setData(0, kItemKindRole, kGroupItem);
        group->setData(0, kGroupNameRole, groupName);
        group->setIcon(0, style()->standardIcon(QStyle::SP_DirIcon));
        group->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsDropEnabled);
        group->setExpanded(true);
        group->setFirstColumnSpanned(true);
        auto font = group->font(0);
        font.setBold(true);
        group->setFont(0, font);
        group->setSizeHint(0, QSize(0, 36));
        for (qsizetype index = 0; index < m_servers.size(); ++index) {
            const auto &server = m_servers.at(index);
            if (server.group.trimmed() != groupName) continue;
            addServerItem(group, index);
        }
        group->setText(0, QStringLiteral("%1  %2").arg(groupName).arg(group->childCount()));
    }
    if (!selected.isEmpty()) selectServerById(selected);
    applyFilter(m_search->text());
}

void HostSidebar::applyFilter(const QString &text)
{
    const auto filter = text.trimmed();
    const auto selectedGroup = m_groupFilter->currentData().toString();
    const bool allGroups = m_groupFilter->currentIndex() == 0;
    int visible = 0;
    for (int row = 0; row < m_list->topLevelItemCount(); ++row) {
        auto *group = m_list->topLevelItem(row);
        if (group->data(0, kItemKindRole).toInt() == kServerItem) {
            const auto profile = profileForItem(group);
            const bool matches = filter.isEmpty()
                || profile.name.contains(filter, Qt::CaseInsensitive)
                || profile.host.contains(filter, Qt::CaseInsensitive);
            const bool groupAllowed = allGroups || m_groupFilter->currentIndex() == 1;
            group->setHidden(!matches || !groupAllowed);
            if (matches && groupAllowed) ++visible;
            continue;
        }
        if (group->data(0, kItemKindRole).toInt() != kGroupItem) continue;
        const bool groupAllowed = allGroups || (m_groupFilter->currentIndex() > 1 && selectedGroup == group->data(0, kGroupNameRole).toString());
        const bool groupMatch = group->data(0, kGroupNameRole).toString()
                                    .contains(filter, Qt::CaseInsensitive);
        bool visibleChild = false;
        for (int childIndex = 0; childIndex < group->childCount(); ++childIndex) {
            auto *item = group->child(childIndex);
            const auto profile = profileForItem(item);
            const bool matches = filter.isEmpty() || groupMatch
                || profile.name.contains(filter, Qt::CaseInsensitive)
                || profile.host.contains(filter, Qt::CaseInsensitive);
            item->setHidden(!matches || !groupAllowed);
            if (matches && groupAllowed) ++visible;
            visibleChild |= matches;
        }
        group->setHidden(!groupAllowed || (!filter.isEmpty() && !groupMatch && !visibleChild));
        if (!filter.isEmpty() && (groupMatch || visibleChild)) group->setExpanded(true);
    }
    m_summary->setText(filter.isEmpty() && allGroups
        ? QStringLiteral("%1 台服务器 · %2 个分组").arg(m_servers.size()).arg(m_groups.size())
        : QStringLiteral("显示 %1 / %2 台服务器 · %3 个分组").arg(visible).arg(m_servers.size()).arg(m_groups.size()));
}

void HostSidebar::rebuildMoveMenu()
{
    m_moveMenu->clear();
    const auto profile = m_contextMenu->property("serverProfile").value<ServerProfile>();
    const auto addTarget = [this, &profile](const QString &label, const QString &group) {
        auto *action = m_moveMenu->addAction(label);
        action->setCheckable(true);
        action->setChecked(profile.group.trimmed() == group);
        action->setEnabled(!action->isChecked());
        connect(action, &QAction::triggered, this, [this, id = profile.id, group] {
            moveServerToGroup(id, group);
        });
    };
    addTarget(kNoGroupLabel, QString{});
    for (const auto &group : std::as_const(m_groups)) addTarget(group, group);
}

void HostSidebar::showContextMenu(const QPoint &position)
{
    auto *item = m_list->itemAt(position);
    const auto profile = profileForItem(item);
    const bool isHost = !profile.id.isEmpty();
    const bool isGroup = item && item->data(0, kItemKindRole).toInt() == kGroupItem;
    const auto group = isGroup ? groupForItem(item) : QString{};
    // Preserve an existing multi-selection when opening the menu on one of
    // its rows. A right-click elsewhere starts a new selection.
    if (item && (!isHost || !m_list->selectedItems().contains(item))) {
        m_list->clearSelection();
        m_list->setCurrentItem(item, 0, QItemSelectionModel::Select);
    }
    const auto selectedProfiles = selectedServerProfiles();
    m_contextMenu->setProperty("serverProfile", QVariant::fromValue(profile));
    m_contextMenu->setProperty("groupName", group);
    m_connectAction->setText(profile.connectionMode == ConnectionMode::Rdp
            ? QStringLiteral("打开远程桌面") : QStringLiteral("连接"));
    m_copyAddressAction->setText(profile.connectionMode == ConnectionMode::Rdp
            ? QStringLiteral("复制远程桌面地址") : QStringLiteral("复制连接地址"));
    for (auto *action : {m_connectAction, m_editAction, m_duplicateAction, m_copyAddressAction,
             m_moveMenu->menuAction()}) action->setVisible(isHost);
    m_deleteAction->setVisible(isHost);
    m_deleteAction->setText(selectedProfiles.size() > 1
        ? QStringLiteral("删除 %1 台主机").arg(selectedProfiles.size())
        : QStringLiteral("删除主机"));
    m_newGroupAction->setVisible(!isHost);
    m_newConnectionAction->setVisible(isGroup);
    m_renameGroupAction->setVisible(isGroup && !group.isEmpty());
    m_deleteGroupAction->setVisible(isGroup && !group.isEmpty());
    if (isHost) rebuildMoveMenu();
    m_contextMenu->popup(m_list->viewport()->mapToGlobal(position));
}

} // namespace noxshell::ui
