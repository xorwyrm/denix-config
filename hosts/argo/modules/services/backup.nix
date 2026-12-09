{
  config,
  delib,
  pkgs,
  ...
}: let
  # Consistent copies of live state; on the stripe, so the mirror isn't
  # filled with a second copy. Listed explicitly below, so restic includes it.
  backupStage = "/scratch/backup-stage";
  backupName = "argo";
  home = "/home/${config.myconfig.constants.username}";
  # Hourly copies of T3's live databases, kept apart from the nightly stage.
  homeStage = "/scratch/backup-stage-home";

  # Matches the keep list agreed when builder became argo: unique work,
  # identities and history; nothing that can be rebuilt or re-downloaded.
  excludes = [
    "**/.#*"
    "**/.direnv"
    # Only under home: the staged T3 runtimes need their node_modules.
    "${home}/**/node_modules"
    "${home}/**/target"

    # Toolchains, package caches and SDKs.
    "${home}/.cache"
    "${home}/.npm"
    "${home}/.bun"
    "${home}/.nvm"
    "${home}/.rustup"
    "${home}/.cargo"
    "${home}/.gradle"
    "${home}/.m2"
    "${home}/.vite-plus"
    "${home}/Android"
    "${home}/.local/share/claude"
    "${home}/.local/share/graveyard"

    # T3's runtimes, tools and release pipeline are rebuilt on demand;
    # its live databases, active runtime and relay client are staged
    # below instead.
    "${home}/.t3/runtime"
    "${home}/.t3/caches"
    "${home}/.t3/tools"
    "${home}/.t3/scratch"
    "${home}/.t3/userdata/*.sqlite*"
    "${home}/.local/state/t3code-channel/source"
    "${home}/.local/state/t3code-channel/releases"

    # Upstream checkouts kept beside local patches.
    "${home}/Projects/android-helium-browser/chromium-*"
    "${home}/Projects/android-helium-browser/depot_tools"
    "${home}/Projects/android-helium-browser/helium"
  ];
