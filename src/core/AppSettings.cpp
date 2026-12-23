#include "AppSettings.h"

#include <QSettings>
#include <QNetworkProxyFactory>
#include <QNetworkProxyQuery>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeySequence>
#include <QSet>
#include <cmath>

namespace noxshell {
AppSettings *AppSettings::instance() { static AppSettings settings; return &settings; }

QVariantMap AppSettings::shortcutDefaults()
{
    return {{"shortcuts/settings", "Ctrl+,"}, {"shortcuts/files", "Ctrl+Shift+F"}, {"shortcuts/agent", "Ctrl+Shift+A"},
#ifdef Q_OS_MACOS
        {"shortcuts/splitVertical", "Ctrl+D"}, {"shortcuts/splitHorizontal", "Ctrl+Shift+D"}};
#else
        {"shortcuts/splitVertical", "Ctrl+Shift+D"}, {"shortcuts/splitHorizontal", "Ctrl+Shift+E"}};
#endif
}
QVariantMap AppSettings::defaults()
{
    auto values = QVariantMap{
        {"general/openTerminal", true}, {"general/showLatency", false},
        {"general/serverStatus", true}, {"general/confirmClose", true},
#ifdef Q_OS_MACOS
        {"general/closeBehavior", "hide"},
#else
        {"general/closeBehavior", "quit"},
#endif
        {"general/rdpImmersive", true}, {"terminal/copyOnSelect", false},
        {"terminal/rightClick", "menu"}, {"terminal/bracketedPaste", true},
        {"terminal/warnMultilinePaste", false}, {"terminal/autoComplete", true},
        {"terminal/prediction", true}, {"terminal/completionAccept", "Tab"},
        {"terminal/completionCycle", "arrows"}, {"terminal/completionWrap", false},
        {"terminal/idleMinutes", 120}, {"terminal/scrollback", 2000},
        {"terminal/sessionLog", false}, {"terminal/shell", "default"},
        {"terminal/wheelBehavior", "arrows"}, {"terminal/fontSize", 12},
        {"terminal/lineSpacing", 1.05}, {"terminal/autoEnglishInput", true},
        {"terminal/fontWeight", 400}, {"terminal/cursorShape", "shell"},
        {"terminal/cursorBlink", true}, {"terminal/palette", "follow"},
        {"terminal/foregroundColor", ""},
        {"terminal/backgroundImage", ""}, {"terminal/backgroundOpacity", 20},
        {"terminal/backgroundFit", "cover"}, {"files/overwrite", "ask"},
        {"files/autoSave", false}, {"agent/notifications", false},
        {"agent/default", "codex"}, {"proxy/mode", "direct"},
        {"proxy/type", "socks5"}, {"proxy/host", "127.0.0.1"},
        {"proxy/port", 1080}, {"proxy/user", ""}, {"proxy/credentialRef", ""},
        {"ai/enabled", false}, {"ai/baseUrl", ""}, {"ai/model", ""},
        {"ai/credentialRef", ""}, {"tabs/showUser", false}, {"tabs/showHost", false},
        {"tabs/maxTitleLength", 20}, {"tabs/confirmClose", true},
        {"ui/themeMode", "system"},
    };
    const auto shortcuts = shortcutDefaults();
    for (auto it = shortcuts.cbegin(); it != shortcuts.cend(); ++it) values.insert(it.key(), it.value());
    return values;
}
namespace {
QString keySequenceIssue(const QKeySequence &sequence)
{
    if (sequence.isEmpty() || sequence.count() != 1 || sequence[0].key() == Qt::Key_unknown
        || sequence[0].key() == Qt::Key_Control || sequence[0].key() == Qt::Key_Meta
        || sequence[0].key() == Qt::Key_Alt || sequence[0].key() == Qt::Key_Shift
        || sequence[0].keyboardModifiers() == Qt::NoModifier)
        return QStringLiteral("请使用带修饰键的单组快捷键");
    for (const auto standard : {QKeySequence::Copy, QKeySequence::Paste, QKeySequence::Cut,
                               QKeySequence::Undo, QKeySequence::Redo, QKeySequence::SelectAll,
                               QKeySequence::Quit, QKeySequence::Close})
        if (QKeySequence::keyBindings(standard).contains(sequence)) return QStringLiteral("该按键保留用于复制、编辑、关闭或退出，不能用于工作区操作");
#ifdef Q_OS_MACOS
    constexpr auto terminalControl = Qt::MetaModifier; // physical Control on macOS
#else
    constexpr auto terminalControl = Qt::ControlModifier;
#endif
    const auto key = sequence[0].key();
    const auto modifiers = sequence[0].keyboardModifiers();
    if ((modifiers == terminalControl && (key == Qt::Key_C || key == Qt::Key_D || key == Qt::Key_Z || key == Qt::Key_L))
        || (modifiers == Qt::AltModifier && (key == Qt::Key_Left || key == Qt::Key_Right)))
        return QStringLiteral("该按键保留用于终端输入和光标移动");
    return {};
}
QVariant checkedSetting(const QString &key,const QVariant &input)
{
    static const QMap<QString,QStringList> enums{
        {"general/closeBehavior",{"quit","hide"}}, {"terminal/rightClick",{"menu","paste"}},
        {"terminal/completionAccept",{"Tab","Enter"}}, {"terminal/completionCycle",{"arrows","ctrl"}},
        {"terminal/shell",{"default","bash","zsh","sh","fish"}}, {"terminal/wheelBehavior",{"arrows","scroll"}},
        {"terminal/cursorShape",{"shell","block","beam","underline"}},
        {"terminal/palette",{"follow","light","dark","solarized","dracula"}},
        {"terminal/backgroundFit",{"cover","contain","stretch","tile"}},
        {"files/overwrite",{"ask","overwrite","skip"}}, {"proxy/mode",{"direct","system","manual"}},
        {"proxy/type",{"http","socks5"}}, {"ui/themeMode",{"system","light","dark"}},
        {"agent/default",{"codebuddy","codex","claude","opencode","kimi","agent"}}
    };
    static const QMap<QString,QPair<double,double>> ranges{
        {"terminal/idleMinutes",{15,720}}, {"terminal/scrollback",{1,10000}},
        {"terminal/fontSize",{8,32}}, {"terminal/fontWeight",{100,900}},
        {"terminal/lineSpacing",{1,2}}, {"terminal/backgroundOpacity",{0,100}},
        {"proxy/port",{1,65535}}, {"tabs/maxTitleLength",{8,60}}
    };
    if(enums.contains(key))return enums[key].contains(input.toString())?QVariant(input.toString()):QVariant{};
    if(ranges.contains(key)) {
        if(input.typeId()==QMetaType::Bool)return {};
        bool ok=false;const double n=input.toDouble(&ok);const auto range=ranges[key];
        if(!ok || !std::isfinite(n) || n<range.first || n>range.second)return {};
        if(key=="terminal/lineSpacing")return n;
        if(std::floor(n)!=n)return {};
        return int(n);
    }
    if(key.startsWith("shortcuts/")) {
        static const QStringList allowed{"shortcuts/settings","shortcuts/files","shortcuts/agent","shortcuts/splitVertical","shortcuts/splitHorizontal"};
        const QKeySequence seq(input.toString(),QKeySequence::PortableText);
        if(!allowed.contains(key)||!keySequenceIssue(seq).isEmpty())return {};
        return seq.toString(QKeySequence::PortableText);
    }
    if(key=="highlight/rules") {
        const auto doc=QJsonDocument::fromJson(input.toByteArray());if(!doc.isArray()||doc.array().size()>64)return {};
        QSet<QString> ids;
        for(const auto &v:doc.array()) {
            const auto rule=v.toObject();const auto id=rule["id"].toString(),pattern=rule["pattern"].toString();
            if(id.isEmpty()||id.size()>80||ids.contains(id)||rule["name"].toString().size()>80||pattern.isEmpty()
                ||pattern.size()>512||!QRegularExpression(pattern).isValid()||!QColor(rule["color"].toString()).isValid())return {};
            ids.insert(id);
        }
        return doc.toJson(QJsonDocument::Compact);
    }
    if (key == "terminal/foregroundColor") {
        if (input.typeId() != QMetaType::QString) return {};
        const auto text = input.toString().trimmed();
        if (text.isEmpty()) return QString{};
        const QColor color(text);
        if (!color.isValid()) return {};
        return color.name(QColor::HexRgb);
    }
    const auto defaults=AppSettings::defaults();
    if(!defaults.contains(key) && key!="terminal/fontFamily")return {};
    if(defaults.value(key).typeId()==QMetaType::Bool)return input.typeId()==QMetaType::Bool?input:QVariant{};
    if(input.typeId()!=QMetaType::QString)return {};
    const auto text=input.toString();if(text.size()>4096 || text.contains(QChar(0)))return {};
    return text;
}
}
QVariant AppSettings::defaultValue(const QString &key) { return defaults().value(key); }
QVariant AppSettings::value(const QString &key) { const auto v=checkedSetting(key,QSettings().value(key,defaultValue(key)));return v.isValid()?v:defaultValue(key); }
QString AppSettings::shortcutError(const QString &key, const QString &text, const QVariantMap &overrides)
{
    if (!shortcutDefaults().contains(key)) return QStringLiteral("未知快捷键设置");
    const QKeySequence sequence(text, QKeySequence::PortableText);
    if (const auto error = keySequenceIssue(sequence); !error.isEmpty()) return error;
    const auto defaults = shortcutDefaults();
    for (auto it = defaults.cbegin(); it != defaults.cend(); ++it)
        if (it.key() != key && QKeySequence(overrides.value(it.key(), value(it.key())).toString(), QKeySequence::PortableText) == sequence)
            return QStringLiteral("该快捷键已被其他工作区操作使用");
    return {};
}
void AppSettings::setValue(const QString &key, const QVariant &v)
{
    const auto checked=checkedSetting(key,v);
    if (!checked.isValid() || value(key) == checked) return;
    if (key.startsWith("shortcuts/") && !shortcutError(key, checked.toString()).isEmpty()) return;
    QSettings s; s.setValue(key, checked); s.sync(); emit changed(key);
}
QByteArray AppSettings::exportSettings()
{
    QJsonObject values;
    QSettings settings;
    for (const auto &key : settings.allKeys()) {
        if (key.endsWith("credentialRef")) continue;
        const auto checked = checkedSetting(key, settings.value(key));
        if (checked.isValid()) values.insert(key, QJsonValue::fromVariant(checked));
    }
    return QJsonDocument(QJsonObject{{"format", "noxshell-settings-v1"}, {"settings", values}}).toJson();
}
QString AppSettings::importSettings(const QByteArray &document)
{
    if (document.isEmpty() || document.size() > 1024 * 1024) return QStringLiteral("设置文件为空或超过 1 MiB 限制");
    QJsonParseError parseError;
    const auto json = QJsonDocument::fromJson(document, &parseError);
    const auto root = json.object();
    if (parseError.error != QJsonParseError::NoError || root.value("format") != "noxshell-settings-v1" || !root.value("settings").isObject())
        return QStringLiteral("设置文件格式不正确");
    const auto values = root.value("settings").toObject();
    if (values.size() > 128) return QStringLiteral("设置项数量超过限制");
    QVariantMap pending;
    for (auto it = values.begin(); it != values.end(); ++it) {
        if (it.key().endsWith("credentialRef")) continue;
        // Ignore keys from newer versions, but reject invalid known values.
        if (!defaults().contains(it.key()) && it.key() != "terminal/fontFamily" && it.key() != "highlight/rules") continue;
        const auto checked = checkedSetting(it.key(), it.value().toVariant());
        if (!checked.isValid()) return QStringLiteral("设置值无效，未应用任何更改：%1").arg(it.key());
        pending.insert(it.key(), checked);
    }
    for (auto it = pending.cbegin(); it != pending.cend(); ++it)
        if (it.key().startsWith("shortcuts/")) {
            const auto error = shortcutError(it.key(), it.value().toString(), pending);
            if (!error.isEmpty()) return QStringLiteral("%1：%2；未应用任何更改").arg(it.key(), error);
        }
    // A settings file may be shared by someone else. Never send an existing
    // saved proxy password to a newly imported proxy endpoint/account.
    for (const auto &key : {"proxy/mode", "proxy/type", "proxy/host", "proxy/port", "proxy/user"})
        if (pending.contains(key) && pending.value(key) != value(key)) {
            pending.insert("proxy/credentialRef", QString{});
            break;
        }
    QSettings settings;
    QVariantMap original;
    for (auto it = pending.cbegin(); it != pending.cend(); ++it) {original.insert(it.key(), settings.value(it.key())); settings.setValue(it.key(), it.value());}
    settings.sync();
    if (settings.status() != QSettings::NoError) {
        for (auto it = original.cbegin(); it != original.cend(); ++it)
            if (it.value().isValid()) settings.setValue(it.key(), it.value()); else settings.remove(it.key());
        settings.sync();
        return QStringLiteral("无法保存本地设置，请检查目录权限");
    }
    emit instance()->changed({});
    return {};
}
void AppSettings::reset()
{
    QSettings s;
    const auto all = defaults();
    for (auto it = all.cbegin(); it != all.cend(); ++it) s.remove(it.key());
    s.remove("terminal/fontFamily"); s.remove("highlight/rules"); s.sync(); emit changed({});
}
QStringList AppSettings::favoriteDirectories(const QString &scope)
{
    if (scope.isEmpty()) return {};
    return QSettings().value(QStringLiteral("files/favoriteDirectories/") + scope).toStringList();
}

