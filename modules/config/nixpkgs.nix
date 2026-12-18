{
  delib,
  inputs,
  ...
}: let
  # Security pin ahead of nixos-unstable (October 21, 2026). Remove it once the
  # pinned nixpkgs carries the fixed version.
  #
  # Node.js October 21 security release (Brotli decoder RCE, TLS hostname
  # bypasses): 24.22.1 is only in nixpkgs staging.
  overlay = final: prev: let
    nodejsPin = node: version: hash:
      node.overrideAttrs (_: {
        inherit version;
        src = prev.fetchurl {
          url = "https://nodejs.org/dist/v${version}/node-v${version}.tar.xz";
          inherit hash;
        };
      });
  in {
    entire = let
      # Entire 0.14.1 requires Go 1.27.5 until nixpkgs catches up.
      go = prev.buildPackages.go_1_27;
      compiler =
        if prev.lib.versionAtLeast go.version "1.27.5"
        then go
        else
          go.overrideAttrs (_: {
            version = "1.27.5";
            src = prev.fetchurl {
              url = "https://go.dev/dl/go1.27.5.src.tar.gz";
              hash = "sha256-cri6xmlmaxpycG8HA7q/iTbzFhg6/UzcR5rbKlmzR3k=";
            };
          });
      package = prev.entire.override {
        buildGo127Module = prev.buildGo127Module.override {go = compiler;};
      };
      pin = (builtins.fromJSON (builtins.readFile ../../.tack/pins.lock.json)).entire-src;
    in
      package.overrideAttrs (_: {
        inherit (pin) version;
        src = {
          outPath = inputs.entire-src;
          inherit (pin) rev tag;
        };
        vendorHash = "sha256-3ZK6+QVRwDMqW+0a9YFsxbNDYay3zRJ7o7hXE9MjYgs=";
      });

    # Post-quantum WireGuard handshakes (Noise IKhfs + ML-KEM-768) landed in
    # 1.106; pin ahead of nixos-unstable and drop once nixpkgs catches up.
    tailscale = prev.tailscale.overrideAttrs (finalAttrs: _: {
      version = "1.106.3";
      src = prev.fetchFromGitHub {
        owner = "tailscale";
        repo = "tailscale";
        tag = "v${finalAttrs.version}";
        hash = "sha256-xdNOzdp+ZI4y2zL4nYnvccFxq/cchQ+S3AG3Qwyf2/w=";
      };
      patches = [];
      vendorHash = "sha256-OtxkMh/cpH2wN0+yThIRCVgtTwzK7rCqDl0LDgrVEYg=";
    });

    # KDE Bug 529559: map CSD blur regions (e.g. Ghostty on GTK 4.24) from
    # surface to frame coordinates. Upstream fix for Plasma 6.8.4.
    kdePackages = prev.kdePackages.overrideScope (_: kprev: {
      kwin =
        if prev.lib.versionOlder kprev.kwin.version "6.8.4"
        then
          kprev.kwin.overrideAttrs (old: {
            patches =
              (old.patches or [])
              ++ [
                (prev.fetchurl {
                  url = "https://invent.kde.org/plasma/kwin/-/commit/66623b13a41c17e85cfef2246427b9cbb2bce571.patch";
                  hash = "sha256-tHWYXSWXe8Y2Fys+T3oGyc5ISSmaTwQ9Xs36l3d0fPs=";
                })
              ];
          })
        else kprev.kwin;
    });

    local = rec {
      nodejs_24 = nodejsPin prev.nodejs_24 "24.22.1" "sha256-T1N5eWKAza6wwvNY/QS2oWzE+336g7WoyRqdljtDUjE=";

      wrapper-v2 = prev.callPackage ../../pkgs/wrapper-v2/package.nix {};
      cobalt = prev.callPackage ../../pkgs/cobalt/package.nix {nodejs = nodejs_24;};
      jellyfin = prev.callPackage ../../pkgs/jellyfin/package.nix {
        inherit inputs;
        pkgs = prev;
      };
      jellyfin-animated-artwork = prev.callPackage ../../pkgs/jellyfin-animated-artwork/package.nix {};
      lidarr = prev.callPackage ../../pkgs/lidarr/package.nix {};
      lidarr-gamdl-bridge = prev.callPackage ../../pkgs/lidarr-gamdl-bridge/package.nix {};
      lidarr-plugin-slskd = prev.callPackage ../../pkgs/lidarr-plugin-slskd/package.nix {};
      mullvad-upgrade-tunnel = prev.callPackage ../../pkgs/mullvad-upgrade-tunnel/package.nix {};
      rip2 = prev.callPackage ../../pkgs/rip2/package.nix {};
      slskd = prev.callPackage ../../pkgs/slskd/package.nix {};
      stalwart = prev.callPackage ../../pkgs/stalwart/package.nix {};
      stalwart-cli = prev.callPackage ../../pkgs/stalwart-cli/package.nix {};
      tailrpproxy = prev.callPackage ../../pkgs/tailrpproxy/package.nix {};
      xorwyrm-ssh = prev.callPackage ../../pkgs/xorwyrm-ssh/package.nix {};
      openmono-kinky = prev.callPackage ../../pkgs/openmono-kinky/package.nix {};
      trmnl-panels = prev.callPackage ../../pkgs/trmnl-panels/package.nix {};
      x-plymouth-catppuccin = prev.callPackage ../../pkgs/x-plymouth-catppuccin/package.nix {};
      cachyos-eac = prev.callPackage ../../pkgs/cachyos-eac/package.nix {};
      ubuntu-signed-grub = prev.callPackage ../../pkgs/ubuntu-signed-grub/package.nix {};
      anispaper = prev.callPackage ../../pkgs/anispaper/package.nix {};
      kwin-effects-glass = final.kdePackages.callPackage ../../pkgs/kwin-effects-glass/package.nix {};
      wavetask = final.kdePackages.callPackage ../../pkgs/wavetask/package.nix {};
      epic-games-launcher = prev.callPackage ../../pkgs/epic-games-launcher/package.nix {};
      # The zen kernel has no legacy iptables backend; Waydroid's network
      # script needs its nftables variant.
      waydroid-nvidia = prev.callPackage ../../pkgs/waydroid-nvidia/package.nix {
        waydroid = prev.waydroid-nftables;
      };
    };
  };
in
  delib.module {
    name = "nixpkgs";

    nixos.always.nixpkgs = {
      config.allowUnfree = true;
      overlays = [overlay];
    };

    darwin.always.nixpkgs = {
      config.allowUnfree = true;
      overlays = [overlay];
    };
  }
