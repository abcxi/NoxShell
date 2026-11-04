#pragma once

#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QSet>
#include <QStringList>
#include <functional>

namespace noxshell::removal {
struct Node {
    QString path;
    bool directory{}, link{};
    QString identity, volume; // Local inode/device where available; SFTP v3 has neither.
};
struct Backend {
    std::function<QString(const QString &, Node &)> stat;
    std::function<QString(const QString &, QStringList &, int)> list;
    std::function<QString(const Node &)> erase;
    std::function<bool()> canceled;
    std::function<void(quint64, quint64)> progress;
};
inline bool allowedPath(const QString &path)
{
    if (path.isEmpty() || path.contains(QChar(0)) || path.size() > 4096
        || !QDir::isAbsolutePath(path) || QDir::cleanPath(path) != path || QDir(path).isRoot()) return false;
    // Never let a browser action recursively remove a system tree or user home.
    static const QSet<QString> protectedPaths{"/bin", "/sbin", "/etc", "/usr", "/var", "/opt",
        "/tmp", "/private", "/private/tmp", "/private/var", "/private/etc", "/dev", "/proc", "/sys",
        "/root", "/home", "/Users", "/System", "/Library", "/Applications", "/Volumes", "/mnt", "/media"};
    const auto lower = path.toLower();
    if (lower.size() > 2 && lower.at(1) == ':') {
        const auto tail = lower.mid(2);
        if (tail == "/windows" || tail == "/program files" || tail == "/program files (x86)"
            || tail == "/programdata" || tail == "/users" || (tail.startsWith("/users/") && tail.count('/') == 2)) return false;
    }
    return !protectedPaths.contains(path) && path != QDir::homePath()
        && !path.startsWith("/dev/") && !path.startsWith("/proc/") && !path.startsWith("/sys/")
        && !(path.startsWith("/home/") && path.count('/') == 2)
        && !(path.startsWith("/Users/") && path.count('/') == 2);
}

// Bounded preflight before the first deletion. No shell, wildcards or symlink
// traversal. Check ancestors again during execution. SFTP v3 cannot provide an
// atomic directory-relative unlink: concurrent remote changes remain possible.
inline QString run(const QString &root, bool expectedDirectory, const Backend &io,
                   int maxItems = 10000, int maxDepth = 64)
{
    if (!allowedPath(root)) return QStringLiteral("拒绝删除：无效路径、系统目录或用户主目录");
    QElapsedTimer clock; clock.start();
    QList<Node> plan;
    QString volume;
    int visited = 0, removed = 0;
    const auto budget = [&]() -> QString {
        if (io.canceled()) return QStringLiteral("已取消删除");
        if (clock.elapsed() > 60000) return QStringLiteral("删除超过 60 秒限制");
        return {};
    };
    const auto ancestors = [&](const QString &path) -> QString {
        QString parent = QFileInfo(path).path();
        while (!QDir(parent).isRoot()) {
            if (const auto error = budget(); !error.isEmpty()) return error;
            Node node;
            if (const auto error = io.stat(parent, node); !error.isEmpty()) return error;
            if (node.link || !node.directory) return QStringLiteral("父路径含链接或已改变，已停止");
            parent = QFileInfo(parent).path();
        }
        return {};
    };
    if (const auto error = ancestors(root); !error.isEmpty()) return error;
    const std::function<QString(const QString &, int)> scan = [&](const QString &path, int depth) -> QString {
        if (const auto error = budget(); !error.isEmpty()) return error;
        if (++visited > maxItems || depth >= maxDepth) return QStringLiteral("超过删除限制（最多 %1 项、%2 层），未开始删除").arg(maxItems).arg(maxDepth);
        Node node;
        if (const auto error = io.stat(path, node); !error.isEmpty()) return error;
        node.path = path;
        if (depth == 0) {
            if (node.directory != expectedDirectory && !node.link) return QStringLiteral("目标类型已改变，请刷新后重试");
            volume = node.volume;
        }
        if (!volume.isEmpty() && node.volume != volume) return QStringLiteral("目录跨越文件系统，未开始删除");
        if (node.directory && !node.link) {
            QStringList names;
            if (const auto error = io.list(path, names, maxItems - visited); !error.isEmpty()) return error;
            QSet<QString> seen;
            for (const auto &name : names) {
                if (name == "." || name == "..") continue;
                if (name.isEmpty() || name.contains('/') || name.contains('\\') || name.contains(QChar(0)) || seen.contains(name))
                    return QStringLiteral("目录包含无效或重复名称，未开始删除");
                seen.insert(name);
                const auto child = path + '/' + name;
                if (child.size() > 4096) return QStringLiteral("路径过长，未开始删除");
                if (const auto error = scan(child, depth + 1); !error.isEmpty()) return error;
            }
        }
        plan.append(node); // postorder; remove directories only after children
        return {};
    };
    if (io.progress) io.progress(0, 0);
    if (const auto error = scan(root, 0); !error.isEmpty()) return error;
    const auto failure = [&](const QString &error) {
        return error + QStringLiteral("（已删除 %1 项；已删除内容无法恢复）").arg(removed);
    };
    for (const auto &node : plan) {
        if (const auto error = budget(); !error.isEmpty()) return failure(error);
        if (const auto error = ancestors(node.path); !error.isEmpty()) return failure(error);
        Node now;
        if (const auto error = io.stat(node.path, now); !error.isEmpty()) return failure(error);
        if (now.directory != node.directory || now.link != node.link
            || (!node.identity.isEmpty() && now.identity != node.identity))
            return failure(QStringLiteral("目标已改变，已停止"));
        if (const auto error = budget(); !error.isEmpty()) return failure(error);
        if (const auto error = io.erase(node); !error.isEmpty()) return failure(error);
        ++removed;
        if (io.progress && (removed % 32 == 0 || removed == plan.size())) io.progress(removed, plan.size());
    }
    return {};
}
} // namespace noxshell::removal
