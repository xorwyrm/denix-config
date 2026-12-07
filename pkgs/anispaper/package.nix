{
  lib,
  stdenv,
  fetchFromGitHub,
  cmake,
  pkg-config,
  wayland-scanner,
  makeWrapper,
  coreutils,
  systemd,
  kdePackages,
  wayland,
  wayland-protocols,
  libGL,
  libglvnd,
  glew,
  freeglut,
  glm,
  mpv,
  libjpeg,
  zlib,
  SDL2,
  lz4,
  ffmpeg,
  libpulseaudio,
  freetype,
  dbus,
  libX11,
  libXrandr,
  libXinerama,
  libXcursor,
  libXi,
  libXxf86vm,
  xorgproto,
}:
stdenv.mkDerivation {
  pname = "anispaper";
  version = "0.2.0-unstable-2026-09-30";

  src = fetchFromGitHub {
    owner = "NixaXI";
    repo = "AnisPaper";
    rev = "e010a7987214e901d21abf57490d15fa768f35e4";
    hash = "sha256-/353Wplo3YtmFse3icLD58sYBgee2wtH3DdQCCHBgZI=";
  };

  nativeBuildInputs = [
    cmake
    pkg-config
    wayland-scanner
    makeWrapper
    kdePackages.wrapQtAppsHook
  ];

  buildInputs = [
    kdePackages.qtbase
    kdePackages.qtdeclarative
    kdePackages.qtwayland
    kdePackages.qtwebchannel
    kdePackages.qtwebengine
    kdePackages.kauth
    wayland
    wayland-protocols
    libGL
    libglvnd
    glew
    freeglut
    glm
    mpv
    libjpeg
    zlib
    SDL2
    lz4
    ffmpeg
    libpulseaudio
    freetype
    dbus
    libX11
    libXrandr
    libXinerama
    libXcursor
    libXi
    libXxf86vm
    xorgproto
  ];

  cmakeFlags = [
    (lib.cmakeBool "BUILD_TESTING" false)
    (lib.cmakeBool "ANISPAPER_ENABLE_SCENE_ENGINE" true)
  ];

  # Upstream vendored linux-wallpaperengine calls OpenGL 4.5 glGetnTexImage on
  # MPRIS track changes, which is a null GLEW pointer in its OpenGL 3.3 context.
  postPatch = ''
    substituteInPlace \
      third_party/linux-wallpaperengine/src/WallpaperEngine/Render/AlbumTexture.cpp \
      --replace-fail \
        'glGetnTexImage (GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, bufferSize, buffer);' \
        'if (glGetnTexImage) { glGetnTexImage (GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, bufferSize, buffer); } else { glGetTexImage (GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, buffer); }'
  '';

  postInstall = ''
    wrapProgram "$out/libexec/anispaper/anis-paperd-session-wrapper" \
      --prefix PATH : "${lib.makeBinPath [coreutils systemd]}"
  '';

  meta = {
    description = "Out-of-process live wallpaper engine for KDE Plasma 6 (Wallpaper Engine Scene & Video)";
    homepage = "https://github.com/NixaXI/AnisPaper";
    license = lib.licenses.gpl3Only;
    platforms = lib.platforms.linux;
    mainProgram = "anis-paper-ui";
  };
}
