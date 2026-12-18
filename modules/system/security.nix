{
  delib,
  lib,
  ...
}:
delib.module {
  name = "system.security";

  options.system.security = with delib; {
    enable = boolOption false;
  };

  nixos.ifEnabled = {myconfig, ...}: {
    security = {
      rtkit.enable = true;

      pam = {
        services.login.enableGnomeKeyring = !myconfig.home.plasma.enable;

        loginLimits = [
          {
            domain = "*";
            item = "nofile";
            type = "-";
            value = "524288";
          }
          {
            domain = "*";
            item = "memlock";
            type = "-";
            value = "32768";
          }
        ];
      };

      sudo-rs = {
        enable = true;
        wheelNeedsPassword = false;
        execWheelOnly = true;
      };

      tpm2 = lib.mkIf myconfig.host.isDesktop {
        enable = true;
        pkcs11.enable = true;
        tctiEnvironment.enable = true;
      };
    };
  };
}
