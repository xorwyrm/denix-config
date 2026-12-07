{
  delib,
  pkgs,
  inputs,
  ...
}:
delib.module {
  name = "system.programs";

  options.system.programs = with delib; {
    enable = boolOption false;
  };

  nixos.ifEnabled = {myconfig, ...}: {
    programs = {
      fish.enable = true;
      gamemode = {
        enable = myconfig.host.isDesktop;
        settings.custom = {
          start = toString (pkgs.writeShellScript "gamemode-start" ''
            ${pkgs.systemd}/bin/systemctl --user kill -s SIGSTOP --kill-who=all anispaper.service 2>/dev/null || true
          '');
          end = toString (pkgs.writeShellScript "gamemode-end" ''
            ${pkgs.systemd}/bin/systemctl --user kill -s SIGCONT --kill-who=all anispaper.service 2>/dev/null || true
          '');
        };
      };

      appimage = {
        enable = true;
        binfmt = true;
        # Some AppImages (e.g. Beam Viewer) bundle libgcrypt without its libgpg-error dep.
        package = pkgs.appimage-run.override {
          extraPkgs = pkgs: [pkgs.libgpg-error];
        };
      };

      hyprland = pkgs.lib.mkIf (myconfig.host.isDesktop && myconfig.home.hyprland.enable) {
        enable = true;
        package = inputs.hyprland.packages.${pkgs.stdenv.hostPlatform.system}.hyprland;
        portalPackage = inputs.hyprland.packages.${pkgs.stdenv.hostPlatform.system}.xdg-desktop-portal-hyprland;
      };

      nh = {
        enable = true;
        flake = "/home/marshall/nix-config";
      };

      nix-ld = {
        enable = true;
        libraries = with pkgs; [
          icu
          gmp
          glibc
          openssl
          stdenv.cc.cc
          # T3's headless Chrome, which renders agents' html_preview and
          # html_render pages and runs its server-side browser tabs.
          alsa-lib
          at-spi2-atk
          at-spi2-core
          atk
          dbus
          expat
          glib
          libgbm
          libxkbcommon
          nspr
          nss
          libX11
          libXcomposite
          libXdamage
          libXext
          libXfixes
          libXrandr
          libxcb
        ];
      };

      obs-studio = pkgs.lib.mkIf myconfig.host.isDesktop {
        enable = true;
        enableVirtualCamera = true;
      };

      steam = pkgs.lib.mkIf myconfig.host.isDesktop {
        enable = true;
      };

      gnupg.agent = {
        enable = true;
        pinentryPackage =
          if myconfig.home.plasma.enable
          then pkgs.pinentry-qt
          else if myconfig.host.isDesktop
          then pkgs.pinentry-gnome3
          else pkgs.pinentry-curses;
      };

      ssh = {
        startAgent = myconfig.host.isServer;
        askPassword =
          if myconfig.host.isServer
          then "${pkgs.kdePackages.ksshaskpass}/bin/ksshaskpass"
          else "";
        extraConfig = ''
          Host *
            KexAlgorithms mlkem768x25519-sha256,sntrup761x25519-sha512,sntrup761x25519-sha512@openssh.com,curve25519-sha256,curve25519-sha256@libssh.org
            Ciphers chacha20-poly1305@openssh.com,aes256-gcm@openssh.com
            MACs hmac-sha2-512-etm@openssh.com,hmac-sha2-256-etm@openssh.com
        '';
      };
    };
  };

  darwin.ifEnabled = {
    programs = {
      fish.enable = true;

      gnupg.agent = {
        enable = true;
        enableSSHSupport = true;
      };
    };
  };
}
