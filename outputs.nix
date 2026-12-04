{denix, ...} @ inputs: let
  systems = ["x86_64-linux" "aarch64-linux" "aarch64-darwin"];
  forAllSystems = inputs.nixpkgs.lib.genAttrs systems;

  treefmtEval = forAllSystems (
    system:
      inputs.treefmt-nix.lib.evalModule (import inputs.nixpkgs {inherit system;}) {
        projectRootFile = "flake.nix";

        programs = {
          alejandra.enable = true;
          deadnix.enable = true;
          jsonfmt.enable = true;
          stylua.enable = true;
          taplo.enable = true;
        };
      }
  );

  mkConfigurations = moduleSystem:
    denix.lib.configurations {
      inherit moduleSystem;
      homeManagerUser = "marshall";

      paths = [
        ./hosts
        ./modules
        ./rices
      ];

      extensions = with denix.lib.extensions; [
        args
        (base.withConfig {
          args.enable = true;
        })
      ];

      specialArgs = {
        inherit inputs;
      };
    };
in {
  nixosConfigurations =
    inputs.nixpkgs.lib.getAttrs ["argo" "navis" "polaris"]
    (mkConfigurations "nixos");

  darwinConfigurations =
    inputs.nixpkgs.lib.getAttrs ["canis"]
    (mkConfigurations "darwin");

  formatter = forAllSystems (system: treefmtEval.${system}.config.build.wrapper);

  checks = forAllSystems (system: {
    formatting = treefmtEval.${system}.config.build.check inputs.self;
  });

  devShells = forAllSystems (
    system: let
      pkgs = import inputs.nixpkgs {inherit system;};
    in {
      default = pkgs.mkShellNoCC {
        packages = with pkgs; [
          alejandra
          git
          lua-language-server
          nh
          statix
          tack

          (writeScriptBin "build" ''
            nix fmt
            nh ${
              if stdenv.hostPlatform.isDarwin
              then "darwin"
              else "os"
            } switch
          '')
          (writeScriptBin "up" ''
            exec tack update "$@"
          '')
        ];

        env = {
          TACK_NIX_CONF_TOKENS = "1";
        };
      };
    }
  );
}
