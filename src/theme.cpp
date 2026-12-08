#include "theme.h"

#include <QColor>
#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusReply>
#include <QDBusVariant>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHash>
#include <QPointer>
#include <QQmlEngine>
#include <QStyleHints>
#include <QTextStream>
#include <QVariant>

namespace {
// Fallbacks for machines without omarchy themes. Keep them boring.
const QString kDarkBackground = QStringLiteral("#101010");
const QString kDarkForeground = QStringLiteral("#eeeeee");
const QString kDarkSelection = QStringLiteral("#186a9a");
const QString kLightBackground = QStringLiteral("#ffffff");
const QString kLightForeground = QStringLiteral("#222324");
const QString kLightSelection = QStringLiteral("#2077b2");
// ⚠️ NOT an arbitrary blue: this is the accent the interface was drawn in, so
// a machine with no Omarchy theme gets the app exactly as it always looked.
const QString kDefaultAccent = QStringLiteral("#27C2FF");

QString currentDir() {
    return QDir::homePath() + QStringLiteral("/.local/state/omarchy/current");
}

QVariant unwrapVariant(QVariant value) {
    while (value.canConvert<QDBusVariant>())
        value = value.value<QDBusVariant>().variant();
    return value;
}

struct PortalCache {
    QVariant colorScheme;
    QVariant textScale;
    bool schemePending = false;
    bool scalePending = false;
};

QHash<const OmarchyTheme *, PortalCache> &portalCaches() {
    static QHash<const OmarchyTheme *, PortalCache> caches;
    return caches;
}

// Asynchronous portal Read so a slow or absent portal never blocks the GUI thread.
void queryPortalAsync(OmarchyTheme *theme, const QString &nameSpace, const QString &key, bool isScheme) {
    if (!theme || (qApp && qApp->property("omaedit.agent").toBool()))
        return;
    const QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected())
        return;

    PortalCache &cache = portalCaches()[theme];
    bool &pending = isScheme ? cache.schemePending : cache.scalePending;
    if (pending)
        return;
    pending = true;

    QDBusMessage request = QDBusMessage::createMethodCall(
        QStringLiteral("org.freedesktop.portal.Desktop"),
        QStringLiteral("/org/freedesktop/portal/desktop"),
        QStringLiteral("org.freedesktop.portal.Settings"),
        QStringLiteral("Read"));
    request << nameSpace << key;

    auto *watcher = new QDBusPendingCallWatcher(bus.asyncCall(request, 150), theme);
    QPointer<OmarchyTheme> guard(theme);
    QObject::connect(watcher, &QDBusPendingCallWatcher::finished, theme, [watcher, guard, isScheme] {
        watcher->deleteLater();
        if (!guard)
            return;
        auto it = portalCaches().find(guard.data());
        if (it == portalCaches().end())
            return;
        (isScheme ? it->schemePending : it->scalePending) = false;
        const QDBusReply<QDBusVariant> reply(*watcher);
        if (!reply.isValid())
            return;
        const QVariant value = reply.value().variant();
        QVariant &slot = isScheme ? it->colorScheme : it->textScale;
        if (slot == value)
            return;
        slot = value;
        guard->reload();
    });
}

bool portalSchemeIsDark(const QVariant &value, bool *known) {
    bool ok = false;
    const uint scheme = unwrapVariant(value).toUInt(&ok);
    if (!ok)
        return false;
    if (scheme == 1 || scheme == 2) {
        *known = true;
        return scheme == 1;
    }
    return false;
}

qreal sanitizedTextScale(const QVariant &value) {
    bool ok = false;
    const qreal scale = unwrapVariant(value).toDouble(&ok);
    if (!ok || scale <= 0)
        return 1.0;
    return qBound(0.5, scale, 3.0);
}

QString unquoted(QString value) {
    if (value.size() >= 2
            && ((value.front() == QLatin1Char('"') && value.back() == QLatin1Char('"'))
                || (value.front() == QLatin1Char('\'') && value.back() == QLatin1Char('\''))))
        return value.mid(1, value.size() - 2);
    return value;
}
}

