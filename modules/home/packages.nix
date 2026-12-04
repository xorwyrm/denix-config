{
  delib,
  pkgs,
  inputs,
  lib,
  ...
}:
delib.module {
  name = "home.packages";

  options.home.packages = with delib; {
    enable = boolOption false;
  };

  home.ifEnabled = {myconfig, ...}: let
    inherit (pkgs.stdenv.hostPlatform) system;

    t3CodeNightly = let
      release = builtins.fromJSON (builtins.readFile ./t3code-release.json);
      inherit (release) version;
      appImage = pkgs.fetchurl {
        url = "https://github.com/${release.repository}/releases/download/${release.tagPrefix}${version}/${release.appImageName or "T3-Code-${version}-x86_64.AppImage"}";
        hash = release.appImageHash;
      };
      package = inputs.t3code-flake.packages.${system}.t3-code-nightly.overrideAttrs {
        inherit version;
        src = pkgs.appimageTools.extract {
          pname = "t3-code-nightly";
          inherit version;
          src = appImage;
        };
      };
    in
      pkgs.symlinkJoin {
        name = "${package.name}-gnome-libsecret";
        paths = [package];
        nativeBuildInputs = [pkgs.makeWrapper];
        postBuild = ''
          rm "$out/bin/${package.meta.mainProgram}"
          makeWrapper "${lib.getExe package}" "$out/bin/${package.meta.mainProgram}" \
            --add-flags "--password-store=gnome-libsecret"

          # T3 Code registers OAuth callbacks against t3code.desktop. Keep
          # that identity and advertise its custom URI scheme to XDG.
          rm "$out/share/applications/t3-code-nightly.desktop"
          install -Dm644 \
            "${package}/share/applications/t3-code-nightly.desktop" \
            "$out/share/applications/t3code.desktop"
          echo 'MimeType=x-scheme-handler/t3code;' \
            >> "$out/share/applications/t3code.desktop"
        '';
      };

    # rip2 with its graveyard on disk. rip's default, /tmp, is RAM-backed here.
    rip = pkgs.writeShellScriptBin "rip" ''
      : "''${RIP_GRAVEYARD:=$HOME/.local/share/graveyard}"
      export RIP_GRAVEYARD
      exec ${lib.getExe pkgs.local.rip2} "$@"
    '';

    basePackages =
      (with pkgs; [
        alejandra
        file
        grc
      ])
      ++ lib.optionals pkgs.stdenv.hostPlatform.isLinux (with pkgs; [
        mullvad-vpn
        wl-clipboard
        xclip
      ])
      ++ [
        inputs.nixvim.packages.${system}.default
        rip
      ];

    desktopPackages =
      (with pkgs; [
        duf
        equibop
        glow
        # nixpkgs' Rust builds now link system sqlite; jellyfin-tui lacks it
        # until NixOS/nixpkgs master's fix reaches nixos-unstable.
        (jellyfin-tui.overrideAttrs (old: {
          buildInputs = old.buildInputs ++ [sqlite];
        }))
        killall
        libnotify
        lm_sensors
        loupe
        meteor-git
        nicotine-plus
        nodejs
        obsidian
        pear-desktop
        playerctl
        ryubing
        statix
        telegram-desktop
        tlrc
        translate-shell
        uv
      ])
      ++ [
        t3CodeNightly
      ]
      ++ lib.optionals (system == "x86_64-linux") [
        inputs.grimoire.packages.${system}.default
      ];
  in {
    home.packages = basePackages ++ lib.optionals myconfig.host.isDesktop desktopPackages;

    # Empty out graveyard entries older than two weeks.
    systemd.user.tmpfiles.rules = lib.mkIf pkgs.stdenv.hostPlatform.isLinux [
      "d %h/.local/share/graveyard 0700 - - 14d"
    ];

    services.tldr-update = lib.mkIf myconfig.host.isDesktop {
      enable = true;
      package = pkgs.tlrc;
    };
  };
}
