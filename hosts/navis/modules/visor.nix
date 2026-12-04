{
  config,
  delib,
  lib,
  pkgs,
  ...
}: let
  espMountPoint = config.boot.loader.efi.efiSysMountPoint;
  expectedEspDevice = config.fileSystems.${espMountPoint}.device;
  visorBootManager = pkgs.local.visor-bootmanager;
  cachyosEac = pkgs.local.cachyos-eac;
  efiBootNext = pkgs.local.efi-bootnext;
  visorBackground = ../assets/visor/shiny-espeon.gif;
  sbctlDbKey = "/var/lib/sbctl/keys/db/db.key";
  sbctlDbCert = "/var/lib/sbctl/keys/db/db.pem";
  # 3 generations (~3x96 MiB initrds + 17 MiB shared kernel) leaves >200 MiB
  # free on the 549 MiB ESP for OpenCore, Visor, and atomic staging copies.
  configurationLimit = 3;
  # The desktop's Windows lives on the other NVMe (nvme0n1) with its own ESP;
  # Visor chainloads its bootmgfw.efi from that partition by PARTUUID.
  windowsEspPartUuid = "81155795-e3ba-45fe-bc06-c3ffa4e404a2";
  visorNixosIcon = pkgs.runCommand "visor-nixos-icon.png" {nativeBuildInputs = [pkgs.imagemagick];} ''
    magick \
      ${pkgs.nixos-icons}/share/icons/hicolor/128x128/apps/nix-snowflake.png \
      -depth 8 \
      PNG32:$out
  '';
  visorWindowsIcon = pkgs.runCommand "visor-windows-icon.png" {nativeBuildInputs = [pkgs.imagemagick];} ''
    magick \
      ${visorBootManager}/share/visor/icons/windows.png \
      -trim \
      +repage \
      -resize '112x112' \
      -channel RGB \
      -fill '#0078D4' \
      -colorize 100% \
      +channel \
      -background none \
      -gravity center \
      -extent 128x128 \
      -depth 8 \
      PNG32:$out
  '';

  # Visor ships no Apple icon: render Simple Icons' Apple logo (CC0) in the
  # menu's light text color, sized like the Windows icon.
  appleLogo = pkgs.fetchurl {
    url = "https://cdn.jsdelivr.net/npm/simple-icons@13.21.0/icons/apple.svg";
    hash = "sha256-KhUJ3M0l5tK8ehGo5SlBB34aSFVeGSzmOGmbnwg8Knw=";
  };
  visorMacosIcon = pkgs.runCommand "visor-macos-icon.png" {nativeBuildInputs = [pkgs.imagemagick pkgs.librsvg];} ''
    rsvg-convert --height 448 ${appleLogo} --output logo.png
    magick logo.png \
      -trim \
      +repage \
      -resize '112x112' \
      -channel RGB \
      -fill '#CDD6F4' \
      -colorize 100% \
      +channel \
      -background none \
      -gravity center \
      -extent 128x128 \
      -depth 8 \
      PNG32:$out
  '';

  visorConfigHeader = pkgs.writeText "navis-visor-boot.conf" ''
    timeout=10
    default=0
    quiet=0
    editor=0
    remember_last=0

    scan=quick
    hotplug=0
    scan_existing=0
    recovery_entries=0
    snapshots=0

    # The GOP starts in 1920x1080; switch to the monitor's native mode (it
    # keeps the current mode if the firmware doesn't offer this one).
    resolution=2560x1440
    title=none
    logo=none
    show_names=1
    center_info=0
    # NixOS, Windows and macOS on the first page; older generations after.
    entries_per_page=3
    box_radius=14
    mouse=1
    font=openmono
    log=1

    title_color=A6E3A1
    name_color=CDD6F4
    highlight_color=A6E3A1
    info_color=A6ADC8
    bg_color=1E1E2E
    blur=clear
    blur_title=1
    blur_color=313244
    animation=1
    anim_speed=8
    fade_speed=10

    icon_size=112
    icon_spacing=72
    underline_color=A6E3A1
    underline_thickness=6

    power_position=bottomright
    shutdown_color=F38BA8
    reboot_color=F9E2AF
    firmware_color=94E2D5
    power_icons=1
    shutdown_icon=\EFI\visor\icons\power_shutdown.png
    reboot_icon=\EFI\visor\icons\power_reboot.png
    firmware_icon=\EFI\visor\icons\power_bios.png

    background=\EFI\visor\backgrounds\shiny-espeon.gif
  '';

  visorSync = pkgs.writeShellApplication {
    name = "navis-visor-sync";

    runtimeInputs = [
      pkgs.coreutils
      pkgs.diffutils
      pkgs.efibootmgr
      pkgs.findutils
      pkgs.gnugrep
      pkgs.sbctl
      pkgs.sbsigntool
      pkgs.util-linux
    ];

    text = ''
      set -euo pipefail

      esp=${lib.escapeShellArg espMountPoint}
      profiles_dir=/nix/var/nix/profiles
      target_system=""
      sign=1
      config_limit=${toString configurationLimit}
      eac_ca=${lib.escapeShellArg (toString cachyosEac.caCert)}
      eac_ca_der=${lib.escapeShellArg (toString cachyosEac.caDer)}
      db_key=${lib.escapeShellArg sbctlDbKey}
      db_cert=${lib.escapeShellArg sbctlDbCert}

      while (($#)); do
        case "$1" in
          --esp)
            [[ $# -ge 2 ]] || {
              echo "navis-visor-sync: --esp requires a path" >&2
              exit 2
            }
            esp="$2"
            shift 2
            ;;
          --profiles-dir)
            [[ $# -ge 2 ]] || {
              echo "navis-visor-sync: --profiles-dir requires a path" >&2
              exit 2
            }
            profiles_dir="$2"
            shift 2
            ;;
          --system)
            [[ $# -ge 2 ]] || {
              echo "navis-visor-sync: --system requires a path" >&2
              exit 2
            }
            target_system="$2"
            shift 2
            ;;
          --unsigned-test)
            sign=0
            shift
            ;;
          *)
            echo "navis-visor-sync: unknown argument: $1" >&2
            exit 2
            ;;
        esac
      done

      if ((sign)); then
        expected_source="$(${pkgs.coreutils}/bin/readlink -f ${lib.escapeShellArg expectedEspDevice})"
        actual_source="$(${pkgs.coreutils}/bin/readlink -f "$(findmnt -n -o SOURCE --target "$esp")")"
        actual_fs="$(findmnt -n -o FSTYPE --target "$esp")"

        if [[ "$actual_source" != "$expected_source" || "$actual_fs" != vfat ]]; then
          echo "navis-visor-sync: refusing unexpected ESP at $esp ($actual_source, $actual_fs)" >&2
          exit 1
        fi
      elif [[ "$(${pkgs.coreutils}/bin/readlink -f "$esp")" == "$(${pkgs.coreutils}/bin/readlink -f ${lib.escapeShellArg espMountPoint})" ]]; then
        echo "navis-visor-sync: refusing an unsigned install to the real ESP" >&2
        exit 1
      fi

      work_tmp="$(mktemp -d)"
      cleanup() {
        rm -rf "$work_tmp"
      }
      trap cleanup EXIT

      is_cachyos_signed() {
        local file="$1"
        local sigs
        sbverify --cert "$eac_ca" "$file" >/dev/null 2>&1 || return 1
        sigs="$(sbverify --list "$file" 2>/dev/null | grep -c '^signature' || true)"
        [[ "$sigs" -eq 1 ]]
      }

      store_hash() {
        local resolved="$1"
        local dir_name
        dir_name="$(basename "$(dirname "$resolved")")"
        printf '%s' "''${dir_name%%-*}"
      }

      # 1. Stage untouched CachyOS-signed systemd-boot for clean PCR 7 NixOS boots.
      sdboot_src=${lib.escapeShellArg "${cachyosEac.systemdBoot}/systemd-bootx64.efi"}
      if ! is_cachyos_signed "$sdboot_src"; then
        echo "navis-visor-sync: systemd-boot binary failed CachyOS signature check" >&2
        exit 1
      fi
      install -d -m0755 \
        "$esp/EFI/systemd" \
        "$esp/EFI/nixos" \
        "$esp/EFI/navis" \
        "$esp/loader/entries"

      sdboot_tmp="$(mktemp "$esp/EFI/systemd/.systemd-bootx64.efi.XXXXXX")"
      install -m0644 "$sdboot_src" "$sdboot_tmp"
      mv -f "$sdboot_tmp" "$esp/EFI/systemd/systemd-bootx64.efi"

      # 2. Collect newest CachyOS-signed NixOS generations (newest first).
      mapfile -t profile_links < <(
        find "$profiles_dir" -maxdepth 1 -type l \
          -name 'system-*-link' -printf '%f\n' \
          | sort -t- -k2,2nr
      )

      declare -A keep_nixos_files=()
      declare -A keep_entries=()
      kept_gens=()

      install_generation() {
        local gen="$1"
        local sys_path="$2"
        local required="$3"

        local kernel_src initrd_src init_path kernel_params
        kernel_src="$(readlink -f "$sys_path/kernel")"
        initrd_src="$(readlink -f "$sys_path/initrd")"
        init_path="$(readlink -f "$sys_path/init")"
        kernel_params="$(cat "$sys_path/kernel-params")"

        if ! is_cachyos_signed "$kernel_src"; then
          if ((required)); then
            echo "navis-visor-sync: target generation $gen kernel is not signed by CachyOS EAC CA: $kernel_src" >&2
            exit 1
          fi
          echo "navis-visor-sync: skipping legacy non-CachyOS generation $gen"
          return 1
        fi

        local k_name i_name entry_name
        k_name="$(store_hash "$kernel_src")-vmlinuz"
        i_name="$(store_hash "$initrd_src")-initrd"
        entry_name="nixos-generation-$gen.conf"

        keep_nixos_files["$k_name"]=1
        keep_nixos_files["$i_name"]=1
        keep_entries["$entry_name"]=1

        if [[ ! -f "$esp/EFI/nixos/$k_name" ]] || ! cmp -s "$kernel_src" "$esp/EFI/nixos/$k_name"; then
          local k_tmp
          k_tmp="$(mktemp "$esp/EFI/nixos/.$k_name.XXXXXX")"
          install -m0644 "$kernel_src" "$k_tmp"
          mv -f "$k_tmp" "$esp/EFI/nixos/$k_name"
        fi

        if [[ ! -f "$esp/EFI/nixos/$i_name" ]] || ! cmp -s "$initrd_src" "$esp/EFI/nixos/$i_name"; then
          local i_tmp
          i_tmp="$(mktemp "$esp/EFI/nixos/.$i_name.XXXXXX")"
          install -m0644 "$initrd_src" "$i_tmp"
          mv -f "$i_tmp" "$esp/EFI/nixos/$i_name"
        fi

        local entry_tmp
        entry_tmp="$(mktemp "$esp/loader/entries/.$entry_name.XXXXXX")"
        cat >"$entry_tmp" <<EOF
      title NixOS (Generation $gen)
      version $gen
      linux /EFI/nixos/$k_name
      initrd /EFI/nixos/$i_name
      options init=$init_path $kernel_params
      EOF
        chmod 0644 "$entry_tmp"
        mv -f "$entry_tmp" "$esp/loader/entries/$entry_name"
        kept_gens+=("$gen")
        return 0
      }

      target_resolved=""
      if [[ -n "$target_system" ]]; then
        target_resolved="$(readlink -f "$target_system")"
      fi

      target_seen=0
      for link_name in "''${profile_links[@]}"; do
        (( ''${#kept_gens[@]} < config_limit )) || break
        if [[ "$link_name" =~ ^system-([0-9]+)-link$ ]]; then
          gen="''${BASH_REMATCH[1]}"
        else
          continue
        fi
        link_path="$profiles_dir/$link_name"
        resolved="$(readlink -f "$link_path")"
        is_target=0
        if [[ -n "$target_resolved" && "$resolved" == "$target_resolved" ]]; then
          is_target=1
          target_seen=1
        fi
        install_generation "$gen" "$resolved" "$is_target" || true
      done

      if [[ -n "$target_resolved" ]] && (( !target_seen )); then
        install_generation "0" "$target_resolved" 1
      fi

      if (( ''${#kept_gens[@]} == 0 )); then
        echo "navis-visor-sync: no CachyOS-signed NixOS generations found" >&2
        exit 1
      fi

      latest_gen="''${kept_gens[0]}"
      loader_conf_tmp="$(mktemp "$esp/loader/.loader.conf.XXXXXX")"
      cat >"$loader_conf_tmp" <<EOF
      default nixos-generation-$latest_gen.conf
      timeout 0
      console-mode max
      editor no
      EOF
      chmod 0644 "$loader_conf_tmp"
      mv -f "$loader_conf_tmp" "$esp/loader/loader.conf"

      # Garbage-collect unreferenced kernels, initrds, and stale loader entries.
      for f in "$esp"/EFI/nixos/*; do
        [[ -f "$f" ]] || continue
        base="$(basename "$f")"
        [[ -n "''${keep_nixos_files[$base]:-}" ]] || rm -f "$f"
      done
      for f in "$esp"/loader/entries/nixos-*.conf; do
        [[ -f "$f" ]] || continue
        base="$(basename "$f")"
        [[ -n "''${keep_entries[$base]:-}" ]] || rm -f "$f"
      done

      # 3. Stage the BootNext trampoline (signed with sbctl so Visor can run it).
      bootnext_src=${lib.escapeShellArg "${efiBootNext}/lib/efi-bootnext/bootnext-nixos.efi"}
      bootnext_tmp="$(mktemp "$esp/EFI/navis/.bootnext-nixos.efi.XXXXXX")"
      if ((sign)); then
        sbsign --key "$db_key" --cert "$db_cert" --output "$bootnext_tmp" "$bootnext_src"
        sbverify --cert "$db_cert" "$bootnext_tmp"
      else
        install -m0644 "$bootnext_src" "$bootnext_tmp"
      fi
      chmod 0644 "$bootnext_tmp"
      mv -f "$bootnext_tmp" "$esp/EFI/navis/bootnext-nixos.efi"

      # vela's OpenCore boots with Secure Boot on: keep it and its drivers signed
      # against the sbctl db key so macOS stays bootable across OpenCore updates.
      if ((sign)) && [[ -f "$esp/EFI/OC/OpenCore.efi" ]]; then
        for image in "$esp/EFI/OC/OpenCore.efi" "$esp"/EFI/OC/Drivers/*.efi; do
          [[ -f "$image" ]] || continue
          if sbverify --cert "$db_cert" "$image" >/dev/null 2>&1; then
            continue
          fi
          signed_tmp="$(mktemp "$image.XXXXXX")"
          sbsign --key "$db_key" --cert "$db_cert" --output "$signed_tmp" "$image"
          chmod 0644 "$signed_tmp"
          mv -f "$signed_tmp" "$image"
          echo "navis-visor-sync: signed ''${image#"$esp"}"
        done
      fi

      # 4. Safety guard: do NOT switch Visor over to bootnext-nixos.efi until
      # CachyOS EAC CA is enrolled in UEFI db, or the next boot would be rejected
      # by Secure Boot when BootNext starts systemd-boot-cachyos-signed.
      if ((sign)); then
        db_enrolled=0
        sbctl --disable-landlock --quiet export-enrolled-keys --dir "$work_tmp/keys" >/dev/null
        for der in "$work_tmp"/keys/DB/*.der; do
          [[ -f "$der" ]] || continue
          if cmp -s "$der" "$eac_ca_der"; then
            db_enrolled=1
            break
          fi
        done

        if (( !db_enrolled )); then
          sync -f "$esp"
          cat >&2 <<'WARN'
      navis-visor-sync: CachyOS EAC CA is NOT enrolled in UEFI db yet.
      Staged systemd-boot + EAC kernel on /boot, but kept your existing Visor
      config intact so the machine stays bootable. Enroll the key and re-sync:
        sudo navis-eac-enroll
        sudo /run/current-system/bin/switch-to-configuration boot
      WARN
          exit 0
        fi
      fi

      # 5. Install Visor as the graphical front door. Selecting NixOS runs
      # bootnext-nixos.efi -> warm reset -> systemd-boot-cachyos-signed (pure PCR 7).
      visor_dir="$esp/EFI/visor"
      install -d -m0755 \
        "$visor_dir/icons" \
        "$visor_dir/backgrounds" \
        "$esp/EFI/BOOT"

      for asset in ${visorBootManager}/share/visor/icons/*.png; do
        install -m0644 "$asset" "$visor_dir/icons/$(basename "$asset")"
      done
      install -m0644 ${visorNixosIcon} "$visor_dir/icons/nixos.png"
      install -m0644 ${visorWindowsIcon} "$visor_dir/icons/windows.png"
      install -m0644 ${visorMacosIcon} "$visor_dir/icons/macos.png"
      for asset in ${visorBootManager}/share/visor/backgrounds/*.png; do
        install -m0644 "$asset" "$visor_dir/backgrounds/$(basename "$asset")"
      done
      install -m0644 ${visorBackground} "$visor_dir/backgrounds/shiny-espeon.gif"
      install -m0644 ${visorBootManager}/share/visor/logo.png "$visor_dir/logo.png"

      efi_tmp="$(mktemp "$visor_dir/.visor_x64.efi.XXXXXX")"
      config_tmp="$(mktemp "$visor_dir/.boot.conf.XXXXXX")"
      if ((sign)); then
        sbsign --key "$db_key" --cert "$db_cert" --output "$efi_tmp" ${visorBootManager}/lib/visor/visor_x64.efi
        sbverify --cert "$db_cert" "$efi_tmp"
      else
        install -m0644 ${visorBootManager}/lib/visor/visor_x64.efi "$efi_tmp"
      fi
      chmod 0644 "$efi_tmp"

      fallback_tmp="$(mktemp "$esp/EFI/BOOT/.BOOTX64.EFI.XXXXXX")"
      install -m0644 "$efi_tmp" "$fallback_tmp"
      mv -f "$fallback_tmp" "$esp/EFI/BOOT/BOOTX64.EFI"

      install -m0644 ${visorConfigHeader} "$config_tmp"

      append_nixos_entry() {
        local gen="$1"
        local is_default="''${2:-0}"
        local display_name

        if [[ "$is_default" == 1 ]]; then
          display_name="NixOS"
        else
          display_name="NixOS - Generation $gen"
        fi

        cat >>"$config_tmp" <<EOF

      entry {
          name = "$display_name"
          icon = \\EFI\\visor\\icons\\nixos.png
          color = A6E3A1
          kernel = \\EFI\\navis\\bootnext-nixos.efi
          cmdline = nixos-generation-$gen.conf
      }
      EOF
      }

      append_nixos_entry "$latest_gen" 1

      cat >>"$config_tmp" <<'EOF'

      entry {
          name = "Windows"
          icon = \EFI\visor\icons\windows.png
          color = 89B4FA
          kernel = \EFI\Microsoft\Boot\bootmgfw.efi
          uuid = ${windowsEspPartUuid}
      }
      EOF

      if [[ -f "$esp/EFI/OC/OpenCore.efi" ]]; then
        cat >>"$config_tmp" <<'EOF'

      entry {
          name = "macOS"
          icon = \EFI\visor\icons\macos.png
          color = CBA6F7
          kernel = \EFI\OC\OpenCore.efi
      }
      EOF
      fi

      for gen in "''${kept_gens[@]:1}"; do
        append_nixos_entry "$gen" 0
      done

      mv -f "$efi_tmp" "$visor_dir/visor_x64.efi"
      mv -f "$config_tmp" "$visor_dir/boot.conf"
      [[ -e "$visor_dir/boot.log" ]] || install -m0644 /dev/null "$visor_dir/boot.log"

      # Drop legacy Lanzaboote UKIs and any previous specialisation staging dir.
      rm -rf "$esp/EFI/cachyos-eac"
      if [[ -d "$esp/EFI/Linux" ]]; then
        find "$esp/EFI/Linux" -maxdepth 1 -type f -name 'nixos-generation-*.efi' -delete
      fi
      sync -f "$esp"

      # 6. Maintain UEFI boot entries: Visor first, NixOS (systemd-boot) right
      # behind it in BootOrder so bootnext-nixos.efi always finds it.
      if ((sign)); then
        esp_parent="$(lsblk -ndo PKNAME "$actual_source" | head -n1)"
        esp_part="$(lsblk -ndo PARTN "$actual_source" | head -n1)"
        if [[ -z "$esp_parent" || ! "$esp_part" =~ ^[0-9]+$ || ! -b "/dev/$esp_parent" ]]; then
          echo "navis-visor-sync: cannot resolve ESP disk and partition for EFI entries" >&2
          exit 1
        fi

        # Clean up any legacy "NixOS EAC" or "Linux Boot Manager" entries.
        while IFS= read -r line; do
          if [[ "''${line,,}" =~ ^boot([0-9a-f]{4})[*]?[[:space:]]+(nixos[[:space:]]eac|linux[[:space:]]boot[[:space:]]manager)([[:space:]]|$) ]]; then
            efibootmgr --quiet --bootnum "''${BASH_REMATCH[1]}" --delete-bootnum
          fi
        done < <(efibootmgr -v)

        find_efi_entry() {
          local want_label="$1"
          local want_loader="$2"
          local line
          while IFS= read -r line; do
            if [[ "''${line,,}" =~ ^boot([0-9a-f]{4})[*]?[[:space:]]+([^[:space:]].*)$ ]] \
              && grep -qiF "$want_loader" <<<"$line"; then
              local id="''${BASH_REMATCH[1]^^}"
              local rest="''${BASH_REMATCH[2]}"
              if [[ "''${rest,,}" == "''${want_label,,}"* ]]; then
                printf '%s' "$id"
                return 0
              fi
            fi
          done < <(efibootmgr -v)
          return 1
        }

        visor_id="$(find_efi_entry "Visor" '\efi\visor\visor_x64.efi' || true)"
        if [[ -z "$visor_id" ]]; then
          efibootmgr \
            --create \
            --disk "/dev/$esp_parent" \
            --part "$esp_part" \
            --label Visor \
            --loader '\EFI\visor\visor_x64.efi' >/dev/null
          visor_id="$(find_efi_entry "Visor" '\efi\visor\visor_x64.efi' || true)"
        fi

        nixos_id="$(find_efi_entry "NixOS" '\efi\systemd\systemd-bootx64.efi' || true)"
        if [[ -z "$nixos_id" ]]; then
          efibootmgr \
            --create-only \
            --disk "/dev/$esp_parent" \
            --part "$esp_part" \
            --label NixOS \
            --loader '\EFI\systemd\systemd-bootx64.efi' >/dev/null
          nixos_id="$(find_efi_entry "NixOS" '\efi\systemd\systemd-bootx64.efi' || true)"
        fi

        if [[ -z "$visor_id" || -z "$nixos_id" ]]; then
          echo "navis-visor-sync: failed to ensure Visor ($visor_id) and NixOS ($nixos_id) EFI entries" >&2
          exit 1
        fi

        efi_state="$(efibootmgr)"
        boot_order=""
        while IFS= read -r line; do
          if [[ "$line" == "BootOrder: "* ]]; then
            boot_order="''${line#BootOrder: }"
            break
          fi
        done <<<"$efi_state"

        new_order="$visor_id,$nixos_id"
        IFS=',' read -r -a boot_ids <<<"$boot_order"
        for boot_id in "''${boot_ids[@]}"; do
          boot_id="''${boot_id//[[:space:]]/}"
          if [[ -n "$boot_id" && "''${boot_id^^}" != "$visor_id" && "''${boot_id^^}" != "$nixos_id" ]]; then
            new_order+=",''${boot_id^^}"
          fi
        done

        if [[ "$boot_order" != "$new_order" ]]; then
          efibootmgr --bootorder "$new_order" >/dev/null
        fi
      fi

      echo "navis-visor-sync: installed ''${#kept_gens[@]} NixOS generation(s) (latest=$latest_gen) with Visor + BootNext trampoline"
    '';
  };

  navisBootInstall = pkgs.writeShellApplication {
    name = "navis-boot-install";

    text = ''
      set -euo pipefail
      if [[ $# -ge 1 && -n "$1" ]]; then
        exec ${lib.getExe visorSync} --system "$1"
      fi
      exec ${lib.getExe visorSync}
    '';
  };
in
  delib.module {
    name = "navis";

    nixos.ifEnabled = {
      boot.loader.external = {
        enable = true;
        installHook = lib.mkForce (lib.getExe navisBootInstall);
      };

      environment.systemPackages = [
        visorSync
      ];
    };
  }
