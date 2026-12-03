#pragma once

#include <QObject>
#include <QVariant>
#include <QColor>
#include <QRegularExpression>
#include <QNetworkProxy>

namespace noxshell {

struct HighlightRule {
    QString id, name, pattern;
    QColor color;
    bool enabled{true};
    bool custom{false};
};

// Each read uses its own QSettings object, including worker-thread snapshots.
class AppSettings final : public QObject {
    Q_OBJECT
public:
    static AppSettings *instance();
    static QVariant value(const QString &key);
    static QVariant defaultValue(const QString &key);
    static QVariantMap defaults();
    static QVariantMap shortcutDefaults();
    static QString shortcutError(const QString &key, const QString &sequence, const QVariantMap &overrides = {});
    static QByteArray exportSettings();
    // Validate the entire document before applying; never imports credentials.
    static QString importSettings(const QByteArray &document);
    static QStringList favoriteDirectories(const QString &scope);
    void setFavoriteDirectories(const QString &scope, const QStringList &paths);
    static QList<HighlightRule> highlightRules();
    static void saveHighlightRules(const QList<HighlightRule> &rules);
    static QNetworkProxy proxyFor(const QString &host, quint16 port);
    void setValue(const QString &key, const QVariant &value);
    void reset();
signals:
    void changed(const QString &key);
    void favoriteDirectoriesChanged(const QString &scope);
};

} // namespace noxshell
