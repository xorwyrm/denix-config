{
  delib,
  lib,
  ...
}: let
  lanIPv4 = "192.168.1.0/24";
in
  delib.module {
    name = "polaris";

    nixos.ifEnabled = {
      services.openssh.openFirewall = false;

      networking = {
        networkmanager = {
          # polaris-lan supplies 1.1.1.1/1.0.0.1 natively to systemd-resolved;
          # suppress the shared module's dispatcher script.
          insertNameservers = lib.mkForce [];
        };
        nftables.enable = true;

        firewall = {
          backend = "nftables";
          checkReversePath = "loose";

          # LAN services are deliberately IPv4-only here. enX0 also has
          # globally routable IPv6 addresses, so interface-scoped rules would
          # expose these ports to the internet.
          extraInputRules = ''
            ip saddr ${lanIPv4} tcp dport { 22, 139, 445, 1883, 2022, 8096, 8123, 8443, 8920 } accept
            iifname "eno1" ip saddr ${lanIPv4} tcp dport 8686 accept
            iifname "eno1" ip saddr ${lanIPv4} tcp dport 8737 accept
            ip saddr ${lanIPv4} udp dport { 137, 138, 1900, 7359, 60000-61000 } accept
          '';

          interfaces = {
            # Incus guests need the host-side dnsmasq listener for DNS and
            # DHCP, but do not otherwise get blanket access to host services.
            incusbr0 = {
              allowedTCPPorts = [53];
              allowedUDPPorts = [53 67];
            };

            tailscale0 = {
              # Direct SMB access to the music share over Tailscale, and T3
              # Code (3773), so the owner's other machines link to it here.
              allowedTCPPorts = [53 445 3773 8443 8686];
              allowedUDPPorts = [53];
            };
          };
        };
      };
    };
  }
