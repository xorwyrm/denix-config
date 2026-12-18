#include "barmenustyle.h"
#include "controlglass.h"
#include "menuglass.h"

#include <KGlobalAccel>
#include <KWindowEffects>
#include <QDBusConnection>
#include <QMenu>
#include <QPainter>
#include <QPainterPath>
#include <QQmlListReference>
#include <QStyleOptionMenuItem>
#include <QWindow>

namespace {
constexpr int padding = 5;
constexpr int corner = NavisMenu::radius;
constexpr int rowHeight = 24;
constexpr int separatorHeight = 11;
constexpr int trailing = 16;
constexpr int iconLeading = 41;
constexpr int textLeading = 16;

QPainterPath outline(const QRect &rect)
{
    QPainterPath path;
    path.addRoundedRect(QRectF(rect).adjusted(.5, .5, -.5, -.5), corner, corner);
    return path;
}

// A native Wayland popup doesn't get the theme's shadow once it has its
// own style. Give KWin a small, stretchable falloff outside the same curve.
// The transparent centre keeps the backdrop clean and the input area exact.
void setShadowTiles(KWindowShadow &shadow)
{
    constexpr int spread = 18;
    constexpr int extent = spread + corner;
    constexpr int side = extent * 2 + 1;
    QImage pixels(side, side, QImage::Format_ARGB32_Premultiplied);
    QRadialGradient fade(side / 2., side / 2., extent);
    fade.setColorAt(0, Qt::transparent);
    fade.setColorAt((corner - 1.) / extent, Qt::transparent);
    fade.setColorAt(double(corner) / extent, QColor(0, 0, 0, 87));
    fade.setColorAt((corner + 1.) / extent, QColor(0, 0, 0, 53));
    fade.setColorAt((corner + 5.) / extent, QColor(0, 0, 0, 30));
    fade.setColorAt((corner + 11.) / extent, QColor(0, 0, 0, 9));
    fade.setColorAt(1, Qt::transparent);
    QPainter painter(&pixels);
    painter.setCompositionMode(QPainter::CompositionMode_Source);
    painter.fillRect(pixels.rect(), fade);
    painter.end();

    auto tile = [&](int x, int y) {
        auto part = KWindowShadowTile::Ptr::create();
        part->setImage(pixels.copy(x, y, x == extent ? 1 : extent, y == extent ? 1 : extent));
        return part;
    };
    shadow.setPadding({spread, spread, spread, spread});
    shadow.setTopLeftTile(tile(0, 0));
    shadow.setTopTile(tile(extent, 0));
    shadow.setTopRightTile(tile(extent + 1, 0));
    shadow.setRightTile(tile(extent + 1, extent));
    shadow.setBottomRightTile(tile(extent + 1, extent + 1));
    shadow.setBottomTile(tile(extent, extent + 1));
    shadow.setBottomLeftTile(tile(0, extent + 1));
    shadow.setLeftTile(tile(0, extent));
}

QString labelFor(const QString &text)
{
    // Plasma adds keyboard mnemonics to the action. Hide the markers in
    // the painted label while retaining escaped ampersands in app names.
    QString label;
    for (qsizetype i = 0; i < text.size() && text[i] != '\t'; ++i) {
        if (text[i] == '&' && ++i == text.size())
            break;
        label += text[i];
    }
    return label;
}

QString shortcutFor(const QString &component, const QString &action)
{
    const auto bindings = KGlobalAccel::self()->globalShortcut(component, action);
    for (const auto &binding : bindings) {
        if (binding.count() != 1)
            continue;
        const auto key = binding[0];
        const auto mods = key.keyboardModifiers();
        if (key.key() == Qt::Key_ScreenSaver || key.key() == Qt::Key_unknown)
            continue;
        QString text;
        if (mods & Qt::ControlModifier) text += u'⌃';
        if (mods & Qt::AltModifier) text += u'⌥';
        if (mods & Qt::ShiftModifier) text += u'⇧';
        if (mods & Qt::MetaModifier) text += u'⌘';
        switch (key.key()) {
        case Qt::Key_PageUp:   return text + u'⇞';
        case Qt::Key_PageDown: return text + u'⇟';
        case Qt::Key_Space:    return text + QStringLiteral("Space");
        default: return text + QKeySequence(key.key()).toString(QKeySequence::NativeText);
        }
    }
    return {};
}

QString commandFor(const QString &label)
{
    return label.startsWith(QLatin1String("Quit ")) ? QStringLiteral("Quit") : label;
}

int leading(const QString &label)
{
    // Golden Gate gives just the first two groups of the system menu
    // symbols. All other rows align to the separator inset.
    return label == "About This Computer" || label == "System Settings…" || label == "Launcher…"
        ? iconLeading : textLeading;
}

QFont shortcutFont(QFont font)
{
    font.setLetterSpacing(QFont::AbsoluteSpacing, 1.5);
    return font;
}

// Compact, single-weight symbols for the desktop actions. Their coordinates
// are in logical pixels so Qt also rasterizes them at fractional scale.
void systemSymbol(QPainter *p, QPointF at, const QString &label, QColor ink)
{
    p->save();
    p->translate(at);
    p->setBrush(Qt::NoBrush);
    p->setPen(QPen(ink, 1.25, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    if (label == "About This Computer") {
        p->drawRoundedRect(QRectF(-5.8, -4.4, 11.6, 7.5), 1, 1);
        p->drawLine(QPointF(0, 3.2), QPointF(0, 4.9));
        p->drawLine(QPointF(-2.1, 5), QPointF(2.1, 5));
    } else if (label == "System Settings…") {
        p->drawEllipse(QPointF(), 4.2, 4.2);
        for (int i = 0; i < 16; ++i) {
            p->drawLine(QPointF(4.15, 0), QPointF(5.08, 0));
            p->rotate(22.5);
        }
        for (int i = 0; i < 3; ++i) {
            p->drawLine(QPointF(), QPointF(3.9, 0));
            p->rotate(120);
        }
    } else if (label == "Launcher…") {
        p->drawEllipse(QPointF(-1.2, -1.2), 3.9, 3.9);
        p->drawLine(QPointF(1.6, 1.6), QPointF(5, 5));
    }
    p->restore();
}

} // namespace

BarMenuStyle::~BarMenuStyle()
{
    detach();
}

void BarMenuStyle::detach()
{
    m_shadow.destroy();
    if (!m_menu)
        return;
    m_menu->removeEventFilter(this);
    disconnect(m_menu, nullptr, this, nullptr);
    m_menu->removeAction(&m_modeDivider);
    if (m_menu->style() == this) {
        if (m_menu->windowHandle())
            KWindowEffects::enableBlurBehind(m_menu->windowHandle(), false);
        m_menu->setStyle(nullptr);
    }
    m_menu = nullptr;
}

void BarMenuStyle::attach(QObject *proxy, const QFont &font, bool systemMenu)
{
    // PlasmaExtras exposes the action list but keeps the popup private.
    // Follow its first action rather than looking for arbitrary top levels.
    if (!proxy) {
        detach();
        return;
    }
    QQmlListReference items(proxy, "content");
    QObject *first = items.isValid() && items.count() ? items.at(0) : nullptr;
    auto *action = first ? first->property("action").value<QAction *>() : nullptr;
    QMenu *popup = nullptr;
    if (action) {
        for (auto *object : action->associatedObjects()) {
            if ((popup = qobject_cast<QMenu *>(object)))
                break;
        }
    }
    if (popup == m_menu && m_font == font && m_system == systemMenu)
        return;
    detach();
    if (!popup)
        return;
    m_menu = popup;
    m_font = font;
    m_system = systemMenu;
    prepareMenu();
    m_menu->setStyle(this);
    m_menu->installEventFilter(this);
    connect(m_menu, &QMenu::aboutToShow, this, &BarMenuStyle::prepareMenu);
    if (m_menu->isVisible()) {
        m_menu->adjustSize();
        updateSurface();
    }
}

void BarMenuStyle::prepareMenu()
{
    // Ordinary blur needs a painted menu background.
    m_glass = ControlGlass::supportsPanes(QDBusConnection::sessionBus().call(ControlGlass::request(), QDBus::Block, 100));

    // Display existing shortcuts only. Registering a shortcut here would
    // steal the keystroke from the app or from KWin.
    m_shortcuts.clear();
    if (m_system) {
        // Plasma rebuilds the native list on every open. Keep the mode
        // switch separate from the utility above it, including for hit tests.
        const auto actions = m_menu->actions();
        for (int i = 1; i < actions.size(); ++i) {
            if (labelFor(actions[i]->text()) == "Switch to Gaming Mode" && !actions[i - 1]->isSeparator()) {
                m_modeDivider.setSeparator(true);
                m_menu->insertAction(actions[i], &m_modeDivider);
                break;
            }
        }
        m_shortcuts.insert("Lock Screen", shortcutFor("ksmserver", "Lock Session"));
        m_shortcuts.insert("Log Out…", shortcutFor("ksmserver", "Log Out"));
    } else {
        m_shortcuts.insert("Minimize", shortcutFor("kwin", "Window Minimize"));
        m_shortcuts.insert("Maximize", shortcutFor("kwin", "Window Maximize"));
        m_shortcuts.insert("Toggle Fullscreen", shortcutFor("kwin", "Window Fullscreen"));
        m_shortcuts.insert("Keep Above Others", shortcutFor("kwin", "Window Above Other Windows"));
        m_shortcuts.insert("Quit", shortcutFor("kwin", "Window Close"));
    }
}

void BarMenuStyle::updateSurface()
{
    auto *window = m_menu->windowHandle();
    if (!window)
        return;
    KWindowEffects::enableBlurBehind(window, true, NavisMenu::blurRegion(m_menu->size()));
    if (!m_shadow.isCreated()) {
        if (!m_shadow.topLeftTile())
            setShadowTiles(m_shadow);
        m_shadow.setWindow(window);
        m_shadow.create();
    }
}

bool BarMenuStyle::eventFilter(QObject *object, QEvent *event)
{
    if (object == m_menu) {
        if (event->type() == QEvent::Show || (event->type() == QEvent::Resize && m_menu->isVisible()))
            updateSurface();
        else if (event->type() == QEvent::Hide)
            m_shadow.destroy();
    }
    return QCommonStyle::eventFilter(object, event);
}

int BarMenuStyle::pixelMetric(PixelMetric metric, const QStyleOption *option, const QWidget *widget) const
{
    switch (metric) {
    case PM_MenuHMargin:
    case PM_MenuPanelWidth: return 0;
    case PM_MenuVMargin: return padding;
    default: return QCommonStyle::pixelMetric(metric, option, widget);
    }
}

int BarMenuStyle::styleHint(StyleHint hint, const QStyleOption *option, const QWidget *widget, QStyleHintReturn *result) const
{
    switch (hint) {
    case SH_UnderlineShortcut: return false;
    case SH_Menu_MouseTracking: return true;
    default: return QCommonStyle::styleHint(hint, option, widget, result);
    }
}

QSize BarMenuStyle::sizeFromContents(ContentsType type, const QStyleOption *option,
                                     const QSize &size, const QWidget *widget) const
{
    auto *item = qstyleoption_cast<const QStyleOptionMenuItem *>(option);
    if (type != CT_MenuItem || !item)
        return QCommonStyle::sizeFromContents(type, option, size, widget);
    if (item->menuItemType == QStyleOptionMenuItem::Separator)
        return {1, separatorHeight};
    const QString label = labelFor(item->text);
    const QString hint = m_shortcuts.value(commandFor(label));
    const QFontMetrics metrics(m_font);
    int width = leading(label) + metrics.horizontalAdvance(label) + trailing;
    if (!hint.isEmpty())
        width += 27 + QFontMetrics(shortcutFont(m_font)).horizontalAdvance(hint);
    return {qMax(m_system ? 261 : 202, width), rowHeight};
}

void BarMenuStyle::drawPrimitive(PrimitiveElement element, const QStyleOption *option,
                                 QPainter *p, const QWidget *widget) const
{
    if (element == PE_FrameMenu)
        return;
    if (element != PE_PanelMenu) {
        QCommonStyle::drawPrimitive(element, option, p, widget);
        return;
    }
    // KWin draws the whole material, including the rim and adaptive tint.
    // Leave only the foreground on the client surface when glass is active.
    if (m_glass)
        return;
    const bool dark = option->palette.window().color().lightness() < 128;
    const QRect rect = widget->rect();
    p->save();
    p->setRenderHint(QPainter::Antialiasing);
    p->setPen(dark ? QColor(255, 255, 255, 38) : QColor(255, 255, 255, 134));
    p->setBrush(dark ? QColor(35, 35, 37, 225) : QColor(248, 248, 251, 227));
    p->drawPath(outline(rect));
    p->restore();
}

void BarMenuStyle::drawControl(ControlElement element, const QStyleOption *option,
                               QPainter *p, const QWidget *widget) const
{
    if (element == CE_MenuEmptyArea)
        return;
    auto *item = qstyleoption_cast<const QStyleOptionMenuItem *>(option);
    if (element != CE_MenuItem || !item) {
        QCommonStyle::drawControl(element, option, p, widget);
        return;
    }
    const bool dark = item->palette.window().color().lightness() < 128;
    const QRect rect = item->rect;
    if (item->menuItemType == QStyleOptionMenuItem::Separator) {
        p->fillRect(rect.left() + trailing, rect.center().y(), rect.width() - 2 * trailing, 1,
                    dark ? QColor(255, 255, 255, 36) : QColor(0, 0, 0, 28));
        return;
    }
    const bool enabled = item->state & State_Enabled;
    const bool selected = enabled && item->state & State_Selected;
    const QString label = labelFor(item->text);
    const QString hint = m_shortcuts.value(commandFor(label));
    const QColor ink = selected ? Qt::white : dark ? QColor(255, 255, 255, 231) : QColor(0, 0, 0, 220);

    p->save();
    p->setRenderHint(QPainter::Antialiasing);
    p->setPen(Qt::NoPen);
    if (selected) {
        p->setBrush(QColor(0, 122, 255));
        p->drawRoundedRect(rect.adjusted(padding, 0, -padding, 0), 7, 7);
    }
    if (!enabled)
        p->setOpacity(.32);
    if (leading(label) == iconLeading)
        systemSymbol(p, QPointF(rect.x() + 25, rect.y() + rowHeight / 2), label, ink);
    p->setFont(m_font);
    p->setPen(ink);
    const auto textRect = rect.adjusted(leading(label), 0, -trailing, 0);
    const int hintSpace = hint.isEmpty() ? 0 : QFontMetrics(shortcutFont(m_font)).horizontalAdvance(hint) + 22;
    p->drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft | Qt::TextSingleLine,
                p->fontMetrics().elidedText(label, Qt::ElideRight, textRect.width() - hintSpace));
    if (!hint.isEmpty()) {
        p->setFont(shortcutFont(m_font));
        if (!selected)
            p->setOpacity(p->opacity() * .4);
        p->drawText(textRect, Qt::AlignVCenter | Qt::AlignRight | Qt::TextSingleLine, hint);
    }
    p->restore();
}
