{
  delib,
  lib,
  pkgs,
  ...
}: let
  theme = pkgs.callPackage ../../../pkgs/mactahoe-gtk-theme/package.nix {};
  name = "MacTahoe-Mocha";
  themeDir = "${theme}/share/themes/${name}";
in
  delib.module {
    name = "navis";

    home.ifEnabled = {
      # Keep the user theme directory in sync with the GTK 4 stylesheet.
      xdg.dataFile."themes/${name}" = {
        source = themeDir;
        force = true;
      };
      # KWin's ShapeCorners clips the outer frame. Keep the soft shadows and
      # resize margins, but omit MacTahoe's hard outlines around that frame.
      gtk.gtk3 = {
        theme = {
          inherit name;
          package = null;
        };
        extraCss = lib.mkAfter ''
          window.csd:not(.popup),
          window.csd:not(.popup) decoration,
          window.csd:not(.popup) headerbar,
          window.csd:not(.popup) .titlebar {
            border-radius: 0;
          }
          window.csd:not(.popup):not(.maximized):not(.fullscreen) decoration {
            box-shadow: 0 3px 3px rgba(0,0,0,0.20), 0 8px 8px rgba(0,0,0,0.20), 0 16px 16px rgba(0,0,0,0.20);
          }
          window.csd:not(.popup):not(.maximized):not(.fullscreen) decoration:backdrop {
            box-shadow: 0 3px 3px rgba(0,0,0,0.12), 0 8px 8px rgba(0,0,0,0.12), 0 16px 16px transparent;
          }
        '';
      };

      # libadwaita loads user CSS separately from the GTK 3 theme. Keep the
      # shared Mocha colour definitions after the import so they take priority.
      gtk.gtk4.extraCss = lib.mkBefore ''
        @import url("file://${themeDir}/gtk-4.0/gtk.css");

        window.csd {
          border-radius: 0;
          outline: none;
        }
        window.csd:not(.maximized):not(.fullscreen) {
          box-shadow: 0 3px 6px rgba(0,0,0,0.15), 0 7px 24px rgba(0,0,0,0.12), 0 12px 32px rgba(0,0,0,0.08);
        }
        window.csd:not(.maximized):not(.fullscreen):backdrop {
          box-shadow: 0 3px 6px rgba(0,0,0,0.10), 0 7px 24px rgba(0,0,0,0.06), 0 12px 32px transparent;
        }

        /* Follow the 12px KWin corner inside MacTahoe's 6px sidebar inset. */
        window.csd .sidebar-pane:not(.end) {
          border-radius: 6px;
        }

        /* The sidebar lets the window tint through. Keep files on the solid view colour. */
        window.nautilus-window.background:not(:backdrop) {
          background-color: alpha(mix(@window_bg_color, @headerbar_bg_color, 0.55), 0.90);
        }
      '';
    };
  }
