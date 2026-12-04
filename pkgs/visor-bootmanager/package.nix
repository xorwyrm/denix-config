{
  lib,
  stdenv,
  fetchFromGitHub,
  gnu-efi,
  gnumake,
  openmono-kinky,
  python3,
}: let
  pythonWithPillow = python3.withPackages (pythonPackages: [pythonPackages.pillow]);
in
  stdenv.mkDerivation {
    pname = "visor-bootmanager";
    version = "1.4";

    src = fetchFromGitHub {
      owner = "IO-ZetZor";
      repo = "Visor-BootManager";
      rev = "c0e559c725873efa8826a1ec9ee7c1385144794a";
      hash = "sha256-v0TVH0oM5D8y5L68Txgh16KV/H0SPPh2rKK4D5XghN0=";
    };

    nativeBuildInputs = [
      gnumake
      pythonWithPillow
    ];

    postPatch = ''
      substituteInPlace Makefile \
        --replace-fail 'font_jetbrains.c' 'font_openmono.c'
      substituteInPlace src/include/font.h \
        --replace-fail 'jetbrains_font' 'openmono_font'
      substituteInPlace src/gui.c \
        --replace-fail 'jetbrains_font' 'openmono_font' \
        --replace-fail "int is_jb = (name[0] == 'j' || name[0] == 'J');" "int is_openmono = (name[0] == 'o' || name[0] == 'O');" \
        --replace-fail 'if (!is_jb)' 'if (!is_openmono)' \
        --replace-fail "only the built-in 'jetbrains' font is available" "only the built-in 'openmono' font is available"
      python tools/bake_font.py \
        ${openmono-kinky}/share/fonts/truetype/OpenMonoKinky-Regular.ttf \
        128 \
        openmono \
        src/font_openmono.c
    '';

    makeFlags = [
      "ARCH=x86_64"
      "GNU_EFI_INC=${gnu-efi}/include/efi"
      "CRT0=${gnu-efi}/lib/crt0-efi-x86_64.o"
      "GNU_EFI_LIB=${gnu-efi}/lib/"
    ];

    installPhase = ''
      runHook preInstall

      install -Dm0644 visor_x64.efi "$out/lib/visor/visor_x64.efi"
      install -Dm0644 boot.conf.example "$out/share/visor/boot.conf.example"
      install -Dm0644 docs/boot.conf.schema.json "$out/share/visor/boot.conf.schema.json"
      cp -r assets/icons "$out/share/visor/icons"
      cp -r assets/backgrounds "$out/share/visor/backgrounds"
      install -Dm0644 assets/logo.png "$out/share/visor/logo.png"

      runHook postInstall
    '';

    meta = {
      description = "Minimal graphical UEFI boot manager";
      homepage = "https://github.com/IO-ZetZor/Visor-BootManager";
      license = lib.licenses.bsd2;
      platforms = ["x86_64-linux"];
    };
  }
