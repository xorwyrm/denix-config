{
  delib,
  pkgs,
  lib,
  ...
}:
delib.module {
  name = "system.fonts";

  options.system.fonts = with delib; {
    enable = boolOption false;
  };

  nixos.ifEnabled = {myconfig, ...}:
    lib.mkIf myconfig.host.isDesktop {
      fonts = {
        fontconfig.defaultFonts = {
          emoji = ["Twitter Color Emoji"];
          sansSerif = ["Rubik"];
          serif = ["Brygada 1918"];
          monospace = ["OpenMono Kinky" "Symbols Nerd Font Mono"];
        };

        packages = with pkgs;
          [
            brygada-1918
            fairfax
            (fairfax-hd.overrideAttrs {dontInstallWebfonts = true;})
            local.openmono-kinky
            material-symbols
            overpass
            proggyfonts
            rubik

            # Vendored Twemoji 17.0.3 build (nixpkgs is on 17.0.2) to avoid
            # rebuilding the full emoji font on every nixpkgs update.
            (runCommandLocal "twitter-color-emoji-17.0.3" {} ''
              install -Dm444 ${../../files/fonts/TwitterColorEmoji.ttf} \
                "$out/share/fonts/truetype/TwitterColorEmoji.ttf"
            '')
          ]
          ++ (with nerd-fonts; [
            iosevka
            jetbrains-mono
            symbols-only
            ubuntu-mono
          ]);
      };
    };
}
