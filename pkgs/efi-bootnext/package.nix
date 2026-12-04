{
  lib,
  stdenv,
  gnu-efi,
  openssl,
  sbsigntool,
  targetBootLabel ? "NixOS",
  binaryName ? "bootnext-nixos.efi",
}:
stdenv.mkDerivation {
  pname = "efi-bootnext";
  version = "1.0";

  src = ./.;

  nativeBuildInputs = [
    openssl
    sbsigntool
  ];

  buildPhase = ''
    runHook preBuild

    $CC \
      -ffreestanding -fno-stack-protector -fno-strict-aliasing \
      -fno-asynchronous-unwind-tables -fno-unwind-tables \
      -fcf-protection=none -fno-PIE -fpic -fshort-wchar \
      -mno-red-zone -DGNU_EFI_USE_MS_ABI \
      -Wall -Wextra -Werror -O2 \
      -I${gnu-efi}/include/efi \
      -I${gnu-efi}/include/efi/x86_64 \
      -DTARGET_BOOT_LABEL='L"${targetBootLabel}"' \
      -c bootnext.c -o bootnext.o

    $CC \
      -nostdlib -shared \
      -Wl,-znocombreloc -Wl,-z,notext -Wl,-Bsymbolic \
      -Wl,-T,${gnu-efi}/lib/elf_x86_64_efi.lds \
      -L ${gnu-efi}/lib \
      ${gnu-efi}/lib/crt0-efi-x86_64.o \
      bootnext.o \
      -lefi -lgnuefi \
      -o bootnext.so

    objcopy \
      -j .text -j .sdata -j .data -j .rodata -j .dynamic \
      -j .dynsym -j .dynstr -j .rel* -j .rela* -j .reloc \
      -O pei-x86-64 --subsystem=10 \
      bootnext.so ${lib.escapeShellArg binaryName}

    runHook postBuild
  '';

  doCheck = true;
  checkPhase = ''
    runHook preCheck

    openssl req -new -x509 -newkey rsa:2048 -nodes \
      -keyout test.key -out test.crt -subj "/CN=test" -days 1 2>/dev/null
    sbsign --key test.key --cert test.crt --output test-signed.efi ${lib.escapeShellArg binaryName}
    sbverify --cert test.crt test-signed.efi

    runHook postCheck
  '';

  installPhase = ''
    runHook preInstall
    install -Dm0644 ${lib.escapeShellArg binaryName} "$out/lib/efi-bootnext/${binaryName}"
    runHook postInstall
  '';

  dontStrip = true;
  dontPatchELF = true;

  meta = {
    description = "Minimal UEFI BootNext trampoline for clean TPM PCR 7 handoff";
    platforms = ["x86_64-linux"];
  };
}
