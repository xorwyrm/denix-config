#include <KConfig>
#include <KConfigGroup>
#include <KGlobalAccel>
#include <KWindowEffects>
#include <PlasmaQuick/PlasmaShellWaylandIntegration>
#include <QAction>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDesktopServices>
#include <QElapsedTimer>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QMoveEvent>
#include <QPainterPath>
#include <QPalette>
#include <QPlatformSurfaceEvent>
#include <QPointer>
#include <QProcess>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickWindow>
#include <QScreen>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QUrl>
#include "barmenustyle.h"
#include "controlglass.h"
#include "notificationstacks.h"

// Use the same tile dimensions as the Control Center pass in the Glass effect.
static QRegion paneRegion(const QRectF &box, bool notification)
{
    const qreal radius = notification && box.height() > 28 ? (box.width() < 200 ? 12 : 22) :
        box.height() > 110 ? (box.width() > 300 ? 22 : 35) :
        (box.width() > 3 * box.height() && box.height() > 40 ? 25 : box.height() / 2);
    QPainterPath path;
    path.addRoundedRect(box, radius, radius);
    return QRegion(path.toFillPolygon().toPolygon());
}

// One Wayland notification surface per entry in Plasma's popup stack. The
// shell sets x/y and visibility, including across displays and panel changes.
class BannerWindow : public QQuickWindow
{
    Q_OBJECT
    Q_PROPERTY(bool critical READ critical WRITE setCritical NOTIFY criticalChanged)
    Q_PROPERTY(bool replying READ replying WRITE setReplying NOTIFY replyingChanged)
    Q_PROPERTY(int inset READ inset CONSTANT)
    Q_PROPERTY(QModelIndex notification READ notification WRITE setNotification NOTIFY notificationChanged)
    Q_PROPERTY(QVariantMap noticeData READ noticeData NOTIFY noticeDataChanged)

public:
    BannerWindow()
    {
        setColor(Qt::transparent);
        // The shared title prefix selects the existing Control Center glass pass.
        setTitle(QStringLiteral("Control Center — Notification"));
        setFlags(Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint | Qt::WindowDoesNotAcceptFocus);
        m_shell = PlasmaShellWaylandIntegration::get(this);
        m_shell->setRole(QtWayland::org_kde_plasma_surface::role_notification);
        m_shell->setTakesFocus(false);
        // KWin animates the notification role itself. A second slide hint
        // would move the glass and the content twice during the same frame.
        connect(this, &QWindow::widthChanged, this, &BannerWindow::updateRegion);
        connect(this, &QWindow::heightChanged, this, &BannerWindow::updateRegion);
    }

    int inset() const { return 6; }
    QModelIndex notification() const { return m_notification; }
    QVariantMap noticeData() const { return m_noticeData; }
    void setNotification(const QModelIndex &item)
    {
        // Keep the last valid content while Plasma retires this delegate.
        if (!item.isValid() || item == m_notification)
            return;
        disconnect(m_updates);
        m_notification = item;
        m_updates = connect(item.model(), &QAbstractItemModel::dataChanged, this,
                            [this](const QModelIndex &first, const QModelIndex &last) {
            if (m_notification.isValid() && first.row() <= m_notification.row() && last.row() >= m_notification.row()) {
                m_noticeData = NotificationStacks::notificationData(m_notification);
                Q_EMIT noticeDataChanged();
            }
        });
        m_noticeData = NotificationStacks::notificationData(item);
        Q_EMIT notificationChanged();
        Q_EMIT noticeDataChanged();
    }
    bool critical() const { return m_critical; }
    bool replying() const { return m_replying; }
    void setCritical(bool value)
    {
        if (m_critical == value)
            return;
        m_critical = value;
        m_shell->setRole(value ? QtWayland::org_kde_plasma_surface::role_criticalnotification
                               : QtWayland::org_kde_plasma_surface::role_notification);
        Q_EMIT criticalChanged();
    }

    void setReplying(bool value)
    {
        if (m_replying == value)
            return;
        m_replying = value;
        m_shell->setTakesFocus(value);
        setFlag(Qt::WindowDoesNotAcceptFocus, !value);
        if (value)
            requestActivate();
        Q_EMIT replyingChanged();
    }

Q_SIGNALS:
    void criticalChanged();
    void replyingChanged();
    void notificationChanged();
    void noticeDataChanged();

protected:
    bool event(QEvent *event) override
    {
        // Placement can precede the first Wayland surface and its move events.
        if (m_shell && event->type() == QEvent::PlatformSurface
            && static_cast<QPlatformSurfaceEvent *>(event)->surfaceEventType() == QPlatformSurfaceEvent::SurfaceCreated) {
            m_shell->setPosition(position());
            updateRegion();
        }
        return QQuickWindow::event(event);
    }
    void moveEvent(QMoveEvent *event) override
    {
        m_shell->setPosition(event->pos());
        QQuickWindow::moveEvent(event);
    }

private:
    void updateRegion()
    {
        if (width() <= 2 * inset() || height() <= inset())
            return;
        const auto glass = paneRegion(QRectF(inset(), inset(), width() - 2 * inset(), height() - inset()), true);
        // The close control overlaps the upper left corner, outside the glass.
        setMask(glass | QRegion(QRect(0, 0, 22, 22), QRegion::Ellipse));
        KWindowEffects::enableBlurBehind(this, true, glass);
    }

