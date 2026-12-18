{
  delib,
  inputs,
  lib,
  pkgs,
  ...
}: let
  frozenSlurp = pkgs.slurp.overrideAttrs (old: {
    patches = (old.patches or []) ++ [./slurp-backdrop.patch];
  });

  ziplineScreenshot = pkgs.writeShellScript "zipline-screenshot" ''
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
        GEOM=$(SLURP_BACKDROP="$FULLFILE" ${lib.getExe frozenSlurp} -b 11111b66 -c a6e3a1ff -w 2 -f '%x %y %w %h') || {
          status=$?
          if [ "$status" -eq 1 ]; then
            exit 0 # Slurp returns 1 on cancel.
          fi
          notify_error "Failed to display screenshot selector"
        }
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
  # Work around a deferred-destruction race in NVIDIA 620.73.04 libnvidia-glcore.so
  # between pw-capture and video-encode when using the nvidia-vulkan backend.
  # Discord Phoenix 2.0 release builds ignore LIBDISCORD_VIDEO_DENY_ENCODERS, so
  # intercept video-codec-probe via LD_PRELOAD and report nvidia-vulkan unavailable
  # so Discord falls back to nvidia-cuda (NVENC CUDA).
  discordVideoProbeWrapper = pkgs.writeShellScript "discord-video-codec-probe-wrapper" ''
    real_probe="$1"
    shift
    unavailable='{"schema":"video-codec-probe/v1","path":"nvidia-vulkan","outcome":{"kind":"unavailable","reason":"disabled by nvidia-vulkan workaround"}}'
    if [ "''${1:-}" = "nvidia-vulkan" ]; then
      printf '%s\n' "$unavailable"
      exit 0
    fi
    if [ "''${1:-}" = "--paths" ] && [ -n "''${2:-}" ]; then
      IFS=',' read -r -a paths <<< "$2"
      kept=()
      denied=0
      for p in "''${paths[@]}"; do
        if [ "$p" = "nvidia-vulkan" ]; then
          denied=1
        else
          kept+=("$p")
        fi
      done
      if [ "$denied" = "1" ]; then
        printf '%s\n' "$unavailable"
      fi
      if [ "''${#kept[@]}" -gt 0 ]; then
        joined="$(IFS=','; printf '%s' "''${kept[*]}")"
        exec "$real_probe" --paths "$joined" "''${@:3}"
      fi
      exit 0
    fi
    exec "$real_probe" "$@"
  '';

  discordOverlayFix =
    pkgs.runCommand "discord-overlay-fix" {
      nativeBuildInputs = [pkgs.gcc];
      buildInputs = [pkgs.wayland.dev];
    } ''
      mkdir -p "$out/lib"
      cc -shared -fPIC -O2 -pthread -Wall -Wextra -Werror \
        -DDISCORD_VIDEO_PROBE_WRAPPER=\"${discordVideoProbeWrapper}\" \
        -I${pkgs.wayland.dev}/include \
        ${./discord-overlay-fix.c} \
        -ldl -o "$out/lib/libdiscord-overlay-fix.so"
    '';

  sunbirdWrapped = pkgs.writeShellScript "sunbird-with-overlay-fix" ''
    export LD_PRELOAD="${discordOverlayFix}/lib/libdiscord-overlay-fix.so''${LD_PRELOAD:+:$LD_PRELOAD}"
    exec "$HOME/.nix-profile/bin/sunbird" "$@"
  '';

  # macOS-style top-left system menu plasmoid packaged as a single directory
  # so KPackage doesn't reject per-file Home Manager store symlinks.
  navisSystemMenu = pkgs.runCommand "navis-systemmenu" {} ''
    dir="$out/share/plasma/plasmoids/org.navis.systemmenu"
    mkdir -p "$dir/contents/ui"

    cat > "$dir/metadata.json" <<'EOF'
    ${builtins.toJSON {
      KPackageStructure = "Plasma/Applet";
      KPlugin = {
        Authors = [{Name = "marshall";}];
        Category = "Application Launchers";
        Description = "Compact macOS-style system menu for the top bar";
        Icon = "start-here-symbolic";
        Id = "org.navis.systemmenu";
        License = "GPL-3.0-or-later";
        Name = "System Menu";
        Version = "1.0";
      };
      X-Plasma-API-Minimum-Version = "6.0";
    }}
    EOF

    cat > "$dir/contents/ui/main.qml" <<'EOF'
    import QtQuick
    import QtQuick.Controls
    import QtQuick.Layouts
    import org.kde.kirigami as Kirigami
    import org.kde.ksvg as KSvg
    import org.kde.plasma.extras as PlasmaExtras
    import org.kde.plasma.plasma5support as Plasma5Support
    import org.kde.plasma.plasmoid
    import org.kde.plasma.private.sessions as Sessions

    PlasmoidItem {
        id: root

        Plasmoid.constraintHints: Plasmoid.CanFillArea
        preferredRepresentation: fullRepresentation

        Sessions.SessionManagement {
            id: session
        }

        Plasma5Support.DataSource {
            id: runner
            engine: "executable"
            connectedSources: []
            onNewData: (source, data) => disconnectSource(source)
        }

        function run(cmd) {
            runner.connectSource(cmd);
        }

        fullRepresentation: AbstractButton {
            id: menuBtn
            readonly property bool menuOpen: systemMenu.status === PlasmaExtras.Menu.Open
            hoverEnabled: true

            Layout.fillHeight: true
            Layout.minimumWidth: implicitWidth
            Layout.preferredWidth: implicitWidth
            Layout.maximumWidth: implicitWidth

            topPadding: 0
            bottomPadding: 0
            leftPadding: Math.max(bg.margins.left, bg.margins.right)
            rightPadding: Math.max(bg.margins.left, bg.margins.right)

            onPressed: {
                if (systemMenu.status === PlasmaExtras.Menu.Closed) {
                    systemMenu.openRelative();
                } else {
                    systemMenu.close();
                }
            }

            background: KSvg.FrameSvgItem {
                id: bg
                imagePath: "widgets/menubaritem"
                prefix: menuBtn.menuOpen ? "pressed" : (menuBtn.hovered ? "hover" : "normal")
            }

            contentItem: Item {
                implicitWidth: 18
                implicitHeight: 18

                Kirigami.Icon {
                    anchors.centerIn: parent
                    anchors.horizontalCenterOffset: -1
                    anchors.verticalCenterOffset: -1
                    width: 18
                    height: 18
                    source: "start-here-symbolic"
                    isMask: true
                    color: menuBtn.menuOpen ? Kirigami.Theme.highlightedTextColor : Kirigami.Theme.textColor
                }
            }

            PlasmaExtras.Menu {
                id: systemMenu
                visualParent: menuBtn
                placement: PlasmaExtras.Menu.BottomPosedLeftAlignedPopup

                PlasmaExtras.MenuItem {
                    text: "About This Computer"
                    onClicked: root.run("kinfocenter")
                }

                PlasmaExtras.MenuItem { separator: true }

                PlasmaExtras.MenuItem {
                    text: "System Settings…"
                    onClicked: root.run("systemsettings")
                }
                PlasmaExtras.MenuItem {
                    text: "Launcher…"
                    onClicked: root.run("vicinae toggle")
                }

                PlasmaExtras.MenuItem { separator: true }

                PlasmaExtras.MenuItem {
                    text: "System Monitor…"
                    onClicked: root.run("plasma-systemmonitor")
                }
                PlasmaExtras.MenuItem {
                    text: "Switch to Gaming Mode"
                    onClicked: root.run("steamosctl switch-to-game-mode")
                }

                PlasmaExtras.MenuItem { separator: true }

                PlasmaExtras.MenuItem {
                    text: "Sleep"
                    enabled: session.canSuspend
                    onClicked: session.suspend()
                }
                PlasmaExtras.MenuItem {
                    text: "Restart…"
                    enabled: session.canReboot
                    onClicked: session.requestReboot()
                }
                PlasmaExtras.MenuItem {
                    text: "Shut Down…"
                    enabled: session.canShutdown
                    onClicked: session.requestShutdown()
                }

                PlasmaExtras.MenuItem { separator: true }

                PlasmaExtras.MenuItem {
                    text: "Lock Screen"
                    enabled: session.canLock
                    onClicked: session.lock()
                }
                PlasmaExtras.MenuItem {
                    text: "Log Out…"
                    enabled: session.canLogout
                    onClicked: session.requestLogout()
                }
            }
        }
    }
    EOF

    appdir="$out/share/plasma/plasmoids/org.navis.appname"
    mkdir -p "$appdir/contents/ui"

    cat > "$appdir/metadata.json" <<'EOF'
    ${builtins.toJSON {
      KPackageStructure = "Plasma/Applet";
      KPlugin = {
        Authors = [{Name = "marshall";}];
        Category = "Windows and Tasks";
        Description = "macOS-style active application name menu for the top bar";
        Icon = "preferences-system-windows";
        Id = "org.navis.appname";
        License = "GPL-3.0-or-later";
        Name = "Active App Name";
        Version = "1.0";
      };
      X-Plasma-API-Minimum-Version = "6.0";
    }}
    EOF

    cat > "$appdir/contents/ui/main.qml" <<'EOF'
    import QtQuick
    import QtQuick.Controls
    import QtQuick.Layouts
    import org.kde.kirigami as Kirigami
    import org.kde.ksvg as KSvg
    import org.kde.plasma.components as PlasmaComponents
    import org.kde.plasma.extras as PlasmaExtras
    import org.kde.plasma.plasmoid
    import org.kde.taskmanager as TaskManager

    PlasmoidItem {
        id: root

        Plasmoid.constraintHints: Plasmoid.CanFillArea
        preferredRepresentation: fullRepresentation

        property string currentAppName: "Desktop"
        property bool hasActiveWindow: false
        property bool menuOpen: false
        property var savedTaskIndex: null

        function refreshActive() {
            const idx = tasksModel.activeTask;
            if (idx && idx.valid) {
                let name = tasksModel.data(idx, TaskManager.AbstractTasksModel.AppName);
                if (!name || String(name).trim().length === 0) {
                    name = tasksModel.data(idx, Qt.DisplayRole);
                }
                if (name && String(name).trim().length > 0) {
                    root.currentAppName = String(name).trim();
                    root.hasActiveWindow = true;
                    root.savedTaskIndex = idx;
                    return;
                }
            }
            if (!root.menuOpen) {
                root.currentAppName = "Desktop";
                root.hasActiveWindow = false;
                root.savedTaskIndex = null;
            }
        }

        TaskManager.TasksModel {
            id: tasksModel
            sortMode: TaskManager.TasksModel.SortDisabled
            groupMode: TaskManager.TasksModel.GroupDisabled
            onActiveTaskChanged: root.refreshActive()
            onDataChanged: root.refreshActive()
            onRowsRemoved: root.refreshActive()
        }

        Component.onCompleted: refreshActive()

        fullRepresentation: AbstractButton {
            id: appBtn
            readonly property bool menuOpen: appMenu.status === PlasmaExtras.Menu.Open
            readonly property real cappedWidth: Math.min(implicitWidth, Kirigami.Units.gridUnit * 14)
            hoverEnabled: true

            Layout.fillHeight: true
            Layout.minimumWidth: cappedWidth
            Layout.preferredWidth: cappedWidth
            Layout.maximumWidth: cappedWidth

            topPadding: bg.margins.top
            bottomPadding: bg.margins.bottom
            leftPadding: bg.margins.left
            rightPadding: bg.margins.right

            onPressed: {
                if (!root.hasActiveWindow) {
                    return;
                }
                if (appMenu.status === PlasmaExtras.Menu.Closed) {
                    if (tasksModel.activeTask && tasksModel.activeTask.valid) {
                        root.savedTaskIndex = tasksModel.activeTask;
                    }
                    appMenu.openRelative();
                } else {
                    appMenu.close();
                }
            }

            background: KSvg.FrameSvgItem {
                id: bg
                imagePath: "widgets/menubaritem"
                prefix: appBtn.menuOpen ? "pressed" : (appBtn.hovered && root.hasActiveWindow ? "hover" : "normal")
            }

            contentItem: PlasmaComponents.Label {
                text: root.currentAppName
                font.weight: Font.Bold
                elide: Text.ElideRight
                verticalAlignment: Text.AlignVCenter
                color: appBtn.menuOpen ? Kirigami.Theme.highlightedTextColor : Kirigami.Theme.textColor
            }

            PlasmaExtras.Menu {
                id: appMenu
                visualParent: appBtn
                placement: PlasmaExtras.Menu.BottomPosedLeftAlignedPopup
                onStatusChanged: {
                    root.menuOpen = (status === PlasmaExtras.Menu.Open);
                    if (!root.menuOpen) {
                        root.refreshActive();
                    }
                }

                PlasmaExtras.MenuItem {
                    text: "Minimize"
                    onClicked: if (root.savedTaskIndex && root.savedTaskIndex.valid) tasksModel.requestToggleMinimized(root.savedTaskIndex)
                }
                PlasmaExtras.MenuItem {
                    text: "Maximize"
                    onClicked: if (root.savedTaskIndex && root.savedTaskIndex.valid) tasksModel.requestToggleMaximized(root.savedTaskIndex)
                }
                PlasmaExtras.MenuItem {
                    text: "Toggle Fullscreen"
                    onClicked: if (root.savedTaskIndex && root.savedTaskIndex.valid) tasksModel.requestToggleFullScreen(root.savedTaskIndex)
                }
                PlasmaExtras.MenuItem {
                    text: "Keep Above Others"
                    onClicked: if (root.savedTaskIndex && root.savedTaskIndex.valid) tasksModel.requestToggleKeepAbove(root.savedTaskIndex)
                }

                PlasmaExtras.MenuItem { separator: true }

                PlasmaExtras.MenuItem {
                    text: "Quit " + root.currentAppName
                    onClicked: if (root.savedTaskIndex && root.savedTaskIndex.valid) tasksModel.requestClose(root.savedTaskIndex)
                }
            }
        }
    }
    EOF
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
          local.anispaper
          local.kwin-effects-glass
          local.wavetask
          navisSystemMenu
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
      ];

      systemd.user.services.anispaper = {
        Unit = {
          Description = "AnisPaper live wallpaper renderer daemon";
          After = ["plasma-workspace.target"];
          PartOf = ["plasma-workspace.target"];
          ConditionEnvironment = "WAYLAND_DISPLAY";
        };

        Service = {
          Type = "simple";
          Environment = [
            "XDG_RUNTIME_DIR=%t"
            "ANISPAPER_STEAM_VDF=%h/.local/share/wallpaper-engine/libraryfolders.vdf"
            "ANISPAPER_WE_ASSETS=%h/.local/share/wallpaper-engine/assets"
          ];
          ExecStart = "${pkgs.local.anispaper}/libexec/anispaper/anis-paperd-session-wrapper ${pkgs.local.anispaper}/bin/anis-paperd";
          Restart = "on-failure";
          RestartSec = 2;
        };

        Install.WantedBy = ["plasma-workspace.target"];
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
          theme = {
            dark.icon_theme = "WhiteSur-dark";
            light.icon_theme = "WhiteSur-dark";
          };
        };
      };

      # Keep desktop-only daemons bound to Plasma so they don't start or
      # crash-loop inside Gamescope Gaming Mode.
      systemd.user.services.vicinae = {
        Unit = {
          After = lib.mkForce ["plasma-workspace.target"];
          PartOf = lib.mkForce ["plasma-workspace.target"];
          ConditionEnvironment = "WAYLAND_DISPLAY";
        };
        Install.WantedBy = lib.mkForce ["plasma-workspace.target"];
      };

      systemd.user.services.tailscale-systray = {
        Unit = {
          Description = "Tailscale system tray";
          After = ["plasma-workspace.target"];
          PartOf = ["plasma-workspace.target"];
          ConditionEnvironment = "WAYLAND_DISPLAY";
        };

        Service = {
          ExecStart = "${lib.getExe pkgs.tailscale} systray --theme dark:nobg";
          Restart = "on-failure";
          RestartSec = 3;
        };

        Install.WantedBy = ["plasma-workspace.target"];
      };

      home.file.".local/bin/zipline-screenshot".source = ziplineScreenshot;
      home.file.".local/bin/sunbird".source = sunbirdWrapped;

      xdg.configFile."plasma-workspace/env/navis-control-glass.sh" = {
        source = pkgs.callPackage ../../pkgs/kwin-effects-glass/session.nix {
          inherit (pkgs.kdePackages) kwin;
          glass = pkgs.local.kwin-effects-glass;
        };
        force = true;
      };

      xdg.dataFile = {
        "plasma/plasmoids/org.navis.controls" = {
          source = pkgs.kdePackages.callPackage ../../pkgs/navis-control-center/package.nix {};
          force = true;
        };

        "wallpaper-engine/libraryfolders.vdf".text = ''
          "libraryfolders"
          {
          	"0"
          	{
          		"path"		"/mnt/Windows/Program Files (x86)/Steam"
          	}
          	"1"
          	{
          		"path"		"/home/marshall/.local/share/Steam"
          	}
          }
        '';

        "applications/switch-to-gaming-mode.desktop".text = ''
          [Desktop Entry]
          Type=Application
          Version=1.5
          Name=Switch to Gaming Mode
          Comment=Switch directly into Steam Gamescope Gaming Mode
          Exec=steamosctl switch-to-game-mode
          Icon=steam
          Categories=Game;System;
          Terminal=false
          NoDisplay=false
          StartupNotify=false
        '';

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
          Actions=open;close;toggle;clipboard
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

          [Desktop Action clipboard]
          Name=Vicinae Clipboard History
          Exec=vicinae cmd launch clipboard:history
          X-KDE-Shortcuts=Meta+V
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
        "$kwrite" --file kwinrc --group Plugins --key blurEnabled --type bool false
        "$kwrite" --file kwinrc --group Plugins --key glassEnabled --type bool true
        "$kwrite" --file kwinrc --group Plugins --key kwin4_effect_shapecornersEnabled --type bool true
        "$kwrite" --file kwinrc --group Plugins --key noslurpanimEnabled --type bool true
        "$kwrite" --file baloofilerc --group "Basic Settings" --key Indexing-Enabled --type bool false
        "$kwrite" --file spectaclerc --group General --key useReleaseToCapture --type bool true

        # Disable cursor launch bounce while keeping taskbar/dock startup bounce.
        "$kwrite" --file klaunchrc --group FeedbackStyle --key BusyCursor --type bool false
        "$kwrite" --file klaunchrc --group FeedbackStyle --key TaskbarButton --type bool true
        "$kwrite" --file klaunchrc --group BusyCursorSettings --key Bouncing --type bool false
        "$kwrite" --file klaunchrc --group BusyCursorSettings --key Blinking --type bool false
        "$kwrite" --file klaunchrc --group BusyCursorSettings --key Static --type bool false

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

        # Seed initial kwin-effects-glass defaults once (dock-first refraction) so System Settings tweaks persist across switches.
        if [ -z "$("$kread" --file kwinrc --group Effect-blurplus --key RefractionStrength)" ]; then
          "$kwrite" --file kwinrc --group Effect-blurplus --key BlurDocks --type bool false
          "$kwrite" --file kwinrc --group Effect-blurplus --key DockBlurStrength 2
          "$kwrite" --file kwinrc --group Effect-blurplus --key DockBlurFinetune 3
          "$kwrite" --file kwinrc --group Effect-blurplus --key DockNoiseStrength 0
          "$kwrite" --file kwinrc --group Effect-blurplus --key TopCornerRadius 12
          "$kwrite" --file kwinrc --group Effect-blurplus --key BottomCornerRadius 12
          "$kwrite" --file kwinrc --group Effect-blurplus --key MenuCornerRadius 12
          "$kwrite" --file kwinrc --group Effect-blurplus --key DockCornerRadius 25
          "$kwrite" --file kwinrc --group Effect-blurplus --key DynamicCorners --type bool true
          "$kwrite" --file kwinrc --group Effect-blurplus --key Brightness 0.95
          "$kwrite" --file kwinrc --group Effect-blurplus --key Contrast 1.04
          "$kwrite" --file kwinrc --group Effect-blurplus --key Saturation 1.16
          "$kwrite" --file kwinrc --group Effect-blurplus --key OklabSaturation --type bool true
          "$kwrite" --file kwinrc --group Effect-blurplus --key TintColor "#301a1e24"
          "$kwrite" --file kwinrc --group Effect-blurplus --key AutoTintAlpha --type bool false
          "$kwrite" --file kwinrc --group Effect-blurplus --key ExcludeDocks --type bool false
          "$kwrite" --file kwinrc --group Effect-blurplus --key ExcludeDecorations --type bool true
          "$kwrite" --file kwinrc --group Effect-blurplus --key ExcludeTooltips --type bool true
          "$kwrite" --file kwinrc --group Effect-blurplus --key ExcludeMenus --type bool true
          "$kwrite" --file kwinrc --group Effect-blurplus --key ExcludeOSD --type bool true
          "$kwrite" --file kwinrc --group Effect-blurplus --key EdgeLightingDock --type bool false
          "$kwrite" --file kwinrc --group Effect-blurplus --key RimGlow --type bool true
          "$kwrite" --file kwinrc --group Effect-blurplus --key GlowColor "#54ffffff"
          "$kwrite" --file kwinrc --group Effect-blurplus --key GlowOffset -- -35
          "$kwrite" --file kwinrc --group Effect-blurplus --key RimGlowColorMix --type bool false
          "$kwrite" --file kwinrc --group Effect-blurplus --key RimAdaptToRefraction --type bool false
          "$kwrite" --file kwinrc --group Effect-blurplus --key RimWidth 10
          "$kwrite" --file kwinrc --group Effect-blurplus --key RimSpecular --type bool false
          "$kwrite" --file kwinrc --group Effect-blurplus --key RimSpecularScale 5
          "$kwrite" --file kwinrc --group Effect-blurplus --key RimSpecularTopLeft --type bool true
          "$kwrite" --file kwinrc --group Effect-blurplus --key RimSpecularTopRight --type bool true
          "$kwrite" --file kwinrc --group Effect-blurplus --key RimSpecularBottomLeft --type bool true
          "$kwrite" --file kwinrc --group Effect-blurplus --key RimSpecularBottomRight --type bool true
          "$kwrite" --file kwinrc --group Effect-blurplus --key RimSpecularTopLeftColor "#ffffff"
          "$kwrite" --file kwinrc --group Effect-blurplus --key RimSpecularBottomRightColor "#eef4fc"
          "$kwrite" --file kwinrc --group Effect-blurplus --key RimSpecularTopRightColor "#c4ccd8"
          "$kwrite" --file kwinrc --group Effect-blurplus --key RimSpecularBottomLeftColor "#cfd7e2"
          "$kwrite" --file kwinrc --group Effect-blurplus --key PhysicallyBasedRefraction --type bool true
          "$kwrite" --file kwinrc --group Effect-blurplus --key RefractionStrength 24
          "$kwrite" --file kwinrc --group Effect-blurplus --key RefractionEdgeSize 2
          "$kwrite" --file kwinrc --group Effect-blurplus --key RefractionNormalPow 6
          "$kwrite" --file kwinrc --group Effect-blurplus --key RefractionBevelIntensity 14
          "$kwrite" --file kwinrc --group Effect-blurplus --key RefractionOffsetStrength 11
          "$kwrite" --file kwinrc --group Effect-blurplus --key RefractionRGBFringing 2.5
          "$kwrite" --file kwinrc --group Effect-blurplus --key BodyRefraction --type bool true
          "$kwrite" --file kwinrc --group Effect-blurplus --key BodyRefractionReach 20
          "$kwrite" --file kwinrc --group Effect-blurplus --key BodyRefractionStrength 18
          "$kwrite" --file kwinrc --group Effect-blurplus --key RefractionExcludeDocks --type bool false
          "$kwrite" --file kwinrc --group Effect-blurplus --key RefractionExcludeWidgets --type bool true
          "$kwrite" --file kwinrc --group Effect-blurplus --key RefractionExcludeWindows --type bool true
          "$kwrite" --file kwinrc --group Effect-blurplus --key RefractionExcludeMenus --type bool true
          "$kwrite" --file kwinrc --group Effect-blurplus --key RefractionExcludeTooltips --type bool true
          "$kwrite" --file kwinrc --group Effect-blurplus --key RefractionExcludeOSD --type bool true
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

        # Clipboard history (Vicinae on Meta+V), launcher (Vicinae on Meta+R), emoji picker.
        "$kwrite" --file kglobalshortcutsrc --group plasmashell --key "show-on-mouse-pos" "none,Meta+V,Show Clipboard Items at Mouse Position"
        "$kwrite" --file kglobalshortcutsrc --group services --group org.kde.krunner.desktop --key _launch --delete || true
        "$kwrite" --file kglobalshortcutsrc --group services --group org.kde.spectacle.desktop --key RecordRegion "Meta+Shift+R"
        "$kwrite" --file kglobalshortcutsrc --group services --group vicinae.desktop --key toggle "Meta+R"
        "$kwrite" --file kglobalshortcutsrc --group services --group vicinae.desktop --key clipboard "Meta+V"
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
