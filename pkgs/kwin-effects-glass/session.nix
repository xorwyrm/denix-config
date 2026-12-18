{
  writeText,
  kwin,
  glass,
}: let
  plugins = "${glass}/lib/qt-6/plugins";
  effect = "kwin/effects/plugins/glass.so";
in
  writeText "navis-control-glass.sh" ''
    # Home Manager and the system can be activated at different times.
    # Only prefer the matching effect when this KWin build is running and
    # the system plugin still differs from the desktop's version.
    if [ "$(readlink -e /run/current-system/sw/bin/kwin_wayland)" = "${kwin}/bin/kwin_wayland" ] &&
       [ "$(readlink -e /run/current-system/sw/lib/qt-6/plugins/${effect})" != "${plugins}/${effect}" ]; then
      export QT_PLUGIN_PATH="${plugins}''${QT_PLUGIN_PATH:+:$QT_PLUGIN_PATH}"
    fi
  ''