OmarchyTheme *OmarchyTheme::instance() {
    static OmarchyTheme *shared = new OmarchyTheme;
    return shared;
}

OmarchyTheme::OmarchyTheme(QObject *parent) : QObject(parent) {
    portalCaches().insert(this, {});
    connect(this, &QObject::destroyed, [self = static_cast<const OmarchyTheme *>(this)] {
        portalCaches().remove(self);
    });

    if (QGuiApplication::styleHints()) {
        connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged,
                this, &OmarchyTheme::reload);
    }

    const bool agent = qApp && qApp->property("omaedit.agent").toBool();
    if (!agent) {
        QDBusConnection::sessionBus().connect(
            QString(),
            QStringLiteral("/org/freedesktop/portal/desktop"),
            QStringLiteral("org.freedesktop.portal.Settings"),
            QStringLiteral("SettingChanged"),
            this,
            SLOT(handlePortalSettingChanged(QString,QString,QDBusVariant)));
    }

    // A theme switch swaps the `current` symlink, so the watch paths have to be
    // re-armed every time, not just at startup.
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, &OmarchyTheme::reload);
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, &OmarchyTheme::reload);

    reload();
    if (!agent) {
        queryPortalAsync(this, QStringLiteral("org.freedesktop.appearance"), QStringLiteral("color-scheme"), true);
        queryPortalAsync(this, QStringLiteral("org.gnome.desktop.interface"), QStringLiteral("text-scaling-factor"), false);
    }
}

QString OmarchyTheme::fixedAccent() {
    return kDefaultAccent;
}

QString OmarchyTheme::themeFile(const QString &home) {
    return home + QStringLiteral("/.local/state/omarchy/current/theme/colors.toml");
}

QString OmarchyTheme::colorsPath() {
    return themeFile(QDir::homePath());
}

QHash<QString, QString> OmarchyTheme::colorsFromFile(const QString &path) {
    QHash<QString, QString> colors;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
        return colors;

    QTextStream in(&file);
    while (!in.atEnd()) {
        const QString line = in.readLine().trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#')))
            continue;

        const int equals = line.indexOf(QLatin1Char('='));
        if (equals < 0)
            continue;

        colors.insert(line.left(equals).trimmed(), unquoted(line.mid(equals + 1).trimmed()));
    }
    return colors;
}

QString OmarchyTheme::foregroundFor(const QString &color) {
    bool known = false;
    const bool dark = isDark(color, &known);
    if (!known)
        return QStringLiteral("black");
    return dark ? QStringLiteral("white") : QStringLiteral("black");
}

bool OmarchyTheme::isDark(const QString &color, bool *known) {
    const QColor parsed = QColor::fromString(color);
    if (!parsed.isValid()) {
        *known = false;
        return false;
    }
    *known = true;
    return 0.299 * parsed.redF() + 0.587 * parsed.greenF() + 0.114 * parsed.blueF() < 0.5;
}

void OmarchyTheme::reload() {
    watchTheme();

    const bool wasDark = m_darkMode;
    const qreal wasTextScale = m_textScale;
    const QString wasBackground = m_background;
    const QString wasForeground = m_foreground;
    const QString wasAccent = m_accent;
    const QString wasSelection = m_selection;
    const bool wasFollowing = m_following;

    m_darkMode = detectDarkMode();
    m_textScale = detectTextScale();

    m_background = m_darkMode ? kDarkBackground : kLightBackground;
    m_foreground = m_darkMode ? kDarkForeground : kLightForeground;
    m_selection = m_darkMode ? kDarkSelection : kLightSelection;
    m_accent = kDefaultAccent;
    m_following = false;

    const QHash<QString, QString> colors = colorsFromFile(colorsPath());
    // Returns whether the theme actually supplied a usable colour: a missing
    // key and a junk value are the same answer — keep the fallback.
    const auto take = [&colors](const QString &key, QString &target) {
        const QString value = colors.value(key);
        if (value.isEmpty() || !QColor::fromString(value).isValid())
            return false;
        target = value;
        return true;
    };
    take(QStringLiteral("background"), m_background);
    take(QStringLiteral("foreground"), m_foreground);
    m_following = take(QStringLiteral("accent"), m_accent);
    take(QStringLiteral("selection"), m_selection);

    // The theme's own mode wins over the portal's: the palette on screen is the
    // one the user picked. Fall back to the background's luminance.
    const QString mode = colors.value(QStringLiteral("mode"));
    if (mode == QStringLiteral("dark") || mode == QStringLiteral("light")) {
        m_darkMode = mode == QStringLiteral("dark");
    } else if (!colors.isEmpty()) {
        bool known = false;
        const bool dark = isDark(m_background, &known);
        if (known)
            m_darkMode = dark;
    }

    if (m_darkMode != wasDark)
        emit darkModeChanged();
    if (!qFuzzyCompare(m_textScale, wasTextScale))
        emit textScaleChanged();
    if (m_background != wasBackground || m_foreground != wasForeground
            || m_accent != wasAccent || m_selection != wasSelection
            || m_following != wasFollowing)
        emit colorsChanged();
}

