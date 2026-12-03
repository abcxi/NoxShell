#pragma once

#include "../core/RemoteFileEntry.h"
#include "../core/ServerProfile.h"

#include <QFrame>
#include <QHash>
#include <QList>
#include <QPair>
#include <QPointer>
#include <QPersistentModelIndex>
#include <QStringList>
#include <memory>

class QDirIterator;
class QProgressDialog;

class QLabel;
class QLineEdit;
class QTreeWidget;
class QMenu;
class QToolButton;
class QAction;
class QTreeWidgetItem;
class QEvent;
class QCheckBox;
class QSplitter;

namespace noxshell {
class SshSession;
}

namespace noxshell::ui {

class RemotePathEdit;
class TransferQueuePanel;

class FilePanel final : public QFrame {
    Q_OBJECT

public:
    explicit FilePanel(SshSession *session, QWidget *parent = nullptr);
    ~FilePanel() override;

    void setServer(const ServerProfile &profile);
    void updateServer(const ServerProfile &profile);
    void syncDirectoryFromTerminalCommand(const QString &command);
    [[nodiscard]] QString currentPath() const { return m_currentPath; }
    void setExpanded(bool expanded);

signals:
    void expansionRequested(bool expanded);
    void closeWorkspaceRequested();
    void fileOpenRequested(const QString &remotePath);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void changeEvent(QEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

private:
    void navigateTo(const QString &path, bool addToHistory = true);
    void showEntries(const QString &path, const RemoteFileEntries &entries);
    void showError(const QString &path, const QString &message);
    void initializeDirectoryTree();
    void refreshDirectoryFavorites();
    void toggleDirectoryFavorite(QTreeWidgetItem *item);
    void showDirectoryFavorites();
    [[nodiscard]] QString directoryFavoritesScope() const;
    void requestDirectoryNode(QTreeWidgetItem *item);
    void populateDirectoryNode(QTreeWidgetItem *item, const RemoteFileEntries &entries);
    void revealDirectoryPath(const QString &path);
    [[nodiscard]] QTreeWidgetItem *directoryItemForPath(const QString &path) const;
    void openInitialDirectory();
    void navigateBack();
    void navigateUp();
    void uploadFile();
    void uploadLocalFiles(const QStringList &localPaths, const QString &remoteDirectory);
    void uploadCheckedFiles(const QStringList &localPaths,const QString &destination,const RemoteFileEntries &entries);
    void nextUploadDirectory();
    bool handleUploadDirectory(const QString &path, const RemoteFileEntries &entries);
    void scanUploadDirectory();
    void stopDirectoryUpload(const QString &message = {});
    QList<QPair<QString, QString>> m_uploadDirectories;
    QPair<QString, QString> m_uploadDirectory;
    RemoteFileEntries m_uploadEntries;
    std::unique_ptr<QDirIterator> m_uploadIterator;
    QPointer<QProgressDialog> m_uploadPreparation;
    QString m_uploadCheckPath;
    QString m_uploadOverwritePolicy;
    int m_uploadPhase{}; // 1: parent listing, 2: mkdir, 3: contents listing, 4: local scan
    int m_uploadVisited{};
    quint64 m_uploadGeneration{};
    QHash<QString,QStringList> m_pendingUploads;
    void downloadSelected();
    void createFile();
    void createDirectory();
    void openFile(QTreeWidgetItem *item);
    void renameSelected();
    void finishInlineRename(bool submit);
    void removeSelected();
    void startNextRemoval();
    void finishRemovalBatch();
    void changeSelectedPermissions();
    void updateActionState();
    void showFileLoading(const QString &detail);
    void hideFileLoading();
    void cancelSizeCalculations();
    void queueDirectorySize(QTreeWidgetItem *item);
    void startNextDirectorySize();
    void updateSizeCell(QTreeWidgetItem *item);
    void applyFileSort(int index);
    [[nodiscard]] QTreeWidgetItem *selectedEntry() const;
    [[nodiscard]] QList<QTreeWidgetItem *> selectedEntries() const;
    static QString normalizePath(const QString &path);

    QPointer<SshSession> m_session;
    QLabel *m_statusLabel{};
    RemotePathEdit *m_pathEdit{};
    QTreeWidget *m_directoryTree{};
    QTreeWidget *m_tree{};
    QWidget *m_fileLoadingOverlay{};
    QLabel *m_fileLoadingDetail{};
    QToolButton *m_backButton{};
    QToolButton *m_upButton{};
    QToolButton *m_refreshButton{};
    QToolButton *m_transferQueueButton{};
    QToolButton *m_directoryFavoritesButton{};
    QMenu *m_directoryFavoritesMenu{};
    QStringList m_directoryFavorites;
    QPersistentModelIndex m_pressedDirectoryStar;
    QCheckBox *m_autoSize{};
    QToolButton *m_expandButton{};
    int m_sortIndex{0};
    QPersistentModelIndex m_pressedSizeAction;
    QMenu *m_contextMenu{};
    QMenu *m_transferQueueMenu{};
    QAction *m_downloadAction{};
    QAction *m_newFileAction{};
    QAction *m_newDirectoryAction{};
    QAction *m_renameAction{};
    QAction *m_removeAction{};
    QAction *m_permissionsAction{};
    TransferQueuePanel *m_transferQueuePanel{};
    ServerProfile m_profile;
    QString m_currentPath{QStringLiteral("/")};
    QString m_homePath{QStringLiteral("/")};
    QString m_pendingPath;
    QString m_directoryTargetPath;
    QHash<QString, QTreeWidgetItem *> m_pendingDirectoryNodes;
    QStringList m_history;
    int m_historyIndex{-1};
    bool m_connected{false};
    bool m_initialDirectoryResolved{false};
    bool m_mutationInFlight{false};
    bool m_inlineRenameActive{false};
    QTreeWidgetItem *m_renamingItem{};
    QLineEdit *m_renameEditor{};
    QString m_renameSourcePath;
    QString m_renameOriginalName;
    QList<QPair<QString, bool>> m_removeQueue;
    int m_removeTotal{};
    int m_removeSucceeded{};
    QStringList m_removeFailures;
    QPointer<QProgressDialog> m_removalDialog;
    bool m_removeCanceled{};
    QString m_postRefreshStatus;
    QStringList m_sizeQueue;
    QString m_sizeActivePath;
    quint64 m_sizeRequest{};
};

} // namespace noxshell::ui
