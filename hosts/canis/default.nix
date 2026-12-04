{
  delib,
  pkgs,
  ...
}:
delib.host {
  name = "canis";

  system = "aarch64-darwin";
  type = "laptop";

  darwin = {
    homebrew = {
      enable = true;
      casks = ["ghostty"];
    };
    # macOS-specific settings
    ids.gids.nixbld = 30000;

    # Fonts
    fonts.packages = with pkgs; ([
        font-awesome
        inter
        local.openmono-kinky
      ]
      ++ (with iosevka-comfy; [
        comfy
        comfy-duo
        comfy-fixed
        comfy-motion
        comfy-motion-duo
        comfy-motion-fixed
        comfy-wide
        comfy-wide-duo
        comfy-wide-fixed
        comfy-wide-motion
        comfy-wide-motion-duo
        comfy-wide-motion-fixed
      ]));

    # Networking
    networking = {
      computerName = "MacBook Air";
      hostName = "canis";
    };

    # System defaults
    system = {
      keyboard.enableKeyMapping = true;
      stateVersion = 5;
      primaryUser = "marshall";

      defaults = {
        NSGlobalDomain = {
          KeyRepeat = 1;
          NSAutomaticCapitalizationEnabled = false;
          NSAutomaticSpellingCorrectionEnabled = false;
        };
      };
    };

    # Touch ID for sudo
    security.pam.services.sudo_local.touchIdAuth = true;
  };

  myconfig = {
    # System modules
    system = {
      nix.enable = true;
      programs.enable = true;
    };

    # Home modules
    home = {
      shell.enable = true;
      fish.enable = true;
      packages.enable = true;
      ghostty.enable = true;
    };

    # Programs
    programs = {
      bun.enable = true;
      git = {
        enable = true;
        credentialHelper = "osxkeychain";
        signingKey = "54EAB4F200CE30C2";
      };
      draconisplusplus.enable = true;
    };
  };
}
