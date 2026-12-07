{
  config,
  delib,
  pkgs,
  ...
}: let
  # Mullvad us-nyc-wg-001, New York NY.
  mullvadPeerPubkey = "8kBm0P9xz3cXVn3so1czm5mLv0dEcrM6vFCOlozQ7Hk=";
  mullvadApiIP = "10.64.0.1";
  wgIface = "wg-mullvad";
  wgTable = "51820";

  # Block all traffic over wg-mullvad except Mullvad's in-tunnel PQ negotiation
  # API (10.64.0.1) while the interface is on its un-upgraded classical key, so
  # tailnet exit-node traffic and Blocky DNS never traverse a classical tunnel
  # and never fall back to the ISP route.
  addPqGuard = ''
    ${pkgs.iptables}/bin/iptables -C OUTPUT -o ${wgIface} ! -d ${mullvadApiIP}/32 -j DROP 2>/dev/null \
      || ${pkgs.iptables}/bin/iptables -I OUTPUT 1 -o ${wgIface} ! -d ${mullvadApiIP}/32 -j DROP
    ${pkgs.iptables}/bin/iptables -C FORWARD -o ${wgIface} -j DROP 2>/dev/null \
      || ${pkgs.iptables}/bin/iptables -I FORWARD 1 -o ${wgIface} -j DROP
    ${pkgs.iptables}/bin/ip6tables -C OUTPUT -o ${wgIface} -j DROP 2>/dev/null \
      || ${pkgs.iptables}/bin/ip6tables -I OUTPUT 1 -o ${wgIface} -j DROP
    ${pkgs.iptables}/bin/ip6tables -C FORWARD -o ${wgIface} -j DROP 2>/dev/null \
      || ${pkgs.iptables}/bin/ip6tables -I FORWARD 1 -o ${wgIface} -j DROP
  '';

  delPqGuard = ''
    ${pkgs.iptables}/bin/iptables -D OUTPUT -o ${wgIface} ! -d ${mullvadApiIP}/32 -j DROP 2>/dev/null || true
    ${pkgs.iptables}/bin/iptables -D FORWARD -o ${wgIface} -j DROP 2>/dev/null || true
    ${pkgs.iptables}/bin/ip6tables -D OUTPUT -o ${wgIface} -j DROP 2>/dev/null || true
    ${pkgs.iptables}/bin/ip6tables -D FORWARD -o ${wgIface} -j DROP 2>/dev/null || true
  '';
