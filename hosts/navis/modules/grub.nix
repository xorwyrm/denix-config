{
  config,
  delib,
  lib,
  pkgs,
  ...
}: let
  espMountPoint = config.boot.loader.efi.efiSysMountPoint;
  expectedEspDevice = config.fileSystems.${espMountPoint}.device;
  cachyosEac = pkgs.local.cachyos-eac;
  ubuntuGrub = pkgs.local.ubuntu-signed-grub;
  openmonoRegular = "${pkgs.local.openmono-kinky}/share/fonts/truetype/OpenMonoKinky-Regular.ttf";
  grubBackgroundSrc = ../assets/grub/shiny-espeon.gif;
  sbctlDbKey = "/var/lib/sbctl/keys/db/db.key";
  sbctlDbCert = "/var/lib/sbctl/keys/db/db.pem";
  # 2 generations (~2x104 MiB initrds + shared kernel + 107 MiB trike initrd)
  # leaves ~150+ MiB free on the 549 MiB ESP for OpenCore, GRUB, and staging.
  configurationLimit = 2;
  # The desktop's Windows lives on the other NVMe (nvme0n1) with its own ESP;
  # GRUB locates its bootmgfw.efi by FAT filesystem UUID.
  windowsEspFsUuid = "5A13-3269";

  appleLogo = pkgs.fetchurl {
    url = "https://cdn.jsdelivr.net/npm/simple-icons@13.21.0/icons/apple.svg";
    hash = "sha256-KhUJ3M0l5tK8ehGo5SlBB34aSFVeGSzmOGmbnwg8Knw=";
  };

  # Native 2560x1440 GRUB theme optimized for zero-lag software GOP rendering:
  # - Translucent Catppuccin Mocha menu card is pre-baked into background.png
  #   so GRUB never alpha-tiles a menu_pixmap_style box on keypresses.
  # - select_c.png and select_w.png are pre-sized opaque RGB (PNG24) bitmaps
  #   matching the full row geometry so moving selection is 2 memcpy blits.
  # - No per-second ticking __timeout__ label redraws.
  grubTheme =
    pkgs.runCommand "navis-grub-theme" {
      nativeBuildInputs = [
        pkgs.grub2_efi
        pkgs.imagemagick
        pkgs.librsvg
      ];
    } ''
      mkdir -p "$out/icons"

      # 1. Pre-rendered 2560x1440 opaque RGB background with subtle scrim,
      #    Catppuccin Mocha card behind the menu (848..1712, 488..952), and
      #    a static footer hint baked in.
      magick '${grubBackgroundSrc}[0]' \
        -resize 2560x1440^ \
        -gravity center \
        -extent 2560x1440 \
        -fill '#1e1e2e' -colorize 38% \
        -fill 'rgba(30,30,46,0.82)' \
        -stroke 'rgba(88,91,112,0.55)' \
        -strokewidth 2 \
        -draw 'roundrectangle 848,488 1712,952 18,18' \
        -stroke none \
        -font ${openmonoRegular} \
        -pointsize 18 \
        -fill '#a6adc8' \
        -gravity north \
        -annotate +0+982 'Up/Down: Select   Enter: Boot   E: Edit' \
        -depth 8 \
        PNG24:"$out/background.png"

      # 2. Full-row opaque RGB selection pixmaps (exact height 60, width >= 800
      #    so GRUB clips in 1 single memcpy blit instead of tiling 16x16 RGBA).
      magick -size 800x60 xc:'#313244' -depth 8 PNG24:"$out/select_c.png"
      magick -size 6x60 xc:'#a6e3a1' -depth 8 PNG24:"$out/select_w.png"

      # 3. Crisp 36x36 OS icons.
      magick \
        ${pkgs.nixos-icons}/share/icons/hicolor/128x128/apps/nix-snowflake.png \
        -resize 36x36 \
        -depth 8 \
        PNG32:"$out/icons/nixos.png"

      magick \
        ${pkgs.nixos-icons}/share/icons/hicolor/128x128/apps/nix-snowflake.png \
        -resize 36x36 \
        -channel RGB \
        -fill '#f9e2af' \
        -colorize 100% \
        +channel \
        -depth 8 \
        PNG32:"$out/icons/trike.png"

      # Clean 4-pane Windows 11 logo in #0078D4.
      magick -size 36x36 xc:none \
        -fill '#0078D4' \
        -draw 'rectangle 3,3 16,16' \
        -draw 'rectangle 19,3 32,16' \
        -draw 'rectangle 3,19 16,32' \
        -draw 'rectangle 19,19 32,32' \
        -depth 8 \
        PNG32:"$out/icons/windows.png"

      rsvg-convert --height 128 ${appleLogo} --output apple.png
      magick apple.png \
        -trim \
        +repage \
        -resize 30x30 \
        -channel RGB \
        -fill '#cdd6f4' \
        -colorize 100% \
        +channel \
        -background none \
        -gravity center \
        -extent 36x36 \
        -depth 8 \
        PNG32:"$out/icons/macos.png"

      # 4. OpenMono Kinky PF2 fonts for GRUB gfxterm/gfxmenu.
      grub-mkfont -s 24 -n "OpenMono 24" -o "$out/openmono-24.pf2" ${openmonoRegular}
      grub-mkfont -s 16 -n "OpenMono 16" -o "$out/openmono-16.pf2" ${openmonoRegular}

      # 5. Native 2560x1440 theme.txt aligned with the baked card.
      cat >"$out/theme.txt" <<'EOF'
      # Catppuccin Mocha Green + Shiny Espeon GRUB theme (native 2560x1440, fast-blit)
      title-text: ""
      desktop-image: "background.png"
      desktop-color: "#1e1e2e"
      terminal-font: "OpenMono 16"
      terminal-left: "10%"
      terminal-top: "10%"
      terminal-width: "80%"
      terminal-height: "80%"
      terminal-border: "0"

      + boot_menu {
        left = 880
        top = 520
        width = 800
        height = 400
        item_font = "OpenMono 24"
        item_color = "#cdd6f4"
        selected_item_font = "OpenMono 24"
        selected_item_color = "#a6e3a1"
        item_height = 60
        item_padding = 14
        item_spacing = 12
        icon_width = 36
        icon_height = 36
        item_icon_space = 18
        selected_item_pixmap_style = "select_*.png"
        scrollbar = false
      }
      EOF
    '';

  grubSync = pkgs.writeShellApplication {
    name = "navis-grub-sync";

    runtimeInputs = [
      pkgs.coreutils
      pkgs.diffutils
      pkgs.efibootmgr
      pkgs.findutils
      pkgs.gnugrep
      pkgs.grub2_efi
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
      shim_src=${lib.escapeShellArg "${ubuntuGrub}/lib/efi/shimx64.efi"}
      grub_src=${lib.escapeShellArg "${ubuntuGrub}/lib/efi/grubx64.efi"}
      theme_src=${lib.escapeShellArg (toString grubTheme)}
      win_fs_uuid=${lib.escapeShellArg windowsEspFsUuid}

      while (($#)); do
        case "$1" in
          --esp)
            [[ $# -ge 2 ]] || {
              echo "navis-grub-sync: --esp requires a path" >&2
              exit 2
            }
            esp="$2"
            shift 2
            ;;
          --profiles-dir)
            [[ $# -ge 2 ]] || {
              echo "navis-grub-sync: --profiles-dir requires a path" >&2
              exit 2
            }
            profiles_dir="$2"
            shift 2
            ;;
          --system)
            [[ $# -ge 2 ]] || {
              echo "navis-grub-sync: --system requires a path" >&2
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
            echo "navis-grub-sync: unknown argument: $1" >&2
            exit 2
            ;;
        esac
      done

      esp_fs_uuid="12CE-A600"
      if ((sign)); then
        expected_source="$(${pkgs.coreutils}/bin/readlink -f ${lib.escapeShellArg expectedEspDevice})"
        actual_source="$(${pkgs.coreutils}/bin/readlink -f "$(findmnt -n -o SOURCE --target "$esp")")"
        actual_fs="$(findmnt -n -o FSTYPE --target "$esp")"

        if [[ "$actual_source" != "$expected_source" || "$actual_fs" != vfat ]]; then
          echo "navis-grub-sync: refusing unexpected ESP at $esp ($actual_source, $actual_fs)" >&2
          exit 1
        fi
        esp_fs_uuid="$(blkid -s UUID -o value "$actual_source")"
        if [[ -z "$esp_fs_uuid" ]]; then
          echo "navis-grub-sync: failed to resolve FAT UUID for $actual_source" >&2
          exit 1
        fi
      elif [[ "$(${pkgs.coreutils}/bin/readlink -f "$esp")" == "$(${pkgs.coreutils}/bin/readlink -f ${lib.escapeShellArg espMountPoint})" ]]; then
        echo "navis-grub-sync: refusing an unsigned install to the real ESP" >&2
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

      # 1. Safety guard: verify CachyOS EAC CA is enrolled in UEFI db so shim
      #    can validate linux-cachyos-eac kernels under Secure Boot.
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
          cat >&2 <<'WARN'
      navis-grub-sync: CachyOS EAC CA is NOT enrolled in UEFI db yet.
      Enroll the key first, then re-sync:
        sudo navis-eac-enroll
        sudo /run/current-system/bin/switch-to-configuration boot
      WARN
          exit 1
        fi
      fi

      install -d -m0755 \
        "$esp/EFI/ubuntu/theme/icons" \
        "$esp/EFI/BOOT" \
        "$esp/EFI/nixos"

      # Clean up any stale hidden tempfiles left over from an interrupted sync.
      rm -f "$esp"/EFI/nixos/.*-* "$esp"/EFI/ubuntu/.*

      # 2. Collect newest CachyOS-signed NixOS generations (newest first) and
      #    record their target files BEFORE copying so obsolete initrds can be
      #    garbage-collected first (avoiding ENOSPC on the 549 MiB ESP).
      mapfile -t profile_links < <(
        find "$profiles_dir" -maxdepth 1 -type l \
          -name 'system-*-link' -printf '%f\n' \
          | sort -t- -k2,2nr
      )

      declare -A keep_nixos_files=()
      kept_gens=()
      declare -A gen_kernel=()
      declare -A gen_kernel_src=()
      declare -A gen_initrd=()
      declare -A gen_initrd_src=()
      declare -A gen_init=()
      declare -A gen_params=()
      latest_sys=""

      collect_generation() {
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
            echo "navis-grub-sync: target generation $gen kernel is not signed by CachyOS EAC CA: $kernel_src" >&2
            exit 1
          fi
          echo "navis-grub-sync: skipping legacy non-CachyOS generation $gen"
          return 1
        fi

        local k_name i_name
        k_name="$(store_hash "$kernel_src")-vmlinuz"
        i_name="$(store_hash "$initrd_src")-initrd"

        keep_nixos_files["$k_name"]=1
        keep_nixos_files["$i_name"]=1

        gen_kernel["$gen"]="$k_name"
        gen_kernel_src["$gen"]="$kernel_src"
        gen_initrd["$gen"]="$i_name"
        gen_initrd_src["$gen"]="$initrd_src"
        gen_init["$gen"]="$init_path"
        gen_params["$gen"]="$kernel_params"

        if [[ -z "$latest_sys" ]]; then
          latest_sys="$sys_path"
        fi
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
        collect_generation "$gen" "$resolved" "$is_target" || true
      done

      if [[ -n "$target_resolved" ]] && (( !target_seen )); then
        collect_generation "0" "$target_resolved" 1
      fi

      if (( ''${#kept_gens[@]} == 0 )); then
        echo "navis-grub-sync: no CachyOS-signed NixOS generations found" >&2
        exit 1
      fi

      latest_gen="''${kept_gens[0]}"

      # 3. Resolve optional NixOS - Trike bare-metal specialisation for the latest
      #    generation before GC so we know which files to keep.
      trike_k_name=""
      trike_i_name=""
      trike_kernel_src=""
      trike_initrd_src=""
      trike_init_path=""
      trike_kernel_params=""
      if [[ -n "$latest_sys" && -d "$latest_sys/specialisation/trike" ]]; then
        trike_sys="$(readlink -f "$latest_sys/specialisation/trike")"
        trike_kernel_src="$(readlink -f "$trike_sys/kernel")"
        trike_initrd_src="$(readlink -f "$trike_sys/initrd")"
        trike_init_path="$(readlink -f "$trike_sys/init")"
        trike_kernel_params="$(cat "$trike_sys/kernel-params")"

        trike_k_name="$(store_hash "$trike_kernel_src")-trike-vmlinuz"
        trike_i_name="$(store_hash "$trike_initrd_src")-trike-initrd"
        keep_nixos_files["$trike_k_name"]=1
        keep_nixos_files["$trike_i_name"]=1
      fi

      # Garbage-collect unreferenced kernels and initrds BEFORE staging new
      # copies so the 549 MiB ESP always has plenty of free space.
      for f in "$esp"/EFI/nixos/*; do
        [[ -f "$f" ]] || continue
        base="$(basename "$f")"
        [[ -n "''${keep_nixos_files[$base]:-}" ]] || rm -f "$f"
      done

      # Stage kept NixOS generations' kernels and initrds atomically.
      for gen in "''${kept_gens[@]}"; do
        k_name="''${gen_kernel[$gen]}"
        i_name="''${gen_initrd[$gen]}"
        kernel_src="''${gen_kernel_src[$gen]}"
        initrd_src="''${gen_initrd_src[$gen]}"

        if [[ ! -f "$esp/EFI/nixos/$k_name" ]] || ! cmp -s "$kernel_src" "$esp/EFI/nixos/$k_name"; then
          k_tmp="$(mktemp "$esp/EFI/nixos/.$k_name.XXXXXX")"
          install -m0644 "$kernel_src" "$k_tmp"
          mv -f "$k_tmp" "$esp/EFI/nixos/$k_name"
        fi

        if [[ ! -f "$esp/EFI/nixos/$i_name" ]] || ! cmp -s "$initrd_src" "$esp/EFI/nixos/$i_name"; then
          i_tmp="$(mktemp "$esp/EFI/nixos/.$i_name.XXXXXX")"
          install -m0644 "$initrd_src" "$i_tmp"
          mv -f "$i_tmp" "$esp/EFI/nixos/$i_name"
        fi
      done

      # Stage NixOS - Trike kernel (signed with sbctl db key) and initrd.
      if [[ -n "$trike_k_name" && -n "$trike_i_name" ]]; then
        need_trike_k=1
        if [[ -f "$esp/EFI/nixos/$trike_k_name" ]]; then
          if ((sign)); then
            sbverify --cert "$db_cert" "$esp/EFI/nixos/$trike_k_name" >/dev/null 2>&1 && need_trike_k=0
          else
            cmp -s "$trike_kernel_src" "$esp/EFI/nixos/$trike_k_name" && need_trike_k=0
          fi
        fi
        if ((need_trike_k)); then
          trike_k_tmp="$(mktemp "$esp/EFI/nixos/.$trike_k_name.XXXXXX")"
          if ((sign)); then
            sbsign --key "$db_key" --cert "$db_cert" --output "$trike_k_tmp" "$trike_kernel_src"
            sbverify --cert "$db_cert" "$trike_k_tmp"
          else
            install -m0644 "$trike_kernel_src" "$trike_k_tmp"
          fi
          chmod 0644 "$trike_k_tmp"
          mv -f "$trike_k_tmp" "$esp/EFI/nixos/$trike_k_name"
        fi

        if [[ ! -f "$esp/EFI/nixos/$trike_i_name" ]] || ! cmp -s "$trike_initrd_src" "$esp/EFI/nixos/$trike_i_name"; then
          trike_i_tmp="$(mktemp "$esp/EFI/nixos/.$trike_i_name.XXXXXX")"
          install -m0644 "$trike_initrd_src" "$trike_i_tmp"
          mv -f "$trike_i_tmp" "$esp/EFI/nixos/$trike_i_name"
        fi
      fi

      # 4. Keep OpenCore and its drivers signed against the sbctl db key so
      #    macOS stays bootable under Secure Boot.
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
          echo "navis-grub-sync: signed ''${image#"$esp"}"
        done
      fi

      # 5. Stage Ubuntu Microsoft-signed shim + Canonical-signed GRUB 2.14.
      #    Ubuntu's grubx64.efi has /EFI/ubuntu embedded as its prefix, so
      #    placing both binaries in /EFI/ubuntu and /EFI/BOOT gives full
      #    Secure Boot support on both the primary entry and UEFI fallback.
      install_if_changed() {
        local src="$1"
        local dst="$2"
        if [[ -f "$dst" ]] && cmp -s "$src" "$dst"; then
          return 0
        fi
        local tmp
        tmp="$(mktemp "$(dirname "$dst")/.$(basename "$dst").XXXXXX")"
        install -m0644 "$src" "$tmp"
        mv -f "$tmp" "$dst"
      }

      install_if_changed "$shim_src" "$esp/EFI/ubuntu/shimx64.efi"
      install_if_changed "$grub_src" "$esp/EFI/ubuntu/grubx64.efi"
      install_if_changed "$shim_src" "$esp/EFI/BOOT/BOOTX64.EFI"
      install_if_changed "$grub_src" "$esp/EFI/BOOT/grubx64.efi"

      # 6. Sync fast native-1440p theme assets (removing obsolete assets like
      #    menu_c.png from earlier test runs).
      rm -f "$esp/EFI/ubuntu/theme/menu_c.png" "$esp/EFI/ubuntu/theme/icons/visor.png"
      for asset in background.png select_c.png select_w.png openmono-24.pf2 openmono-16.pf2 theme.txt; do
        install_if_changed "$theme_src/$asset" "$esp/EFI/ubuntu/theme/$asset"
      done
      for icon in nixos.png trike.png windows.png macos.png; do
        install_if_changed "$theme_src/icons/$icon" "$esp/EFI/ubuntu/theme/icons/$icon"
      done

      # 7. Generate and syntax-check /EFI/ubuntu/grub.cfg.
      grub_cfg_tmp="$(mktemp "$esp/EFI/ubuntu/.grub.cfg.XXXXXX")"
      cat >"$grub_cfg_tmp" <<EOF
      search --no-floppy --set=root --fs-uuid $esp_fs_uuid
      set prefix=(\$root)/EFI/ubuntu

      loadfont \$prefix/theme/openmono-24.pf2
      loadfont \$prefix/theme/openmono-16.pf2

      set gfxmode=2560x1440,auto
      set gfxpayload=keep
      terminal_output gfxterm

      set theme=\$prefix/theme/theme.txt
      set timeout_style=menu
      set timeout=10
      set default=0

      menuentry "NixOS" --class nixos {
          linux /EFI/nixos/''${gen_kernel[$latest_gen]} init=''${gen_init[$latest_gen]} ''${gen_params[$latest_gen]}
          initrd /EFI/nixos/''${gen_initrd[$latest_gen]}
      }
      EOF

      if [[ -n "$trike_k_name" && -n "$trike_i_name" ]]; then
        cat >>"$grub_cfg_tmp" <<EOF

      menuentry "NixOS - Trike" --class trike {
          linux /EFI/nixos/$trike_k_name init=$trike_init_path $trike_kernel_params
          initrd /EFI/nixos/$trike_i_name
      }
      EOF
      fi

      cat >>"$grub_cfg_tmp" <<EOF

      menuentry "Windows" --class windows {
          search --no-floppy --set=winroot --fs-uuid $win_fs_uuid
          chainloader (\$winroot)/EFI/Microsoft/Boot/bootmgfw.efi
      }
      EOF

      if [[ -f "$esp/EFI/OC/OpenCore.efi" ]]; then
        cat >>"$grub_cfg_tmp" <<'EOF'

      menuentry "macOS" --class macos {
          chainloader /EFI/OC/OpenCore.efi
      }
      EOF
      fi

      if (( ''${#kept_gens[@]} > 1 )); then
        cat >>"$grub_cfg_tmp" <<'EOF'

      submenu "Older Generations" --class nixos {
      EOF
        for gen in "''${kept_gens[@]:1}"; do
          cat >>"$grub_cfg_tmp" <<EOF
          menuentry "NixOS (Generation $gen)" --class nixos {
              linux /EFI/nixos/''${gen_kernel[$gen]} init=''${gen_init[$gen]} ''${gen_params[$gen]}
              initrd /EFI/nixos/''${gen_initrd[$gen]}
          }
      EOF
        done
        cat >>"$grub_cfg_tmp" <<'EOF'
      }
      EOF
      fi

      grub-script-check "$grub_cfg_tmp"
      chmod 0644 "$grub_cfg_tmp"
      mv -f "$grub_cfg_tmp" "$esp/EFI/ubuntu/grub.cfg"

      # 8. Remove obsolete Visor / BootNext / systemd-boot / Lanzaboote files
      #    now that signed GRUB + validated grub.cfg are safely staged.
      rm -rf "$esp/EFI/visor" "$esp/EFI/navis" "$esp/EFI/systemd" "$esp/loader" "$esp/EFI/cachyos-eac"
      if [[ -d "$esp/EFI/Linux" ]]; then
        find "$esp/EFI/Linux" -maxdepth 1 -type f -name 'nixos-generation-*.efi' -delete
      fi
      sync -f "$esp"

      # 9. Maintain UEFI boot entries: NixOS (\EFI\ubuntu\shimx64.efi) first,
      #    removing legacy Visor / GRUB-Test / systemd-boot NixOS entries.
      if ((sign)); then
        esp_parent="$(lsblk -ndo PKNAME "$actual_source" | head -n1)"
        esp_part="$(lsblk -ndo PARTN "$actual_source" | head -n1)"
        if [[ -z "$esp_parent" || ! "$esp_part" =~ ^[0-9]+$ || ! -b "/dev/$esp_parent" ]]; then
          echo "navis-grub-sync: cannot resolve ESP disk and partition for EFI entries" >&2
          exit 1
        fi

        find_shim_entry() {
          local line
          while IFS= read -r line; do
            if [[ "''${line,,}" =~ ^boot([0-9a-f]{4})[*]?[[:space:]]+nixos([[:space:]]|$) ]] \
              && grep -qiF '\efi\ubuntu\shimx64.efi' <<<"$line"; then
              printf '%s' "''${BASH_REMATCH[1]^^}"
              return 0
            fi
          done < <(efibootmgr -v)
          return 1
        }

        nixos_id="$(find_shim_entry || true)"
        if [[ -z "$nixos_id" ]]; then
          efibootmgr \
            --create \
            --disk "/dev/$esp_parent" \
            --part "$esp_part" \
            --label NixOS \
            --loader '\EFI\ubuntu\shimx64.efi' >/dev/null
          nixos_id="$(find_shim_entry || true)"
        fi

        if [[ -z "$nixos_id" ]]; then
          echo "navis-grub-sync: failed to ensure NixOS (\EFI\ubuntu\shimx64.efi) EFI entry" >&2
          exit 1
        fi

        # Clean up legacy Visor, GRUB-Test, old systemd-boot NixOS, NixOS EAC,
        # and Linux Boot Manager entries (never touching our new NixOS entry).
        while IFS= read -r line; do
          if [[ "''${line,,}" =~ ^boot([0-9a-f]{4})[*]?[[:space:]]+(.+)$ ]]; then
            entry_id="''${BASH_REMATCH[1]^^}"
            [[ "$entry_id" != "$nixos_id" ]] || continue
            if [[ "''${line,,}" =~ ^boot[0-9a-f]{4}[*]?[[:space:]]+(visor|grub-test|nixos[[:space:]]eac|linux[[:space:]]boot[[:space:]]manager)([[:space:]]|$) ]] \
              || ( [[ "''${line,,}" =~ ^boot[0-9a-f]{4}[*]?[[:space:]]+nixos([[:space:]]|$) ]] && grep -qiF '\efi\systemd\systemd-bootx64.efi' <<<"$line" ); then
              efibootmgr --quiet --bootnum "$entry_id" --delete-bootnum
            fi
          fi
        done < <(efibootmgr -v)

        efi_state="$(efibootmgr)"
        boot_order=""
        while IFS= read -r line; do
          if [[ "$line" == "BootOrder: "* ]]; then
            boot_order="''${line#BootOrder: }"
            break
          fi
        done <<<"$efi_state"

        new_order="$nixos_id"
        IFS=',' read -r -a boot_ids <<<"$boot_order"
        for boot_id in "''${boot_ids[@]}"; do
          boot_id="''${boot_id//[[:space:]]/}"
          if [[ -n "$boot_id" && "''${boot_id^^}" != "$nixos_id" ]]; then
            new_order+=",''${boot_id^^}"
          fi
        done

        if [[ "$boot_order" != "$new_order" ]]; then
          efibootmgr --bootorder "$new_order" >/dev/null
        fi
      fi

      echo "navis-grub-sync: installed ''${#kept_gens[@]} NixOS generation(s) (latest=$latest_gen) with Ubuntu-signed GRUB 2.14"
    '';
  };

  navisBootInstall = pkgs.writeShellApplication {
    name = "navis-boot-install";

    text = ''
      set -euo pipefail
      if [[ $# -ge 1 && -n "$1" ]]; then
        exec ${lib.getExe grubSync} --system "$1"
      fi
      exec ${lib.getExe grubSync}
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
        grubSync
      ];
    };
  }
