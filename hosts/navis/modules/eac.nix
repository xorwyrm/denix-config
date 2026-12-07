{
  config,
  delib,
  lib,
  pkgs,
  ...
}: let
  cachyosEac = pkgs.local.cachyos-eac;
  espMountPoint = config.boot.loader.efi.efiSysMountPoint;

  # Reuse nixpkgs' NVIDIA userspace (matching linux-cachyos-eac-nvidia-open's
  # driver version) while swapping only the kernel module output for CachyOS's
  # pre-signed open modules.
  eacNvidiaPackage =
    pkgs.linuxPackages_zen.nvidiaPackages.bleeding_edge
    // {
      open = cachyosEac.nvidiaOpen;
    };

  eacKernelPackages = (pkgs.linuxKernel.packagesFor cachyosEac.kernel).extend (_: prev: {
    nvidiaPackages =
      prev.nvidiaPackages
      // {
        bleeding_edge = eacNvidiaPackage;
      };
  });

  navisEacEnroll = pkgs.writeShellApplication {
    name = "navis-eac-enroll";

    runtimeInputs = [
      pkgs.coreutils
      pkgs.diffutils
      pkgs.gnugrep
      pkgs.sbctl
    ];

    text = ''
      set -euo pipefail

      confirm=0
      while (($#)); do
        case "$1" in
          --confirm)
            confirm=1
            shift
            ;;
          *)
            echo "usage: sudo navis-eac-enroll [--confirm]" >&2
            exit 2
            ;;
        esac
      done

      if [[ "$(id -u)" -ne 0 ]]; then
        echo "navis-eac-enroll: must be run as root" >&2
        exit 1
      fi

      sbctl_out="$(sbctl status)"
      if ! grep -q 'Secure Boot:.*Enabled' <<<"$sbctl_out"; then
        echo "navis-eac-enroll: Secure Boot is not enabled" >&2
        exit 1
      fi
      if ! grep -q 'Setup Mode:.*Disabled' <<<"$sbctl_out"; then
        echo "navis-eac-enroll: firmware is in Setup Mode" >&2
        exit 1
      fi

      tmp="$(mktemp -d)"
      trap 'rm -rf "$tmp"' EXIT

      sbctl --disable-landlock --quiet export-enrolled-keys --dir "$tmp/keys" >/dev/null
      for der in "$tmp"/keys/DB/*.der; do
        [[ -f "$der" ]] || continue
        if cmp -s "$der" ${lib.escapeShellArg (toString cachyosEac.caDer)}; then
          echo "navis-eac-enroll: CachyOS EAC CA is already enrolled in UEFI db"
          exit 0
        fi
      done

      if (( !confirm )); then
        cat <<'WARN'
      WARNING: Appending CachyOS EAC CA to the UEFI Secure Boot database (db)
      changes TPM PCR 7 measurements. Make sure you have your LUKS recovery
      passphrase for /dev/mapper/enc (and Windows BitLocker recovery key, if
      enabled) before continuing.
      WARN
        if [[ -t 0 ]]; then
          read -r -p "Continue and append CachyOS EAC CA to UEFI db? [y/N] " reply
          [[ "$reply" =~ ^[Yy]$ ]] || exit 1
        else
          echo "navis-eac-enroll: pass --confirm in non-interactive mode" >&2
          exit 1
        fi
      fi

      install -d -m0755 /var/lib/sbctl/keys/custom/db
      install -m0644 \
        ${lib.escapeShellArg (toString cachyosEac.caDer)} \
        /var/lib/sbctl/keys/custom/db/cachyos-eac-ca.der

      sbctl enroll-keys --append --partial db --custom --ignore-immutable
      echo "navis-eac-enroll: CachyOS EAC CA enrolled into UEFI db"
      echo "Next: sudo /run/current-system/bin/switch-to-configuration boot"
    '';
  };

  navisEacStatus = pkgs.writeShellApplication {
    name = "navis-eac-status";

    runtimeInputs = [
      pkgs.coreutils
      pkgs.diffutils
      pkgs.efibootmgr
      pkgs.gawk
      pkgs.gnugrep
      pkgs.gnused
      pkgs.gzip
      pkgs.openssl
      pkgs.sbctl
      pkgs.sbsigntool
      pkgs.tpm2-tools
    ];

    text = ''
      set -uo pipefail

      esp=${lib.escapeShellArg espMountPoint}
      eac_ca=${lib.escapeShellArg (toString cachyosEac.caCert)}
      eac_ca_der=${lib.escapeShellArg (toString cachyosEac.caDer)}
      eac_ca_name="CachyOS EAC CA"

      if [[ "$(id -u)" -ne 0 ]]; then
        echo "navis-eac-status: must be run as root" >&2
        exit 1
      fi

      failed=0
      warned=0

      ok() { echo "[ OK ] $*"; }
      fail() { echo "[FAIL] $*"; failed=$((failed + 1)); }
      warn() { echo "[WARN] $*"; warned=$((warned + 1)); }
      hint() { echo "       $*"; }

      cn() {
        openssl x509 -inform DER -noout -subject -nameopt multiline 2>/dev/null \
          | sed -n 's/^ *commonName *= //p'
      }

      tmp="$(mktemp -d)"
      trap 'rm -rf "$tmp"' EXIT

      sbctl_out="$(sbctl status)"
      if grep -q 'Secure Boot:.*Enabled' <<<"$sbctl_out"; then
        ok "Secure Boot is enabled"
      else
        fail "Secure Boot is disabled"
      fi

      if grep -q 'Setup Mode:.*Disabled' <<<"$sbctl_out"; then
        ok "Setup Mode is disabled"
      else
        fail "Firmware is in Setup Mode"
      fi

      if [[ "$(cat /sys/class/tpm/tpm0/tpm_version_major 2>/dev/null)" == "2" ]]; then
        ok "TPM 2.0 found"
        if [[ -d /sys/class/tpm/tpm0/pcr-sha256 ]]; then
          ok "SHA-256 PCR bank is active"
        else
          fail "SHA-256 PCR bank is not active"
        fi
      else
        fail "No TPM 2.0 found"
      fi

      db_enrolled=0
      sbctl --disable-landlock --quiet export-enrolled-keys --dir "$tmp/keys" >/dev/null
      for der in "$tmp"/keys/DB/*.der; do
        [[ -f "$der" ]] || continue
        if cmp -s "$der" "$eac_ca_der"; then
          db_enrolled=1
          break
        fi
      done
      if ((db_enrolled)); then
        ok "$eac_ca_name is enrolled in UEFI db"
      else
        fail "$eac_ca_name is not enrolled in UEFI db"
        hint "Run: sudo navis-eac-enroll && sudo /run/current-system/bin/switch-to-configuration boot"
      fi

      check_cachyos_sig() {
        local file="$1"
        local sigs
        if [[ ! -f "$file" ]]; then
          fail "$file is missing"
          return
        fi
        sigs="$(sbverify --list "$file" 2>/dev/null | grep -c '^signature' || true)"
        if sbverify --cert "$eac_ca" "$file" >/dev/null 2>&1; then
          if [[ "$sigs" -eq 1 ]]; then
            ok "$file is signed only by CachyOS"
          else
            fail "$file has $sigs signatures (expected 1)"
          fi
        else
          fail "$file is not signed by $eac_ca_name"
        fi
      }

      if [[ -f "$esp/EFI/ubuntu/shimx64.efi" ]] \
        && sbverify --list "$esp/EFI/ubuntu/shimx64.efi" 2>/dev/null | grep -q 'Microsoft Corporation UEFI CA 2011'; then
        ok "$esp/EFI/ubuntu/shimx64.efi is signed by Microsoft Corporation UEFI CA 2011"
      else
        fail "$esp/EFI/ubuntu/shimx64.efi is missing or not signed by Microsoft Corporation UEFI CA 2011"
      fi

      if [[ -f "$esp/EFI/ubuntu/grubx64.efi" ]] \
        && sbverify --list "$esp/EFI/ubuntu/grubx64.efi" 2>/dev/null | grep -q 'Canonical Ltd\. Secure Boot Signing'; then
        ok "$esp/EFI/ubuntu/grubx64.efi is signed by Canonical Ltd. Secure Boot Signing"
      else
        fail "$esp/EFI/ubuntu/grubx64.efi is missing or not signed by Canonical Ltd. Secure Boot Signing"
      fi

      found_kernels=0
      for kernel in "$esp"/EFI/nixos/*-vmlinuz; do
        [[ -f "$kernel" ]] || continue
        [[ "$kernel" == *-trike-vmlinuz ]] && continue
        check_cachyos_sig "$kernel"
        found_kernels=1
      done
      if (( !found_kernels )); then
        fail "No kernels found under $esp/EFI/nixos/*-vmlinuz"
      fi

      if efibootmgr -v | grep -qiF '\efi\ubuntu\shimx64.efi'; then
        ok "UEFI firmware boot entry for NixOS (signed GRUB via shim) exists"
      else
        fail "UEFI firmware boot entry for NixOS (signed GRUB via shim) is missing"
      fi

      if [[ "$(uname -r)" != *-cachyos-eac ]]; then
        echo
        if ((failed > 0)); then
          echo "$failed check(s) failed."
          exit 1
        fi
        echo "Boot files are ready. Reboot into NixOS and re-run 'sudo navis-eac-status' to verify runtime checks."
        exit 0
      fi

      on_cmdline() {
        [[ "$(tr ' ' '\n' </proc/cmdline | grep "^''${1%%=*}=" | tail -n1)" == "$1" ]]
      }

      for opt in \
        "lockdown=integrity" \
        "lsm=landlock,lockdown,yama,integrity,bpf" \
        "intel_iommu=on" \
        "iommu.passthrough=0" \
        "module.sig_enforce=1" \
        "sysctl.kernel.kexec_load_disabled=1"; do
        if on_cmdline "$opt"; then
          ok "cmdline: $opt"
        else
          fail "cmdline missing: $opt"
        fi
      done

      if grep -qw 'iommu=pt' /proc/cmdline; then
        fail "cmdline still contains iommu=pt"
      else
        ok "cmdline does not contain iommu=pt"
      fi

      if grep -q '\[integrity\]' /sys/kernel/security/lockdown 2>/dev/null; then
        ok "Lockdown is in integrity mode"
      else
        fail "Lockdown is not in integrity mode"
      fi

      if grep -q 'bpf' /sys/kernel/security/lsm 2>/dev/null; then
        ok "BPF LSM is active"
      else
        fail "BPF LSM is not active"
      fi

      if [[ "$(cat /sys/module/module/parameters/sig_enforce 2>/dev/null)" == "Y" ]]; then
        ok "Module signatures are enforced"
      else
        fail "Module signatures are not enforced"
      fi

      if [[ "$(cat /proc/sys/kernel/kexec_load_disabled 2>/dev/null)" == "1" ]]; then
        ok "kexec is disabled"
      else
        fail "kexec is not disabled"
      fi

      if [[ -r /sys/kernel/btf/vmlinux ]]; then
        ok "BTF is available (/sys/kernel/btf/vmlinux)"
      else
        fail "BTF is not available (/sys/kernel/btf/vmlinux)"
      fi

      if [[ -r /proc/config.gz ]]; then
        if zcat /proc/config.gz 2>/dev/null | grep -qx 'CONFIG_ACPI_TABLE_UPGRADE=y'; then
          fail "Kernel has CONFIG_ACPI_TABLE_UPGRADE=y"
        else
          ok "Kernel does not allow ACPI table upgrades from initramfs"
        fi
      fi

      if ! ls /sys/kernel/iommu_groups/*/type >/dev/null 2>&1; then
        fail "IOMMU is disabled (check AMD-Vi / IOMMU in BIOS)"
      elif ! grep -qx -e DMA -e DMA-FQ /sys/kernel/iommu_groups/*/type; then
        fail "IOMMU is in passthrough mode"
      else
        iommu_other=0
        for group in /sys/kernel/iommu_groups/*; do
          [[ "$(cat "$group/type")" == "identity" ]] || continue
          gpu=""
          devs=""
          for dev in "$group"/devices/*; do
            if [[ "$(cat "$dev/vendor" 2>/dev/null)" == "0x1002" ]] \
              && [[ "$(cat "$dev/class" 2>/dev/null)" == 0x03* ]]; then
              gpu="''${dev##*/}"
            fi
            devs+=" ''${dev##*/}"
          done
          if [[ -n "$gpu" ]]; then
            warn "IOMMU is bypassed by AMD GPU $gpu (kernel default for AMD GPUs)"
          else
            fail "IOMMU is bypassed by ''${devs# }"
            iommu_other=1
          fi
        done
        if (( !iommu_other )); then
          ok "IOMMU is enabled (DMA translation active)"
        fi
      fi

      tpm2_eventlog /sys/kernel/security/tpm0/binary_bios_measurements >"$tmp/eventlog" 2>/dev/null || true
      if [[ ! -s "$tmp/eventlog" ]]; then
        fail "Could not read TPM event log"
      else
        verified=0
        others=()
        while IFS=$'\t' read -r uname data; do
          [[ "$uname" == "SbatLevel" ]] && continue
          [[ "''${#data}" -gt 32 ]] || continue
          echo "''${data:32}" | tr a-f A-F | basenc --base16 -d >"$tmp/authority.der" 2>/dev/null || continue
          if cmp -s "$tmp/authority.der" "$eac_ca_der"; then
            verified=1
            continue
          fi
          name="$(cn <"$tmp/authority.der" || true)"
          [[ -n "$name" ]] || name="unnamed certificate/hash"
          others+=("$name")
        done < <(
          awk '
            /EventNum:/ { f=0; u="" }
            /EV_EFI_VARIABLE_AUTHORITY/ { f=1 }
            f && /UnicodeName:/ { u=$2 }
            f && /VariableData:/ { gsub(/"/, "", $2); print u "\t" $2; f=0 }
          ' "$tmp/eventlog"
        )

        if ((verified)); then
          ok "PCR 7 boot chain verified by $eac_ca_name"
        else
          fail "PCR 7 boot chain was NOT verified by $eac_ca_name"
        fi
        for name in "''${others[@]}"; do
          if [[ "$name" == Microsoft* || "$name" == "Canonical Ltd. Master Certificate Authority" ]]; then
            ok "PCR 7 boot chain authority: $name"
          else
            warn "PCR 7 also verified by: $name"
          fi
        done
      fi

      echo
      if ((failed > 0)); then
        echo "$failed check(s) failed."
        exit 1
      elif ((warned > 0)); then
        echo "No checks failed ($warned warning(s))."
      else
        echo "All checks passed. This boot meets Easy Anti-Cheat Linux v2 requirements."
      fi
    '';
  };
in
  delib.module {
    name = "navis";

    nixos.ifEnabled = {
      assertions = [
        {
          assertion = eacNvidiaPackage.version == cachyosEac.nvidiaVersion;
          message = "navis NVIDIA userspace (${eacNvidiaPackage.version}) must match linux-cachyos-eac-nvidia-open (${cachyosEac.nvidiaVersion})";
        }
      ];

      environment.systemPackages = [
        pkgs.local.epic-games-launcher
        navisEacEnroll
        navisEacStatus
      ];

      security.lsm = lib.mkForce [
        "landlock"
        "lockdown"
        "yama"
        "integrity"
        "bpf"
      ];

      boot = {
        kernelPackages = lib.mkForce eacKernelPackages;

        kernelParams = [
          "lockdown=integrity"
          # EAC Linux v2 checks /proc/cmdline for intel_iommu=on even on AMD
          # CPUs (harmlessly ignored by the kernel on AMD).
          "intel_iommu=on"
          "iommu.passthrough=0"
          "module.sig_enforce=1"
          "sysctl.kernel.kexec_load_disabled=1"
        ];
      };

      # Reload and start the self-updating EAC EOS socket unit after
      # impermanence mounts /usr/lib/systemd/system during local-fs.target.
      systemd.services.easyanticheat-eos-boot-activate = {
        description = "Load persisted Easy Anti-Cheat EOS systemd units";
        after = ["local-fs.target"];
        wantedBy = ["multi-user.target"];
        unitConfig.ConditionPathExists = "/usr/lib/systemd/system/easyanticheat_eos.socket";
        serviceConfig.Type = "oneshot";
        script = ''
          ${pkgs.systemd}/bin/systemctl daemon-reload
          ${pkgs.systemd}/bin/systemctl start --no-block easyanticheat_eos.socket
        '';
      };

      # Out-of-tree unsigned v4l2loopback cannot load under module.sig_enforce=1.
      programs.obs-studio.enableVirtualCamera = lib.mkForce false;
    };
  }
