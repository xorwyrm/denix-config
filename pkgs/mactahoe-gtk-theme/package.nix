{
  lib,
  stdenvNoCC,
  fetchFromGitHub,
  sassc,
}:
stdenvNoCC.mkDerivation {
  pname = "mactahoe-gtk-mocha";
  version = "0-unstable-2026-09-28";

  src = fetchFromGitHub {
    owner = "vinceliuice";
    repo = "MacTahoe-gtk-theme";
    rev = "1e45e19f510edb8cde18fa84d6cd5319f60b086b";
    hash = "sha256-6a42HU49N4ChSm4AyW7i6FYAIENZzDogpZzM51muCbg=";
  };

  nativeBuildInputs = [sassc];
  dontConfigure = true;

  # Compile the GTK entry points directly. Upstream's desktop installer
  # also manages shell themes and replaces files in the user's GTK config.
  postPatch = ''
    mv src/sass/_theme-options{,-temp}.scss
    mv src/sass/_gtk-base{,-temp}.scss
    substituteInPlace src/sass/_gtk-base-temp.scss \
      --replace-fail "theme: 'default'" "theme: 'green'" \
      --replace-fail "gnome_version: 'old'" "gnome_version: 'new'"

    # Negative margins on an empty AdwTabBox give it a minimum width of -6.
    substituteInPlace src/sass/gtk/apps/_libadwaita.scss \
      --replace-fail 'margin: 0 -3px;' 'margin: 0;'

    # GTK 3 derives widget states from these Sass colours. Modern libadwaita
    # also picks up the named colours supplied by the Catppuccin rice.
    substituteInPlace src/sass/_colors-palette.scss \
      --replace-fail '#79B757' '#a6e3a1' \
      --replace-fail '#ED5F5D' '#f38ba8' \
      --replace-fail '#E9873A' '#fab387' \
      --replace-fail '#2E7CF7' '#89b4fa'
    substituteInPlace src/sass/_colors.scss \
      --replace-fail '#242424' '#181825' \
      --replace-fail '#333333' '#1e1e2e' \
      --replace-fail '#dadada' '#cdd6f4' \
      --replace-fail '#dedede' '#cdd6f4' \
      --replace-fail '#afafaf' '#bac2de' \
      --replace-fail '#999999' '#a6adc8' \
      --replace-fail '#FDFDFD' '#cdd6f4' \
      --replace-fail '#3484e2' '#89b4fa' \
      --replace-fail '$light_fg_color;' '#11111b;'
  '';

  buildPhase = ''
    runHook preBuild
    for version in 3.0 4.0; do
      sassc -t expanded "src/main/gtk-$version/gtk-Dark.scss" "gtk-$version.css"
    done
    runHook postBuild
  '';

  installPhase = ''
    runHook preInstall
    theme="$out/share/themes/MacTahoe-Mocha"
    for version in 3.0 4.0; do
      dir="$theme/gtk-$version"
      install -Dm644 "gtk-$version.css" "$dir/gtk.css"
      ln -s gtk.css "$dir/gtk-dark.css"
      cp -r src/assets/gtk/common-assets/assets "$dir/"
      cp -r src/assets/gtk/scalable "$dir/assets/"
      cp -r src/assets/gtk/windows-assets/titlebutton "$dir/windows-assets"
      cp src/assets/gtk/thumbnails/thumbnail-Dark-green.png "$dir/thumbnail.png"
    done
    install -Dm644 COPYING "$out/share/licenses/mactahoe-gtk-mocha/COPYING"
    runHook postInstall
  '';

  meta = {
    description = "MacTahoe Dark for GTK 3 and GTK 4 with Catppuccin Mocha colours";
    homepage = "https://github.com/vinceliuice/MacTahoe-gtk-theme";
    license = lib.licenses.mit;
    platforms = lib.platforms.linux;
  };
}
