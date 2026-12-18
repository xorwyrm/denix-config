{
  lib,
  stdenv,
  fetchFromGitHub,
  cmake,
  extra-cmake-modules,
  wrapQtAppsHook,
  qtbase,
  qtdeclarative,
  kbookmarks,
  kconfig,
  kconfigwidgets,
  kcoreaddons,
  kglobalaccel,
  ki18n,
  kio,
  knotifications,
  kservice,
  kwindowsystem,
  kxmlgui,
  kwin,
  layer-shell-qt,
  libksysguard,
  libplasma,
  plasma-activities,
  plasma-activities-stats,
  plasma-workspace,
}:
stdenv.mkDerivation {
  pname = "wavetask";
  version = "0-unstable-2026-11-03";

  src = fetchFromGitHub {
    owner = "vickoc911";
    repo = "org.vicko.wavetask";
    rev = "54c6a7669a54fcb49d617da30b6a3b746619739c";
    hash = "sha256-kpNBLVGeBXUBc9knlTAe781VPCwm5t+HD3goj+UZjQA=";
  };

  nativeBuildInputs = [
    cmake
    extra-cmake-modules
    wrapQtAppsHook
  ];

  buildInputs = [
    qtbase
    qtdeclarative
    kbookmarks
    kconfig
    kconfigwidgets
    kcoreaddons
    kglobalaccel
    ki18n
    kio
    knotifications
    kservice
    kwindowsystem
    kxmlgui
    kwin
    layer-shell-qt
    libksysguard
    libplasma
    plasma-activities
    plasma-activities-stats
    plasma-workspace
  ];

  # 1. Pass a clean rectangular QRegion to KWindowEffects::enableBlurBehind so
  #    kwin-effects-glass carves smooth anti-aliased SDF corners instead of
  #    stair-stepped QRegion::Ellipse strips, and configure LayerShellQt so a
  #    tall dock panel (for unclipped bounce/zoom over windows) still reserves
  #    an exact symmetric strut (bottomGap + pillHeight + topGap) with a
  #    click-through transparent headroom above the pill.
  # 2. Turn the "No background" skin into a pure dynamic Liquid Glass mask:
  #    no PNG overlay, symmetric tight margins around icons, equal top/bottom
  #    float gaps, vertically centered icons with round macOS dots, and no
  #    redundant startup spinner.
  postPatch = ''
            substituteInPlace plugin/CMakeLists.txt \
              --replace-fail 'find_package(KSysGuard REQUIRED)' 'find_package(KSysGuard REQUIRED)
        find_package(LayerShellQt REQUIRED)' \
              --replace-fail 'KSysGuard::ProcessCore' 'KSysGuard::ProcessCore
                LayerShellQt::Interface'

            substituteInPlace plugin/backend.cpp \
              --replace-fail '#include <KWindowEffects>' '#include <KWindowEffects>
        #include <LayerShellQt/Window>
        #include <QEvent>
        #include <QPointer>
        #include <QRect>
        #include <QSize>' \
              --replace-fail '    QRegion region;' '    if (enable && (w <= 0 || h <= 0 || h >= window->height())) {
                return;
            }
            const QRect newRect = enable ? QRect(x, y, w, h) : QRect();
            const bool prevEnabled = window->property("wavetaskBlurEnabled").toBool();
            const QRect prevRect = window->property("wavetaskBlurRect").toRect();
            const bool blurChanged = (prevEnabled != enable) || (prevRect != newRect);
            if (blurChanged) {
                window->setProperty("wavetaskBlurEnabled", enable);
                window->setProperty("wavetaskBlurRect", newRect);
                KWindowEffects::enableBlurBehind(window, enable, enable ? QRegion(newRect) : QRegion());
            }
            if (enable && w > 0 && h > 0) {
                bool surfaceDirty = false;
                const int maskTop = std::max(0, y);
                const QSize winSize = window->size();
                const QRegion desiredMask(0, maskTop, winSize.width(), std::max(1, winSize.height() - maskTop));
                window->setProperty("wavetaskMaskTop", maskTop);
                if (!window->property("wavetaskMaskFilterInstalled").toBool()) {
                    window->setProperty("wavetaskMaskFilterInstalled", true);
                    class WaveTaskMaskGuard : public QObject {
                    public:
                        explicit WaveTaskMaskGuard(QWindow *w) : QObject(w), m_win(w) {}
                        bool eventFilter(QObject *, QEvent *ev) override {
                            const auto t = ev->type();
                            if (t == QEvent::Resize || t == QEvent::Expose || t == QEvent::Show || t == QEvent::UpdateRequest) {
                                if (m_win) {
                                    const int top = m_win->property("wavetaskMaskTop").toInt();
                                    const QSize sz = m_win->size();
                                    if (top > 0 && top < sz.height()) {
                                        const QRegion want(0, top, sz.width(), sz.height() - top);
                                        if (m_win->mask() != want) {
                                            m_win->setMask(want);
                                        }
                                    }
                                }
                            }
                            return false;
                        }
                    private:
                        QPointer<QWindow> m_win;
                    };
                    window->installEventFilter(new WaveTaskMaskGuard(window));
                }
                if (window->mask() != desiredMask) {
                    window->setMask(desiredMask);
                    surfaceDirty = true;
                }
                if (auto *layerWin = LayerShellQt::Window::get(window)) {
                    if (layerWin->layer() != LayerShellQt::Window::LayerTop) {
                        layerWin->setLayer(LayerShellQt::Window::LayerTop);
                        surfaceDirty = true;
                    }
                    const int bottomGap = window->height() - (y + h);
                    const int strut = h + bottomGap * 2;
                    if (bottomGap >= 0 && strut > 0 && strut < window->height()) {
                        layerWin->setProperty("wavetaskStrut", strut);
                        if (!layerWin->property("wavetaskHooked").toBool()) {
                            layerWin->setProperty("wavetaskHooked", true);
                            QPointer<QWindow> safeWin(window);
                            QObject::connect(layerWin, &LayerShellQt::Window::exclusionZoneChanged, layerWin, [layerWin, safeWin]() {
                                const int target = layerWin->property("wavetaskStrut").toInt();
                                if (target > 0 && layerWin->exclusionZone() != target) {
                                    layerWin->setExclusiveZone(target);
                                    if (safeWin) safeWin->requestUpdate();
                                }
                            });
                            QObject::connect(layerWin, &LayerShellQt::Window::layerChanged, layerWin, [layerWin, safeWin]() {
                                if (layerWin->layer() != LayerShellQt::Window::LayerTop) {
                                    layerWin->setLayer(LayerShellQt::Window::LayerTop);
                                    if (safeWin) safeWin->requestUpdate();
                                }
                            });
                        }
                        if (layerWin->exclusionZone() != strut) {
                            layerWin->setExclusiveZone(strut);
                            surfaceDirty = true;
                        }
                    }
                }
                if (blurChanged || surfaceDirty) {
                    window->requestUpdate();
                }
            }
            return;
            QRegion region;'

            substituteInPlace "package/contents/skins/No background/Config.qml" \
              --replace-fail 'property string image: "bg.png"' 'property string imageTop: ""
            property string imageBottom: ""
            property string imageLeft: ""
            property string imageRight: ""
            property string image: ""' \
              --replace-fail 'property bool blur: false' 'property bool blur: true' \
              --replace-fail 'property int blurRadius: 28' 'property int blurRadius: 28' \
              --replace-fail 'property int outsideLeftMargin: 10' 'property int outsideLeftMargin: 25' \
              --replace-fail 'property int outsideTopMargin: 16' 'property int outsideTopMargin: 4' \
              --replace-fail 'property int outsideRightMargin: 10' 'property int outsideRightMargin: 25' \
              --replace-fail 'property int outsideBottomMargin: -4' 'property int outsideBottomMargin: 5'

            substituteInPlace package/contents/ui/main.qml \
              --replace-fail \
                'property bool isBackgroundDisabled: true' \
                'property bool isBackgroundDisabled: true
        Plasmoid.backgroundHints: PlasmaCore.Types.NoBackground
        onParentChanged: applyBackgroundHint()' \
              --replace-fail \
                'visible: source.toString() !== ""' \
                'visible: (Plasmoid.configuration.skinName === "No background") || source.toString() !== ""' \
              --replace-fail \
                'opacity: 1.0' \
                'opacity: (Plasmoid.configuration.skinName === "No background") ? 0.0 : 1.0' \
              --replace-fail \
                'readonly property real topMarginSkin: tasks.containmentItem.height - 76' \
                'readonly property real topMarginSkin: (tasks.containmentItem ? tasks.containmentItem.height : tasks.height) - 76' \
              --replace-fail \
                'readonly property real leftMarginSkin: tasks.containmentItem.width - 76' \
                'readonly property real leftMarginSkin: (tasks.containmentItem ? tasks.containmentItem.width : tasks.width) - 76' \
              --replace-fail \
                'onWindowChanged: scheduleBlurUpdate()' \
                'onWindowChanged: { blurSettleTimer.ticks = 0; scheduleBlurUpdate(); blurSettleTimer.restart(); }
                    Component.onCompleted: { blurSettleTimer.ticks = 0; scheduleBlurUpdate(); blurSettleTimer.restart(); }
                    Timer {
                        id: blurSettleTimer
                        interval: 150
                        repeat: true
                        property int ticks: 0
                        onTriggered: {
                            updateBlur();
                            ticks += 1;
                            if (ticks >= 10) {
                                ticks = 0;
                                stop();
                            }
                        }
                    }' \
              --replace-fail \
                'interval: 1200' \
                'interval: 16' \
              --replace-fail \
                'repeat: false // Lo hacemos repetir hasta que encuentre el contenedor' \
                'repeat: true // Retry quickly until containmentItem is attached' \
              --replace-fail \
                'readonly property int maxStep: 5' \
                'readonly property int maxStep: 60' \
              --replace-fail \
                '(mousePos - taskList.smoothMouse) * 0.3' \
                '(mousePos - taskList.smoothMouse)' \
              --replace-fail \
                'win.requestUpdate();' \
                ';' \
              --replace-fail \
                'top: parent.top' \
                'top: parent.top; topMargin: (!tasks.vertical && Plasmoid.location === PlasmaCore.Types.BottomEdge && Plasmoid.configuration.skinName === "No background") ? -11 : 0'

            # Replace stretched SVG dash indicator with a crisp round macOS dot on "No background" skin
            # and disable the redundant startup loading spinner (since the icon already bounces).
            substituteInPlace package/contents/ui/Task.qml \
              --replace-fail \
                'duration: 200' \
                'duration: 150' \
              --replace-fail \
                'imagePath: (Plasmoid.configuration.skinName === "Default Plasma") ? "widgets/tasks" : tasks.skinParams.imagetask' \
                'opacity: (Plasmoid.configuration.skinName === "No background") ? 0.0 : 1.0; imagePath: (Plasmoid.configuration.skinName === "Default Plasma") ? "widgets/tasks" : tasks.skinParams.imagetask' \
              --replace-fail \
                'active: model.IsStartup' \
                'active: false'
            awk '
              /source: "TaskProgressOverlay.qml"/ {
                print
                getline
                print
                print "    Rectangle {"
                print "        visible: !inPopup && !task.model.IsLauncher && Plasmoid.configuration.skinName === \"No background\" && !tasksRoot.vertical"
                print "        width: 4.5"
                print "        height: 4.5"
                print "        radius: 2.25"
                print "        antialiasing: true"
                print "        anchors.horizontalCenter: iconBox.horizontalCenter"
                print "        anchors.top: iconBox.bottom"
                print "        anchors.topMargin: -2"
                print "        color: \"#f4f6f9\""
                print "        opacity: task.model.IsActive ? 0.96 : (task.model.IsMinimized ? 0.48 : 0.80)"
                print "    }"
                next
              }
              { print }
            ' package/contents/ui/Task.qml > package/contents/ui/Task.qml.new
            mv package/contents/ui/Task.qml.new package/contents/ui/Task.qml

            # Replace Plasma Kirigami.Badge + BadgeEffect cutout with a compact macOS Tahoe red notification pill.
            cat > package/contents/ui/TaskBadgeOverlay.qml <<'BADGE_EOF'
    import QtQuick

    Item {
        id: root
        z: 10

        readonly property int badgeHeight: Math.max(15, Math.round(Math.min(root.width, root.height) * 0.36))

        Rectangle {
            id: badgeRect
            visible: task.smartLauncherItem && task.smartLauncherItem.countVisible
            height: root.badgeHeight
            width: Math.max(height, Math.ceil(badgeText.implicitWidth) + Math.round(height * 0.56))
            radius: height / 2
            antialiasing: true

            anchors.right: parent.right
            anchors.rightMargin: -Math.round(height * 0.08)
            anchors.top: parent.top
            anchors.topMargin: -Math.round(height * 0.14)

            gradient: Gradient {
                GradientStop { position: 0.0; color: "#ff453a" }
                GradientStop { position: 1.0; color: "#eb342a" }
            }

            Text {
                id: badgeText
                anchors.centerIn: parent
                color: "#ffffff"
                font.pixelSize: Math.max(9, Math.round(badgeRect.height * 0.58))
                font.weight: Font.Medium
                renderType: Text.NativeRendering
                text: {
                    let unreadCount = task.smartLauncherItem ? task.smartLauncherItem.count : 0;
                    if (unreadCount > 9999) {
                        return "9k+";
                    } else if (unreadCount > 999) {
                        return Math.floor(unreadCount / 1000) + "k";
                    } else {
                        return unreadCount.toLocaleString(Qt.locale(), 'f', 0);
                    }
                }
            }
        }
    }
    BADGE_EOF
  '';

  meta = {
    description = "KDE Plasma 6 task manager dock with macOS-style parabolic zoom and launch bounce animations";
    homepage = "https://github.com/vickoc911/org.vicko.wavetask";
    license = lib.licenses.gpl2Plus;
    platforms = lib.platforms.linux;
  };
}
