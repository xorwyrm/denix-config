{
  lib,
  stdenvNoCC,
  fetchurl,
  unzip,
}:
stdenvNoCC.mkDerivation (finalAttrs: {
  pname = "openmono-kinky";
  version = "1.001";

  src = fetchurl {
    url = "https://github.com/anomalyco/openmono/releases/download/v${finalAttrs.version}/OpenMonoKinky-${finalAttrs.version}.zip";
    hash = "sha256-sFRHL2l3DaDcaHwc+PfP/v/1cCXcESNc/uNlclV4p5Y=";
  };

  nativeBuildInputs = [unzip];

  dontConfigure = true;
  dontBuild = true;

  installPhase = ''
    runHook preInstall

    install -Dm444 ttf/*.ttf -t "$out/share/fonts/truetype"
    install -Dm444 OFL.txt -t "$out/share/doc/openmono-kinky"

    runHook postInstall
  '';

  meta = {
    description = "OpenMono Kinky monospace font family by Anomaly";
    homepage = "https://openmono.com/";
    license = lib.licenses.ofl;
    platforms = lib.platforms.all;
  };
})
