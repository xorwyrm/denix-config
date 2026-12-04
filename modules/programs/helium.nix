{
  delib,
  pkgs,
  ...
}:
delib.module {
  name = "programs.helium";

  options.programs.helium = with delib; {
    enable = boolOption false;
  };

  home.ifEnabled = let
    helium = pkgs.appimageTools.wrapType2 rec {
      pname = "helium";
      version = "0.12.1.1";

      src = pkgs.fetchurl {
        url = "https://github.com/imputnet/helium-linux/releases/download/${version}/${pname}-${version}-x86_64.AppImage";
        sha256 = "sha256-+UE+JqQtxbA5szPvAohapXlES21VBOdNsV6Ej1dRRfs=";
      };

      extraInstallCommands = let
        contents = pkgs.appimageTools.extract {inherit pname version src;};
      in ''
        install -m 444 -D ${contents}/${pname}.desktop -t $out/share/applications
        substituteInPlace $out/share/applications/${pname}.desktop \
          --replace 'Exec=AppRun' 'Exec=${pname}'
        cp -r ${contents}/usr/share/icons $out/share
      '';
    };
  in {
    home.packages = [helium];
  };
}
