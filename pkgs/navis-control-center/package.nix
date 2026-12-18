{
  stdenv,
  runCommand,
  cmake,
  pkg-config,
  qtbase,
  qtdeclarative,
  qtshadertools,
  libplasma,
  kconfig,
  kglobalaccel,
  kwindowsystem,
  plasma-wayland-protocols,
  wayland,
  wayland-scanner,
  wrapQtAppsHook,
}: let
  surface = stdenv.mkDerivation {
    pname = "navis-control-surface";
    version = "1.0";
    src = ./native;
    nativeBuildInputs = [cmake pkg-config wayland-scanner qtshadertools wrapQtAppsHook];
    buildInputs = [qtbase qtdeclarative libplasma kconfig kglobalaccel kwindowsystem wayland];
    dontWrapQtApps = true;
    # The PlasmaQuick integration header refers to these generated private
    # protocol headers, which libplasma does not install.
    preConfigure = ''
      xml=${plasma-wayland-protocols}/share/plasma-wayland-protocols/plasma-shell.xml
      wayland-scanner client-header "$xml" wayland-plasma-shell-client-protocol.h
      ${qtbase}/libexec/qtwaylandscanner client-header "$xml" > qwayland-plasma-shell.h
      ${qtshadertools}/bin/qsb --glsl "100 es,120,150" -o thumb.frag.qsb thumb.frag
    '';
  };
in
  runCommand "navis-control-center" {} ''
    cp -r ${./package} "$out"
    chmod u+w "$out/contents/ui"
    native="$out/contents/ui/Native"
    cp -r ${surface}/lib/Native "$native"
    chmod u+w "$native" "$native/qmldir"
    # Qt caches protected plugins by their import URL for the lifetime of
    # plasmashell. Give each immutable applet revision its own private URI.
    revision=$(basename "$out" | cut -d- -f1)
    substituteInPlace "$native/qmldir" \
      --replace-fail 'module org.navis.controls.surface' "module org.navis.controls.surface.v$revision"
  ''
