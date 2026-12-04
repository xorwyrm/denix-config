{delib, ...}:
delib.module {
  name = "navis";

  nixos.ifEnabled = {
    sops = {
      defaultSopsFile = ../../../secrets/navis.yaml;
      # Activation runs before impermanence bind-mounts /persist, so read the
      # persisted post-quantum age identity directly.
      age = {
        keyFile = "/persist/var/lib/sops-nix/key.txt";
        sshKeyPaths = [];
      };
      gnupg.sshKeyPaths = [];

      secrets = {
        cifs = {};
        passwd = {};
        zipline_token = {
          owner = "marshall";
        };
      };
    };
  };
}
