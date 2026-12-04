{
  description = "Modular configuration of NixOS, Home Manager, and Nix-Darwin with Denix";

  inputs.tack-resolve = {
    url = "github:manic-systems/tack?dir=.tack";
    flake = false;
  };

  outputs = args: let
    inputs =
      (import args.tack-resolve {
        resolverDir = ./.tack;
        overrides = args.tackOverrides or {};
        flakeInputs = builtins.removeAttrs args ["tack-resolve"];
      })
      // {
        inherit (args) self;
      };
  in
    import ./outputs.nix inputs;
}
