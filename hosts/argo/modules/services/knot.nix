{
  config,
  delib,
  ...
}: let
  hostname = "knot.xorwyrm.sh";
  tunnelId = "6354bdcd-529a-42ca-8b46-1b17d57eb1ac";
  inherit (config.services.tangled.knot-rs) stateDir;
in
  delib.module {
    name = "argo";

    nixos.ifEnabled = {
      sops.secrets = {
        knot_env.sopsFile = ../../../../secrets/argo-knot.yaml;
        knot_tunnel_credentials.sopsFile = ../../../../secrets/argo-knot.yaml;
      };

      services.tangled.knot-rs = {
        enable = true;
        environmentFile = config.sops.secrets.knot_env.path;
        openFirewall = false;

        settings = {
          server = {
            inherit hostname;
            admins = ["did:plc:htuqa7pmfgournou327vytkd"]; # xorwyrm.sh, on pds.xorwyrm.sh
          };
          atproto.plc_directory = "https://plc.directory";
          contact.email = "hi@xorwyrm.sh";

          git.object_format = "sha1";

          lfs = {
            store_path = "${stateDir}/lfs";
            free_space_floor_bytes = 100 * 1024 * 1024 * 1024;
          };

          xrpc = {
            trusted_proxy_header = "cf-connecting-ip";
            trusted_proxies = ["127.0.0.1" "::1"];
          };
        };
      };

      systemd.services.knot-rs.unitConfig.RequiresMountsFor = [stateDir];

      services.cloudflared = {
        enable = true;
        tunnels.${tunnelId} = {
          credentialsFile = config.sops.secrets.knot_tunnel_credentials.path;
          protocol = "quic";
          ingress = {
            ${hostname}.service = "http://127.0.0.1:5555";
            "pds.xorwyrm.sh".service = "http://127.0.0.1:${toString config.services.bluesky-pds.settings.PDS_PORT}";
            "mail.xorwyrm.sh".service = "http://127.0.0.1:3000";
          };
          default = "http_status:404";
        };
      };

      systemd.services."cloudflared-tunnel-${tunnelId}".environment.TUNNEL_POST_QUANTUM = "true";
    };
  }