    PlasmaShellWaylandIntegration *m_shell = nullptr;
    QPersistentModelIndex m_notification;
    QMetaObject::Connection m_updates;
    QVariantMap m_noticeData;
    bool m_critical = false;
    bool m_replying = false;
};

// A regular transparent Wayland surface. Plasma provides placement and focus,
// but no applet popup, theme frame, decoration, or dialog shadow.
class ControlWindow : public QQuickWindow
{
    Q_OBJECT
    Q_PROPERTY(QVariantList panes READ panes WRITE setPanes NOTIFY panesChanged)
    Q_PROPERTY(QRect activePane READ activePane WRITE setActivePane NOTIFY activePaneChanged)
    Q_PROPERTY(QRect scrollArea READ scrollArea WRITE setScrollArea NOTIFY scrollAreaChanged)
    Q_PROPERTY(bool darkMode READ darkMode NOTIFY appearanceChanged)
    Q_PROPERTY(QString colorScheme READ colorScheme NOTIFY appearanceChanged)

public:
    ControlWindow()
    {
        setColor(Qt::transparent);
        setTitle(QStringLiteral("Control Center"));
        setFlags(Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::NoDropShadowWindowHint);
        PlasmaShellWaylandIntegration::get(this)->setTakesFocus(true);
        // Expose a separate, unassigned action in System Settings → Shortcuts.
        auto *history = new QAction(QStringLiteral("Show Notification Center"), this);
        history->setObjectName(QStringLiteral("navis notification center"));
        history->setProperty("componentName", QStringLiteral("plasmashell"));
        connect(history, &QAction::triggered, this, &ControlWindow::notificationCenterTriggered);
        KGlobalAccel::self()->setGlobalShortcut(history, QKeySequence());
        connect(&m_schemeChange, &QProcess::finished, this, &ControlWindow::readAppearance);
        readAppearance();
        // A single animation frame can change every row and both masks.
        // Submit the final geometry once, before the scene is synchronized.
        connect(this, &QQuickWindow::afterAnimating, this, [this] {
            if (!isVisible())
                return;
            Q_EMIT syncPanes();
            if (m_regionPending)
                updateRegion();
        });
        connect(this, &QWindow::visibleChanged, this, [this](bool shown) {
            if (!shown)
                m_closed.start();
        });
        connect(qGuiApp, &QGuiApplication::focusWindowChanged, this, [this](QWindow *next) {
            if (next == this) {
                m_focused = true;
            } else if (isVisible() && m_focused && (!next || !isAncestorOf(next))) {
                hide();
            }
        });
    }

    QVariantList panes() const { return m_panes; }
    QRect activePane() const { return m_activePane; }
    void setActivePane(const QRect &pane)
    {
        if (m_activePane == pane)
            return;
        m_activePane = pane;
        scheduleRegion();
        Q_EMIT activePaneChanged();
    }
    QRect scrollArea() const { return m_scrollArea; }
    void setScrollArea(const QRect &area)
    {
        if (area == m_scrollArea)
            return;
        m_glassDirty |= area.isEmpty() != m_scrollArea.isEmpty();
        m_scrollArea = area;
        scheduleRegion();
        Q_EMIT scrollAreaChanged();
    }

    void setPanes(const QVariantList &panes)
    {
        if (m_panes == panes)
            return;
        m_panes = panes;
        m_glassDirty = true;
        // KWin still composites the last surface during its close animation.
        // Prepare hidden changes without replacing that surface's glass mask.
        scheduleRegion();
        Q_EMIT panesChanged();
    }