void OmarchyTheme::handlePortalSettingChanged(const QString &nameSpace, const QString &key,
                                              const QDBusVariant &value) {
    Q_UNUSED(nameSpace)
    if (key == QStringLiteral("color-scheme")) {
        portalCaches()[this].colorScheme = value.variant();
        reload();
    } else if (key == QStringLiteral("text-scaling-factor")) {
        portalCaches()[this].textScale = value.variant();
        reload();
    }
}

void OmarchyTheme::watchTheme() {
    const QStringList watched = m_watcher.files() + m_watcher.directories();
    if (!watched.isEmpty())
        m_watcher.removePaths(watched);

    // ⚠️ The parent matters as much as the target: setting a theme REPLACES
    // the `current` symlink, which leaves the inode behind it untouched, so a
    // watcher armed only on what the link points at hears nothing ever again.
    // The directory holding the link does get the event, and that is what
    // makes a live theme change repaint a running window.
    const QString stateDir = QFileInfo(currentDir()).path();
    const QString themeDir = currentDir() + QStringLiteral("/theme");
    if (QDir(stateDir).exists())
        m_watcher.addPath(stateDir);
    if (QDir(currentDir()).exists())
        m_watcher.addPath(currentDir());
    if (QDir(themeDir).exists())
        m_watcher.addPath(themeDir);
    if (QFileInfo::exists(colorsPath()))
        m_watcher.addPath(colorsPath());
}

bool OmarchyTheme::detectDarkMode() const {
    bool known = false;
    const QVariant scheme = portalCaches().value(this).colorScheme;
    if (scheme.isValid()) {
        const bool dark = portalSchemeIsDark(scheme, &known);
        if (known)
            return dark;
    }

    if (QGuiApplication::styleHints()) {
        const Qt::ColorScheme qtScheme = QGuiApplication::styleHints()->colorScheme();
        if (qtScheme != Qt::ColorScheme::Unknown)
            return qtScheme == Qt::ColorScheme::Dark;
    }

    return true;
}

qreal OmarchyTheme::detectTextScale() const {
    const QVariant factor = portalCaches().value(this).textScale;
    return factor.isValid() ? sanitizedTextScale(factor) : 1.0;
}

// Registered at application startup rather than beside the other QML types in
// main.cpp: every window builds its own QQmlApplicationEngine and so does each
// QML test, and Ui/Theme.qml — a singleton every one of them imports — would
// fail to load wherever the registration had been forgotten, taking the whole
// interface with it.
//
// The instance is shared (see instance()), C++-owned, and outlives every
// engine that reads it.
static void registerOmarchyTheme() {
    qmlRegisterSingletonType<OmarchyTheme>(
        "OmaEdit.Desktop", 1, 0, "OmarchyTheme",
        [](QQmlEngine *, QJSEngine *) -> QObject * {
            OmarchyTheme *theme = OmarchyTheme::instance();
            QQmlEngine::setObjectOwnership(theme, QQmlEngine::CppOwnership);
            return theme;
        });
}
Q_COREAPP_STARTUP_FUNCTION(registerOmarchyTheme)
