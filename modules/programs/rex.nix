{
  delib,
  inputs,
  lib,
  ...
}: let
  # navis's address on trike-br0, the bridge Trike's guests share with it.
  trikeHostAddress = "10.0.2.2";
in
  delib.module {
    name = "programs.rex";

    options.programs.rex = with delib; {
      enable = boolOption false;
      # Also serve Rex to Trike's Windows guest, at 10.0.2.2:7297.
      trike = boolOption false;
    };

    # The bridge only exists while Trike runs, but the server starts at login,
    # so it binds the bridge address before the address is there.
    nixos.ifEnabled = {myconfig, ...}:
      lib.mkIf myconfig.programs.rex.trike {
        boot.kernel.sysctl."net.ipv4.ip_nonlocal_bind" = 1;
      };

    home.ifEnabled = {myconfig, ...}: {
      imports = [inputs.rex.homeModules.default];

      # Runs the server as a user service; this also installs the rex command.
      services.rex = lib.mkMerge [
        {enable = true;}
        # A TCP listener can't tell who is calling, so anyone who reaches it has
        # full control of the server. Only Trike's guests can reach the bridge
        # address: the firewall closes the port everywhere else.
        (lib.mkIf myconfig.programs.rex.trike {
          extraListen = ["${trikeHostAddress}:7297"];
          allowAnonymous = true;
        })
      ];
    };
  }
