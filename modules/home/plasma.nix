{
  delib,
  inputs,
  lib,
  pkgs,
  ...
}: let
  ziplineScreenshot = pkgs.writeShellScriptBin "zipline-screenshot" ''
    set -euo pipefail
    TMPFILE=$(mktemp --suffix=.png)
    FULLFILE=""
    cleanup() {
      rm -f "$TMPFILE"
      if [ -n "$FULLFILE" ]; then
        rm -f "$FULLFILE"
      fi
    }
    trap cleanup EXIT

    notify_error() {
      ${lib.getExe pkgs.libnotify} -u critical "Screenshot failed" "$1"
      exit 1
    }

    mode="''${1:-region}"
    case "$mode" in
      region)
        FULLFILE=$(mktemp --suffix=.png)
        ${lib.getExe pkgs.kdePackages.spectacle} -i -b -n -f -o "$FULLFILE" >/dev/null 2>&1 || notify_error "Failed to capture screen"
        if ! GEOM=$(${lib.getExe pkgs.slurp} -b 11111b66 -c a6e3a1ff -w 2 -f '%x %y %w %h'); then
          exit 0
        fi
        read -r x y w h <<<"$GEOM"
        if [ -z "$w" ] || [ -z "$h" ] || [ "$w" -le 0 ] || [ "$h" -le 0 ]; then
          exit 0
        fi
        ${pkgs.imagemagick}/bin/magick "$FULLFILE" -crop "''${w}x''${h}+''${x}+''${y}" +repage "$TMPFILE" || notify_error "Failed to crop screenshot"
        rm -f "$FULLFILE"
        FULLFILE=""
        ;;
      window)
        ${lib.getExe pkgs.kdePackages.spectacle} -i -b -n -a -o "$TMPFILE" >/dev/null 2>&1 || true
        ;;
      monitor)
        ${lib.getExe pkgs.kdePackages.spectacle} -i -b -n -m -o "$TMPFILE" >/dev/null 2>&1 || true
        ;;
      *)
        ${lib.getExe pkgs.kdePackages.spectacle} -i -b -n "$@" -o "$TMPFILE" >/dev/null 2>&1 || true
        ;;
    esac

    if [ ! -s "$TMPFILE" ]; then
      exit 0
    fi

    TOKEN=$(tr -d '\n' </run/secrets/zipline_token 2>/dev/null) || notify_error "Failed to read zipline token"

    RESPONSE=$(${lib.getExe pkgs.curl} -s \
      -H "Authorization: $TOKEN" \
      -F "file=@$TMPFILE;type=image/png" \
      "https://zip.pupbrained.dev/api/upload") || notify_error "Upload request failed"

    URL=$(echo "$RESPONSE" | ${lib.getExe pkgs.jq} -r '.files[0].url') || notify_error "Failed to parse upload response"

    if [ -z "$URL" ] || [ "$URL" = "null" ]; then
      notify_error "Upload failed: invalid response from server"
    fi

    ${pkgs.wl-clipboard}/bin/wl-copy --type image/png <"$TMPFILE" || notify_error "Failed to copy screenshot to clipboard"

    trap - EXIT
    (
      ACTION=$(${lib.getExe pkgs.libnotify} \
        -i "$TMPFILE" \
        --action="open=Open uploaded URL" \
        "Screenshot uploaded" \
        "Image copied to clipboard" || true)

      if [ "$ACTION" = "open" ]; then
        ${pkgs.xdg-utils}/bin/xdg-open "$URL" >/dev/null 2>&1 || true
      fi

      rm -f "$TMPFILE"
    ) &
  '';

  # Work around Discord Phoenix's Linux overlay omitting set_exclusive_zone(-1)
  # on its zwlr_layer_shell_v1 surface, which causes KWin to clamp the overlay
  # below Always-Visible Plasma panels instead of using full output geometry.
  discordOverlayFix =
    pkgs.runCommand "discord-overlay-fix" {
      nativeBuildInputs = [pkgs.gcc];
      buildInputs = [pkgs.wayland.dev];
    } ''
      mkdir -p "$out/lib"
      cc -shared -fPIC -O2 -pthread -Wall -Wextra -Werror \
        -I${pkgs.wayland.dev}/include \
        ${./discord-overlay-fix.c} \
        -ldl -o "$out/lib/libdiscord-overlay-fix.so"
    '';

  sunbirdWrapped = pkgs.writeShellScript "sunbird-with-overlay-fix" ''
    export LD_PRELOAD="${discordOverlayFix}/lib/libdiscord-overlay-fix.so''${LD_PRELOAD:+:$LD_PRELOAD}"
    exec "$HOME/.nix-profile/bin/sunbird" "$@"
  '';