    Q_INVOKABLE void toggle(QQuickItem *launcher)
    {
        if (isVisible()) {
            hide();
            return;
        }
        // The click on the launcher may already have deactivated the window.
        if (!launcher || !launcher->window() || (m_closed.isValid() && m_closed.elapsed() < 150))
            return;
        readAppearance();
        m_focused = false;
        // Effects can be unloaded while the panel is hidden. Refresh the
        // capability once per opening without blocking the first frame.
        auto *query = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(ControlGlass::request(), 100), this);
        connect(query, &QDBusPendingCallWatcher::finished, this, [this](QDBusPendingCallWatcher *call) {
            const bool supported = ControlGlass::supportsPanes(call->reply());
            call->deleteLater();
            if (supported == m_controlSurfaces)
                return;
            m_controlSurfaces = supported;
            if (!m_scrollArea.isEmpty()) {
                m_glassDirty = true;
                scheduleRegion();
            }
        });
        QQuickWindow *panel = launcher->window();
        setTransientParent(panel);
        setScreen(panel->screen());
        const QRect screenBounds = screen()->geometry();
        const QRect panelBounds = panel->mask().isEmpty() ? QRect(QPoint(), panel->size()) : panel->mask().boundingRect();
        const QPoint corner(screenBounds.right() + 1 - width(),
                            panel->y() + panelBounds.bottom() + 1);
        setPosition(corner);
        PlasmaShellWaylandIntegration::get(this)->setPosition(corner);
        Q_EMIT syncPanes();
        m_glassDirty = true;
        updateRegion();
        show();
        requestActivate();
    }

    bool darkMode() const { return m_darkMode; }
    QString colorScheme() const { return m_colorScheme; }

    Q_INVOKABLE void applyColorScheme(const QString &scheme)
    {
        // Plasma's global light/dark switch also replaces icons, window
        // decorations and the shell theme. Only change the color palette.
        if (scheme.isEmpty() || scheme.startsWith(QLatin1Char('-')) || m_schemeChange.state() != QProcess::NotRunning)
            return;
        m_schemeChange.start(QStringLiteral("plasma-apply-colorscheme"), {scheme});
    }

    Q_INVOKABLE void shortcut(const QString &component, const QString &name)
    {
        auto message = QDBusMessage::createMethodCall(QStringLiteral("org.kde.kglobalaccel"),
            QStringLiteral("/component/") + component, QStringLiteral("org.kde.kglobalaccel.Component"),
            QStringLiteral("invokeShortcut"));
        message << name;
        QDBusConnection::sessionBus().send(message);
    }

    Q_INVOKABLE void editWidgets()
    {
        hide();
        QDBusConnection::sessionBus().send(QDBusMessage::createMethodCall(
            QStringLiteral("org.kde.plasmashell"), QStringLiteral("/PlasmaShell"),
            QStringLiteral("org.kde.PlasmaShell"), QStringLiteral("toggleWidgetExplorer")));
    }

    Q_INVOKABLE bool launch(const QString &name)
    {
        bool started = false;
        if (name.startsWith(QStringLiteral("kcm_")))
            started = QProcess::startDetached(QStringLiteral("systemsettings"), {name});
        else if (name == QStringLiteral("bluedevil-wizard") || name == QStringLiteral("bluedevil-sendfile"))
            started = QProcess::startDetached(name, {});
        if (started)
            hide();
        return started;
    }

    Q_INVOKABLE QVariantList volumes() const
    {
        QVariantList result;
        for (const auto &vol : QStorageInfo::mountedVolumes()) {
            if (!vol.isReady() || vol.bytesTotal() <= 0 || (!vol.isRoot()
                && !vol.rootPath().startsWith(QStringLiteral("/mnt/"))
                && !vol.rootPath().startsWith(QStringLiteral("/run/media/"))))
                continue;
            result.append(QVariantMap{{"name", vol.isRoot() ? QSysInfo::machineHostName() : vol.displayName()},
                                     {"path", QUrl::fromLocalFile(vol.rootPath())},
                                     {"available", QLocale().formattedDataSize(vol.bytesAvailable())}});
        }
        return result;
    }

Q_SIGNALS:
    void notificationCenterTriggered();
    void syncPanes();
    void panesChanged();
    void activePaneChanged();
    void scrollAreaChanged();
    void appearanceChanged();

