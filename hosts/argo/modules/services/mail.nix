{
  config,
  delib,
  lib,
  pkgs,
  ...
}: let
  username = config.myconfig.constants.username;
  mtaStsPolicy = pkgs.writeText "mta-sts.txt" "version: STSv1\r\nmode: enforce\r\nmax_age: 604800\r\nmx: mail.skulldogged.dev\r\n";
in
  # Native Rust Sift mail stack for skulldogged.dev and xorwyrm.sh:
  # - sift-mta (dedicated unprivileged user): public SMTP :25 (STARTTLS via ACME) +
  #   loopback submission 127.0.0.1:587 + DKIM signing + Unbound DNSSEC + Rspamd
  # - sift-server (runs as marshall on 127.0.0.1:3000 behind Cloudflare Tunnel at
  #   mail.xorwyrm.sh): SQLite WAL + zstd blobs + v2 sync + WebAuthn + Ask Sift + PQ push
  # - nginx + ACME: Let's Encrypt certs for mail.skulldogged.dev (STARTTLS) and
  #   mta-sts.skulldogged.dev (RFC 8461 policy)
  #
  # Stalwart's unit and /var/lib/stalwart stay intact (disabled by default) as a
  # fast rollback path: stop sift-mta/sift-server/nginx and start stalwart.
  delib.module {
    name = "argo";

    nixos.ifEnabled = {
      users = {
        groups.stalwart = {};
        users.stalwart = {
          isSystemUser = true;
          group = "stalwart";
          home = "/var/lib/stalwart";
        };

        groups.sift = {};
        users.sift-mta = {
          isSystemUser = true;
          group = "sift";
          extraGroups = ["acme"];
          home = "/var/lib/sift";
        };
        users.${username}.extraGroups = ["sift"];
        users.nginx.extraGroups = ["acme"];
      };

      systemd.tmpfiles.rules = [
        "d /var/lib/sift 0770 root sift - -"
        "d /var/lib/sift/release 0755 root sift - -"
        "d /var/lib/sift/release/bin 0755 root sift - -"
        "d /var/lib/sift/release/web 0755 root sift - -"
        "d /var/lib/sift/blobs 0750 ${username} sift - -"
        "d /var/lib/sift/config 0750 ${username} sift - -"
        "d /var/lib/sift/dkim 0750 root sift - -"
        "d /var/lib/sift/mta_queue 0750 sift-mta sift - -"
        "d /var/lib/sift/spool 2770 sift-mta sift - -"
        "d /var/lib/sift/spool/inbound 2770 sift-mta sift - -"
        "d /var/lib/sift/spool/inbound/tmp 2770 sift-mta sift - -"
        "d /var/lib/sift/spool/inbound/new 2770 sift-mta sift - -"
        "d /var/lib/sift/spool/inbound/quarantine 2770 sift-mta sift - -"
        "d /var/lib/sift/spool/outbound 2770 sift-mta sift - -"
        "d /var/lib/sift/spool/outbound/tmp 2770 sift-mta sift - -"
        "d /var/lib/sift/spool/outbound/new 2770 sift-mta sift - -"
        "d /var/lib/sift/spool/events 2770 sift-mta sift - -"
        "d /var/lib/sift/spool/events/tmp 2770 sift-mta sift - -"
        "d /var/lib/sift/spool/events/new 2770 sift-mta sift - -"
      ];

      # TLS certificates via Let's Encrypt HTTP-01 + RFC 8461 MTA-STS policy.
      security.acme = {
        acceptTerms = true;
        defaults.email = "postmaster@skulldogged.dev";
        certs."mail.skulldogged.dev" = {
          group = lib.mkForce "acme";
          reloadServices = ["nginx.service" "sift-mta.service"];
        };
        certs."mta-sts.skulldogged.dev" = {
          group = lib.mkForce "acme";
          reloadServices = ["nginx.service"];
        };
      };

      services.nginx = {
        enable = true;
        # Bind only the public addresses so tailscaled keeps :443 on tailscale0.
        defaultListenAddresses = ["37.27.111.236" "[2a01:4f9:3070:2256::2]"];
        recommendedTlsSettings = true;
        recommendedOptimisation = true;
        recommendedGzipSettings = true;

        virtualHosts."mail.skulldogged.dev" = {
          enableACME = true;
          forceSSL = true;
          locations."/".return = "302 https://mail.xorwyrm.sh$request_uri";
        };

        virtualHosts."mta-sts.skulldogged.dev" = {
          enableACME = true;
          forceSSL = true;
          locations."= /.well-known/mta-sts.txt" = {
            alias = mtaStsPolicy;
            extraConfig = ''
              default_type text/plain;
              add_header Cache-Control "max-age=604800" always;
            '';
          };
          locations."/".return = "404";
        };
      };

      # Loopback-only spam scoring called by sift-mta (http://127.0.0.1:11333/checkv2).
      services.rspamd = {
        enable = true;
        workers.normal = {
          bindSockets = ["127.0.0.1:11333"];
        };
        workers.controller = {
          bindSockets = ["127.0.0.1:11334"];
        };
        workers.rspamd_proxy.enable = false;
        locals."options.inc".text = ''
          dns {
            nameserver = ["127.0.0.1:5335:10"];
          }
        '';
      };

      systemd.services.rspamd = {
        after = ["unbound.service"];
        wants = ["unbound.service"];
      };

      # Public SMTP + loopback submission + outbound DKIM/MX delivery.
      systemd.services.sift-mta = {
        description = "Sift Native Mail Transfer Agent";
        wantedBy = ["multi-user.target"];
        wants = [
          "network-online.target"
          "unbound.service"
          "rspamd.service"
          "acme-mail.skulldogged.dev.service"
        ];
        after = [
          "network-online.target"
          "unbound.service"
          "rspamd.service"
          "acme-mail.skulldogged.dev.service"
        ];
        conflicts = ["stalwart.service" "postfix.service"];

        environment = {
          SIFT_DATA_DIR = "/var/lib/sift";
          SIFT_MTA_HOSTNAME = "mail.skulldogged.dev";
          SIFT_SMTP_BIND = "[::]:25";
          SIFT_SUBMISSION_BIND = "127.0.0.1:587";
          SIFT_UNBOUND_ADDR = "127.0.0.1:5335";
          SIFT_RSPAMD_URL = "http://127.0.0.1:11333";
          SIFT_DKIM_DIR = "/var/lib/sift/dkim";
          SIFT_DKIM_SELECTOR = "sift";
          SIFT_TLS_CERT = "/var/lib/acme/mail.skulldogged.dev/fullchain.pem";
          SIFT_TLS_KEY = "/var/lib/acme/mail.skulldogged.dev/key.pem";
          RUST_LOG = "info";
        };

        serviceConfig = {
          ExecStart = "/var/lib/sift/release/bin/sift-mta";
          User = "sift-mta";
          Group = "sift";
          UMask = "0007";
          AmbientCapabilities = ["CAP_NET_BIND_SERVICE"];
          CapabilityBoundingSet = ["CAP_NET_BIND_SERVICE"];
          LimitNOFILE = 65536;
          Restart = "on-failure";
          RestartSec = 3;
          SyslogIdentifier = "sift-mta";

          NoNewPrivileges = true;
          PrivateDevices = true;
          PrivateTmp = true;
          ProtectHome = true;
          ProtectSystem = "strict";
          ProtectKernelTunables = true;
          ProtectKernelModules = true;
          ProtectKernelLogs = true;
          ProtectControlGroups = true;
          ProtectClock = true;
          ProtectHostname = true;
          RestrictNamespaces = true;
          RestrictRealtime = true;
          LockPersonality = true;
          MemoryDenyWriteExecute = true;
          SystemCallArchitectures = "native";
          RestrictAddressFamilies = ["AF_INET" "AF_INET6" "AF_UNIX"];
          ReadWritePaths = [
            "/var/lib/sift/spool"
            "/var/lib/sift/mta_queue"
          ];
          ReadOnlyPaths = [
            "/var/lib/sift/release"
            "/var/lib/sift/config"
            "/var/lib/sift/dkim"
            "/var/lib/acme/mail.skulldogged.dev"
          ];
        };
      };

      # Loopback HTTP/WS API + Web UI server (exposed at https://mail.xorwyrm.sh via cloudflared).
      systemd.services.sift-server = {
        description = "Sift Native Mail Server";
        wantedBy = ["multi-user.target"];
        wants = ["network-online.target" "sift-mta.service"];
        after = ["network-online.target" "sift-mta.service"];

        environment = {
          SIFT_DATA_DIR = "/var/lib/sift";
          SIFT_BIND = "127.0.0.1:3000";
          SIFT_RP_ID = "mail.xorwyrm.sh";
          SIFT_RP_ORIGIN = "https://mail.xorwyrm.sh";
          SIFT_COOKIE_SECURE = "true";
          SIFT_MTA_STS_MX = "mail.skulldogged.dev";
          SIFT_AI_CLI_ENABLED = "true";
          SIFT_WEB_DIST = "/var/lib/sift/release/web";
          SIFT_ANDROID_APK_KEY_HASHES = "KiFNcJV5dMzZpjZ-BG9t-boE8OeNLcw0BsDMUzXg6N8";
          SIFT_ANDROID_SHA256_CERTS = "2A:21:4D:70:95:79:74:CC:D9:A6:36:7E:04:6F:6D:F9:BA:04:F0:E7:8D:2D:CC:34:06:C0:CC:53:35:E0:E8:DF";
          PATH = lib.mkForce "/home/${username}/.local/bin:/etc/profiles/per-user/${username}/bin:/run/current-system/sw/bin";
          HOME = "/home/${username}";
          RUST_LOG = "info";
        };

        serviceConfig = {
          ExecStart = "/var/lib/sift/release/bin/sift-server";
          User = username;
          Group = "sift";
          UMask = "0007";
          EnvironmentFile = "-/home/${username}/Projects/sift/.env";
          LimitNOFILE = 65536;
          Restart = "on-failure";
          RestartSec = 3;
          SyslogIdentifier = "sift-server";
        };
      };

      # Kept on disk (not started at boot) as a quick rollback path.
      environment.etc."stalwart/config.json".text = builtins.toJSON {
        "@type" = "RocksDb";
        path = "/var/lib/stalwart/";
        blobSize = 16834;
        bufferSize = 134217728;
        poolWorkers = null;
        cacheSize = 134217728;
      };

      systemd.services.stalwart = {
        description = "Stalwart (rollback fallback, disabled by default)";
        wantedBy = [];
        wants = ["network-online.target" "unbound.service"];
        after = ["network-online.target" "unbound.service"];
        conflicts = ["postfix.service" "sift-mta.service"];

        environment.STALWART_RECOVERY_MODE_PORT = "18080";

        serviceConfig = {
          ExecStart = "${pkgs.local.stalwart}/bin/stalwart --config=/etc/stalwart/config.json";
          User = "stalwart";
          Group = "stalwart";
          AmbientCapabilities = ["CAP_NET_BIND_SERVICE"];
          StateDirectory = "stalwart";
          StateDirectoryMode = "0750";
          LogsDirectory = "stalwart";
          LimitNOFILE = 65536;
          KillMode = "process";
          KillSignal = "SIGINT";
          Restart = "on-failure";
          RestartSec = 5;
          SyslogIdentifier = "stalwart";
        };
      };

      # Network-online ordering only works if something waits for it.
      systemd.network.wait-online.enable = lib.mkForce true;

      # A validating resolver of argo's own: DANE/MTA-STS/DKIM need DNSSEC, and
      # blocklists such as Spamhaus refuse queries from shared resolvers.
      services.unbound = {
        enable = true;
        resolveLocalQueries = false;
        settings = {
          server = {
            interface = ["127.0.0.1@5335" "::1@5335"];
            port = 5335;
            access-control = ["127.0.0.0/8 allow" "::1/128 allow"];
            do-ip6 = true;
            prefetch = true;
            qname-minimisation = true;
            hide-identity = true;
            hide-version = true;
          };
        };
      };

      networking.firewall.allowedTCPPorts = [
        25 # SMTP (sift-mta)
        80 # HTTP (ACME HTTP-01 & HTTPS redirect)
        443 # HTTPS (mail.skulldogged.dev redirect + mta-sts.skulldogged.dev policy)
      ];
    };
  }