in
  delib.module {
    name = "home.plasma";

    options.home.plasma = with delib; {
      enable = boolOption false;
      autoLogin = boolOption true;
    };

    nixos.ifEnabled = {
      myconfig,
      cfg,
      ...
    }: {
      services = {
        desktopManager.plasma6.enable = true;

        displayManager = {
          defaultSession = "plasma";
          autoLogin = lib.mkIf cfg.autoLogin {
            enable = true;
            user = myconfig.constants.username;
          };

          sddm = {
            enable = true;
            wayland.enable = true;
          };
        };
      };

      security.pam.services = {
        sddm.kwallet.enable = true;
        login.kwallet.enable = true;
      };

      environment = {
        sessionVariables = {
          __GLX_VENDOR_LIBRARY_NAME = "nvidia";
          __GL_SHADER_DISK_CACHE = "1";
          __GL_SHADER_DISK_CACHE_SIZE = "26843545600";
          LIBVA_DRIVER_NAME = "nvidia";
          NVD_BACKEND = "direct";
        };

        systemPackages = with pkgs; [
          (catppuccin-kde.override {
            flavour = ["mocha"];
            accents = ["green"];
          })
          darkly
          ddcutil
          kde-rounded-corners
          kdePackages.spectacle
          plasma-panel-colorizer
          plasmusic-toolbar
          utterly-round-plasma-style
          whitesur-icon-theme
          wl-clipboard
        ];
      };
    };

    home.ifEnabled = {
      home.packages = [
        pkgs.linux-wallpaperengine
        ziplineScreenshot
      ];

      systemd.user.services.linux-wallpaperengine = {
        Unit = {
          Description = "Wallpaper Engine (Elden Ring - Little Ranni and Blaidd)";
          After = ["graphical-session.target"];
          PartOf = ["graphical-session.target"];
        };

        Service = {
          ExecStart = "${lib.getExe pkgs.linux-wallpaperengine} --screen-root DP-3 --layer bottom --scaling fill --fps 30 --silent --assets-dir %h/.local/share/wallpaper-engine/assets %h/.local/share/wallpaper-engine/wallpapers/2847826034";
          Restart = "on-failure";
          RestartSec = 3;
        };

        Install.WantedBy = ["graphical-session.target"];
      };

      programs.vicinae = {
        enable = true;
        mutableSettings = true;

        systemd = {
          enable = true;
          autoStart = true;
        };

        settings = {
          updates.show_notice = false;
        };
      };

      systemd.user.services.tailscale-systray = {
        Unit = {
          Description = "Tailscale system tray";
          After = ["graphical-session.target"];
          PartOf = ["graphical-session.target"];
        };

        Service = {
          ExecStart = "${lib.getExe pkgs.tailscale} systray --theme dark:nobg";
          Restart = "on-failure";
          RestartSec = 3;
        };

        Install.WantedBy = ["graphical-session.target"];
      };

      home.file.".local/bin/sunbird".source = sunbirdWrapped;

      xdg.dataFile = {
        # Place Zipline screenshot actions in ~/.local/share/applications/
        # instead of ~/.nix-profile/share/applications/ so KSycoca/KGlobalAccelD
        # caches a stable path that doesn't break when old Nix profiles are GC'd.
        "applications/zipline-screenshot.desktop".text = ''
          [Desktop Entry]
          Type=Application
          Version=1.5
          Name=Zipline Screenshot
          Comment=Take a screenshot and upload to Zipline
          Exec=zipline-screenshot region
          Icon=spectacle
          Categories=Utility;
          Terminal=false
          NoDisplay=false
          StartupNotify=false
          Actions=window;monitor;region;

          [Desktop Action window]
          Name=Screenshot Active Window (Zipline)
          Exec=zipline-screenshot window
          X-KDE-Shortcuts=Meta+Shift+S

          [Desktop Action monitor]
          Name=Screenshot Active Monitor (Zipline)
          Exec=zipline-screenshot monitor
          X-KDE-Shortcuts=Alt+#

          [Desktop Action region]
          Name=Screenshot Region (Zipline)
          Exec=zipline-screenshot region
          X-KDE-Shortcuts=Alt+$
        '';

        # Add X-KDE-Shortcuts=Meta+R to Vicinae's toggle action so KGlobalAccel
        # auto-discovers and registers it via KSycoca without requiring a relogin.
        "applications/vicinae.desktop".text = ''
          [Desktop Entry]
          Type=Application
          Name=Vicinae
          GenericName=Vicinae
          Comment=A focused launcher for your desktop
          Exec=vicinae server --replace
          Terminal=false
          Icon=vicinae
          Categories=Utility;Accessibility;
          NoDisplay=false
          Actions=open;close;toggle
          StartupWMClass=vicinae
          StartupNotify=false

          [Desktop Action open]
          Name=Open Vicinae Window
          Exec=vicinae open

          [Desktop Action close]
          Name=Close Vicinae Window
          Exec=vicinae close

          [Desktop Action toggle]
          Name=Toggle Vicinae Window
          Exec=vicinae toggle
          X-KDE-Shortcuts=Meta+R
        '';

        # Override ~/.nix-profile/share/applications/sunbird*.desktop via
        # ~/.local/share/applications/ so nix profile doesn't collide.
        "applications/sunbird.desktop".text = ''
          [Desktop Entry]
          Categories=Network;InstantMessaging
          Comment=Discord Phoenix with Sunbird
          Exec=${sunbirdWrapped} %U
          Icon=com.discord.libdiscord
          MimeType=x-scheme-handler/discord
          Name=Sunbird
          StartupNotify=true
          StartupWMClass=com.discord.libdiscord
          Type=Application
          Version=1.5
        '';

        "applications/sunbird-gate-only.desktop".text = ''
          [Desktop Entry]
          Categories=Network;InstantMessaging
          Comment=Discord Phoenix past the access gate, without plugins
          Exec=${sunbirdWrapped} --no-runtime %U
          Icon=com.discord.libdiscord
          Name=Sunbird (access gate only)
          StartupNotify=true
          StartupWMClass=com.discord.libdiscord
          Type=Application
          Version=1.5
        '';

        "kwin/effects/noslurpanim/metadata.json".text = builtins.toJSON {
          KPackageStructure = "KWin/Effect";
          KPlugin = {
            Category = "Appearance";
            Description = "Disable KWin open and close animations for slurp screenshot overlays";
            EnabledByDefault = true;
            Id = "noslurpanim";
            License = "GPL";
            Name = "No Slurp Animation";
          };
          X-KDE-Ordering = 50;
          X-Plasma-API = "javascript";
        };

        "kwin/effects/noslurpanim/contents/code/main.js".text = ''
          "use strict";

          function isSlurp(window) {
              return window.windowClass === "slurp slurp";
          }

          const noSlurpAnimEffect = {
              slotWindowAdded(window) {
                  if (isSlurp(window)) {
                      effect.grab(window, Effect.WindowAddedGrabRole);
                  }
              },
              slotWindowClosed(window) {
                  if (isSlurp(window)) {
                      effect.grab(window, Effect.WindowClosedGrabRole);
                  }
              },
              init() {
                  effects.windowAdded.connect(this.slotWindowAdded.bind(this));
                  effects.windowClosed.connect(this.slotWindowClosed.bind(this));
              },
          };

          noSlurpAnimEffect.init();
        '';
      };

      # Apply transferred Hyprland shortcuts and KWin defaults via
      # kwriteconfig6 so ~/.config/kglobalshortcutsrc and kwinrc stay
      # writable for KDE System Settings.
      home.activation.configurePlasmaShortcuts = inputs.home-manager.lib.hm.dag.entryAfter ["writeBoundary"] ''
        kwrite="${pkgs.kdePackages.kconfig}/bin/kwriteconfig6"
        kread="${pkgs.kdePackages.kconfig}/bin/kreadconfig6"

        "$kwrite" --file kdeglobals --group General --key BrowserApplication "helium.desktop"
        "$kwrite" --file kwinrc --group Compositing --key AllowTearing --type bool true
        "$kwrite" --file kwinrc --group Plugins --key poloniumEnabled --type bool false
        "$kwrite" --file kwinrc --group Plugins --key kwin4_effect_shapecornersEnabled --type bool true
        "$kwrite" --file kwinrc --group Plugins --key noslurpanimEnabled --type bool true
        "$kwrite" --file baloofilerc --group "Basic Settings" --key Indexing-Enabled --type bool false
        "$kwrite" --file spectaclerc --group General --key useReleaseToCapture --type bool true

        # Disable automatic screen lock, dimming, display sleep, and auto-suspend, and default to Performance mode.
        "$kwrite" --file kscreenlockerrc --group Daemon --key Autolock --type bool false
        "$kwrite" --file kscreenlockerrc --group Daemon --key LockOnResume --type bool false
        "$kwrite" --file powerdevilrc --group AC --group Display --key DimDisplayWhenIdle --type bool false
        "$kwrite" --file powerdevilrc --group AC --group Display --key TurnOffDisplayWhenIdle --type bool false
        "$kwrite" --file powerdevilrc --group AC --group Display --key LockBeforeTurnOffDisplay --type bool false
        "$kwrite" --file powerdevilrc --group AC --group Performance --key PowerProfile "performance"
        "$kwrite" --file powerdevilrc --group AC --group SuspendAndShutdown --key AutoSuspendAction 0

        # Seed initial ShapeCorners defaults once so System Settings tweaks persist across switches.
        if [ -z "$("$kread" --file kwinrc --group Round-Corners --key Size)" ]; then
          "$kwrite" --file kwinrc --group Round-Corners --key Size 12
          "$kwrite" --file kwinrc --group Round-Corners --key InactiveCornerRadius 12
          "$kwrite" --file kwinrc --group Round-Corners --key DisableRoundFullScreen --type bool true
          "$kwrite" --file kwinrc --group Round-Corners --key DisableRoundMaximize --type bool true
          "$kwrite" --file kwinrc --group Round-Corners --key DisableOutlineFullScreen --type bool true
          "$kwrite" --file kwinrc --group Round-Corners --key DisableOutlineMaximize --type bool true
          "$kwrite" --file kwinrc --group Round-Corners --key Exclusions "slurp,discord-phoenix discord-phoenix,steam_proton,steam_app_fn"
        else
          exclusions="$("$kread" --file kwinrc --group Round-Corners --key Exclusions)"
          for item in "discord-phoenix discord-phoenix" "steam_proton" "steam_app_fn"; do
            case ",$exclusions," in
              *,"$item",*) ;;
              ",,") exclusions="$item" ;;
              *) exclusions="$exclusions,$item" ;;
            esac
          done
          "$kwrite" --file kwinrc --group Round-Corners --key Exclusions "$exclusions"
        fi

        # Free Meta+{W,D,T,Q} defaults so our app and window binds win.
        "$kwrite" --file kglobalshortcutsrc --group kwin --key "Overview" "none,Meta+W,Toggle Overview"
        "$kwrite" --file kglobalshortcutsrc --group kwin --key "Show Desktop" "none,Meta+D,Peek at Desktop"
        "$kwrite" --file kglobalshortcutsrc --group kwin --key "Edit Tiles" "none,Meta+T,Toggle Tiles Editor"
        "$kwrite" --file kglobalshortcutsrc --group plasmashell --key "manage activities" "none,Meta+Q,Show Activity Switcher"

        # Use Meta+1..9,0 to open or focus the corresponding dock app instead of virtual desktops.
        for i in 1 2 3 4 5 6 7 8 9 10; do
          key=$((i % 10))
          "$kwrite" --file kglobalshortcutsrc --group kwin --key "Switch to Desktop $i" "none,,Switch to Desktop $i"
          "$kwrite" --file kglobalshortcutsrc --group kwin --key "Window to Desktop $i" "none,,Window to Desktop $i"
          "$kwrite" --file kglobalshortcutsrc --group plasmashell --key "activate task manager entry $i" "Meta+$key,Meta+$key,Activate Task Manager Entry $i"
        done

        # Clear stale WezTerm Meta+Return binding if present.
        "$kwrite" --file kglobalshortcutsrc --group services --group org.wezfurlong.wezterm.desktop --key _launch --delete || true

        # Window & session management.
        "$kwrite" --file kglobalshortcutsrc --group kwin --key "Window Close" "Meta+Q,Alt+F4,Close Window"
        "$kwrite" --file kglobalshortcutsrc --group kwin --key "Window Fullscreen" "Meta+F,,Make Window Fullscreen"
        "$kwrite" --file ksmserver --key "Log Out" "Meta+Shift+Q,Ctrl+Alt+Del,Show Logout Screen"

        # Clipboard history, launcher (Vicinae on Meta+R), emoji picker.
        "$kwrite" --file kglobalshortcutsrc --group plasmashell --key "show-on-mouse-pos" "Meta+V,Meta+V,Show Clipboard Items at Mouse Position"
        "$kwrite" --file kglobalshortcutsrc --group services --group org.kde.krunner.desktop --key _launch --delete || true
        "$kwrite" --file kglobalshortcutsrc --group services --group org.kde.spectacle.desktop --key RecordRegion "Meta+Shift+R"
        "$kwrite" --file kglobalshortcutsrc --group services --group vicinae.desktop --key toggle "Meta+R"
        "$kwrite" --file kglobalshortcutsrc --group services --group org.kde.plasma.emojier.desktop --key _launch "Meta+."

        # Core apps (terminal, browser, file manager, Discord, Telegram).
        "$kwrite" --file kglobalshortcutsrc --group services --group com.mitchellh.ghostty.desktop --key _launch "Meta+Return"
        "$kwrite" --file kglobalshortcutsrc --group services --group helium.desktop --key _launch "Meta+W"
        "$kwrite" --file kglobalshortcutsrc --group services --group org.gnome.Nautilus.desktop --key _launch "Meta+E"
        "$kwrite" --file kglobalshortcutsrc --group services --group sunbird.desktop --key _launch "Meta+D"
        "$kwrite" --file kglobalshortcutsrc --group services --group org.telegram.desktop.desktop --key _launch "Meta+T"

        # Zipline screenshots (Meta+Shift+S window, Alt+Shift+3 monitor, Alt+Shift+4 region).
        "$kwrite" --file kglobalshortcutsrc --group services --group org.kde.spectacle.desktop --key _launch "Print"
        for old in zipline-screenshot-window.desktop zipline-screenshot-monitor.desktop zipline-screenshot-region.desktop; do
          "$kwrite" --file kglobalshortcutsrc --group services --group "$old" --key _launch --delete || true
        done
        "$kwrite" --file kglobalshortcutsrc --group services --group zipline-screenshot.desktop --key window "Meta+Shift+S"
        "$kwrite" --file kglobalshortcutsrc --group services --group zipline-screenshot.desktop --key monitor "Alt+#"
        "$kwrite" --file kglobalshortcutsrc --group services --group zipline-screenshot.desktop --key region 'Alt+$'

        # Point Sunbird's login autostart at the wrapped launcher so the overlay fix loads on boot.
        if [ -f "$HOME/.config/autostart/sunbird.desktop" ]; then
          "$kwrite" --file "$HOME/.config/autostart/sunbird.desktop" --group "Desktop Entry" --key Exec "$HOME/.local/bin/sunbird"
        fi
      '';
    };
  }
