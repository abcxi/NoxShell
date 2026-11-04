#pragma once
#include "ServerProfile.h"
#include "LinuxMetrics.h"
#include "RemoteFileEntry.h"
#include <atomic>
#include <memory>
#include <functional>

namespace noxshell::local {
using Cancellation = std::shared_ptr<std::atomic_bool>;
struct Result {
    QString error;
    QByteArray data;
    RemoteFileEntries entries;
    quint64 bytes{};
    LinuxMetricsSnapshot snapshot;
};
ServerProfile profile();
QString shell(const QString &selection = QStringLiteral("default"));
QStringList shellArguments(const QString &selection = QStringLiteral("default"));
Result list(const QString &path, const Cancellation &active);
Result read(const QString &path, quint64 cap);
Result write(const QString &path, const QByteArray &data, bool overwrite);
Result remove(const QString &path, bool directory, const Cancellation &active, const Cancellation &operation,
    const std::function<void(quint64, quint64)> &progress = {});
Result mutate(RemoteFileOperation operation, const QString &path, const QString &destination = {}, quint32 mode = 0, bool recursive = false);
Result copy(const QString &source, const QString &target, const Cancellation &active, const Cancellation &transfer, quint64 rate);
Result directorySize(const QString &path, const Cancellation &active);
Result metrics(const Cancellation &active, bool processes, bool disks);
Result command(const QByteArray &command, const Cancellation &active);
}