in
  delib.module {
    name = "argo";

    # Polaris's pattern, in argo's own Backblaze bucket with a key scoped to
    # it, so nothing on argo can reach Polaris's backups.
    nixos.ifEnabled = {
      sops = {
        secrets = {
          restic_b2_key_id = {};
          restic_b2_application_key = {};
          restic_repository_password = {};
        };

        templates."restic-b2.env" = {
          owner = "root";
          group = "root";
          mode = "0400";
          content = ''
            AWS_ACCESS_KEY_ID=${config.sops.placeholder.restic_b2_key_id}
            AWS_SECRET_ACCESS_KEY=${config.sops.placeholder.restic_b2_application_key}
            RESTIC_REPOSITORY=s3:s3.us-east-005.backblazeb2.com/argo-restic-125a85
          '';
        };
      };

      services.restic.backups.${backupName} = {
        initialize = true;
        environmentFile = config.sops.templates."restic-b2.env".path;
        passwordFile = config.sops.secrets.restic_repository_password.path;

        paths = [
          # Identities, credentials, configuration, checkouts with unpushed
          # work, the fleet's git origins, harness logins and history.
          "/etc"
          home
          "/root"
          "/var/lib/nixos"
          "/var/lib/nix-builder"
          "/var/lib/sops-nix"
          # The Tangled knot's own subvolume, also in the hourly job below;
          # here for the longer daily, monthly and yearly history.
          "/var/lib/knot"
          backupStage
        ];

        exclude = excludes;

        extraBackupArgs = [
          "--cleanup-cache"
          "--compression=auto"
          "--exclude-caches"
          "--one-file-system"
          "--tag=${backupName}"
          # Continues the history builder started before the move.
          "--host=${backupName}"
          "--retry-lock=30m"
        ];

        # --tag keeps this from pruning the hourly snapshots, and vice versa.
        pruneOpts = [
          "--tag=${backupName}"
          "--group-by=host,tags"
          "--retry-lock=30m"
          "--keep-daily=7"
          "--keep-weekly=5"
          "--keep-monthly=12"
          "--keep-yearly=3"
        ];

        checkOpts = ["--with-cache"];

        timerConfig = {
          OnCalendar = "*-*-* 03:15:00";
          Persistent = true;
          RandomizedDelaySec = "30m";
        };

        backupPrepareCommand = ''
          #!${pkgs.runtimeShell}
          set -euo pipefail
          umask 0077

          stage=${backupStage}
          systemctl=${pkgs.systemd}/bin/systemctl
          rsync=${pkgs.rsync}/bin/rsync
          install=${pkgs.coreutils}/bin/install
          sqlite3=${pkgs.sqlite}/bin/sqlite3

          "$install" -d -m 0700 "$stage"

          sync_state() {
            local source=$1
            local destination=$2
            shift 2
            if [[ -d "$source" ]]; then
              "$install" -d -m 0700 "$destination"
              "$rsync" -aHAX --delete --delete-excluded --numeric-ids "$@" "$source/" "$destination/"
            fi
          }

          # Mail (Sift native stack): consistent live SQLite snapshots + blobs/config/DKIM/key.
          if [[ -d /var/lib/sift ]]; then
            "$install" -d -m 0700 "$stage/sift" "$stage/sift/mta_queue"
            if [[ -f /var/lib/sift/sift.db ]]; then
              "$sqlite3" -cmd '.timeout 30000' /var/lib/sift/sift.db ".backup '$stage/sift/sift.db'"
            fi
            if [[ -f /var/lib/sift/mta_queue/mta_queue.db ]]; then
              "$sqlite3" -cmd '.timeout 30000' /var/lib/sift/mta_queue/mta_queue.db ".backup '$stage/sift/mta_queue/mta_queue.db'"
            fi
            sync_state /var/lib/sift/blobs "$stage/sift/blobs"
            sync_state /var/lib/sift/config "$stage/sift/config"
            sync_state /var/lib/sift/dkim "$stage/sift/dkim"
            sync_state /var/lib/sift/mta_queue/blobs "$stage/sift/mta_queue/blobs"
            if [[ -f /var/lib/sift/server_key.bin ]]; then
              "$install" -m 0600 /var/lib/sift/server_key.bin "$stage/sift/server_key.bin"
            fi
          fi

          # Legacy Stalwart store (only stopped if active; stays backed up while retained for rollback).
          restart_stalwart=0
          if "$systemctl" is-active --quiet stalwart.service; then
            "$systemctl" stop stalwart.service
            restart_stalwart=1
          fi
          trap '[[ $restart_stalwart == 1 ]] && "$systemctl" start stalwart.service' EXIT
          sync_state /var/lib/stalwart "$stage/stalwart"
          if [[ $restart_stalwart == 1 ]]; then
            "$systemctl" start stalwart.service
            restart_stalwart=0
          fi
          trap - EXIT

          # The T3 relay's Postgres database.
          if "$systemctl" is-active --quiet postgresql.service; then
            ${pkgs.util-linux}/bin/runuser -u postgres -- \
              ${config.services.postgresql.package}/bin/pg_dump -Fc \
              -p ${toString config.services.postgresql.settings.port} t3relay > "$stage/t3-relay.pgdump"
          fi

          # T3's databases, copied consistently while it keeps running.
          # Skip server-owner.sqlite, which is a 0-byte exclusive lock file.
          "$install" -d -m 0700 "$stage/t3"
          ${pkgs.coreutils}/bin/rm -f "$stage/t3/server-owner.sqlite"
          for db in ${home}/.t3/userdata/*.sqlite; do
            [[ -f "$db" ]] || continue
            [[ "$(basename "$db")" == "server-owner.sqlite" ]] && continue
            "$sqlite3" -cmd '.timeout 30000' "$db" ".backup '$stage/t3/$(basename "$db")'"
          done

          # T3's launcher and active runtime (one version each), so T3 starts
          # straight after a restore instead of waiting on its release pipeline.
          launcher=$(${pkgs.gnugrep}/bin/grep -hEo '/runtime/versions/[^/"]+' \
            ${home}/.config/systemd/user/t3code.service \
            ${home}/.config/systemd/user/t3code.service.d/*.conf 2>/dev/null \
            | ${pkgs.coreutils}/bin/tail -1 \
            | ${pkgs.gnused}/bin/sed 's|.*/||') || true
          active=$(${pkgs.gnused}/bin/sed -nE 's/.*"activeVersion": *"([^"]+)".*/\1/p' ${home}/.t3/runtime/service-state.json 2>/dev/null) || true
          "$install" -d -m 0700 "$stage/t3-runtime"
          for version in $launcher $active; do
            [[ -n "$version" ]] || continue
            sync_state "${home}/.t3/runtime/versions/$version" "$stage/t3-runtime/versions/$version"
          done
          for f in service-state.json service-launcher.mjs; do
            [[ -f "${home}/.t3/runtime/$f" ]] && "$install" -m 0600 "${home}/.t3/runtime/$f" "$stage/t3-runtime/"
          done

          # T3's relay client, which T3 only installs when a client asks.
          sync_state ${home}/.t3/tools/cloudflared "$stage/t3-tools/cloudflared"

          # personal-agent's release binary; its build tree on /scratch is left out.
          if [[ -x ${home}/personal-agent/target/release/personal-agentd ]]; then
            "$install" -d -m 0700 "$stage/personal-agent"
            "$install" -m 0755 ${home}/personal-agent/target/release/personal-agentd "$stage/personal-agent/"
          fi

          # The xorwyrm.sh PDS: keys, blobs and everything else, then each SQLite
          # database copied consistently while it keeps running.
          if [[ -d /var/lib/pds ]]; then
            sync_state /var/lib/pds "$stage/pds" --exclude='*.sqlite' --exclude='*.sqlite-wal' --exclude='*.sqlite-shm'
            (cd /var/lib/pds && ${pkgs.findutils}/bin/find . -name '*.sqlite' -print0) |
              while IFS= read -r -d "" db; do
                "$install" -d -m 0700 "$stage/pds/$(${pkgs.coreutils}/bin/dirname "$db")"
                "$sqlite3" -cmd '.timeout 30000' "/var/lib/pds/$db" ".backup '$stage/pds/$db'"
              done
          fi

          # State whose live copy is safe or atomically replaced.
          sync_state /var/lib/tailscale "$stage/tailscale"
          sync_state /scratch/docker/volumes "$stage/docker-volumes"
        '';
      };

      # Home and the knot's repositories are on the striped filesystem, so a
      # dead drive loses them; hourly snapshots cap that at an hour. Mail is on
      # the mirror and stays nightly.
      services.restic.backups."${backupName}-home" = {
        environmentFile = config.sops.templates."restic-b2.env".path;
        passwordFile = config.sops.secrets.restic_repository_password.path;
        paths = [home homeStage "/var/lib/knot"];
        exclude = excludes;

        extraBackupArgs = [
          "--compression=auto"
          "--exclude-caches"
          "--one-file-system"
          "--tag=${backupName}-home"
          "--host=${backupName}"
          "--retry-lock=30m"
        ];

        pruneOpts = [
          "--tag=${backupName}-home"
          "--group-by=host,tags"
          "--retry-lock=30m"
          "--keep-hourly=24"
          "--keep-daily=7"
        ];

        timerConfig = {
          OnCalendar = "hourly";
          Persistent = true;
          RandomizedDelaySec = "5m";
        };

        backupPrepareCommand = ''
          #!${pkgs.runtimeShell}
          set -euo pipefail
          umask 0077
          ${pkgs.coreutils}/bin/install -d -m 0700 ${homeStage}/t3
          ${pkgs.coreutils}/bin/rm -f ${homeStage}/t3/server-owner.sqlite
          for db in ${home}/.t3/userdata/*.sqlite; do
            [[ -f "$db" ]] || continue
            [[ "$(${pkgs.coreutils}/bin/basename "$db")" == "server-owner.sqlite" ]] && continue
            ${pkgs.sqlite}/bin/sqlite3 -cmd '.timeout 30000' "$db" ".backup '${homeStage}/t3/$(${pkgs.coreutils}/bin/basename "$db")'"
          done
        '';
      };

      systemd = {
        services."restic-check-${backupName}-data" = {
          description = "Verify a rotating subset of the ${backupName} Restic repository";
          wants = ["network-online.target"];
          after = ["network-online.target"];
          environment.RESTIC_PASSWORD_FILE = config.sops.secrets.restic_repository_password.path;
          environment.RESTIC_CACHE_DIR = "/var/cache/restic-backups-${backupName}";
          serviceConfig = {
            Type = "oneshot";
            EnvironmentFile = config.sops.templates."restic-b2.env".path;
            ExecStart = "${pkgs.restic}/bin/restic check --with-cache --read-data-subset=5%";
            CacheDirectory = "restic-backups-${backupName}";
            CacheDirectoryMode = "0700";
          };
        };

        timers."restic-check-${backupName}-data" = {
          description = "Weekly Restic data-integrity verification";
          wantedBy = ["timers.target"];
          timerConfig = {
            OnCalendar = "Sun *-*-* 05:00:00";
            Persistent = true;
            RandomizedDelaySec = "1h";
          };
        };

        tmpfiles.rules = [
          "d ${backupStage} 0700 root root - -"
          "d ${homeStage} 0700 root root - -"
        ];
      };
    };
  }
