#pragma once

#include <KWindowShadow>
#include <QAction>
#include <QCommonStyle>
#include <QFont>
#include <QHash>
#include <QPointer>

class QMenu;

// A style local to a PlasmaExtras.Menu. Qt continues to manage the native
// popup, its action geometry, keyboard navigation and accessibility.
class BarMenuStyle : public QCommonStyle
{
    Q_OBJECT

public:
    ~BarMenuStyle() override;
    Q_INVOKABLE void attach(QObject *proxy, const QFont &font, bool systemMenu);

    int pixelMetric(PixelMetric, const QStyleOption *, const QWidget *) const override;
    int styleHint(StyleHint, const QStyleOption *, const QWidget *, QStyleHintReturn *) const override;
    QSize sizeFromContents(ContentsType, const QStyleOption *, const QSize &, const QWidget *) const override;
    void drawPrimitive(PrimitiveElement, const QStyleOption *, QPainter *, const QWidget *) const override;
    void drawControl(ControlElement, const QStyleOption *, QPainter *, const QWidget *) const override;

private:
    bool eventFilter(QObject *, QEvent *) override;
    void detach();
    void prepareMenu();
    void updateSurface();
    QPointer<QMenu> m_menu;
    QAction m_modeDivider;
    KWindowShadow m_shadow;
    QFont m_font;
    QHash<QString, QString> m_shortcuts;
    bool m_system = false;
    bool m_glass = false;
};
