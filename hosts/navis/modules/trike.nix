{
  config,
  delib,
  lib,
  pkgs,
  ...
}: let
  trikeKernelPackages = pkgs.linuxPackages_6_12;
  trikeKmods = pkgs.callPackage ../../../pkgs/trike-kmods/package.nix {
    kernel = trikeKernelPackages.kernel;
  };

  # Preserve all base navis kernel params except EAC lockdown/signing/oops-panic.
  baseNavisKernelParams =
    builtins.filter (
      p:
        !(builtins.elem p [
          "lockdown=integrity"
          "module.sig_enforce=1"
          "oops=panic"
          "sysctl.kernel.kexec_load_disabled=1"
        ])
        && !(lib.hasPrefix "lsm=" p)
        && !(lib.hasPrefix "vt.default_" p)
    )
    config.boot.kernelParams;

  trikeKernelParams =
    baseNavisKernelParams
    ++ [
      "lsm=landlock,yama,bpf"
      "nokaslr"
      "no5lvl"
      "cma=1G"
      "nowatchdog"
      "trike.native=1"
    ];

  trikeNativeStop = pkgs.writeShellApplication {
    name = "trike-native-stop";
    runtimeInputs = [
      pkgs.coreutils
      pkgs.gnugrep
      pkgs.iproute2
      pkgs.iptables
      pkgs.kmod
      pkgs.procps
      pkgs.util-linux
    ];
    text = ''
      set -euo pipefail

      RUN_DIR="''${XDG_RUNTIME_DIR:-/tmp}/trikernel-live"

      echo "[trike-native] Stopping userspace daemons..."
      for pf in wl.pid gpud.pid fsd.pid clip_g2h.pid clip_h2g.pid mac_upload.pid xnu_cat.pid nt_cat.pid; do
        if [[ -f "$RUN_DIR/$pf" ]]; then
          pid="$(cat "$RUN_DIR/$pf" 2>/dev/null || true)"
          [[ -n "$pid" ]] && kill "$pid" 2>/dev/null || true
          rm -f "$RUN_DIR/$pf"
        fi
      done
      sleep 0.5

      sudo bash -s <<'ROOT_EOF'
      set -euo pipefail
      STATE_DIR="/run/trike-native"

      for mod in nt xnu fki; do
        if [[ -d "/sys/module/$mod" ]]; then
          echo "[trike-native] Unloading $mod.ko..."
          rmmod "$mod" || echo "[trike-native] warning: rmmod $mod returned $?"
        fi
      done

      iptables -t nat -D PREROUTING -i trike-br0 -d 10.0.2.3 -p udp --dport 53 -j DNAT --to-destination 1.1.1.1:53 2>/dev/null || true
      iptables -t nat -D PREROUTING -i trike-br0 -d 10.0.2.3 -p tcp --dport 53 -j DNAT --to-destination 1.1.1.1:53 2>/dev/null || true

      if ip link show trike-br0 >/dev/null 2>&1; then
        ip link set trike-br0 down || true
        ip link del trike-br0 || true
      fi

      for lf in mac.loop nt.loop; do
        if [[ -f "$STATE_DIR/$lf" ]]; then
          ldev="$(cat "$STATE_DIR/$lf")"
          [[ -n "$ldev" ]] && losetup -d "$ldev" 2>/dev/null || true
          rm -f "$STATE_DIR/$lf"
        fi
      done

      for sf in mac.snap nt.snap; do
        if [[ -f "$STATE_DIR/$sf" ]]; then
          spath="$(cat "$STATE_DIR/$sf")"
          [[ -n "$spath" ]] && rm -f "$spath" || true
          rm -f "$STATE_DIR/$sf"
        fi
      done

      rm -rf /run/trike-firmware "$STATE_DIR"
      ROOT_EOF
      echo "[trike-native] Stopped cleanly."
    '';
  };

  trikeNativeStart = pkgs.writeShellApplication {
    name = "trike-native-start";
    runtimeInputs = [
      pkgs.coreutils
      pkgs.gnugrep
      pkgs.iproute2
      pkgs.iptables
      pkgs.kmod
      pkgs.procps
      pkgs.util-linux
      pkgs.wl-clipboard
      trikeNativeStop
    ];
    text = ''
      set -euo pipefail

      if ! grep -qw 'trike.native=1' /proc/cmdline; then
        echo "ERROR: Refusing to load Trike kernel modules outside the 'NixOS - Trike' specialisation!" >&2
        echo "Reboot and choose 'NixOS - Trike' in GRUB first." >&2
        exit 1
      fi

      BUNDLE_DIR="''${TRIKE_BUNDLE_DIR:-$HOME/trikernel-live}"
      SHARE_DIR="''${TRIKE_SHARE_DIR:-$HOME/Shared}"
      MACOS_DISK="''${TRIKE_MACOS_DISK:-$BUNDLE_DIR/macos-tahoe-desktop.img}"
      NT_DISK="''${TRIKE_NT_DISK:-$BUNDLE_DIR/images/nt_seamless.img}"
      USE_MACOS=1
      USE_NT=1
      PERSISTENT=0
      XNU_INIT_MB=256
      NT_INIT_MB=128
      XNU_MAX_MB=0
      NT_MAX_MB=0
      XNU_CPU=4
      XNU_NCPUS=4
      NT_CPU=8
      NT_NCPUS=4
      FB_W=2560
      FB_H=1440
      CTL_PORT=17702

      while (($#)); do
        case "$1" in
          --no-macos) USE_MACOS=0; shift ;;
          --no-nt) USE_NT=0; shift ;;
          --persistent) PERSISTENT=1; shift ;;
          --xnu-ram) XNU_MAX_MB="$2"; shift 2 ;;
          --nt-ram) NT_MAX_MB="$2"; shift 2 ;;
          --xnu-init) XNU_INIT_MB="$2"; shift 2 ;;
          --nt-init) NT_INIT_MB="$2"; shift 2 ;;
          --fb) FB_W="''${2%x*}"; FB_H="''${2#*x}"; shift 2 ;;
          *)
            echo "Usage: trike-native-start [--no-macos] [--no-nt] [--persistent] [--xnu-ram MAX_MB] [--nt-ram MAX_MB] [--xnu-init MB] [--nt-init MB] [--fb WxH]" >&2
            exit 2
            ;;
        esac
      done

      if [[ -z "''${WAYLAND_DISPLAY:-}" ]]; then
        echo "ERROR: WAYLAND_DISPLAY is not set. Run trike-native-start from your Wayland desktop session." >&2
        exit 1
      fi

      RUN_DIR="''${XDG_RUNTIME_DIR:-/tmp}/trikernel-live"
      mkdir -p "$RUN_DIR" "$SHARE_DIR"
      echo "$CTL_PORT" > "''${XDG_RUNTIME_DIR:-/tmp}/trikernel-live.port"
      rm -f "$RUN_DIR/trikernel-wl.sock" "$RUN_DIR/trikernel-fsd.sock" "$RUN_DIR/trike-dmabuf.sock"

      echo "[trike-native] Bare-metal Trike on $(uname -r) (shared 12-thread CPU | macOS $XNU_NCPUS vCPUs | Windows $NT_NCPUS vCPUs)"
      echo "[trike-native] RAM: Dynamic Shared Pool (macOS init=''${XNU_INIT_MB} MiB, Windows init=''${NT_INIT_MB} MiB, grows/shrinks on demand with Linux + 512 MiB zero-copy SHM)"

      # Detect host theme (dark/light) for theme sync
      INIT_THEME="dark"
      if [[ -f "$HOME/.config/kdeglobals" ]] && grep -qi 'BreezeLight' "$HOME/.config/kdeglobals"; then
        INIT_THEME="light"
      fi

      # Prepare disk images (instant BTRFS CoW snapshots unless --persistent)
      MAC_BACKING=""
      NT_BACKING=""
      MAC_SNAP=""
      NT_SNAP=""
      if ((USE_MACOS)); then
        if [[ ! -f "$MACOS_DISK" ]]; then
          echo "ERROR: macOS disk not found: $MACOS_DISK" >&2
          exit 1
        fi
        if ((PERSISTENT)); then
          MAC_BACKING="$MACOS_DISK"
        else
          MAC_SNAP="$BUNDLE_DIR/.native-macos-snap-$$.img"
          cp --reflink=auto "$MACOS_DISK" "$MAC_SNAP"
          MAC_BACKING="$MAC_SNAP"
        fi
      fi
      if ((USE_NT)); then
        if [[ ! -f "$NT_DISK" ]]; then
          echo "ERROR: Windows NT disk not found: $NT_DISK" >&2
          exit 1
        fi
        if ((PERSISTENT)); then
          NT_BACKING="$NT_DISK"
        else
          NT_SNAP="$BUNDLE_DIR/.native-nt-snap-$$.img"
          cp --reflink=auto "$NT_DISK" "$NT_SNAP"
          NT_BACKING="$NT_SNAP"
        fi
      fi

      cleanup() {
        trap - ERR INT TERM
        trike-native-stop || true
      }
      trap cleanup ERR INT TERM

      # 1. Start host shared filesystem daemon
      "$BUNDLE_DIR/guest-bin/trikernel-fsd" "$SHARE_DIR" "$RUN_DIR/trikernel-fsd.sock" >"$RUN_DIR/host-fsd.log" 2>&1 &
      echo $! > "$RUN_DIR/fsd.pid"

      # 2. Start native trikernel-wl (direct /dev/fki-* zero-copy + DMA-BUF listener)
      TRIKERNEL_THEME="$INIT_THEME" \
      TRIKERNEL_WL_SOCK="$RUN_DIR/trikernel-wl.sock" \
      TRIKERNEL_WL_TCP_PORT="$CTL_PORT" \
      TRIKERNEL_FSD_SOCK="$RUN_DIR/trikernel-fsd.sock" \
      TRIKERNEL_DMABUF_SOCK="$RUN_DIR/trike-dmabuf.sock" \
      TRIKERNEL_THEME_STATE="$RUN_DIR/trikernel-theme" \
        "$BUNDLE_DIR/host-bin/trikernel-wl" >"$RUN_DIR/trikernel-wl.log" 2>&1 &
      echo $! > "$RUN_DIR/wl.pid"

      # 3. Load fki.ko, xnu.ko, nt.ko and set up L2 bridge as root
      # Avoid giant single-block CMA pre-reservation stall (allocate per-domain dynamically)
      RESERVE_MB=0
      ROOT_UUID="$(cat "$BUNDLE_DIR/firmware/macos-tahoe-desktop.uuid")"
      MOD_DIR="${trikeKmods}/lib/modules/${trikeKernelPackages.kernel.modDirVersion}/extra"
      if [[ ! -f "$MOD_DIR/fki.ko" ]]; then
        MOD_DIR="/run/booted-system/kernel-modules/lib/modules/$(uname -r)/extra"
      fi

      sudo bash -s \
        "$BUNDLE_DIR" "$MOD_DIR" "$RESERVE_MB" \
        "$USE_MACOS" "$MAC_BACKING" "$MAC_SNAP" "$XNU_INIT_MB" "$XNU_MAX_MB" "$XNU_CPU" "$XNU_NCPUS" "$ROOT_UUID" \
        "$USE_NT" "$NT_BACKING" "$NT_SNAP" "$NT_INIT_MB" "$NT_MAX_MB" "$NT_CPU" "$NT_NCPUS" \
        "$FB_W" "$FB_H" <<'ROOT_EOF'
      set -euo pipefail
      BUNDLE_DIR="$1"; MOD_DIR="$2"; RESERVE_MB="$3"
      USE_MACOS="$4"; MAC_BACKING="$5"; MAC_SNAP="$6"; XNU_INIT_MB="$7"; XNU_MAX_MB="$8"; XNU_CPU="$9"; XNU_NCPUS="''${10}"; ROOT_UUID="''${11}"
      USE_NT="''${12}"; NT_BACKING="''${13}"; NT_SNAP="''${14}"; NT_INIT_MB="''${15}"; NT_MAX_MB="''${16}"; NT_CPU="''${17}"; NT_NCPUS="''${18}"
      FB_W="''${19}"; FB_H="''${20}"

      STATE_DIR="/run/trike-native"
      mkdir -p "$STATE_DIR" /run/trike-firmware/xnu /run/trike-firmware/nt

      ln -sf "$BUNDLE_DIR/firmware/kc-x86_64.bin" /run/trike-firmware/xnu/kc.bin
      ln -sf "$BUNDLE_DIR/firmware/system.x86.trustcache.tc" /run/trike-firmware/xnu/system.trustcache
      for f in ntoskrnl.exe hal_fki.dll fki_disk.sys fastfat.sys SYSTEM SYSTEM_DESKTOP c_1252.nls c_437.nls l_intl.nls; do
        ln -sf "$BUNDLE_DIR/firmware/$f" "/run/trike-firmware/nt/$f"
      done
      echo -n "/run/trike-firmware" > /sys/module/firmware_class/parameters/path

      [[ -n "$MAC_SNAP" ]] && echo "$MAC_SNAP" > "$STATE_DIR/mac.snap"
      [[ -n "$NT_SNAP" ]] && echo "$NT_SNAP" > "$STATE_DIR/nt.snap"

      MAC_LOOP=""
      NT_LOOP=""
      if ((USE_MACOS)); then
        MAC_LOOP="$(losetup --find --show "$MAC_BACKING")"
        echo "$MAC_LOOP" > "$STATE_DIR/mac.loop"
      fi
      if ((USE_NT)); then
        NT_LOOP="$(losetup --find --show "$NT_BACKING")"
        echo "$NT_LOOP" > "$STATE_DIR/nt.loop"
      fi

      # Load FKI core with 512 MiB native bare-metal SHM (/dev/fki-ivshmem)
      # Guest DRAM is allocated dynamically from Linux's normal buddy pool (zero CMA).
      if [[ ! -d /sys/module/fki ]]; then
        insmod "$MOD_DIR/fki.ko" reserve_mb="$RESERVE_MB" native_shm_mb=512
      fi

      # Load macOS Tahoe (XNU) with dynamic shared RAM
      if ((USE_MACOS)) && [[ ! -d /sys/module/xnu ]]; then
        BOOTARGS="debug=0x8 serial=3 cpus=$XNU_NCPUS amfi_get_out_of_my_way=1 lp-sip0=0xfff panic_on_crash_disabled=1"
        insmod "$MOD_DIR/xnu.ko" \
          image=xnu/kc.bin mode=2 dyn_ram=1 init_mb="$XNU_INIT_MB" max_ram_mb="$XNU_MAX_MB" \
          disk="$MAC_LOOP" root_uuid="$ROOT_UUID" \
          trustcache=xnu/system.trustcache fb_width="$FB_W" fb_height="$FB_H" \
          bootargs="\"$BOOTARGS\"" async=1 cpu="$XNU_CPU" ncpus="$XNU_NCPUS"
      fi

      # Load Windows NT (LiberNT) with dynamic shared RAM
      if ((USE_NT)) && [[ ! -d /sys/module/nt ]]; then
        insmod "$MOD_DIR/nt.ko" \
          image=nt/ntoskrnl.exe hal=nt/hal_fki.dll disk_drv=nt/fki_disk.sys fs_drv=nt/fastfat.sys \
          hive=nt/SYSTEM_DESKTOP nls_ansi=nt/c_1252.nls nls_oem=nt/c_437.nls nls_uni=nt/l_intl.nls \
          disk="$NT_LOOP" dyn_ram=1 init_mb="$NT_INIT_MB" max_ram_mb="$NT_MAX_MB" \
          fb_width="$FB_W" fb_height="$FB_H" \
          stop_at_hal_init0=0 stop_at_phase1=0 async=1 cpu="$NT_CPU" ncpus="$NT_NCPUS"
      fi

      # Ensure device node permissions for the desktop user
      for _ in $(seq 1 40); do
        [[ -e /dev/fki-ivshmem ]] && break
        sleep 0.05
      done
      chmod 0666 /dev/fki-* /dev/xnu-* 2>/dev/null || true

      # Unified L2 bridge (trike-br0 = 10.0.2.2/24 + virtual DNS 10.0.2.3/24) with NixOS NAT
      ip link show trike-br0 >/dev/null 2>&1 || ip link add name trike-br0 type bridge
      ip addr replace 10.0.2.2/24 dev trike-br0
      ip addr replace 10.0.2.3/24 dev trike-br0
      ip link set trike-br0 up
      for iface in xnu0 nt0 trike-nt0; do
        if [[ -d "/sys/class/net/$iface" ]]; then
          ip link set "$iface" master trike-br0 up || true
        fi
      done
      # Forward QEMU/slirp default guest DNS 10.0.2.3:53 -> 1.1.1.1:53 (after nixos-nat-pre mark)
      iptables -t nat -C PREROUTING -i trike-br0 -d 10.0.2.3 -p udp --dport 53 -j DNAT --to-destination 1.1.1.1:53 2>/dev/null || \
        iptables -t nat -A PREROUTING -i trike-br0 -d 10.0.2.3 -p udp --dport 53 -j DNAT --to-destination 1.1.1.1:53
      iptables -t nat -C PREROUTING -i trike-br0 -d 10.0.2.3 -p tcp --dport 53 -j DNAT --to-destination 1.1.1.1:53 2>/dev/null || \
        iptables -t nat -A PREROUTING -i trike-br0 -d 10.0.2.3 -p tcp --dport 53 -j DNAT --to-destination 1.1.1.1:53
      ROOT_EOF

      # 4. Start Trike-GPU paravirtual Vulkan daemon on native /dev/fki-ivshmem (RTX 5060 zero-copy!)
      if [[ -e /dev/fki-ivshmem && -x "$BUNDLE_DIR/host-bin/trike-gpud" ]]; then
        TRIKE_VULKAN_LIB="${pkgs.vulkan-loader}/lib/libvulkan.so.1" \
          "$BUNDLE_DIR/host-bin/trike-gpud" \
            --ivshmem /dev/fki-ivshmem \
            --dmabuf-sock "$RUN_DIR/trike-dmabuf.sock" \
            >"$RUN_DIR/trike-gpud.log" 2>&1 &
        echo $! > "$RUN_DIR/gpud.pid"
      fi

      # 5. Start console log readers + macOS xnu-seamless/mac-launch.sh uploader
      if ((USE_NT)) && [[ -e /dev/fki-nt-chan0 ]]; then
        cat /dev/fki-nt-chan0 >"$RUN_DIR/nt-chan0.log" 2>&1 &
        echo $! > "$RUN_DIR/nt_cat.pid"
      fi

      if ((USE_MACOS)) && [[ -e /dev/xnu-chan0 ]]; then
        (
          exec 3<>/dev/xnu-chan0
          cat <&3 >"$RUN_DIR/macos-console.log" 2>&1 &
          CAT_PID=$!
          echo "$CAT_PID" > "$RUN_DIR/xnu_cat.pid"

          i=0
          while ((i < 600)); do
            if grep -qE "IOConsoleUsers|HID: Legacy shim|AppleKeyStore:.*unexpected session|bash-3\.2#|root#" "$RUN_DIR/macos-console.log" 2>/dev/null; then
              echo "[trike-native] macOS shell ready; uploading xnu-seamless + mac-launch.sh..."
              sleep 1
              printf '\nstty -echo; echo FKI_""TTY_READY\n' >&3
              u=0
              while ((u < 240)); do
                grep -q "FKI_TTY_READY" "$RUN_DIR/macos-console.log" 2>/dev/null && break
                sleep 0.25; u=$((u + 1))
              done

              tmp="/tmp/fki_upload_seam.b64"
              printf ": > %s\n" "$tmp" >&3
              sleep 0.1
              cnum=0; lcnt=0; buf=""
              while IFS= read -r line; do
                buf+="''${line}"$'\n'
                lcnt=$((lcnt + 1))
                if ((lcnt >= 8)); then
                  cnum=$((cnum + 1))
                  ack="CK_SEAM_''${cnum}_OK"
                  printf "cat <<'E' >> %s\n%sE\necho CK_\"\"SEAM_%s_OK\n" "$tmp" "$buf" "$cnum" >&3
                  u=0
                  while ((u < 600)); do
                    grep -q "$ack" "$RUN_DIR/macos-console.log" 2>/dev/null && break
                    sleep 0.05; u=$((u + 1))
                  done
                  buf=""; lcnt=0
                fi
              done < "$BUNDLE_DIR/firmware/xnu-seamless.gz.b64"
              if ((lcnt > 0)); then
                cnum=$((cnum + 1))
                ack="CK_SEAM_''${cnum}_OK"
                printf "cat <<'E' >> %s\n%sE\necho CK_\"\"SEAM_%s_OK\n" "$tmp" "$buf" "$cnum" >&3
                u=0
                while ((u < 600)); do
                  grep -q "$ack" "$RUN_DIR/macos-console.log" 2>/dev/null && break
                  sleep 0.05; u=$((u + 1))
                done
              fi
              printf "/usr/bin/base64 -D -i %s | /usr/bin/gunzip > /tmp/xnu-seamless && rm -f %s && echo FKI_\"\"SEAM_DONE\n" "$tmp" "$tmp" >&3
              u=0
              while ((u < 300)); do
                grep -q "FKI_SEAM_DONE" "$RUN_DIR/macos-console.log" 2>/dev/null && break
                sleep 0.1; u=$((u + 1))
              done
              echo "[trike-native] xnu-seamless uploaded ($cnum chunks)"

              printf ": > /tmp/mac-launch.sh\n" >&3
              sleep 0.1
              mc=0; ml=0; mbuf=""
              while IFS= read -r line; do
                mbuf+="''${line}"$'\n'
                ml=$((ml + 1))
                if ((ml >= 6)); then
                  mc=$((mc + 1))
                  mack="CK_ML_''${mc}_OK"
                  printf "cat <<'ML_EOF' >> /tmp/mac-launch.sh\n%sML_EOF\necho CK_\"\"ML_%s_OK\n" "$mbuf" "$mc" >&3
                  u=0
                  while ((u < 200)); do
                    grep -q "$mack" "$RUN_DIR/macos-console.log" 2>/dev/null && break
                    sleep 0.05; u=$((u + 1))
                  done
                  mbuf=""; ml=0
                fi
              done < "$BUNDLE_DIR/firmware/mac-launch.sh"
              if ((ml > 0)); then
                mc=$((mc + 1))
                mack="CK_ML_''${mc}_OK"
                printf "cat <<'ML_EOF' >> /tmp/mac-launch.sh\n%sML_EOF\necho CK_\"\"ML_%s_OK\n" "$mbuf" "$mc" >&3
                u=0
                while ((u < 200)); do
                  grep -q "$mack" "$RUN_DIR/macos-console.log" 2>/dev/null && break
                  sleep 0.05; u=$((u + 1))
                done
              fi
              printf "chmod 755 /tmp/mac-launch.sh && exec /bin/sh /tmp/mac-launch.sh\n" >&3
              echo "[trike-native] mac-launch.sh started ($mc chunks)"
              break
            fi
            sleep 0.5; i=$((i + 1))
          done
          wait "$CAT_PID" 2>/dev/null || true
        ) &
        echo $! > "$RUN_DIR/mac_upload.pid"
      fi

      echo "[trike-native] Live! Logs: $RUN_DIR/{trikernel-wl,trike-gpud,macos-console,nt-chan0}.log"
      echo "[trike-native] Launch apps with: $BUNDLE_DIR/host-bin/mac-run <App>  |  $BUNDLE_DIR/host-bin/win-run <App>"
      echo "[trike-native] Press Ctrl-C or run 'trike-native-stop' to unload cleanly."
      wait "$(cat "$RUN_DIR/wl.pid")"
    '';
  };
