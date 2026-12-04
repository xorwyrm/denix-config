{
  delib,
  lib,
  pkgs,
  ...
}: let
  isDarwin = pkgs.stdenv.hostPlatform.isDarwin;
in
  delib.module {
    name = "home.ghostty";

    options.home.ghostty = with delib; {
      enable = boolOption false;
    };

    home.ifEnabled = {myconfig, ...}: let
      isPlasma = myconfig.home.plasma.enable;
    in {
      programs.ghostty = {
        enable = true;

        # nixpkgs' Ghostty package is Linux-only. On macOS, nix-darwin installs
        # the official Homebrew cask while Home Manager still owns this config.
        package =
          if isDarwin
          then null
          else pkgs.ghostty;

        settings =
          {
            theme = lib.mkDefault "Catppuccin Mocha";
            font-family =
              ["OpenMono Kinky"]
              ++ lib.optionals (!isDarwin) [
                "Symbols Nerd Font Mono"
                "Twitter Color Emoji"
              ];
            font-size =
              if isDarwin
              then 14
              else 10.5;

            cursor-style = "bar";
            cursor-style-blink = true;

            background-opacity =
              if isDarwin || isPlasma
              then 0.85
              else 0.8;
            background-blur =
              if isDarwin
              then 32
              else if isPlasma
              then true
              else false;

            scrollbar = "never";
            window-width = 115;
            window-height = 36;
            window-padding-x = 0;
            window-padding-y = 0;
            window-padding-balance = false;
            confirm-close-surface = false;
            copy-on-select = false;
            resize-overlay = "never";
          }
          // lib.optionalAttrs isDarwin {
            # Keep the native resizable frame without a titlebar.
            macos-titlebar-style = "hidden";
            window-decoration = "auto";
          }
          // lib.optionalAttrs (!isDarwin) {
            font-style = "Medium";
            font-style-italic = "Medium Italic";
            freetype-load-flags = "no-hinting";
            # Avoid io_uring's idle event waits showing up as bogus Linux I/O PSI pressure.
            async-backend = "epoll";
            window-decoration =
              if isPlasma
              then "client"
              else "none";
          }
          // lib.optionalAttrs isPlasma {
            window-theme = "ghostty";
            gtk-toolbar-style = "flat";
            gtk-titlebar-style = "native";
            window-show-tab-bar = "auto";
          };
      };
    };
  }
