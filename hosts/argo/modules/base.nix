{
  config,
  delib,
  inputs,
  lib,
  pkgs,
  ...
}:
delib.module {
  name = "argo";

  options.argo = with delib; {
    enable = boolOption false;
  };

  nixos.ifEnabled = let
    username = config.myconfig.constants.username;
  in {
    sops = {
      defaultSopsFile = ../../../secrets/argo.yaml;
      age = {
        keyFile = "/var/lib/sops-nix/key.txt";
        sshKeyPaths = [];
      };
      gnupg.sshKeyPaths = [];
    };

    time.timeZone = "America/New_York";

    nix = {
      nixPath = ["nixpkgs=${inputs.nixpkgs}"];
      registry.nixpkgs.flake = inputs.nixpkgs;

      settings = {
        # Builds and their temporary trees go to the stripe, not RAM or the mirror.
        build-dir = "/scratch/nix-build";
        # Polaris builds here as nix-builder; agents run as marshall and stay untrusted.
        trusted-users = lib.mkForce ["root" "nix-builder"];
      };
    };

    users = {
      groups.nix-builder = {};
      users.nix-builder = {
        isSystemUser = true;
        group = "nix-builder";
        home = "/var/lib/nix-builder";
        createHome = true;
        shell = pkgs.bashInteractive;
        # Remote builds only: these keys can't open a shell.
        openssh.authorizedKeys.keys = map (key: ''restrict,command="${config.nix.package}/bin/nix-daemon --stdio" ${key}'') [
          "ssh-mldsa44-ed25519 AAAAE3NzaC1tbGRzYTQ0LWVkMjU1MTkAAAVAre2lXjmXwKisFwytZ/fEVYoLgisBB7vdj462bvSuNIb7tXux+GWmjnj3BrsCOrVLse4UGIe/HEy3tRNk3s+xVw7R1n1uOBEPDrq5E+r8Z5zQunSvMHTQo9sZkRqKcLl7WmJYnGoK+HwQZjWywa0TwXI+wai6AZA0THAA3HA9wI17CqlM8GIIGtYzNT1Fp3oKdRq6tl190W0dTpA3WvSsMRzZA1iDibuSTDIqV4qedfxdH2t8CQWXYnKBXDvR77MQEK2KjJtiV0tQ5NLN8rSrQxL4mTKyyqpi66JE749oeq8JzOPdsGCOBR3KoS3PQmuFA0dwRumU7QNtHXj2PS1Rm0KwuLqtfyWSxuEVeZocI9lVcXZZ2vp2NQs1lIlqgUd8R5END8wxuk1sHzUzeJTgwtt+oUsgCwjtXUkZLSQV9wDfhhxAmIv7NHG5/+23rdjBpw6ZIqkcjyt+dD7aOS2NVsdIIjzOHjLi81Jgka6s9xgipOr2374kzQPtmDjGx3+/M96nEYdsFTx61ZzbY+S51T2exIzY/XGiR2VPxGUV2P0fyDOEkhnWf2SHE9Q1ZrCZxYs0U58EitXCrbzrVvd8L/dG6+Fv7N9+390Blk3j/0Ynh7AULKOURNcb+F0kaSphkJhfeWJPNdjE28ZyhGIDWBx+dWXD3XAEhC9cTnY518OC/wC98wT5WoZO2/xVsT63hATDK/ICHI7umOLZCraaQq80AconBajF0DoBQ4sdcW7Hn8ylOuEIawgkg/n+St2NlcBuwVS0tNVFZxXLSk+0fwsdD0hO3yuFENj6b4f3Ry3o14YIuOK6TU02cOEUdjP+6JZGMbtuXlr28HUwlyG0M+03xdrXvMtLU+JuboCFO+yy0x06j73ECr2yijlNblQrGat5Oys3vSt3LDasJN2EEIO6vXBX/Og+s5gUTecp6zxJDh3RReUTN8JxsB1YLcc7rqqSrLYCImkBj712Rl4CeJAYHvwZLzEDaGJGNC97tDr0xoajI1pTNkryT9avAw6FWK4OR7h42elGNxPr9ViPCvfi8OXmwjqX9BJ3i6f/ZhEWoBTfJv0J3FjhCeA0hcs05sHvSnvP2dOoYmtKVTQpb2Ge3Uschg9FD8LQ/YmaGj0jSrDdqAvj02grCsUHwXb7bp+FouP11LA9kNjO6O7jm50UTxtrKSqIUvLtZkbaxBBm/RMcIZ38MCGT1dkUudKhqCaOBdJICYFXbH6bh6kjU+BmI3M+YB/FfWNzc1DuvmiJsJt2+JCUDQVfTaYAkY9mV1SvWhjaobrJbvRbB50DfEKAGXhMEZnUDfdCQBvPjDH15VMnC8idcZlDz8Hl/4nyg6FxdWkLmb/LCuLo3CmrU+0T0WpzZ2RN5X0ETxcbQgv4IO9fKSCOWr4ybYQrQGpVcF0eOX+0wNdT001JkrcSbz0LpVfJ5Qe0EGUuB2tKCFIL+WlhekHHYXtemjZcJ0l5+hpsq5yqU+nzzV6++oKk8TsS8UkYw5SLfgG8UIUS2q04XMLfSfK3A8iDVhkzVpu3nTOjZpjNe0s7gibtdy+4z/6sVdsUeM064PqAUgTxbeHcreR2YmrfB29cRyqPYdpVNiakg6GSYkkrLkuysgV4ChZsd60Ar1uHu4SQaezc+bkZHixVL5vG3sDBiIvYLITvg09XQb9y/GH7SWnP5qmKv9TdieZ9hCWvjE7Wre2ofR6OxcBfSaveqlIF57B5ZxpTWcPSCvSb0W/G16H8SiJvcmGoTaCitAOVxra98vOCH4kt/RjrePMvwl5ezedWB8r3 nix-builder@polaris-pq"
          "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIJe8dn/plNp53zGSzHTZjjrQbo94WWMZf7508agyIwQQ agenix"
        ];
      };
    };

    # Agents' baseline toolset, present in every shell and service.
    environment = {
      systemPackages = with pkgs; [
        android-tools
        curl
        fd
        gdb
        gh
        git
        git-lfs
        htop
        jq
        lldb
        local.stalwart-cli
        local.nodejs_24
        p7zip
        python3
        ripgrep
        rsync
        sqlite
        strace
        tmux
        unzip
        uv
        wget
        zip
      ];

      # Temporary files land on the stripe.
      sessionVariables.TMPDIR = "/scratch/tmp";
    };

    # Prebuilt binaries and `#!/usr/bin/env` scripts work without packaging.
    services.envfs.enable = true;

    # Caches on the stripe too, for login shells and user services (T3 and the
    # harnesses it starts) alike.
    home-manager.users.${username} = {
      xdg.cacheHome = "/scratch/cache/${username}";
      systemd.user.sessionVariables.TMPDIR = "/scratch/tmp";
    };

    systemd.tmpfiles.rules = [
      "d /scratch/tmp 1777 root root 10d"
      "d /scratch/cache 0755 root root - -"
      "d /scratch/cache/${username} 0700 ${username} users - -"
      "d /scratch/nix-build 0755 root root - -"
    ];

    virtualisation.docker = {
      enable = true;
      daemon.settings.data-root = "/scratch/docker";
    };

    services.tailscale.enable = true;
  };
}
