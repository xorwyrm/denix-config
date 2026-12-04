{
  bash,
  coreutils,
  curl,
  epic-games-launcher,
  fetchFromGitHub,
  fetchurl,
  findutils,
  gamemode,
  gawk,
  gnugrep,
  gnused,
  gnutar,
  gzip,
  inotify-tools,
  lib,
  libnotify,
  python3,
  runCommand,
  umu-launcher,
  util-linux,
  extraUmuPkgs ? _pkgs: [],
  extraUmuLibraries ? _pkgs: [],
  extraUmuEnv ? {},
}: let
  pname = "epic-games-launcher";
  version = "0.127.0";
  build = "gc5cf008";

  src = fetchurl {
    url = "https://content-download-egs.distro.on.epicgames.com/Builds/EGLv2/${version}%2B${build}/Linux/EpicGamesLauncher-x86_64.deb";
    hash = "sha256-JwnWF6nRKBdjOgPq731xD/EGrSW4RhhoG3ybaa0D4EE=";
  };

  unwrapped = epic-games-launcher.unwrapped.overrideAttrs {
    inherit version src;
  };

  eglUmuSrc = fetchFromGitHub {
    owner = "Open-Wine-Components";
    repo = "egl-umu";
    rev = "98a8fba298911915b7e98cb45018c41d1836603e";
    hash = "sha256-B/ychBf7JQfCv9pcCG1rg9kU17IOKPH7TpaREGF6gO0=";
  };

  umu = umu-launcher.override {
    extraPkgs = pkgs:
      with pkgs;
        [
          gamemode
          mangohud
        ]
        ++ extraUmuPkgs pkgs;
    extraLibraries = extraUmuLibraries;
    extraProfile = ''
      export PROTON_ENABLE_WAYLAND="''${PROTON_ENABLE_WAYLAND:-1}"
      export __GL_SHADER_DISK_CACHE=1
      export __GL_SHADER_DISK_CACHE_SIZE="''${__GL_SHADER_DISK_CACHE_SIZE:-26843545600}"
      if [ -z "''${VKD3D_SHADER_CACHE_PATH:-}" ]; then
        if [ -n "''${WINEPREFIX:-}" ]; then
          export VKD3D_SHADER_CACHE_PATH="$WINEPREFIX/shadercache"
        else
          export VKD3D_SHADER_CACHE_PATH="''${XDG_CACHE_HOME:-$HOME/.cache}/vkd3d-proton"
        fi
        mkdir -p "$VKD3D_SHADER_CACHE_PATH" 2>/dev/null || true
      fi
    '';
    extraEnv = extraUmuEnv;
  };

  runtimePath = lib.makeBinPath [
    bash
    coreutils
    curl
    findutils
    gamemode
    gawk
    gnugrep
    gnused
    gnutar
    gzip
    inotify-tools
    libnotify
    python3
    umu
    util-linux
  ];
in
  runCommand "${pname}-${version}" {
    inherit pname version;
    meta = epic-games-launcher.meta;
    passthru = {
      inherit src unwrapped eglUmuSrc umu;
    };
  } ''
    mkdir -p "$out/bin" "$out/share"

    # Patch upstream egl-umu for NixOS:
    # - use /usr/bin/env bash instead of /bin/bash
    # - inject Nix runtime tools + umu-run onto PATH (survives into copied proton shims)
    # - recognize wrapGAppsHook3's .EpicGamesLauncher-wrapped binary
    # - avoid caching transient /nix/store launcher paths in ~/.config/egl-umu.conf
    {
      printf '#!/usr/bin/env bash\n'
      printf 'export PATH="%s:$PATH"\n' '${runtimePath}'
      printf 'export EGL_DISABLE_SELF_UPDATE="''${EGL_DISABLE_SELF_UPDATE:-1}"\n'
      printf 'export EGL_LAUNCHER="''${EGL_LAUNCHER:-%s}"\n' '${unwrapped}/bin/EpicGamesLauncher'
      tail -n +2 '${eglUmuSrc}/egl-umu' \
        | sed \
            -e 's#case "$(basename "$e")" in EpicGamesLauncher|egl-bin)#case "$(basename "$e")" in EpicGamesLauncher|.EpicGamesLauncher-wrapped|egl-bin)#' \
            -e 's#case "$launcher" in /usr/bin/EpicGamesLauncher)#case "$launcher" in /usr/bin/EpicGamesLauncher|/nix/store/*)#' \
            -e 's#    exec "$umu" "$@"$#    exec gamemoderun "$umu" "$@"#'
    } > "$out/bin/egl-umu"
    chmod 0755 "$out/bin/egl-umu"
    ${bash}/bin/bash -n "$out/bin/egl-umu"

    # Main entry point invoked by epic-games-launcher.desktop (and CLI).
    # Defaults to latest GE-Proton via umu unless PROTONPATH or EGL_PROTON_PIN
    # is set in the environment or ~/.config/egl-umu.conf.
    cat > "$out/bin/epic-games-launcher" <<EOF
    #!/usr/bin/env bash
    if [ -z "\''${PROTONPATH:-}" ] && [ -z "\''${EGL_PROTON_PIN:-}" ] \\
       && ! ${gnugrep}/bin/grep -qE '^(PROTONPATH|EGL_PROTON_PIN)=' "\''${XDG_CONFIG_HOME:-\$HOME/.config}/egl-umu.conf" 2>/dev/null; then
      export PROTONPATH="GE-Proton"
    fi
    exec "$out/bin/egl-umu" "\$@"
    EOF
    chmod 0755 "$out/bin/epic-games-launcher"
    ${bash}/bin/bash -n "$out/bin/epic-games-launcher"

    ln -s '${unwrapped}/share/applications' "$out/share/applications"
    ln -s '${unwrapped}/share/icons' "$out/share/icons"
  ''