in
  delib.module {
    name = "navis";

    nixos.ifEnabled = {
      specialisation.trike.configuration = {
        system.nixos.tags = ["trike"];

        # Standard NixOS Linux 6.12 + matching RTX 5060 open driver + Trike kmods.
        # Default CachyOS EAC boot entry remains 100% untouched.
        boot = {
          kernelPackages = lib.mkOverride 40 trikeKernelPackages;
          extraModulePackages = [trikeKmods];
          kernelParams = lib.mkOverride 40 trikeKernelParams;
        };

        security.lsm = lib.mkOverride 40 [
          "landlock"
          "yama"
          "bpf"
        ];

        networking = {
          nat = {
            enable = true;
            internalInterfaces = ["trike-br0"];
          };
          firewall.trustedInterfaces = ["trike-br0"];
          networkmanager.unmanaged = [
            "interface-name:xnu0"
            "interface-name:nt0"
            "interface-name:trike-nt0"
            "interface-name:trike-br0"
          ];
        };

        services.udev.extraRules = ''
          KERNEL=="fki-*", MODE="0660", GROUP="users"
          KERNEL=="xnu-*", MODE="0660", GROUP="users"
        '';

        environment.systemPackages = [
          trikeNativeStart
          trikeNativeStop
        ];
      };
    };
  }
