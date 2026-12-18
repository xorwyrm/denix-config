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
  trikeNvrmd = pkgs.callPackage ../../../pkgs/trike-nvrmd/package.nix {};
  # Keep the guest filesystem out of Plasma's removable-device list.
  trikeDiskRules = pkgs.writeTextFile {
    name = "trike-disk-rules";
    destination = "/lib/udev/rules.d/99-trike-disk.rules";
    text = ''
      SUBSYSTEM=="block", KERNEL=="loop[0-9]*", ENV{DEVTYPE}=="disk", ENV{ID_FS_LABEL}=="LIBERNT", ATTR{loop/backing_file}=="*/.native-nt-snap-*.img|*/images/nt_seamless.img", ENV{UDISKS_IGNORE}="1"
    '';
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
      for pf in wl.pid gpud.pid nvrmd.pid fsd.pid nfsd.pid clip_g2h.pid clip_h2g.pid mac_upload.pid xnu_cat.pid nt_cat.pid; do
        if [[ -f "$RUN_DIR/$pf" ]]; then
          pid="$(cat "$RUN_DIR/$pf" 2>/dev/null || true)"
          [[ -n "$pid" ]] && kill "$pid" 2>/dev/null || true
          rm -f "$RUN_DIR/$pf"
        fi
      done
      # Older trikernel-fsd builds ignored SIGTERM; never leave one holding the share or /dev/fki-nt-hostcall.
      pkill -KILL -x trikernel-fsd 2>/dev/null || true
      sleep 0.5

      # macOS keeps its disk between runs, so have it flush before XNU is unloaded.
      # trikernel-wl held /dev/xnu-chan1 until it was stopped above.
      if [[ -d /sys/module/xnu && -e /dev/xnu-chan1 ]] && exec 4<>/dev/xnu-chan1; then
        echo "[trike-native] Flushing the macOS disk..."
        # A macOS that panicked has closed the channel, and the write fails; one that
        # hangs stops reading it, and the write blocks once the ring is full.
        if timeout 5 bash -c "printf 'SYNC\\n' >&4" 2>/dev/null; then
          timeout 10 grep -q -m1 "ACK SYNC" <&4 || echo "[trike-native] warning: macOS did not confirm the flush"
        else
          echo "[trike-native] macOS is not responding (it may have panicked or hung); skipping the flush"
        fi
        exec 4>&-
      fi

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
      pkgs.findutils
      pkgs.gnugrep
      pkgs.iproute2
      pkgs.iptables
      pkgs.kmod
      pkgs.procps
      pkgs.unfs3
      pkgs.util-linux
      pkgs.wl-clipboard
      trikeNativeStop
      trikeNvrmd
    ];
    text = ''
      set -euo pipefail

      if ! grep -qw 'trike.native=1' /proc/cmdline; then
        echo "ERROR: Refusing to load Trike kernel modules outside the 'NixOS - Trike' specialisation!" >&2
        echo "Reboot and choose 'NixOS - Trike' in GRUB first." >&2
        exit 1
      fi

      BUNDLE_DIR="''${TRIKE_BUNDLE_DIR:-$HOME/trikernel-live}"
      SHARE_DIR="''${TRIKE_SHARE_DIR:-$HOME}"
      MACOS_DISK="''${TRIKE_MACOS_DISK:-$BUNDLE_DIR/macos-tahoe-desktop.img}"
      # macOS keeps its own disk (a reflinked copy of MACOS_DISK) and home here
      MAC_HOME="''${TRIKE_MACOS_HOME:-$HOME/Trike/macOS}"
      MAC_GUEST_DIR="$BUNDLE_DIR/macos-guest"
      NT_DISK="''${TRIKE_NT_DISK:-$BUNDLE_DIR/images/nt_seamless.img}"
      USE_MACOS=0 # macOS is opt-in (--macos) while it isn't in use
      USE_NT=1
      PERSISTENT=0
      MACOS_RESET=0
      MACOS_SNAPSHOT=0
      XNU_INIT_MB=1024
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
          --macos) USE_MACOS=1; shift ;;
          --no-macos) USE_MACOS=0; shift ;;
          --no-nt) USE_NT=0; shift ;;
          --persistent) PERSISTENT=1; shift ;;
          --macos-reset) MACOS_RESET=1; shift ;;
          --macos-snapshot) MACOS_SNAPSHOT=1; shift ;;
          --xnu-ram) XNU_MAX_MB="$2"; shift 2 ;;
          --nt-ram) NT_MAX_MB="$2"; shift 2 ;;
          --xnu-init) XNU_INIT_MB="$2"; shift 2 ;;
          --nt-init) NT_INIT_MB="$2"; shift 2 ;;
          --fb) FB_W="''${2%x*}"; FB_H="''${2#*x}"; shift 2 ;;
          *)
            echo "Usage: trike-native-start [--macos | --no-macos] [--no-nt] [--persistent] [--macos-reset] [--macos-snapshot] [--xnu-ram MAX_MB] [--nt-ram MAX_MB] [--xnu-init MB] [--nt-init MB] [--fb WxH]" >&2
            echo "  --persistent      boot Windows from its image in place instead of a throwaway copy" >&2
            echo "  --macos-reset     replace the macOS disk in $MAC_HOME with a fresh copy of the base image" >&2
            echo "  --macos-snapshot  boot a throwaway copy of the macOS disk" >&2
            exit 2
            ;;
        esac
      done

      if [[ -z "''${WAYLAND_DISPLAY:-}" ]]; then
        echo "ERROR: WAYLAND_DISPLAY is not set. Run trike-native-start from your Wayland desktop session." >&2
        exit 1
      fi

      # Starting over a loaded session would attach new daemons and disks to the
      # old kernels, including one that has crashed.
      if [[ -d /sys/module/xnu || -d /sys/module/nt ]]; then
        echo "ERROR: Trike from an earlier session is still loaded. Run trike-native-stop first." >&2
        exit 1
      fi

      RUN_DIR="''${XDG_RUNTIME_DIR:-/tmp}/trikernel-live"
      mkdir -p "$RUN_DIR" "$SHARE_DIR"
      echo "$CTL_PORT" > "''${XDG_RUNTIME_DIR:-/tmp}/trikernel-live.port"
      echo "$SHARE_DIR" > "$RUN_DIR/share.dir"
      rm -f "$RUN_DIR/trikernel-wl.sock" "$RUN_DIR/trikernel-fsd.sock" "$RUN_DIR/trike-dmabuf.sock"

      echo "[trike-native] Bare-metal Trike on $(uname -r) (shared 12-thread CPU | macOS $XNU_NCPUS vCPUs | Windows $NT_NCPUS vCPUs)"
      echo "[trike-native] RAM: Dynamic Shared Pool (macOS init=''${XNU_INIT_MB} MiB, Windows init=''${NT_INIT_MB} MiB, grows/shrinks on demand with Linux + 512 MiB zero-copy SHM)"

      # Detect host theme (dark/light) for theme sync
      INIT_THEME="dark"
      if [[ -f "$HOME/.config/kdeglobals" ]] && grep -qi 'BreezeLight' "$HOME/.config/kdeglobals"; then
        INIT_THEME="light"
      fi

      # Prepare disk images. macOS runs from its persistent disk; Windows from an
      # instant BTRFS CoW snapshot unless --persistent.
      MAC_BACKING=""
      NT_BACKING=""
      MAC_SNAP=""
      NT_SNAP=""
      if ((USE_MACOS)); then
        if [[ ! -f "$MACOS_DISK" ]]; then
          echo "ERROR: macOS disk not found: $MACOS_DISK" >&2
          exit 1
        fi
        if [[ ! -f "$MAC_GUEST_DIR/trike-boot.sh" ]]; then
          echo "ERROR: macOS guest files not found in $MAC_GUEST_DIR" >&2
          exit 1
        fi
        if [[ "$SHARE_DIR$MAC_GUEST_DIR" == *" "* ]]; then
          echo "ERROR: the share and bundle paths can't contain spaces (they go on the macOS boot line)" >&2
          exit 1
        fi
        MAC_DISK="$MAC_HOME/disk.img"
        mkdir -p "$MAC_HOME"
        if ((MACOS_RESET)); then rm -f "$MAC_DISK"; fi
        if [[ ! -f "$MAC_DISK" ]]; then
          echo "[trike-native] Creating the macOS disk at $MAC_DISK..."
          MAC_NEW="$MAC_HOME/.disk.img.new"
          rm -f "$MAC_NEW"
          cp --reflink=auto "$MACOS_DISK" "$MAC_NEW"
          # Install the Trike boot daemon. It runs the window agent and mounts the
          # host share, fetching updates to both from $MAC_GUEST_DIR over NFS.
          sudo bash -s "$MAC_NEW" "$MAC_GUEST_DIR" <<'ROOT_EOF'
      set -euo pipefail
      img="$1"; guest="$2"
      modprobe hfsplus
      loop="$(losetup --find --show --partscan "$img")"
      mnt="$(mktemp -d)"
      trap 'umount "$mnt" 2>/dev/null || true; losetup -d "$loop"; rmdir "$mnt"' EXIT
      for _ in $(seq 1 40); do
        [[ -b "''${loop}p1" ]] && break
        sleep 0.05
      done
      mount -t hfsplus -o rw,force "''${loop}p1" "$mnt"
      install -d -o 0 -g 0 -m 755 "$mnt/usr/local/trike"
      install -o 0 -g 0 -m 755 "$guest/trike-boot.sh" "$guest/trike-session.sh" "$guest/xnu-seamless" "$mnt/usr/local/trike/"
      if [[ -f "$guest/TrikeWindow.dylib" ]]; then
        install -o 0 -g 0 -m 755 "$guest/TrikeWindow.dylib" "$mnt/usr/local/trike/"
      fi
      # With the system's own daemons: launchd starts /Library/LaunchDaemons ~45 s later
      install -o 0 -g 0 -m 644 "$guest/org.trike.boot.plist" "$mnt/System/Library/LaunchDaemons/"
      # Trike's login session, which opens no Terminal, Dock or Finder
      install -o 0 -g 0 -m 755 "$guest/loginwindow" "$mnt/usr/local/bin/loginwindow"
      # The boot daemon owns the console; the old debug shell would compete for its input.
      rm -f "$mnt/Library/LaunchDaemons/xnulinux.shell.plist" "$mnt/System/Library/LaunchDaemons/xnulinux.shell.plist"
      ROOT_EOF
          mv "$MAC_NEW" "$MAC_DISK"
        fi
        if ((MACOS_SNAPSHOT)); then
          MAC_SNAP="$MAC_HOME/.snapshot-$$.img"
          cp --reflink=auto "$MAC_DISK" "$MAC_SNAP"
          MAC_BACKING="$MAC_SNAP"
        else
          MAC_BACKING="$MAC_DISK"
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
        "$FB_W" "$FB_H" "$SHARE_DIR" "$MAC_GUEST_DIR" <<'ROOT_EOF'
      set -euo pipefail
      BUNDLE_DIR="$1"; MOD_DIR="$2"; RESERVE_MB="$3"
      USE_MACOS="$4"; MAC_BACKING="$5"; MAC_SNAP="$6"; XNU_INIT_MB="$7"; XNU_MAX_MB="$8"; XNU_CPU="$9"; XNU_NCPUS="''${10}"; ROOT_UUID="''${11}"
      USE_NT="''${12}"; NT_BACKING="''${13}"; NT_SNAP="''${14}"; NT_INIT_MB="''${15}"; NT_MAX_MB="''${16}"; NT_CPU="''${17}"; NT_NCPUS="''${18}"
      FB_W="''${19}"; FB_H="''${20}"; SHARE_DIR="''${21}"; MAC_GUEST_DIR="''${22}"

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
        # The standalone launcher can run before the next NixOS switch.
        # Load the rule before losetup generates the first disk event.
        rule=99-trike-disk.rules
        if [[ ! -e "/etc/udev/rules.d/$rule" && ! -e "/run/udev/rules.d/$rule" ]]; then
          install -Dm644 "${trikeDiskRules}/lib/udev/rules.d/$rule" "/run/udev/rules.d/$rule"
          udevadm control --reload
        fi
        NT_LOOP="$(losetup --find --show "$NT_BACKING")"
        echo "$NT_LOOP" > "$STATE_DIR/nt.loop"
      fi

      # Load FKI core with 512 MiB native bare-metal SHM (/dev/fki-ivshmem)
      # Guest DRAM is allocated dynamically from Linux's normal buddy pool (zero CMA).
      if [[ ! -d /sys/module/fki ]]; then
        insmod "$MOD_DIR/fki.ko" reserve_mb="$RESERVE_MB" native_shm_mb=512 surface_uid="$SUDO_UID"
      fi

      # Each guest starts on dozens of 2 MiB blocks. When page cache fills RAM,
      # too few are free for compaction to assemble them, so drop clean cache first.
      if { ((USE_MACOS)) && [[ ! -d /sys/module/xnu ]]; } || { ((USE_NT)) && [[ ! -d /sys/module/nt ]]; }; then
        echo 1 > /proc/sys/vm/drop_caches
        echo 1 > /proc/sys/vm/compact_memory
      fi

      # Load macOS Tahoe (XNU) with dynamic shared RAM
      if ((USE_MACOS)) && [[ ! -d /sys/module/xnu ]]; then
        # trike_sys/trike_share: NFS exports the macOS boot daemon mounts from 10.0.2.2.
        # trike_sysver: version of the files in trike_sys; the daemon skips the
        # mount and copy when it already has this version.
        MAC_SYSVER="$(find "$MAC_GUEST_DIR" -type f -printf '%P %s %T@\n' | sort | sha1sum | cut -c1-12)"
        BOOTARGS="debug=0x8 serial=3 cpus=$XNU_NCPUS amfi_get_out_of_my_way=1 lp-sip0=0xfff panic_on_crash_disabled=1 nvaccel=1 trike_sys=$MAC_GUEST_DIR trike_sysver=$MAC_SYSVER trike_share=$SHARE_DIR"
        insmod "$MOD_DIR/xnu.ko" \
          image=xnu/kc.bin mode=2 dyn_ram=1 ram_mb="$XNU_INIT_MB" init_mb="$XNU_INIT_MB" max_ram_mb="$XNU_MAX_MB" \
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

      # macOS Metal: NVK in macOS reaches the RTX 5060 through this daemon
      if ((USE_MACOS)) && [[ -e /dev/xnu-hostcall ]]; then
        trike-nvrmd >"$RUN_DIR/trike-nvrmd.log" 2>&1 &
        echo $! > "$RUN_DIR/nvrmd.pid"
      fi

      # 5. NFS server for macOS on trike-br0: its boot files (read-only) and the
      #    shared folder it mounts at ~/Host
      if ((USE_MACOS)); then
        printf '%s 10.0.2.20(rw,insecure)\n%s 10.0.2.20(ro,insecure)\n' "$SHARE_DIR" "$MAC_GUEST_DIR" >"$RUN_DIR/macos-exports"
        unfsd -d -s -t -p -u -n 12049 -m 12049 -l 10.0.2.2 -e "$RUN_DIR/macos-exports" >"$RUN_DIR/macos-nfsd.log" 2>&1 &
        echo $! > "$RUN_DIR/nfsd.pid"
      fi

      # 6. Console log readers
      if ((USE_NT)) && [[ -e /dev/fki-nt-chan0 ]]; then
        cat /dev/fki-nt-chan0 >"$RUN_DIR/nt-chan0.log" 2>&1 &
        echo $! > "$RUN_DIR/nt_cat.pid"
      fi
      if ((USE_MACOS)) && [[ -e /dev/xnu-chan0 ]]; then
        cat /dev/xnu-chan0 >"$RUN_DIR/macos-console.log" 2>&1 &
        echo $! > "$RUN_DIR/xnu_cat.pid"
      fi

      echo "[trike-native] Live! Logs: $RUN_DIR/{trikernel-wl,trike-gpud,macos-console,nt-chan0}.log"
      echo "[trike-native] Launch apps with: mac-run <App>  |  win-run <App or path/to/file.exe>"
      echo "[trike-native] Press Ctrl-C or run 'trike-native-stop' to unload cleanly."
      wait "$(cat "$RUN_DIR/wl.pid")"
    '';
  };

  trikeWinRun = pkgs.writeShellApplication {
    name = "win-run";
    text = ''
      BUNDLE_DIR="''${TRIKE_BUNDLE_DIR:-$HOME/trikernel-live}"
      exec "$BUNDLE_DIR/host-bin/win-run" "$@"
    '';
  };

  trikeMacRun = pkgs.writeShellApplication {
    name = "mac-run";
    text = ''
      BUNDLE_DIR="''${TRIKE_BUNDLE_DIR:-$HOME/trikernel-live}"
      exec "$BUNDLE_DIR/host-bin/mac-run" "$@"
    '';
  };
in
  delib.module {
    name = "navis";

    nixos.ifEnabled = {
      # Keep CLI wrappers in PATH even if plain `nixos-rebuild switch` is run
      # without `--specialisation trike` (trike-native-start itself guards trike.native=1).
      environment.systemPackages = [
        trikeNativeStart
        trikeNativeStop
        trikeWinRun
        trikeMacRun
      ];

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

        services.udev.packages = [trikeDiskRules];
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
