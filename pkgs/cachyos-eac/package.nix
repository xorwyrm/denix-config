{
  lib,
  stdenvNoCC,
  runCommand,
  fetchurl,
  gnutar,
  zstd,
  sbsigntool,
}: let
  repoBase = "https://mirror.cachyos.org/repo/x86_64/cachyos";

  kernelVersion = "7.3.5";
  kernelRelease = "2";
  modDirVersion = "${kernelVersion}-${kernelRelease}-cachyos-eac";
  nvidiaVersion = "620.73.04";
  systemdBootVersion = "262.2_1-1";
  signingKeyVersion = "1-2";

  signingKeyPkg = fetchurl {
    url = "${repoBase}/cachyos-eac-signing-key-${signingKeyVersion}-any.pkg.tar.zst";
    hash = "sha256-qnr47+0KwggYoPxCMiFQckI3arqzJJusQVJN3ztLxI0=";
  };

  systemdBootPkg = fetchurl {
    url = "${repoBase}/systemd-boot-cachyos-signed-${systemdBootVersion}-x86_64.pkg.tar.zst";
    hash = "sha256-VVOov5qZydkkFEFOmRT7A1YIrr8AnDea8NNnJXqt/KY=";
  };

  kernelPkg = fetchurl {
    url = "${repoBase}/linux-cachyos-eac-${kernelVersion}-${kernelRelease}-x86_64.pkg.tar.zst";
    hash = "sha256-i5PoJSXsbmdX1rHY+yLGG0cJ+7YjmuqZEX6d+ZIHi/k=";
  };

  nvidiaOpenPkg = fetchurl {
    url = "${repoBase}/linux-cachyos-eac-nvidia-open-${kernelVersion}-${kernelRelease}-x86_64.pkg.tar.zst";
    hash = "sha256-HiU8372EjQTFLmm78gefNkCI6oF5v3FtxU/+POnTZb4=";
  };

  signingKey = stdenvNoCC.mkDerivation {
    pname = "cachyos-eac-signing-key";
    version = signingKeyVersion;
    src = signingKeyPkg;

    nativeBuildInputs = [
      gnutar
      zstd
    ];

    dontUnpack = true;
    dontConfigure = true;
    dontBuild = true;
    dontFixup = true;

    installPhase = ''
      runHook preInstall
      mkdir -p work "$out/share/cachyos-eac"
      tar --zstd -xf "$src" -C work
      install -m0644 work/usr/share/cachyos-eac/cachyos-eac-ca.crt "$out/share/cachyos-eac/cachyos-eac-ca.crt"
      install -m0644 work/usr/share/cachyos-eac/cachyos-eac-ca.der "$out/share/cachyos-eac/cachyos-eac-ca.der"
      runHook postInstall
    '';
  };

  caCert = "${signingKey}/share/cachyos-eac/cachyos-eac-ca.crt";
  caDer = "${signingKey}/share/cachyos-eac/cachyos-eac-ca.der";

  systemdBoot = stdenvNoCC.mkDerivation {
    pname = "systemd-boot-cachyos-signed";
    version = systemdBootVersion;
    src = systemdBootPkg;

    nativeBuildInputs = [
      gnutar
      zstd
      sbsigntool
    ];

    dontUnpack = true;
    dontConfigure = true;
    dontBuild = true;
    dontFixup = true;

    installPhase = ''
      runHook preInstall
      mkdir -p work "$out"
      tar --zstd -xf "$src" -C work
      install -m0644 \
        work/usr/lib/systemd/boot/efi/systemd-bootx64.efi.signed \
        "$out/systemd-bootx64.efi"

      sbverify --cert ${caCert} "$out/systemd-bootx64.efi"
      sigs="$(sbverify --list "$out/systemd-bootx64.efi" | grep -c '^signature')"
      if [[ "$sigs" -ne 1 ]]; then
        echo "expected exactly 1 signature on systemd-bootx64.efi, found $sigs" >&2
        exit 1
      fi
      runHook postInstall
    '';
  };

  # Pre-signed kernel and in-tree modules from CachyOS. Kept byte-for-byte
  # untouched (no stripping/fixup) so the CachyOS EAC Authenticode and PKCS#7
  # module signatures stay intact.
  kernel = stdenvNoCC.mkDerivation {
    pname = "linux-cachyos-eac";
    version = kernelVersion;
    src = kernelPkg;

    nativeBuildInputs = [
      gnutar
      zstd
      sbsigntool
    ];

    dontUnpack = true;
    dontConfigure = true;
    dontBuild = true;
    dontFixup = true;

    installPhase = ''
      runHook preInstall
      mkdir -p work "$out/lib/modules"
      tar --zstd -xf "$src" -C work

      src_mod="work/usr/lib/modules/${modDirVersion}"
      install -m0644 "$src_mod/vmlinuz" "$out/bzImage"

      sbverify --cert ${caCert} "$out/bzImage"
      sigs="$(sbverify --list "$out/bzImage" | grep -c '^signature')"
      if [[ "$sigs" -ne 1 ]]; then
        echo "expected exactly 1 signature on bzImage, found $sigs" >&2
        exit 1
      fi

      cp -a "$src_mod" "$out/lib/modules/${modDirVersion}"
      rm -f \
        "$out/lib/modules/${modDirVersion}/vmlinuz" \
        "$out/lib/modules/${modDirVersion}/pkgbase"
      # Satisfy nixpkgs' kmodigest hook in aggregateModules (the pre-signed
      # CachyOS bzImage already carries its own built-in module signing key).
      touch "$out/lib/modules/${modDirVersion}/modules.cer"
      runHook postInstall
    '';

    passthru = {
      inherit modDirVersion;
      target = "bzImage";
      version = kernelVersion;
      kernelAtLeast = lib.versionAtLeast kernelVersion;
      kernelOlder = lib.versionOlder kernelVersion;
      features = {
        efiBootStub = true;
        ia32Emulation = true;
        iwmmxt = false;
        needsCifsUtils = true;
      };
      buildDTBs = false;
      inherit configfile;
      config = {
        isSet = opt: lib.elem opt ["MODULES" "IA32_EMULATION" "IP_NF_MATCH_RPFILTER"];
        isYes = opt: lib.elem opt ["MODULES" "IA32_EMULATION"];
        isModule = opt: opt == "IP_NF_MATCH_RPFILTER";
        isEnabled = opt: lib.elem opt ["MODULES" "IA32_EMULATION" "IP_NF_MATCH_RPFILTER"];
      };
      # NixOS's kernel.nix applies `kernel.override` (for randstructSeed /
      # kernelPatches); the pre-signed binary kernel cannot be rebuilt.
      override = _: kernel;
      meta = {
        description = "Pre-signed CachyOS EAC Linux v2 kernel binary and modules";
        homepage = "https://wiki.cachyos.org/configuration/easy_anti_cheat/";
        platforms = ["x86_64-linux"];
      };
    };
  };

  # Extract the kernel's embedded IKCONFIG (.config) so NixOS modules such as
  # sysctl.nix (55-nixos-aslr-entropy.conf) can inspect kernel build options.
  configfile =
    runCommand "linux-cachyos-eac-config-${kernelVersion}"
    {
      nativeBuildInputs = [zstd];
    }
    ''
      try_extract() {
        local file="$1"
        local st ed
        st="$(grep -abo -m1 'IKCFG_ST' "$file" | cut -d: -f1 || true)"
        [[ -n "$st" ]] || return 1
        ed="$(grep -abo 'IKCFG_ED' "$file" | cut -d: -f1 | awk -v st="$st" '$1 > st + 8 { print $1; exit }')"
        [[ -n "$ed" ]] || return 1
        dd if="$file" iflag=skip_bytes,count_bytes skip="$((st + 8))" count="$((ed - st - 8))" bs=65536 status=none \
          | gzip -dc > "$out" || return 1
        grep -q '^CONFIG_' "$out"
      }

      if try_extract "${kernel}/bzImage"; then
        exit 0
      fi

      while IFS= read -r pos; do
        [[ -n "$pos" ]] || continue
        dd if="${kernel}/bzImage" iflag=skip_bytes skip="$pos" bs=65536 status=none \
          | zstd -d --stdout > vmlinux 2>/dev/null || true
        if [[ -s vmlinux ]] && try_extract vmlinux; then
          exit 0
        fi
      done < <(grep -abo $'\x28\xb5\x2f\xfd' "${kernel}/bzImage" | cut -d: -f1 || true)

      echo "failed to extract IKCONFIG from ${kernel}/bzImage" >&2
      exit 1
    '';

  nvidiaOpen = stdenvNoCC.mkDerivation {
    pname = "linux-cachyos-eac-nvidia-open";
    version = nvidiaVersion;
    src = nvidiaOpenPkg;

    nativeBuildInputs = [
      gnutar
      zstd
    ];

    dontUnpack = true;
    dontConfigure = true;
    dontBuild = true;
    dontFixup = true;

    installPhase = ''
      runHook preInstall
      mkdir -p work "$out/lib/modules/${modDirVersion}/extra"
      tar --zstd -xf "$src" -C work
      install -m0644 \
        work/usr/lib/modules/${modDirVersion}/extramodules/*.ko.zst \
        "$out/lib/modules/${modDirVersion}/extra/"
      for mod in "$out/lib/modules/${modDirVersion}/extra/"*.ko.zst; do
        touch "''${mod%.zst}.cer"
      done
      runHook postInstall
    '';

    meta = {
      description = "Pre-signed CachyOS NVIDIA open kernel modules for linux-cachyos-eac";
      homepage = "https://wiki.cachyos.org/configuration/easy_anti_cheat/";
      license = lib.licenses.mit;
      platforms = ["x86_64-linux"];
    };
  };
in {
  inherit
    caCert
    caDer
    kernel
    kernelVersion
    modDirVersion
    nvidiaOpen
    nvidiaVersion
    signingKey
    systemdBoot
    ;
}
