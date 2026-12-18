{
  config,
  delib,
  ...
}:
delib.module {
  name = "navis";

  nixos.ifEnabled = {
    environment.persistence."/persist" = {
      hideMounts = true;

      files = ["/etc/machine-id"];

      directories = [
        "/etc/ssh"
        "/etc/NetworkManager"
        "/root/.ssh"
        "/var/lib/bluetooth"
        "/var/lib/iwd"
        "/var/lib/NetworkManager"
        "/var/lib/nixos"
        "/var/lib/sbctl"
        "/var/lib/sddm"
        "/var/lib/systemd/coredump"
        "/var/lib/systemd/bert"
        "/var/lib/systemd/kdump"
        "/var/lib/systemd/pstore"
        "/var/lib/systemd/rfkill"
        "/var/lib/systemd/timers"
        "/var/lib/navis-diagnostics"
        "/var/lib/rasdaemon"
        "/var/lib/decky-loader"
        "/var/lib/tailscale"
        # Android images, the container config and its data; the vendor image
        # waydroid-nvidia-setup gated and its backup of the official one.
        "/var/lib/waydroid"
        "/var/lib/waydroid-nvidia"
        # Self-updating Easy Anti-Cheat Linux v2 service binary, systemd
        # socket/service units, and authorized-user state.
        "/usr/local/bin"
        "/usr/lib/systemd/system"
        "/var/lib/easyanticheat_eos"
      ];
    };

    # rfkill restores radio state before local-fs.target.
    systemd.services.systemd-rfkill.unitConfig.RequiresMountsFor = "/var/lib/systemd/rfkill";

    fileSystems = {
      "/" = {
        device = "/dev/disk/by-uuid/d375c3a3-63a3-47f8-8b77-58fabbb8f67b";
        fsType = "btrfs";
        options = ["subvol=root"];
      };

      "/home" = {
        device = "/dev/disk/by-uuid/d375c3a3-63a3-47f8-8b77-58fabbb8f67b";
        fsType = "btrfs";
        options = [
          "subvol=home"
          "compress=zstd"
        ];
      };

      "/nix" = {
        device = "/dev/disk/by-uuid/d375c3a3-63a3-47f8-8b77-58fabbb8f67b";
        fsType = "btrfs";
        options = [
          "subvol=nix"
          "compress=zstd"
          "noatime"
        ];
      };

      "/persist" = {
        device = "/dev/disk/by-uuid/d375c3a3-63a3-47f8-8b77-58fabbb8f67b";
        neededForBoot = true;
        fsType = "btrfs";
        options = [
          "subvol=persist"
          "compress=zstd"
        ];
      };

      "/var/log" = {
        device = "/dev/disk/by-uuid/d375c3a3-63a3-47f8-8b77-58fabbb8f67b";
        fsType = "btrfs";
        options = [
          "subvol=log"
          "compress=zstd"
          "noatime"
        ];
        neededForBoot = true;
      };

      "/boot" = {
        device = "/dev/disk/by-uuid/12CE-A600";
        fsType = "vfat";
        options = [
          "fmask=0022"
          "dmask=0022"
        ];
      };

      "/mnt/Windows" = {
        device = "/dev/disk/by-uuid/607C16507C162178";
        fsType = "ntfs3";
        noCheck = true;
        # Deliberately omit `force` so ntfs3 refuses a dirty/hibernated volume.
        # `noauto` + `x-systemd.automount` keeps both boot and `nh os switch`
        # succeeding cleanly when the volume is dirty, while still mounting on
        # first access once it's clean.
        options = [
          "rw"
          "uid=1000"
          "gid=100"
          "umask=007"
          "noauto"
          "nofail"
          "x-systemd.automount"
          "x-systemd.device-timeout=5s"
        ];
      };

      "/mnt/Music" = {
        device = "//192.168.1.82/music";
        fsType = "cifs";
        options = [
          "noauto,x-systemd.automount,x-systemd.idle-timeout=5m,x-systemd.device-timeout=5s,x-systemd.mount-timeout=5s,vers=3.1.1,seal,uid=1000,gid=100,credentials=${config.sops.secrets.cifs.path}"
        ];
      };
    };

    # Prefer ntfs3 over the kernel's `ntfs` (ntfsplus) driver, which hits
    # `ntfs_attr_value_is_valid()` errors on large fragmented files with
    # external 0x80 ($DATA) MFT attributes.
    environment.etc."udisks2/mount_options.conf".text = ''
      [defaults]
      ntfs_drivers=ntfs3,ntfs
    '';

    services.btrfs.autoScrub = {
      enable = true;
      fileSystems = ["/dev/mapper/enc"];
      limit = "500M";
    };
  };
}
