{delib, ...}:
delib.module {
  name = "system.networking";

  options.system.networking = with delib; {
    enable = boolOption false;
    hostName = strOption "navis";
  };

  nixos.ifEnabled = {myconfig, ...}: {
    networking = {
      firewall.enable = true;
      hostName = myconfig.system.networking.hostName;
      # NetworkManager handles DHCP; running dhcpcd alongside it causes
      # duplicate IPs, competing default routes, and periodic route drops.
      useDHCP = false;
      dhcpcd.enable = false;

      networkmanager.enable = true;
    };

    # Use systemd-resolved so NetworkManager and Tailscale MagicDNS share
    # split DNS cleanly instead of fighting over /etc/resolv.conf.
    services.resolved.enable = true;
  };
}
