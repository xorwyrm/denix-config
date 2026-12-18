{
  delib,
  inputs,
  pkgs,
  ...
}:
delib.module {
  name = "programs.helium";

  options.programs.helium = with delib; {
    enable = boolOption false;
  };

  home.ifEnabled = let
    lock = builtins.fromJSON (builtins.readFile ../../.tack/pins.lock.json);
    helium = pkgs.stdenvNoCC.mkDerivation {
      pname = "helium";
      inherit (lock.helium-src) version;
      src = inputs.helium-src;
      unpackCmd = "tar -xJf $curSrc";
      dontStrip = true;
      dontWrapQtApps = true;

      nativeBuildInputs = with pkgs; [autoPatchelfHook makeWrapper];
      buildInputs = with pkgs; [
        alsa-lib
        at-spi2-core
        cairo
        cups
        dbus
        expat
        glib
        kdePackages.qtbase
        libgbm
        libx11
        libxcb
        libxcomposite
        libxdamage
        libxext
        libxfixes
        libxkbcommon
        libxrandr
        nspr
        nss
        pango
        stdenv.cc.cc.lib
      ];

      # Chromium loads these at runtime.
      runtimeDependencies = with pkgs;
        map lib.getLib [
          gtk3
          libdrm
          libGL
          libpulseaudio
          libva
          pipewire
          systemd
          vulkan-loader
          wayland
        ];

      installPhase = ''
        runHook preInstall
        dest="$out/opt/helium"
        mkdir -p "$dest" "$out/bin"
        cp -a . "$dest/"
        rm -f "$dest/libqt5_shim.so" # Plasma uses Qt 6.
        install -Dm644 helium.desktop "$out/share/applications/helium.desktop"
        install -Dm644 product_logo_256.png "$out/share/icons/hicolor/256x256/apps/helium.png"

        # Use the NixOS driver search paths for Vulkan.
        ln -sfT ${pkgs.lib.getLib pkgs.vulkan-loader}/lib/libvulkan.so.1 "$dest/libvulkan.so.1"

        # Keep the same cookie encryption backend outside Plasma, too.
        makeWrapper "$dest/helium" "$out/bin/helium" \
          --set CHROME_WRAPPER "$out/bin/helium" \
          --add-flags "--password-store=kwallet6"
        runHook postInstall
      '';

      meta.mainProgram = "helium";
    };
  in {
    home.packages = [helium];
  };
}
