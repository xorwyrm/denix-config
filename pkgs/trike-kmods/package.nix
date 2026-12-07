{
  stdenv,
  kernel,
}:
stdenv.mkDerivation {
  pname = "trike-kmods";
  version = "0.1.0-${kernel.version}";

  src = ./src;

  nativeBuildInputs = kernel.moduleBuildDependencies;

  hardeningDisable = ["pic" "format"];

  buildPhase = ''
    runHook preBuild

    KDIR="${kernel.dev}/lib/modules/${kernel.modDirVersion}/build"
    MAKE_FLAGS=(
      -C "$KDIR"
      "ARCH=${stdenv.hostPlatform.linuxArch}"
      "KERNELRELEASE=${kernel.modDirVersion}"
    )

    make "''${MAKE_FLAGS[@]}" "M=$PWD/fki-ko" modules
    make "''${MAKE_FLAGS[@]}" "M=$PWD/xnu-ko" \
      "KBUILD_EXTRA_SYMBOLS=$PWD/fki-ko/Module.symvers" modules
    make "''${MAKE_FLAGS[@]}" "M=$PWD/nt-ko" \
      "KBUILD_EXTRA_SYMBOLS=$PWD/fki-ko/Module.symvers" modules

    runHook postBuild
  '';

  installPhase = ''
    runHook preInstall

    moddir="$out/lib/modules/${kernel.modDirVersion}/extra"
    install -Dm0644 fki-ko/fki.ko "$moddir/fki.ko"
    install -Dm0644 xnu-ko/xnu.ko "$moddir/xnu.ko"
    install -Dm0644 nt-ko/nt.ko "$moddir/nt.ko"
    # nixpkgs aggregateModules concatenates per-module .ko.cer files into modules.cer
    touch "$moddir/fki.ko.cer" "$moddir/xnu.ko.cer" "$moddir/nt.ko.cer"

    runHook postInstall
  '';

  meta = {
    description = "Trike multi-kernel FKI, XNU (macOS), and LiberNT (Windows) Linux kernel modules";
    platforms = ["x86_64-linux"];
  };
}
