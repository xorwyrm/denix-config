{
  delib,
  lib,
  pkgs,
  ...
}:
delib.module {
  name = "system.jovian";

  options.system.jovian = with delib; {
    enable = boolOption false;
    autoStart = boolOption false;
    deckyLoader = boolOption true;
  };

  nixos.ifEnabled = {
    myconfig,
    cfg,
    ...
  }:
    lib.mkMerge [
      {
        jovian = {
          # Keep AMD/Steam Deck kernel cmdline & earlyoom overrides off on desktop hardware.
          steamos.useSteamOSConfig = false;

          steam = {
            enable = true;
            autoStart = cfg.autoStart;
            user = myconfig.constants.username;
          };

          decky-loader = {
            enable = cfg.deckyLoader;
            user = myconfig.constants.username;
            extraPackages = with pkgs; [
              curl
              python3
              unzip
            ];
          };
        };

        # jovian.steam enables Orca screen reader by default.
        services.orca.enable = false;

        # Jovian launches Steam with `-steamdeck -pipewire` everywhere. Outside
        # Gamescope, `-pipewire` makes Steam request a ScreenCast portal session
        # on every start, so Plasma shows a screen-share prompt. Only pass it
        # inside Gaming Mode, where gamescope-session exports
        # GAMESCOPE_WAYLAND_DISPLAY and provides the stream directly. The wrapper
        # splices extraArgs unquoted into a bash `exec`, so this expands at launch.
        programs.steam.package = lib.mkForce (pkgs.jovianPackages.steam.override {
          extraArgs = "-steamdeck \${GAMESCOPE_WAYLAND_DISPLAY:+-pipewire}";
        });

        # Keep KWallet6 and Secret Service (ksecretd) available inside Gamescope
        # Gaming Mode using Qt's offscreen platform so launchers (Epic Games
        # Launcher) and browsers (Helium) keep their keyring access and cookies.
        systemd.user.services.gamescope-kwalletd6 = {
          description = "KWallet6 daemon for Gamescope Gaming Mode";
          after = ["gamescope-session.service"];
          partOf = ["gamescope-session.service"];
          wantedBy = ["gamescope-session.service"];
          serviceConfig = {
            EnvironmentFile = "-%t/gamescope-environment";
            Environment = ["QT_QPA_PLATFORM=offscreen"];
            ExecStart = "${pkgs.kdePackages.kwallet}/bin/kwalletd6";
            Restart = "on-failure";
            RestartSec = 2;
          };
        };

        systemd.user.services.gamescope-ksecretd = {
          description = "KDE Secret Service (ksecretd) for Gamescope Gaming Mode";
          after = ["gamescope-session.service" "gamescope-kwalletd6.service"];
          partOf = ["gamescope-session.service"];
          wantedBy = ["gamescope-session.service"];
          serviceConfig = {
            EnvironmentFile = "-%t/gamescope-environment";
            Environment = ["QT_QPA_PLATFORM=offscreen"];
            ExecStart = "${pkgs.kdePackages.kwallet}/bin/ksecretd";
            Restart = "on-failure";
            RestartSec = 2;
          };
        };
      }

      # In on-demand mode, enable steamos-manager's one-shot session switching so
      # `steamosctl switch-to-game-mode` and Steam's "Switch to Desktop" bounce
      # cleanly between Plasma and Gamescope without stopping at SDDM, while
      # keeping Plasma as the default boot session.
      (lib.mkIf (!cfg.autoStart) {
        environment.etc."sddm.conf.d/holo.conf".text = "";

        services.displayManager.sddm.autoLogin.relogin = true;

        systemd.services.display-manager.serviceConfig.ExecStartPre = "-${pkgs.coreutils}/bin/rm -f /etc/sddm.conf.d/zzt-steamos-temp-login.conf";

        systemd.user.services.steamos-manager-session-cleanup = {
          overrideStrategy = "asDropin";
          wantedBy = ["graphical-session.target"];
        };

        systemd.user.services.jovian-setup-desktop-session = {
          wants = ["steamos-manager.service"];
          after = ["steamos-manager.service"];

          serviceConfig = {
            Type = "oneshot";
            ExecStart = pkgs.writeShellScript "jovian-setup-session-defaults" ''
              ${pkgs.jovianPackages.steamos-manager}/bin/steamosctl set-default-desktop-session plasma.desktop
              ${pkgs.jovianPackages.steamos-manager}/bin/steamosctl set-default-login-mode desktop
            '';
          };

          wantedBy = ["graphical-session.target"];
        };

        xdg.portal.configPackages = lib.mkDefault [pkgs.jovianPackages.gamescope-session];
      })
    ];
}
