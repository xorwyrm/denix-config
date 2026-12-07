{
  delib,
  lib,
  ...
}:
delib.module {
  name = "system.services";

  options.system.services = with delib; {
    enable = boolOption false;
  };

  nixos.ifEnabled = {myconfig, ...}: {
    services = {
      flatpak.enable = lib.mkDefault myconfig.host.isDesktop;
      geoclue2.enable = myconfig.host.isDesktop;
      getty.autologinUser = lib.mkIf (myconfig.host.isDesktop && !myconfig.home.plasma.enable) myconfig.constants.username;
      gnome.gnome-keyring.enable = myconfig.host.isDesktop && !myconfig.home.plasma.enable;
      mullvad-vpn.enable = false;
      udisks2.enable = true;
      xserver.enable = lib.mkDefault myconfig.host.isDesktop;

      # Cap persistent journals so chatty services don't chew through SSD writes
      # and fill up to systemd's 10%-of-filesystem default (~4 GiB).
      journald.settings.Journal.SystemMaxUse = "500M";

      libinput = lib.mkIf myconfig.host.isDesktop {
        enable = true;
        touchpad.naturalScrolling = true;
      };

      openssh = {
        enable = true;

        hostKeys = [
          {
            path = "/etc/ssh/ssh_host_mldsa44_ed25519_key";
            type = "mldsa44-ed25519";
          }
          {
            path = "/etc/ssh/ssh_host_ed25519_key";
            type = "ed25519";
          }
        ];

        settings = {
          PasswordAuthentication = false;
          PermitRootLogin = "no";
          KbdInteractiveAuthentication = false;
          KexAlgorithms = [
            "mlkem768x25519-sha256"
            "sntrup761x25519-sha512"
            "sntrup761x25519-sha512@openssh.com"
          ];
          Ciphers = [
            "chacha20-poly1305@openssh.com"
            "aes256-gcm@openssh.com"
          ];
          Macs = [
            "hmac-sha2-512-etm@openssh.com"
            "hmac-sha2-256-etm@openssh.com"
          ];
          HostKeyAlgorithms = "ssh-mldsa44-ed25519-cert,ssh-mldsa44-ed25519,ssh-ed25519-cert-v01@openssh.com,ssh-ed25519";
          PubkeyAcceptedAlgorithms = "ssh-mldsa44-ed25519-cert,ssh-mldsa44-ed25519,ssh-ed25519-cert-v01@openssh.com,ssh-ed25519,ecdsa-sha2-nistp256-cert-v01@openssh.com,ecdsa-sha2-nistp256,sk-ssh-ed25519@openssh.com,sk-ecdsa-sha2-nistp256@openssh.com";
        };
      };

      pipewire = {
        enable = true;
        pulse.enable = true;

        alsa = {
          enable = true;
          support32Bit = true;
        };
      };
    };

    systemd = {
      tpm2.enable = myconfig.host.isDesktop;
      network.wait-online.enable = false;

      # The 64-bit defaults allow systemd-coredump to process and store up to
      # 32 GiB per crash. Electron's huge mapped address space can hit that
      # ceiling and saturate memory and storage I/O even when the compressed
      # dump is small.
      coredump.settings.Coredump = {
        Storage = "external";
        Compress = true;
        ProcessSizeMax = "512M";
        ExternalSizeMax = "512M";
        MaxUse = "1G";
        KeepFree = "10G";
      };
    };
  };
}