void AppSettings::setFavoriteDirectories(const QString &scope, const QStringList &paths)
{
    if (scope.isEmpty()) return;
    QSettings settings;
    const auto key = QStringLiteral("files/favoriteDirectories/") + scope;
    if (paths.isEmpty()) settings.remove(key);
    else settings.setValue(key, paths);
    emit favoriteDirectoriesChanged(scope);
}

QList<HighlightRule> AppSettings::highlightRules()
{
    const auto stored = value("highlight/rules").toByteArray();
    if (!stored.isEmpty()) {
        QList<HighlightRule> rules;
        for (const auto &item : QJsonDocument::fromJson(stored).array()) {
            const auto o = item.toObject();
            rules.append({o["id"].toString(), o["name"].toString(), o["pattern"].toString(),
                QColor(o["color"].toString()), o["enabled"].toBool(), o["custom"].toBool()});
        }
        return rules;
    }
    return {
        {"ipv4", "IPv4 地址", R"(\b(?:(?:25[0-5]|2[0-4]\d|[01]?\d\d?)\.){3}(?:25[0-5]|2[0-4]\d|[01]?\d\d?)\b)", QColor("#00ACC1")},
        {"error", "ERROR 日志", R"((?i)\b(?:ERROR|FATAL|CRITICAL|FAIL(?:ED|URE)?)\b)", QColor("#F4515A")},
        {"warn", "WARN 日志", R"((?i)\bWARN(?:ING)?\b)", QColor("#E49A30")},
        {"info", "INFO 日志", R"((?i)\bINFO\b)", QColor("#27AE60")},
        {"debug", "DEBUG 日志", R"((?i)\bDEBUG\b)", QColor("#7588C7")},
        {"time", "时间戳", R"(\b\d{4}-\d{2}-\d{2}[T ]\d{2}:\d{2}:\d{2}(?:\.\d+)?(?:Z|[+-]\d{2}:?\d{2})?\b|\b\d{2}:\d{2}:\d{2}\b)", QColor("#AD7FEF")},
        {"url", "URL", R"(https?://[^\s<>]+)", QColor("#3D9EED")},
        {"path", "文件路径", R"((?:~|/)(?:[\w.-]+/)+[\w.-]*)", QColor("#38B5A0")},
    };
}
void AppSettings::saveHighlightRules(const QList<HighlightRule> &rules)
{
    QJsonArray array;
    for (const auto &r : rules) array.append(QJsonObject{{"id", r.id}, {"name", r.name},
        {"pattern", r.pattern}, {"color", r.color.name()}, {"enabled", r.enabled}, {"custom", r.custom}});
    instance()->setValue("highlight/rules", QJsonDocument(array).toJson(QJsonDocument::Compact));
}
QNetworkProxy AppSettings::proxyFor(const QString &host, quint16 port)
{
    const auto mode = value("proxy/mode").toString();
    if (mode == "system") {
        const auto proxies = QNetworkProxyFactory::systemProxyForQuery(QNetworkProxyQuery(host, port, "ssh"));
        for (const auto &p : proxies)
            if (p.type() == QNetworkProxy::Socks5Proxy || p.type() == QNetworkProxy::HttpProxy
                || p.type() == QNetworkProxy::NoProxy) return p;
        return QNetworkProxy(QNetworkProxy::NoProxy);
    }
    if (mode != "manual") return QNetworkProxy(QNetworkProxy::NoProxy);
    return QNetworkProxy(value("proxy/type").toString() == "http" ? QNetworkProxy::HttpProxy : QNetworkProxy::Socks5Proxy,
        value("proxy/host").toString(), value("proxy/port").value<quint16>(), value("proxy/user").toString());
}
} // namespace noxshell
