{stdenv}:
# Linux side of Trike macOS Metal: answers the TrikeNVRM kext's NVIDIA RM
# escapes over /dev/xnu-hostcall using /dev/nvidiactl and /dev/nvidia0.
stdenv.mkDerivation {
  pname = "trike-nvrmd";
  version = "0.1.0";
  src = ./src;
  buildPhase = ''
    runHook preBuild
    $CC -O2 -Wall -Wextra -o trike-nvrmd trike-nvrmd.c -lpthread
    runHook postBuild
  '';
  installPhase = ''
    runHook preInstall
    install -Dm0755 trike-nvrmd "$out/bin/trike-nvrmd"
    runHook postInstall
  '';
  meta.mainProgram = "trike-nvrmd";
}
