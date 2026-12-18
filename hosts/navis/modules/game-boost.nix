{
  delib,
  pkgs,
  ...
}: let
  python = pkgs.python3.withPackages (ps: [ps.dbus-python ps.pygobject3]);
in
  delib.module {
    name = "navis";

    home.ifEnabled = {
      # GameMode already owns the CPU governor and AnisPaper pause/resume.
      # Apply a moderate priority bump to registered games, including Proton.
      xdg.configFile."gamemode.ini".text = ''
        [general]
        renice=5
      '';

      systemd.user.services.game-boost = {
        Unit = {
          Description = "Game Boost for Plasma";
          After = ["plasma-workspace.target"];
          PartOf = ["plasma-workspace.target"];
          ConditionEnvironment = "XDG_CURRENT_DESKTOP=KDE";
        };
        Service = {
          Type = "dbus";
          BusName = "local.navis.GameBoost";
          Environment = "GI_TYPELIB_PATH=${pkgs.glib.out}/lib/girepository-1.0";
          ExecStart = "${python}/bin/python3 -u ${./game-boost.py} ${./game-boost.js}";
          Restart = "on-failure";
          RestartSec = 2;
          RuntimeDirectory = "game-boost";
          RuntimeDirectoryPreserve = "restart";
        };
        Install.WantedBy = ["plasma-workspace.target"];
      };
    };
  }