private:
    void readAppearance()
    {
        const KConfig config(QStringLiteral("kdeglobals"), KConfig::NoGlobals);
        const QString scheme = config.group("General").readEntry("ColorScheme", QString());
        const QColor background = config.group("Colors:Window").readEntry("BackgroundNormal",
                                                                         qGuiApp->palette().color(QPalette::Window));
        const bool dark = background.lightnessF() < 0.5;
        if (m_colorScheme == scheme && m_darkMode == dark)
            return;
        m_colorScheme = scheme;
        m_darkMode = dark;
        Q_EMIT appearanceChanged();
    }

    void scheduleRegion()
    {
        if (isVisible() && !m_regionPending) {
            m_regionPending = true;
            update();
        }
    }

    void updateRegion()
    {
        m_regionPending = false;
        // A list needs continuous wheel input across the gaps and around
        // its overhanging close buttons. Leave the blur margins click-through.
        if (m_glassDirty) {
            m_glassDirty = false;
            m_glass = {};
            for (const auto &pane : std::as_const(m_panes)) {
                const QRectF box = pane.toRectF();
                if (box.isEmpty())
                    continue;
                // Only the panel-aware effect reconstructs rounded history
                // cards from rectangles. Keep their silhouette on plain blur.
                if (m_scrollArea.isEmpty()) {
                    m_glass |= paneRegion(box, false);
                } else if (m_controlSurfaces) {
                    m_glass |= box.toAlignedRect();
                } else if (box.width() > 200 && box.height() <= 8) {
                    // Stacked cards expose only the bottom of a 46 px card.
                    const QRectF card(box.x(), box.bottom() - 46, box.width(), 46);
                    m_glass |= paneRegion(card, true).intersected(box.toAlignedRect());
                } else {
                    m_glass |= paneRegion(box, true);
                }
            }
            if (!m_glass.isEmpty() || !m_scrollArea.isEmpty())
                KWindowEffects::enableBlurBehind(this, !m_glass.isEmpty(), m_glass);
        }
        if (m_glass.isEmpty() && m_scrollArea.isEmpty())
            return;
        // During a drill-in only the moving detail is interactive. Keeping
        // this contour separate lets the effect resolve overlapping lenses.
        if (!m_activePane.isEmpty())
            setMask(paneRegion(m_activePane, false));
        else
            setMask(m_scrollArea.isEmpty() ? m_glass : QRegion(m_scrollArea));
    }

    QElapsedTimer m_closed;
    QProcess m_schemeChange;
    QString m_colorScheme;
    bool m_darkMode = false;
    QVariantList m_panes;
    QRegion m_glass;
    bool m_glassDirty = true;
    bool m_controlSurfaces = false;
    QRect m_activePane;
    QRect m_scrollArea;
    bool m_regionPending = false;
    bool m_focused = false;
};

class PanelFonts : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool hasSystemFace READ hasSystemFace CONSTANT)
public:
    PanelFonts()
    {
        // Keep a locally supplied system face out of the package and the
        // desktop-wide font database. Use its actual, localized family name.
        const auto file = QStandardPaths::locate(QStandardPaths::GenericDataLocation,
                                                 QStringLiteral("navis-control-center/SFNS.ttf"));
        if (!file.isEmpty()) {
            const int id = QFontDatabase::addApplicationFont(file);
            if (id >= 0) {
                m_families = QFontDatabase::applicationFontFamilies(id);
                m_hasSystemFace = !m_families.isEmpty();
            }
        }
        m_families << QStringLiteral("SF Pro") << QStringLiteral("SF Pro Text")
                   << QGuiApplication::font().family();
    }

    bool hasSystemFace() const { return m_hasSystemFace; }

    Q_INVOKABLE QFont face(int pixels, int weight, bool tabular = false) const
    {
        QFont font(m_families, -1, weight);
        font.setPixelSize(pixels);
        font.setHintingPreference(QFont::PreferNoHinting);
        font.setStyleStrategy(QFont::NoSubpixelAntialias);
        // The typeface defaults to its display cut (28). Its text cut
        // starts at 17, with size-dependent tracking below that point.
        font.setVariableAxis("opsz", qMax(17, pixels));
        font.setVariableAxis("wght", weight == QFont::Medium ? 510 :
                                    weight == QFont::DemiBold ? 590 : weight);
        // Match stroke weight on glass without widening the text. Use
        // the face's G4 for headings, G3 for labels and G2 for body text.
        if (weight == QFont::DemiBold)
            font.setVariableAxis("GRAD", pixels >= 16 ? 488 : 466);
        else if (weight == QFont::Medium || weight == QFont::Normal)
            font.setVariableAxis("GRAD", weight == QFont::Medium ? 432 : 444);
        if (tabular)
            font.setFeature("tnum", 1);
        return font;
    }

private:
    bool m_hasSystemFace = false;
    QStringList m_families;
};

class ControlsPlugin : public QQmlExtensionPlugin
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID QQmlExtensionInterface_iid)
public:
    void registerTypes(const char *uri) override
    {
        qmlRegisterSingletonType<PanelFonts>(uri, 1, 0, "PanelFonts",
            [](QQmlEngine *, QJSEngine *) -> QObject * { return new PanelFonts; });
        qmlRegisterType<ControlWindow>(uri, 1, 0, "ControlWindow");
        qmlRegisterType<BarMenuStyle>(uri, 1, 0, "BarMenuStyle");
        qmlRegisterType<BannerWindow>(uri, 1, 0, "BannerWindow");
        qmlRegisterType<NotificationStacks>(uri, 1, 0, "NotificationStacks");
    }
};

#include "surface.moc"
