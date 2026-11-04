#include "LocalHost.h"
#include "SafeRemoval.h"
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStorageInfo>
#include <QStandardPaths>
#include <QSysInfo>
#include <QThread>
#include <algorithm>
#include <cerrno>
#ifndef Q_OS_WIN
#include <pwd.h>
#include <unistd.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <cstdlib>
#else
#include <windows.h>
#endif
#ifdef Q_OS_MACOS
#include <mach/mach.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <net/if_dl.h>
#endif

namespace noxshell::local {
namespace {
bool valid(const QString &path) { return QDir::isAbsolutePath(path) && !path.contains(QChar(0)); }
QByteArray boundedRead(const QString &path, qint64 cap = 1024 * 1024)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.read(cap) : QByteArray{};
}
Result failed(const QString &message) { Result r; r.error = message; return r; }
QString preserveDestinationMetadata(QSaveFile &temporary, const QString &destination)
{
#ifndef Q_OS_WIN
    struct stat original{}, staged{};
    if (::lstat(QFile::encodeName(destination).constData(), &original) != 0)
        return errno == ENOENT ? QString{} : QStringLiteral("无法读取本机目标属性，未替换原文件");
    const int fd = int(temporary.handle());
    if (!S_ISREG(original.st_mode) || ::fstat(fd, &staged) != 0)
        return QStringLiteral("目标并非普通文件或无法检查属性，未替换原文件");
    if ((staged.st_uid != original.st_uid || staged.st_gid != original.st_gid)
        && ::fchown(fd, original.st_uid, original.st_gid) != 0)
        return QStringLiteral("无法保留本机目标原用户/用户组，未替换原文件");
    if (::fchmod(fd, original.st_mode & 07777U) != 0 || ::fstat(fd, &staged) != 0
        || staged.st_uid != original.st_uid || staged.st_gid != original.st_gid
        || (staged.st_mode & 07777U) != (original.st_mode & 07777U))
        return QStringLiteral("本机目标权限或属主保留校验失败，未替换原文件");
#else
    Q_UNUSED(temporary); Q_UNUSED(destination);
#endif
    return {};
}
}
ServerProfile profile()
{
    ServerProfile p;
    p.id = QStringLiteral("__local_host__");
    p.host = QStringLiteral("localhost");
    p.port = 0;
    p.connectionMode = ConnectionMode::Local;
#ifdef Q_OS_MACOS
    p.os = QStringLiteral("macos");
    p.name = QStringLiteral("本地 · macOS");
#elif defined(Q_OS_WIN)
    p.os = QStringLiteral("windows");
    p.name = QStringLiteral("本地 · Windows");
#else
    p.os = QStringLiteral("linux");
    p.name = QStringLiteral("本地 · Linux");
#endif
    p.user = qEnvironmentVariable("USER", qEnvironmentVariable("USERNAME"));
#ifndef Q_OS_WIN
    if (const auto *account = getpwuid(getuid())) p.user = QString::fromLocal8Bit(account->pw_name);
#endif
    return p;
}
QString shell(const QString &selection)
{
    if (selection != QStringLiteral("default")) {
        if (!QStringList{"zsh", "bash", "sh", "fish"}.contains(selection)) return {};
        for (const auto &directory : {QString("/bin"), QString("/usr/bin"), QString("/opt/homebrew/bin"), QString("/usr/local/bin")}) {
            const auto candidate = QDir(directory).filePath(selection);
            const QFileInfo file(candidate);
            if (file.isFile() && file.isExecutable()) return candidate;
        }
        return QStandardPaths::findExecutable(selection);
    }
#ifdef Q_OS_WIN
    auto executable = QStandardPaths::findExecutable(QStringLiteral("pwsh"));
    if (executable.isEmpty()) executable = QStandardPaths::findExecutable(QStringLiteral("powershell"));
    if (executable.isEmpty()) executable = QDir(qEnvironmentVariable("SystemRoot", "C:/Windows")).filePath("System32/WindowsPowerShell/v1.0/powershell.exe");
    return executable;
#else
    QString executable;
    if (const auto *account = getpwuid(getuid())) executable = QString::fromLocal8Bit(account->pw_shell);
    if (executable.isEmpty()) executable = qEnvironmentVariable("SHELL");
    return valid(executable) && QFileInfo(executable).isExecutable() ? executable : QStringLiteral("/bin/sh");
#endif
}
QStringList shellArguments(const QString &selection)
{
#ifdef Q_OS_WIN
    if (selection != QStringLiteral("default")) return {QStringLiteral("-l"), QStringLiteral("-i")};
    return {QStringLiteral("-NoLogo"), QStringLiteral("-NoProfile"), QStringLiteral("-NoExit"), QStringLiteral("-Command"), QStringLiteral("-")};
#else
    Q_UNUSED(selection);
    return {QStringLiteral("-l"), QStringLiteral("-i")};
#endif
}
Result list(const QString &path, const Cancellation &active)
{
    if (!valid(path) || !QFileInfo(path).isDir() || !QFileInfo(path).isReadable()) return failed(QStringLiteral("本地目录不存在或无权读取"));
    Result result;
    QElapsedTimer timer; timer.start();
    QDirIterator it(path, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
    while (active->load() && it.hasNext()) {
        if (result.entries.size() >= 5000 || timer.elapsed() > 3000) return failed(QStringLiteral("本地目录超过 5000 项或读取超时，请缩小目录范围"));
        it.next(); const auto info = it.fileInfo();
        RemoteFileEntry e;
        e.name = info.fileName(); e.path = info.absoluteFilePath(); e.owner = info.owner(); e.group = info.group();
        e.ownerIdsValid = true; e.userId = info.ownerId(); e.groupId = info.groupId();
        e.size = qMax<qint64>(0, info.size()); e.directory = info.isDir(); e.symbolicLink = info.isSymLink();
        e.modifiedAt = info.lastModified();
#ifndef Q_OS_WIN
        struct stat st{};
        if (::lstat(QFile::encodeName(e.path).constData(), &st) == 0) e.permissions = st.st_mode;
#endif
        result.entries.append(e);
    }
    return result;
}
Result read(const QString &path, quint64 cap)
{
    if (!valid(path) || !QFileInfo(path).isFile() || QFileInfo(path).isSymLink()) return failed(QStringLiteral("仅可编辑本地普通文件，不跟随符号链接"));
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return failed(file.errorString());
    cap = qMin<quint64>(cap, 4 * 1024 * 1024);
    Result result; result.data = file.read(cap + 1);
    if (quint64(result.data.size()) > cap) return failed(QStringLiteral("本地文件超过编辑大小限制"));
    return result;
}
Result write(const QString &path, const QByteArray &data, bool overwrite)
{
    const QFileInfo info(path);
    if (!valid(path) || info.isSymLink() || (info.exists() && !info.isFile()) || (!overwrite && info.exists()) || data.size() > 4 * 1024 * 1024)
        return failed(QStringLiteral("本地写入被拒绝：目标类型、覆盖条件或文件大小不符合要求"));
    QSaveFile file(path); file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size()) return failed(file.errorString());
    const auto metadataError = preserveDestinationMetadata(file, path);
    if (!metadataError.isEmpty()) return failed(metadataError);
    if (!file.commit()) return failed(file.errorString());
    return {};
}
Result remove(const QString &path, bool directory, const Cancellation &active, const Cancellation &operation,
              const std::function<void(quint64, quint64)> &progress)
{
    const QFileInfo target(path);
    if (directory && !target.isSymLink() && target.canonicalFilePath() == QFileInfo(QDir::homePath()).canonicalFilePath())
        return failed(QStringLiteral("拒绝删除用户主目录"));
    removal::Backend io;
    io.canceled = [=] { return !active || !active->load() || !operation || !operation->load(); };
    io.stat = [](const QString &name, removal::Node &node) -> QString {
#ifndef Q_OS_WIN
        struct stat attrs{};
        if (::lstat(QFile::encodeName(name).constData(), &attrs) != 0) return QStringLiteral("无法检查目标：%1").arg(name);
        node.directory = S_ISDIR(attrs.st_mode); node.link = S_ISLNK(attrs.st_mode);
        if (!node.directory && !node.link && !S_ISREG(attrs.st_mode)) return QStringLiteral("拒绝删除特殊文件：%1").arg(name);
        node.volume = QString::number(attrs.st_dev);
        node.identity = node.volume + ':' + QString::number(attrs.st_ino);
#else
        const QFileInfo info(name);
        if (!info.exists() && !info.isSymLink()) return QStringLiteral("目标不存在：%1").arg(name);
        node.directory = info.isDir() && !info.isSymLink(); node.link = info.isSymLink();
#endif
        return {};
    };
    io.list = [&io](const QString &name, QStringList &names, int cap) -> QString {
        if (!QFileInfo(name).isReadable()) return QStringLiteral("目录不可读：%1").arg(name);
        QDirIterator it(name, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
        while (it.hasNext()) {
            if (io.canceled()) return QStringLiteral("已取消删除");
            if (names.size() >= cap) return QStringLiteral("超过 10000 项删除限制，未开始删除");
            it.next(); names.append(it.fileName());
        }
        return {};
    };
    io.erase = [active, operation](const removal::Node &node) -> QString {
#ifndef Q_OS_WIN
        // Resolve every parent relative to an open directory FD, never through
        // a symlink. Recheck the planned inode at that FD before unlinkat.
        const auto parts = node.path.split('/', Qt::SkipEmptyParts);
        int parent = ::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (parent < 0) return QStringLiteral("无法安全打开删除路径");
        for (int i = 0; i + 1 < parts.size(); ++i) {
            const int next = ::openat(parent, QFile::encodeName(parts[i]).constData(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            ::close(parent); parent = next;
            if (parent < 0) return QStringLiteral("父路径已改变或无权访问，已停止");
        }
        const auto name = QFile::encodeName(parts.last());
        struct stat attrs{};
        bool ok = ::fstatat(parent, name.constData(), &attrs, AT_SYMLINK_NOFOLLOW) == 0
            && node.identity == QString::number(attrs.st_dev) + ':' + QString::number(attrs.st_ino)
            && node.directory == bool(S_ISDIR(attrs.st_mode)) && node.link == bool(S_ISLNK(attrs.st_mode));
        if (ok && active->load() && operation->load())
            ok = ::unlinkat(parent, name.constData(), node.directory && !node.link ? AT_REMOVEDIR : 0) == 0;
        else ok = false;
        ::close(parent);
#else
        const bool ok = node.directory && !node.link ? QDir().rmdir(node.path) : QFile::remove(node.path);
#endif
        return ok ? QString{} : QStringLiteral("删除失败：%1").arg(node.path);
    };
    io.progress = progress;
    return failed(removal::run(path, directory, io));
}
Result mutate(RemoteFileOperation operation, const QString &path, const QString &destination, quint32 mode, bool recursive)
{
    if (!valid(path) || QFileInfo(path).isRoot()) return failed(QStringLiteral("无效本地路径或系统根目录"));
    const auto info = QFileInfo(path);
    bool ok = false;
    switch (operation) {
    case RemoteFileOperation::MakeDirectory: ok = QDir().mkdir(path); break;
    case RemoteFileOperation::Rename:
        ok = valid(destination) && !QFileInfo::exists(destination) && !QFileInfo(destination).isSymLink() && QDir().rename(path, destination); break;
    case RemoteFileOperation::Remove:
        ok = info.isDir() && !info.isSymLink() ? QDir().rmdir(path) : QFile::remove(path); break;
    case RemoteFileOperation::ChangePermissions:
        if (recursive) return failed(QStringLiteral("本地递归改权限暂不支持，请使用本地终端明确执行"));
#ifndef Q_OS_WIN
        ok = !info.isSymLink() && ::chmod(QFile::encodeName(path).constData(), mode & 0777U) == 0;
#endif
        break;
    default: break;
    }
    return ok ? Result{} : failed(QStringLiteral("本地操作失败：请检查权限、同名项；仅可删除空目录，不跟随链接改权限"));
}
Result copy(const QString &source, const QString &target, const Cancellation &active, const Cancellation &transfer, quint64 rate)
{
    if (!valid(source) || !valid(target) || !QFileInfo(source).isFile() || QFileInfo(source).isSymLink()
        || QFileInfo(target).isSymLink() || (QFileInfo::exists(target) && !QFileInfo(target).isFile())
        || QFileInfo(source).canonicalFilePath() == QFileInfo(target).canonicalFilePath())
        return failed(QStringLiteral("仅支持不同路径的普通文件复制，不跟随符号链接"));
    QFile input(source); QSaveFile output(target); output.setDirectWriteFallback(false);
    if (!input.open(QIODevice::ReadOnly)) return failed(input.errorString());
    if (!output.open(QIODevice::WriteOnly)) return failed(output.errorString());
    Result result; QElapsedTimer timer; timer.start();
    while (!input.atEnd()) {
        if (!active->load() || !transfer->load()) return failed(QStringLiteral("已取消本地复制"));
        const auto bytes = input.read(64 * 1024);
        if (bytes.isEmpty() && input.error() != QFile::NoError) return failed(input.errorString());
        if (output.write(bytes) != bytes.size()) return failed(output.errorString());
        result.bytes += bytes.size();
        while (rate && result.bytes * 1000.0 / rate > timer.elapsed()) {
            if (!active->load() || !transfer->load()) return failed(QStringLiteral("已取消本地复制"));
            QThread::msleep(10);
        }
    }
    if (!active->load() || !transfer->load()) return failed(QStringLiteral("已取消本地复制"));
    const auto metadataError = preserveDestinationMetadata(output, target);
    if (!metadataError.isEmpty()) return failed(metadataError);
    if (!output.commit()) return failed(output.errorString());
    return result;
}
Result directorySize(const QString &path, const Cancellation &active)
{
    if (!valid(path) || QFileInfo(path).isSymLink()) return failed(QStringLiteral("无效本地目录"));
    Result result; QElapsedTimer timer; timer.start(); int count = 0;
    QDirIterator it(path, QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (active->load() && it.hasNext()) {
        if (++count > 10000 || timer.elapsed() > 2000) return failed(QStringLiteral("目录超过 10000 项或计算超时"));
        it.next(); const auto info = it.fileInfo();
        if (info.isFile() && !info.isSymLink()) result.bytes += qMax<qint64>(0, info.size());
    }
    return result;
}
Result command(const QByteArray &command, const Cancellation &active)
{
#ifdef Q_OS_WIN
    Q_UNUSED(command); Q_UNUSED(active);
    return failed(QStringLiteral("Windows 本地管理工具尚未接入；请使用本地终端"));
#else
    QProcess process; process.setProcessChannelMode(QProcess::MergedChannels);
    process.start(QStringLiteral("/bin/sh"), {QStringLiteral("-c"), QString::fromUtf8(command)});
    process.closeWriteChannel(); Result result; QElapsedTimer timer; timer.start();
    while (process.state() != QProcess::NotRunning) {
        process.waitForReadyRead(40); result.data += process.readAll();
        if (!active->load() || timer.elapsed() > 14000 || result.data.size() > 512 * 1024) {
            process.kill(); process.waitForFinished(1000); return failed(QStringLiteral("本地工具已取消、超时或输出超限"));
        }
    }
    result.data += process.readAll();
    if (result.data.size() > 512 * 1024) return failed(QStringLiteral("本地工具输出超限"));
    if (process.error() == QProcess::FailedToStart) result.error = process.errorString();
    return result;
#endif
}
Result metrics(const Cancellation &active, bool processes, bool disks)
{
    Result r; auto &s = r.snapshot;
    s.capturedAt = QDateTime::currentDateTime(); s.cpuCoreCount = qMax(1, QThread::idealThreadCount());
#ifdef Q_OS_MACOS
    natural_t cpus = 0; processor_info_array_t info = nullptr; mach_msg_type_number_t count = 0;
    if (host_processor_info(mach_host_self(), PROCESSOR_CPU_LOAD_INFO, &cpus, &info, &count) == KERN_SUCCESS) {
        for (natural_t i = 0; i < cpus; ++i) {
            LinuxCpuTimes c;
            c.user = info[i * CPU_STATE_MAX + CPU_STATE_USER]; c.nice = info[i * CPU_STATE_MAX + CPU_STATE_NICE];
            c.system = info[i * CPU_STATE_MAX + CPU_STATE_SYSTEM]; c.idle = info[i * CPU_STATE_MAX + CPU_STATE_IDLE];
            s.cpu.user += c.user; s.cpu.nice += c.nice; s.cpu.system += c.system; s.cpu.idle += c.idle; s.cpuCores.append(c);
        }
        vm_deallocate(mach_task_self(), reinterpret_cast<vm_address_t>(info), count * sizeof(integer_t));
    }
    size_t size = sizeof(s.memoryTotalBytes); sysctlbyname("hw.memsize", &s.memoryTotalBytes, &size, nullptr, 0);
    vm_statistics64_data_t vm{}; mach_msg_type_number_t vmCount = HOST_VM_INFO64_COUNT;
    if (host_statistics64(mach_host_self(), HOST_VM_INFO64, reinterpret_cast<host_info64_t>(&vm), &vmCount) == KERN_SUCCESS)
        s.memoryAvailableBytes = quint64(vm.free_count + vm.inactive_count) * vm_page_size;
    timeval boot{}; int mib[]{CTL_KERN, KERN_BOOTTIME}; size = sizeof(boot);
    if (sysctl(mib, 2, &boot, &size, nullptr, 0) == 0) s.uptimeSeconds = qMax<qint64>(0, QDateTime::currentSecsSinceEpoch() - boot.tv_sec);
    if (!s.uptimeSeconds) {timespec uptime{}; if (clock_gettime(CLOCK_MONOTONIC, &uptime) == 0) s.uptimeSeconds = uptime.tv_sec;}
    double load[3]{}; if (getloadavg(load, 3) == 3) {s.load1 = load[0]; s.load5 = load[1]; s.load15 = load[2];}
    ifaddrs *interfaces = nullptr;
    if (getifaddrs(&interfaces) == 0) {
        for (auto *it = interfaces; it; it = it->ifa_next) if (it->ifa_addr && it->ifa_addr->sa_family == AF_LINK && it->ifa_data) {
            auto *data = static_cast<if_data *>(it->ifa_data);
            s.networks.append({QString::fromLocal8Bit(it->ifa_name), data->ifi_ibytes, data->ifi_obytes});
        }
        freeifaddrs(interfaces);
    }
#elif defined(Q_OS_LINUX)
    for (const auto &line : boundedRead("/proc/stat").split('\n')) {
        if (!line.startsWith("cpu")) continue;
        const auto f = line.simplified().split(' '); if (f.size() < 5) continue;
        LinuxCpuTimes c; c.user = f[1].toULongLong(); c.nice = f[2].toULongLong(); c.system = f[3].toULongLong(); c.idle = f[4].toULongLong();
        if (f.size() > 5) c.ioWait = f[5].toULongLong();
        if (f[0] == "cpu") s.cpu = c; else s.cpuCores.append(c);
    }
    for (const auto &line : boundedRead("/proc/meminfo").split('\n')) {
        const auto f = line.simplified().split(' '); if (f.size() < 2) continue;
        if (f[0] == "MemTotal:") s.memoryTotalBytes = f[1].toULongLong() * 1024;
        if (f[0] == "MemAvailable:") s.memoryAvailableBytes = f[1].toULongLong() * 1024;
    }
    s.uptimeSeconds = boundedRead("/proc/uptime").split(' ').first().toDouble();
    const auto load = boundedRead("/proc/loadavg").split(' ');
    if (load.size() >= 3) {s.load1 = load[0].toDouble(); s.load5 = load[1].toDouble(); s.load15 = load[2].toDouble();}
    for (const auto &line : boundedRead("/proc/net/dev").split('\n')) {
        const auto colon = line.indexOf(':'); if (colon < 0) continue;
        const auto f = line.mid(colon + 1).simplified().split(' '); if (f.size() < 9) continue;
        s.networks.append({QString::fromUtf8(line.left(colon).trimmed()), f[0].toULongLong(), f[8].toULongLong()});
    }
#elif defined(Q_OS_WIN)
    FILETIME idle{}, kernel{}, user{};
    if (GetSystemTimes(&idle, &kernel, &user)) {
        const auto ticks = [](FILETIME f) {return (quint64(f.dwHighDateTime) << 32) | f.dwLowDateTime;};
        s.cpu.idle = ticks(idle); s.cpu.system = ticks(kernel) - ticks(idle); s.cpu.user = ticks(user);
    }
    MEMORYSTATUSEX memory{}; memory.dwLength = sizeof(memory);
    if (GlobalMemoryStatusEx(&memory)) {s.memoryTotalBytes = memory.ullTotalPhys; s.memoryAvailableBytes = memory.ullAvailPhys;}
    s.uptimeSeconds = GetTickCount64() / 1000;
#endif
    if (disks) for (const auto &disk : QStorageInfo::mountedVolumes()) {
        if (s.disks.size() >= 128 || !active->load()) break;
        if (!disk.isReady() || disk.bytesTotal() <= 0) continue;
        const quint64 total = disk.bytesTotal(), available = qMax<qint64>(0, disk.bytesAvailable());
        const quint64 used = total - qMin<quint64>(total, qMax<qint64>(0, disk.bytesFree()));
        s.disks.append({QString::fromUtf8(disk.fileSystemType()), disk.rootPath(), total, used, available, int(used * 100.0 / total)});
    }
    s.includesDisks = disks;
#ifndef Q_OS_WIN
    // Only fixed read-only ps arguments. No shell or user command interpolation.
    if (processes) {
    QProcess ps; ps.start(QStringLiteral("/bin/ps"), {"-axo", "pid=,user=,%cpu=,%mem=,rss=,comm="});
    QElapsedTimer timer; timer.start(); QByteArray output;
    while (ps.state() != QProcess::NotRunning) {
        ps.waitForReadyRead(40); output += ps.readAllStandardOutput();
        if (!active->load() || timer.elapsed() > 1500 || output.size() > 1024 * 1024) {ps.kill(); ps.waitForFinished(500); break;}
    }
    output += ps.readAllStandardOutput();
    const QRegularExpression pattern(QStringLiteral("^\\s*(\\d+)\\s+(\\S+)\\s+([\\d.]+)\\s+([\\d.]+)\\s+(\\d+)\\s+(.+)$"));
    for (const auto &line : output.split('\n')) {
        const auto match = pattern.match(QString::fromUtf8(line)); if (!match.hasMatch()) continue;
        s.processes.append({match.captured(1).toInt(), match.captured(2), match.captured(3).toDouble(), match.captured(4).toDouble(), match.captured(5).toULongLong() * 1024, match.captured(6)});
    }
    std::sort(s.processes.begin(), s.processes.end(), [](const auto &a, const auto &b) {return a.cpuPercent > b.cpuPercent;});
    if (s.processes.size() > 100) s.processes.resize(100);
    s.includesProcesses = true;
    }
#else
    Q_UNUSED(processes);
#endif
    return r;
}
}
