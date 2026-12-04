{delib, ...}:
delib.module {
  name = "polaris";

  nixos.ifEnabled = {
    services = {
      # Polaris's own lookups stay on systemd-resolved (1.1.1.1/1.0.0.1 from
      # polaris-lan, plus MagicDNS for tailnet names). Only the Tailscale exit
      # node and tailnet DNS clients go through Blocky + Mullvad.
      resolved = {
        enable = true;
        # Polaris doesn't accept Tailscale DNS, so only tailnet names go to
        # MagicDNS. A delegate, unlike settings on tailscale0, isn't reset by
        # tailscaled.
        dnsDelegates.tailnet.Delegate = {
          DNS = "100.100.100.100";
          Domains = "~skate-altair.ts.net";
        };
      };

      # The shared lists live in modules/system/blocky.nix. Mullvad's resolvers
      # only answer plain DNS inside its tunnel; vpn.nix routes them there.
      blocky.settings = {
        # Tailscale only: host and Incus lookups bypass Blocky and Mullvad.
        ports.dns = [
          "100.92.239.38:53"
          "[fd7a:115c:a1e0::9137:ef26]:53"
        ];
        upstreams.groups.default = [
          "194.242.2.2"
          "2a07:e340::2"
        ];
        # Blocky looks up its list hosts through Mullvad over the tunnel.
        bootstrapDns = [
          {upstream = "194.242.2.2";}
          {upstream = "2a07:e340::2";}
        ];
      };
    };

    # It binds the tailnet addresses, so it waits for them.
    systemd.services.blocky = {
      after = ["tailscale-online.target"];
      wants = ["tailscale-online.target"];
    };
  };
}