in
  delib.module {
    name = "polaris";

    nixos.ifEnabled = {
      sops.secrets.mullvad_private_key = {
        owner = "root";
        mode = "0400";
      };

      services.tailscale = {
        enable = true;
        # No subnet routes. tailscale set leaves prefs it isn't given alone, so
        # this has to say so to drop a route once advertised (10.100.0.53, now
        # only for Incus guests).
        extraSetFlags = ["--accept-dns=false" "--advertise-exit-node" "--advertise-routes="];
        openFirewall = true;
        useRoutingFeatures = "server";
      };

      # Traffic accepted by this proxy becomes Polaris-originated traffic, so
      # it follows the normal ISP route instead of the wg-mullvad policy route
      # used for packets forwarded from Tailscale clients.
      services.microsocks = {
        enable = true;
        ip = "100.92.239.38";
        port = 1080;
      };

      networking.firewall.interfaces.tailscale0.allowedTCPPorts = [1080];

      # It binds the tailnet address, so it waits for it. It only wants
      # tailscaled: the bound socket outlasts a tailscaled restart.
      systemd.services.microsocks = {
        after = ["tailscale-online.target"];
        wants = ["tailscale-online.target"];
      };

      networking.wireguard.interfaces.${wgIface} = {
        ips = [
          "10.65.182.233/32"
          "fc00:bbbb:bbbb:bb01::2:b6e8/128"
        ];
        privateKeyFile = config.sops.secrets.mullvad_private_key.path;
        table = wgTable;

        peers = [
          {
            publicKey = mullvadPeerPubkey;
            allowedIPs = ["0.0.0.0/0" "::/0"];
            endpoint = "23.165.56.3:51820";
            persistentKeepalive = 25;
          }
        ];

        postSetup = ''
          ${addPqGuard}
          ${pkgs.iproute2}/bin/ip rule add to 194.242.2.2/32 table ${wgTable} priority 9999 2>/dev/null || true
          ${pkgs.iproute2}/bin/ip -6 rule add to 2a07:e340::2/128 table ${wgTable} priority 9999 2>/dev/null || true
          ${pkgs.iproute2}/bin/ip rule add from 100.64.0.0/10 table ${wgTable} priority 10000 2>/dev/null || true
          ${pkgs.iproute2}/bin/ip -6 rule add from fd7a:115c:a1e0::/48 table ${wgTable} priority 10000 2>/dev/null || true
          ${pkgs.iptables}/bin/iptables -t nat -C PREROUTING -i tailscale0 -p udp --dport 53 -j REDIRECT --to-ports 53 2>/dev/null \
            || ${pkgs.iptables}/bin/iptables -t nat -A PREROUTING -i tailscale0 -p udp --dport 53 -j REDIRECT --to-ports 53
          ${pkgs.iptables}/bin/iptables -t nat -C PREROUTING -i tailscale0 -p tcp --dport 53 -j REDIRECT --to-ports 53 2>/dev/null \
            || ${pkgs.iptables}/bin/iptables -t nat -A PREROUTING -i tailscale0 -p tcp --dport 53 -j REDIRECT --to-ports 53
          ${pkgs.iptables}/bin/ip6tables -t nat -C PREROUTING -i tailscale0 -p udp --dport 53 -j REDIRECT --to-ports 53 2>/dev/null \
            || ${pkgs.iptables}/bin/ip6tables -t nat -A PREROUTING -i tailscale0 -p udp --dport 53 -j REDIRECT --to-ports 53
          ${pkgs.iptables}/bin/ip6tables -t nat -C PREROUTING -i tailscale0 -p tcp --dport 53 -j REDIRECT --to-ports 53 2>/dev/null \
            || ${pkgs.iptables}/bin/ip6tables -t nat -A PREROUTING -i tailscale0 -p tcp --dport 53 -j REDIRECT --to-ports 53
          ${pkgs.iptables}/bin/iptables -t nat -C POSTROUTING -s 100.64.0.0/10 -o ${wgIface} -j MASQUERADE 2>/dev/null \
            || ${pkgs.iptables}/bin/iptables -t nat -A POSTROUTING -s 100.64.0.0/10 -o ${wgIface} -j MASQUERADE
          ${pkgs.iptables}/bin/ip6tables -t nat -C POSTROUTING -s fd7a:115c:a1e0::/48 -o ${wgIface} -j MASQUERADE 2>/dev/null \
            || ${pkgs.iptables}/bin/ip6tables -t nat -A POSTROUTING -s fd7a:115c:a1e0::/48 -o ${wgIface} -j MASQUERADE
        '';

        postShutdown = ''
          ${pkgs.iproute2}/bin/ip rule del to ${mullvadApiIP}/32 table ${wgTable} priority 9998 2>/dev/null || true
          ${pkgs.iproute2}/bin/ip rule del to 194.242.2.2/32 table ${wgTable} priority 9999 2>/dev/null || true
          ${pkgs.iproute2}/bin/ip -6 rule del to 2a07:e340::2/128 table ${wgTable} priority 9999 2>/dev/null || true
          ${pkgs.iproute2}/bin/ip rule del from 100.64.0.0/10 table ${wgTable} priority 10000 2>/dev/null || true
          ${pkgs.iproute2}/bin/ip -6 rule del from fd7a:115c:a1e0::/48 table ${wgTable} priority 10000 2>/dev/null || true
          ${pkgs.iptables}/bin/iptables -t nat -D PREROUTING -i tailscale0 -p udp --dport 53 -j REDIRECT --to-ports 53 2>/dev/null || true
          ${pkgs.iptables}/bin/iptables -t nat -D PREROUTING -i tailscale0 -p tcp --dport 53 -j REDIRECT --to-ports 53 2>/dev/null || true
          ${pkgs.iptables}/bin/ip6tables -t nat -D PREROUTING -i tailscale0 -p udp --dport 53 -j REDIRECT --to-ports 53 2>/dev/null || true
          ${pkgs.iptables}/bin/ip6tables -t nat -D PREROUTING -i tailscale0 -p tcp --dport 53 -j REDIRECT --to-ports 53 2>/dev/null || true
          ${pkgs.iptables}/bin/iptables -t nat -D POSTROUTING -s 100.64.0.0/10 -o ${wgIface} -j MASQUERADE 2>/dev/null || true
          ${pkgs.iptables}/bin/ip6tables -t nat -D POSTROUTING -s fd7a:115c:a1e0::/48 -o ${wgIface} -j MASQUERADE 2>/dev/null || true
          ${delPqGuard}
        '';
      };

      systemd = {
        # Negotiate a post-quantum ephemeral peer (Classic McEliece + ML-KEM-1024
        # PSK) with Mullvad's relay over 10.64.0.1:1337 once the peer and route
        # exist, then lift the fail-closed PQ guard.
        services.wg-mullvad-pq = {
          description = "Upgrade wg-mullvad to a post-quantum Mullvad ephemeral peer";
          bindsTo = ["wireguard-${wgIface}.target"];
          partOf = ["wireguard-${wgIface}.service"];
          after = ["wireguard-${wgIface}.target" "network-online.target"];
          wants = ["network-online.target"];
          wantedBy = ["multi-user.target" "wireguard-${wgIface}.target"];

          serviceConfig = {
            Type = "oneshot";
            RemainAfterExit = true;
          };

          script = ''
            set -euo pipefail

            wg=${pkgs.wireguard-tools}/bin/wg
            ip=${pkgs.iproute2}/bin/ip
            upgrade=${pkgs.local.mullvad-upgrade-tunnel}/bin/mullvad-upgrade-tunnel

            ${addPqGuard}

            cleanup() {
              "$ip" rule del to ${mullvadApiIP}/32 table ${wgTable} priority 9998 2>/dev/null || true
            }
            trap cleanup EXIT

            "$ip" rule add to ${mullvadApiIP}/32 table ${wgTable} priority 9998 2>/dev/null || true

            # Always start from the registered base key so restarts (e.g. after a
            # relay reboot forgets our ephemeral peer) re-negotiate cleanly.
            "$wg" set ${wgIface} \
              private-key ${config.sops.secrets.mullvad_private_key.path} \
              peer ${mullvadPeerPubkey} preshared-key /dev/null

            upgraded=0
            for attempt in 1 2 3 4 5; do
              if "$upgrade" -wg-interface ${wgIface} -kem cme-mlkem; then
                upgraded=1
                break
              fi
              echo "wg-mullvad-pq: attempt $attempt failed; retrying in 3s" >&2
              sleep 3
            done

            if (( !upgraded )); then
              echo "wg-mullvad-pq: failed to negotiate PQ PSK; leaving tunnel fail-closed" >&2
              exit 1
            fi

            psk="$("$wg" show ${wgIface} preshared-keys | ${pkgs.gawk}/bin/awk '{print $2; exit}')"
            if [[ -z "$psk" || "$psk" == "(none)" ]]; then
              echo "wg-mullvad-pq: no preshared key installed after upgrade; leaving tunnel fail-closed" >&2
              exit 1
            fi

            ${delPqGuard}
            echo "wg-mullvad-pq: post-quantum PSK (cme-mlkem) active on ${wgIface}"
          '';
        };

        # Ephemeral peers are held in memory by Mullvad's relay and lost if the
        # relay reboots. Check every 2 minutes that a PQ PSK is installed and
        # handshakes are current; re-negotiate if not.
        services.wg-mullvad-pq-watchdog = {
          description = "Ensure wg-mullvad maintains an active post-quantum ephemeral peer";
          after = ["wireguard-${wgIface}.target" "wg-mullvad-pq.service"];
          requires = ["wireguard-${wgIface}.target"];

          serviceConfig.Type = "oneshot";

          script = ''
            set -euo pipefail

            wg=${pkgs.wireguard-tools}/bin/wg
            systemctl=${pkgs.systemd}/bin/systemctl

            if ! "$systemctl" is-active --quiet wg-mullvad-pq.service; then
              echo "wg-mullvad-pq-watchdog: wg-mullvad-pq is not active; restarting"
              exec "$systemctl" restart wg-mullvad-pq.service
            fi

            psk="$("$wg" show ${wgIface} preshared-keys | ${pkgs.gawk}/bin/awk '{print $2; exit}')"
            if [[ -z "$psk" || "$psk" == "(none)" ]]; then
              echo "wg-mullvad-pq-watchdog: preshared key missing; restarting wg-mullvad-pq"
              exec "$systemctl" restart wg-mullvad-pq.service
            fi

            last="$("$wg" show ${wgIface} latest-handshakes | ${pkgs.gawk}/bin/awk '{print $2; exit}')"
            now="$(date +%s)"
            if [[ -z "$last" || "$last" == "0" || $((now - last)) -gt 300 ]]; then
              echo "wg-mullvad-pq-watchdog: handshake stale (last=$last, now=$now); restarting wg-mullvad-pq"
              exec "$systemctl" restart wg-mullvad-pq.service
            fi
          '';
        };

        timers.wg-mullvad-pq-watchdog = {
          description = "Periodic post-quantum WireGuard health check for wg-mullvad";
          wantedBy = ["timers.target"];
          timerConfig = {
            OnBootSec = "2min";
            OnUnitActiveSec = "2min";
          };
        };
      };
    };
  }
