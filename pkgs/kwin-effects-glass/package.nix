{
  lib,
  stdenv,
  fetchFromGitHub,
  cmake,
  extra-cmake-modules,
  kwin,
  wrapQtAppsHook,
  qttools,
}:
stdenv.mkDerivation {
  pname = "kwin-effects-glass";
  version = "1.6.3-unstable-2026-12-03";

  src = fetchFromGitHub {
    owner = "4v3ngR";
    repo = "kwin-effects-glass";
    rev = "a589608d036b3742b3cbae1632428419ededadb3";
    hash = "sha256-z0h8Sy0zkNivQlIS6pR+afFr+RwNlQeJ4wUtTIff4BA=";
  };

  patches = [./control-surfaces.patch];

  nativeBuildInputs = [
    cmake
    extra-cmake-modules
    wrapQtAppsHook
  ];

  buildInputs = [
    kwin
    qttools
  ];

  # 1. Use a continuous superellipse (n = 2.4) squircle SDF in BOTH glass.glsl and
  #    onscreen_rounded.glsl (replacing KWin's circular sdfRoundedBox) for pixel-exact
  #    macOS Tahoe corner curvature (0.15px RMSE at DockCornerRadius = 25 on H = 63).
  # 2. For docks (w->isDock()), size nativeBox/blurSize from backgroundRect (the actual
  #    blur pill) instead of w->frameGeometry() (the full 128px dock window), so corners,
  #    refraction bevel, and rim highlights render in true 1:1 pixels instead of being
  #    vertically squashed 2x.
  # 3. Fix upstream RefractionExcludeWidgets so excluding Plasma popups/widgets
  #    doesn't also exclude Plasma docks (both have class org.kde.plasmashell).
  # 4. Suppress refraction and rim borders on thin full-width docks (e.g. top menu
  #    bar where corner radius exceeds panel height) and refraction-excluded surfaces
  #    (popups, tooltips, menus, windows) so they keep clean blur without borders.
  # 5. Backport KDE Bug 529559 (KWin 66623b13a41c): map CSD surface blur/opaque
  #    regions from bufferGeometry (surface space, which includes GTK 4 CSD
  #    shadows) into frameGeometry space so GTK 4 windows like Ghostty don't get
  #    offset blur.
  postPatch = ''
    cp ${../navis-control-center/native/menuglass.h} src/menuglass.h

    # Qt can retain the previously loaded effect's resources after a reload.
    # Keep the per-surface shaders with the plugin that supplies their uniforms.
    substituteInPlace src/blur.cpp src/blur.qrc \
      --replace-fail /effects/glass/ /effects/glass-${builtins.substring 0 12 (builtins.hashFile "sha256" ./control-surfaces.patch)}/

    substituteInPlace src/shaders/glass.glsl \
      --replace-fail \
        'return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - r;' \
        'vec2 u = max(q, 0.0);
    float squircle = (u.x > 0.0 || u.y > 0.0) ? pow(pow(u.x, 2.4) + pow(u.y, 2.4), 1.0 / 2.4) : 0.0;
    return min(max(q.x, q.y), 0.0) + squircle - r;'

    substituteInPlace src/shaders/onscreen_rounded.glsl \
      --replace-fail \
        'float f = sdfRoundedBox(vertex, box.xy, box.zw, cornerRadius);' \
        'float f = roundedRectangleDist(vec2(vertex.x - box.x, -(vertex.y - box.y)), box.zw, cornerRadius);'

    # Match real macOS Tahoe 1px razor-sharp Liquid Glass inner hairline (measured from macOS 27.2):
    # crisp ~1.0px inner rim decaying cleanly by 2px, continuous around the full squircle with subtle
    # top-left / bottom-right Fresnel boost and chroma-preserving luminous glass catchlight.
    substituteInPlace src/shaders/rim.glsl \
      --replace-fail \
        'float falloff = exp(s.dist / (2.0 * width));' \
        'float d = -s.dist;
        float falloff = exp(-pow(max(d - 0.5, 0.0) / (0.65 * width), 2.0));' \
      --replace-fail \
        'float lightWeight = mix(horizontalEdge, pointLight, abs(glowOffset));' \
        'vec2 rimDir = normalize(vec2(position.x / max(halfSize.x, 1.0), position.y / max(halfSize.y, 1.0)) + vec2(1e-5));
        float rimDiag = 0.5 + 0.5 * abs(dot(rimDir, normalize(vec2(-0.6, 0.8))));
        float lightWeight = mix(0.45, 1.0, rimDiag);' \
      --replace-fail \
        'outline = mix(outline, tint, glowMask);' \
        'vec3 glassHighlight = clamp(outline * 1.15 + tint * 0.55, 0.0, 1.0);
        outline = mix(outline, glassHighlight, clamp(glowMask, 0.0, 1.0));'

    # A running KWin may predate the Home Manager plugin path. Game Boost
    # unloads effects and restores them by name, so keep this package's
    # plugin directory in KWin's search path after a successful live load.
    substituteInPlace src/blur.cpp \
      --replace-fail '    m_valid = true;' \
        "    m_valid = true;
    QCoreApplication::addLibraryPath(QStringLiteral(\"$out/lib/qt-6/plugins\"));" \
      --replace-fail \
        'const QRectF transformedRect = QRectF{' \
        'const QRectF transformedRect = w->isDock() ? QRectF(backgroundRect) : QRectF{' \
      --replace-fail \
        '(m_settings.refraction.excludeWidgets && isPlasmaShellWindow) ||' \
        '(m_settings.refraction.excludeWidgets && isPlasmaShellWindow && !w->isDock()) ||' \
      --replace-fail \
        'm_roundedOnscreenPass.shader->setUniform(m_roundedOnscreenPass.refractionStrengthLocation, isRefractionExcluded ? 0.0f : m_settings.refraction.refractionStrength);' \
        'const bool suppressRimAndRefraction = isRefractionExcluded || (isOverRounded && w->isDock());
    m_roundedOnscreenPass.shader->setUniform(m_roundedOnscreenPass.refractionStrengthLocation, suppressRimAndRefraction ? 0.0f : m_settings.refraction.refractionStrength);' \
      --replace-fail \
        'm_roundedOnscreenPass.shader->setUniform(m_roundedOnscreenPass.rimGlowLocation, m_settings.general.rimGlow ? 1 : 0);' \
        'm_roundedOnscreenPass.shader->setUniform(m_roundedOnscreenPass.rimGlowLocation, (!suppressRimAndRefraction && m_settings.general.rimGlow) ? 1 : 0);' \
      --replace-fail \
        'm_roundedOnscreenPass.shader->setUniform(m_roundedOnscreenPass.rimSpecularLocation, m_settings.general.rimSpecular ? 1 : 0);' \
        'm_roundedOnscreenPass.shader->setUniform(m_roundedOnscreenPass.rimSpecularLocation, (!suppressRimAndRefraction && m_settings.general.rimSpecular) ? 1 : 0);' \
      --replace-fail \
        'const QPoint clientOffset = w->contentsRect().topLeft().toPoint();' \
        'const QPoint clientOffset = w->decoration() ? w->contentsRect().topLeft().toPoint() : (w->bufferGeometry().topLeft() - w->frameGeometry().topLeft()).toPoint();' \
      --replace-fail \
        'region = content->translated(
                                w->contentsRect().x(),
                                w->contentsRect().y()) & w->contentsRect().toAlignedRect();' \
        'const QPoint surfaceOffset = w->decoration()
                            ? w->contentsRect().topLeft().toPoint()
                            : (w->bufferGeometry().topLeft() - w->frameGeometry().topLeft()).toPoint();
                        region = content->translated(surfaceOffset.x(), surfaceOffset.y()) & w->contentsRect().toAlignedRect();'
  '';

  meta = {
    description = "Fork of the KWin Blur effect for KDE Plasma 6 with liquid glass refraction and force blur";
    homepage = "https://github.com/4v3ngR/kwin-effects-glass";
    license = lib.licenses.gpl3Only;
    platforms = lib.platforms.linux;
  };
}
