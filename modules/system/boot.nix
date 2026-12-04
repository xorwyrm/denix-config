{
  delib,
  pkgs,
  lib,
  ...
}:
delib.module {
  name = "system.boot";

  options.system.boot = with delib; {
    enable = boolOption false;

    enableIntelGraphics =
      description
      (boolOption false)
      "Enable the Intel graphics driver instead of blacklisting i915";

    cpuVendor =
      description
      (enumOption ["intel" "amd"] "intel")
      "CPU vendor, for the matching KVM module and IOMMU kernel parameters";

    enableIommu =
      description
      (boolOption false)
      "Enable the IOMMU for device passthrough";

    iommuPassthrough =
      description
      (boolOption true)
      "Set iommu=pt when IOMMU parameters are emitted (must be false for EAC Linux v2)";

    disableFirmwareFramebuffer =
      description
      (boolOption false)
      "Prevent the firmware framebuffer from reserving GPU memory needed for passthrough";
  };

  nixos.ifEnabled = {myconfig, ...}: let
    enableIntelGraphics = myconfig.system.boot.enableIntelGraphics;
    isAmd = myconfig.system.boot.cpuVendor == "amd";
    enableIommu = myconfig.system.boot.enableIommu;
    iommuPassthrough = myconfig.system.boot.iommuPassthrough;
    disableFirmwareFramebuffer = myconfig.system.boot.disableFirmwareFramebuffer;

    # v4l2loopback's kbuild `modules_install` leaves depmod's index files in
    # $out/lib/modules/<release>, and those collide with the kernel's own
    # copies when boot.extraModulePackages (from obs-studio's virtual camera)
    # is merged into the module tree. aggregateModules reruns depmod over the
    # merged tree, so the per-package indexes are only in the way.
    kernelPackages = pkgs.linuxPackages_zen.extend (_: kprev: {
      v4l2loopback = kprev.v4l2loopback.overrideAttrs (old: {
        postInstall =
          (old.postInstall or "")
          + ''
            rm -f "$out"/lib/modules/*/modules.*
          '';
      });
    });
  in {
    boot = {
      kernelPackages = lib.mkIf myconfig.host.isDesktop kernelPackages;
      tmp.useTmpfs = true;

      kernel.sysctl = lib.mkIf myconfig.host.isDesktop {
        "kernel.perf_event_paranoid" = 1;
        "kernel.kptr_restrict" = 0;
      };

      blacklistedKernelModules =
        lib.optionals myconfig.host.isDesktop ["nouveau"]
        ++ lib.optional (myconfig.host.isDesktop && !enableIntelGraphics) "i915";

      kernelModules = lib.optionals myconfig.host.isDesktop [
        (
          if isAmd
          then "kvm-amd"
          else "kvm-intel"
        )
        "ntsync"
      ];

      supportedFilesystems =
        ["ntfs"]
        ++ lib.optionals myconfig.host.isDesktop [
          "btrfs"
          "ntfs3"
        ];

      extraModprobeConfig = lib.mkIf myconfig.host.isDesktop (
        "options nvidia "
        + lib.concatStringsSep " " [
          "NVreg_EnablePCIeGen3=1"
          "NVreg_RegistryDwords=RMUseSwI2c=0x01;RMI2cSpeed=100"
          "NVreg_UsePageAttributeTable=1"
        ]
      );

      kernelParams =
        # The AMD IOMMU is on by default; Intel's needs intel_iommu=on.
        lib.optionals (myconfig.host.isDesktop || enableIommu) (
          lib.optional (!isAmd) "intel_iommu=on"
          ++ lib.optional iommuPassthrough "iommu=pt"
        )
        ++ lib.optionals myconfig.host.isDesktop (
          [
            "kvm.ignore_msrs=1"
            "modprobe.blacklist=nouveau${lib.optionalString (!enableIntelGraphics) ",i915"}"
            "nvidia_drm.fbdev=1"
          ]
          # nvidia_drm.vblank=1 tanks KWin Wayland to ~10-15 FPS once apps open
          # on NVIDIA 620.x; only emit it when running Hyprland.
          ++ lib.optional myconfig.home.hyprland.enable "nvidia_drm.vblank=1"
        )
        ++ lib.optional disableFirmwareFramebuffer "initcall_blacklist=sysfb_init";

      loader.efi.canTouchEfiVariables = true;
    };
  };
}
