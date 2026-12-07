{
  lib,
  stdenvNoCC,
  fetchurl,
  dpkg,
  sbsigntool,
}: let
  shimVersion = "1.59+15.8-0ubuntu2";
  grubVersion = "1.215+2.14-2ubuntu1";

  shimDeb = fetchurl {
    url = "https://launchpad.net/ubuntu/+archive/primary/+files/shim-signed_${shimVersion}_amd64.deb";
    hash = "sha256-+O1xzi2RowS21euEmX+EbzMbVUV4vALb/njhOtisgak=";
  };

  grubDeb = fetchurl {
    url = "https://launchpad.net/ubuntu/+archive/primary/+files/grub-efi-amd64-signed_${grubVersion}_amd64.deb";
    hash = "sha256-YD/n2wZWNHgNlXa6tI/OgUOgRRaXxb51ps2x9qXjkYg=";
  };
in
  stdenvNoCC.mkDerivation {
    pname = "ubuntu-signed-grub";
    version = grubVersion;

    dontUnpack = true;
    dontConfigure = true;
    dontBuild = true;
    dontFixup = true;

    nativeBuildInputs = [
      dpkg
      sbsigntool
    ];

    installPhase = ''
      runHook preInstall

      mkdir -p work/shim work/grub "$out/lib/efi"
      dpkg-deb -x ${shimDeb} work/shim
      dpkg-deb -x ${grubDeb} work/grub

      shim_efi="work/shim/usr/lib/shim/shimx64.efi.signed.latest"
      grub_efi="work/grub/usr/lib/grub/x86_64-efi-signed/grubx64.efi.signed"

      sbverify --list "$shim_efi" | grep -q 'Microsoft Corporation UEFI CA 2011'
      sbverify --list "$grub_efi" | grep -q 'Canonical Ltd\. Secure Boot Signing'

      install -m0644 "$shim_efi" "$out/lib/efi/shimx64.efi"
      install -m0644 "$grub_efi" "$out/lib/efi/grubx64.efi"

      runHook postInstall
    '';

    meta = {
      description = "Ubuntu Microsoft-signed shim and Canonical-signed GRUB 2.14 EFI binaries";
      platforms = ["x86_64-linux"];
      license = lib.licenses.gpl3Plus;
    };
  }
