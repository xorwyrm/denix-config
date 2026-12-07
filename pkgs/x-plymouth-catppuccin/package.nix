{
  lib,
  stdenvNoCC,
  librsvg,
  imagemagick,
  logoWidth ? 720,
  statusLines ? 5,
  accent ? "a6e3a1",
}: let
  palette = {
    SURFACE_ROOT = "1e1e2e"; # Catppuccin Mocha Base (matches Visor bg_color)
    SURFACE_DEFAULT = "313244"; # Surface0 (matches Visor blur_color)
    BORDER_DEFAULT = "45475a"; # Surface1 (progress bar trough)
    BORDER_CONTROL = "585b70"; # Surface2 (LUKS entry border)
    ACCENT = lib.removePrefix "#" accent; # Green #a6e3a1 (matches Visor highlight_color)
    TEXT_HEADING = "cdd6f4"; # Text (LUKS bullets & question text)
    TEXT_SECONDARY = "bac2de"; # Subtext1 (title, lock icon, LUKS prompt)
    TEXT_TERTIARY = "a6adc8"; # Subtext0 (fading systemd status lines)
    STATUS_WARNING = "f9e2af"; # Yellow (Caps Lock indicator)
  };

  scaled = factor: toString (logoWidth * factor / 614.0);
  padding = toString (logoWidth * 48 / 614);

  # Convert "1e1e2e" -> "0.117647, 0.117647, 0.180392" for Plymouth script API.
  channels = hex:
    lib.concatMapStringsSep ", " (
      i: toString (lib.fromHexString (builtins.substring i 2 hex) / 255.0)
    ) [0 2 4];

  substituteFlags = format:
    lib.concatStringsSep " " (
      lib.mapAttrsToList (name: hex: "--replace-quiet @${name}@ '${format hex}'") palette
    );
in
  assert lib.assertMsg (builtins.match "[0-9a-fA-F]{6}" palette.ACCENT != null) "accent must be a 6-digit hex color";
  assert lib.assertMsg (builtins.isInt statusLines && statusLines >= 0) "statusLines must be >= 0";
    stdenvNoCC.mkDerivation {
      pname = "x-plymouth-catppuccin";
      version = "0.1.0";

      src = ./src;

      nativeBuildInputs = [
        librsvg
        imagemagick
      ];

      dontConfigure = true;
      dontBuild = true;

      installPhase = ''
        runHook preInstall

        theme_dir="$out/share/plymouth/themes/x-plymouth-catppuccin"
        mkdir -p "$theme_dir"

        substitute x-plymouth-catppuccin.plymouth "$theme_dir/x-plymouth-catppuccin.plymouth" \
          --replace-fail @THEME_DIR@ "$theme_dir"
        substitute x-plymouth-catppuccin.script "$theme_dir/x-plymouth-catppuccin.script" \
          ${substituteFlags channels} \
          --replace-fail @STATUS_LINES@ ${toString statusLines}

        # Render the 6-color Catppuccin Mocha NixOS logo at 2x then scale cleanly
        # with padding for the soft glow falloff.
        rsvg-convert -w ${toString (logoWidth * 2)} nixos-logo-catppuccin.svg -o logo-source.png
        magick logo-source.png -trim +repage -resize ${toString logoWidth}x \
          -background none -gravity center \
          -extent "%[fx:w+2*${padding}]x%[fx:h+2*${padding}]" \
          "$theme_dir/logo.png"

        # Self-colored glow: blur the colored logo directly at two radii (matching
        # X-Plymouth's sigma=2 and sigma=15) and screen-composite them so each
        # pastel lambda glows in its own color and the wordmark glows soft white.
        magick \
          \( "$theme_dir/logo.png" -channel RGBA -blur 0x${scaled 2.5} \) \
          \( "$theme_dir/logo.png" -channel RGBA -blur 0x${scaled 17} \) \
          -compose screen -composite \
          -channel A -evaluate multiply 1.25 +channel \
          "$theme_dir/glow.png"

        for icon in entry bullet lock capslock; do
          substitute "icons/$icon.svg" "$icon.svg" ${substituteFlags (hex: "#${hex}")}
          rsvg-convert "$icon.svg" -o "$theme_dir/$icon.png"
        done

        magick -size 1x1 'xc:#${palette.BORDER_DEFAULT}' "$theme_dir/progress-trough.png"
        magick -size 1x1 'xc:#${palette.ACCENT}' "$theme_dir/progress-fill.png"

        if grep -n '@[A-Z_]*@' "$theme_dir/x-plymouth-catppuccin.script" "$theme_dir/x-plymouth-catppuccin.plymouth" *.svg; then
          echo "unfilled placeholder found" >&2
          exit 1
        fi

        runHook postInstall
      '';

      meta = {
        description = "Catppuccin Mocha NixOS Plymouth theme based on X-Plymouth";
        homepage = "https://github.com/x-tech-laboratories/X-Plymouth";
        license = lib.licenses.gpl3Only;
        platforms = lib.platforms.linux;
      };
    }
