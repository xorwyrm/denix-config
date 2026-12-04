#!/usr/bin/env bash
set -euo pipefail

script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
state_dir="${T3CODE_CHANNEL_STATE_DIR:-$HOME/.local/state/t3code-channel}"
source_repo="$state_dir/source"
state_file="$state_dir/state.json"
health_file="$state_dir/health.json"
fork_repo="${T3CODE_CHANNEL_FORK_REPO:-skulldorged/t3code}"
fork_url="https://github.com/${fork_repo}.git"
upstream_url="${T3CODE_CHANNEL_UPSTREAM_URL:-https://github.com/pingdotgg/t3code.git}"
overlay_manifest="${T3CODE_CHANNEL_OVERLAYS_FILE:-$script_dir/overlays.json}"
deploy_script="${T3CODE_CHANNEL_DEPLOY_SCRIPT:-$script_dir/deploy.sh}"

mkdir -p "$state_dir"
exec 9>"$state_dir/update.lock"
if ! flock -n 9; then
  printf '%s Another T3 Code channel update is already running.\n' "$(date --iso-8601=seconds)"
  exit 0
fi

log() {
  printf '%s %s\n' "$(date --iso-8601=seconds)" "$*"
}

main_sha=""
nightly_tag=""
origin_sha=""
integration_sha=""
overlay_shas_json="[]"
workflow_url=""
current_stage="initializing"
integration_active=0

write_health() {
  local status="$1"
  local incident_key="$2"
  local summary="$3"
  local temporary_health="$health_file.new"
  node -e '
    const fs = require("node:fs");
    const [output, status, incidentKey, summary, stage, originSha, mainSha, nightlyTag, integrationSha, workflowUrl, overlays] = process.argv.slice(1);
    fs.writeFileSync(output, `${JSON.stringify({
      status,
      incidentKey: incidentKey || null,
      summary,
      stage,
      originSha: originSha || null,
      mainSha: mainSha || null,
      nightlyTag: nightlyTag || null,
      integrationSha: integrationSha || null,
      workflowUrl: workflowUrl || null,
      overlays: JSON.parse(overlays || "[]"),
      checkedAt: new Date().toISOString(),
    }, null, 2)}\n`, { mode: 0o600 });
  ' "$temporary_health" "$status" "$incident_key" "$summary" "$current_stage" \
    "$origin_sha" "$main_sha" "$nightly_tag" "$integration_sha" "$workflow_url" "$overlay_shas_json"
  mv "$temporary_health" "$health_file"
  # A stuck updater asks T3 for an agent to fix it, once until a run succeeds.
  if [[ "$status" == "blocked" || "$status" == "failed" ]]; then
    node "$script_dir/alert.mjs" "$health_file" || true
  elif [[ "$status" == "healthy" ]]; then
    node "$script_dir/alert.mjs" "$health_file" --resolved || true
  fi
}

health_has_incident() {
  local incident_key="$1"
  [[ -f "$health_file" ]] && node -e '
    const fs = require("node:fs");
    const [path, expected] = process.argv.slice(1);
    try {
      const health = JSON.parse(fs.readFileSync(path, "utf8"));
      process.exit(health.status !== "healthy" && health.incidentKey === expected ? 0 : 1);
    } catch {
      process.exit(1);
    }
  ' "$health_file" "$incident_key"
}

record_unexpected_failure() {
  local exit_code="$?"
  trap - ERR
  if [[ "$integration_active" == "1" ]]; then
    if ! restore_integration_base; then
      log "Could not restore the source checkout after the upstream merge conflict."
      exit 1
    fi
    if ! git -C "$source_repo" reset --hard "$integration_base_sha" >/dev/null 2>&1; then
      log "Could not restore the source checkout after an integration failure."
      exit 1
    fi
  fi
  write_health \
    "failed" \
    "unexpected:${current_stage}:${origin_sha:-unknown}:${main_sha:-unknown}:${nightly_tag:-unknown}" \
    "The T3 Code channel updater failed unexpectedly during ${current_stage}."
  exit "$exit_code"
}

write_release_state() {
  local deployment_status="$1"
  local temporary_state="$state_file.new"
  node -e '
    const fs = require("node:fs");
    const [output, version, mainSha, nightlyTag, integrationSha, workflowUrl, deploymentStatus, overlays] = process.argv.slice(1);
    fs.writeFileSync(output, `${JSON.stringify({
      version,
      mainSha,
      nightlyTag,
      integrationSha,
      workflowUrl,
      overlays: JSON.parse(overlays),
      deploymentStatus,
      updatedAt: new Date().toISOString(),
    }, null, 2)}\n`, { mode: 0o600 });
  ' "$temporary_state" "$version" "$main_sha" "$nightly_tag" "$integration_sha" "$workflow_url" "$deployment_status" "$overlay_shas_json"
  mv "$temporary_state" "$state_file"
}

mark_deployment_complete() {
  local temporary_state="$state_file.new"
  node -e '
    const fs = require("node:fs");
    const [input, output] = process.argv.slice(1);
    const state = JSON.parse(fs.readFileSync(input, "utf8"));
    fs.writeFileSync(output, `${JSON.stringify({
      ...state,
      deploymentStatus: "complete",
      updatedAt: new Date().toISOString(),
    }, null, 2)}\n`, { mode: 0o600 });
  ' "$state_file" "$temporary_state"
  mv "$temporary_state" "$state_file"
}

run_deployment() {
  "$deploy_script" "$1"
}

require_command() {
  if ! command -v "$1" >/dev/null 2>&1; then
    log "Missing required command: $1"
    exit 1
  fi
}

for command_name in git gh node flock sha256sum; do
  require_command "$command_name"
done

if [[ ! -f "$overlay_manifest" ]] || ! node --input-type=module -e 'import(process.argv[1]).then(({readOverlayManifest}) => readOverlayManifest(process.argv[2]))' "$script_dir/source-selection.mjs" "$overlay_manifest"; then
  log "The overlay manifest is missing or invalid: $overlay_manifest"
  write_health "failed" "invalid-overlay-manifest" "The configured overlay manifest is missing or invalid."
  exit 1
fi

trap record_unexpected_failure ERR

# A published release is deployable independently of newer source changes.
# Retry it before fetching or merging, which may need manual intervention,
# unless someone has pushed to the fork's main since: that newer source
# replaces it, for example to fix a target the pending release can't deploy to.
pending_superseded=false
if [[ -f "$state_file" ]] && [[ "$(node -e 'const s=require(process.argv[1]); process.stdout.write(s.deploymentStatus ?? "")' "$state_file")" == "pending" ]]; then
  pending_integration="$(node -e 'process.stdout.write(require(process.argv[1]).integrationSha ?? "")' "$state_file")"
  fork_main="$(git ls-remote "$fork_url" refs/heads/main 2>/dev/null | cut -f1)" || fork_main=""
  if [[ -n "$fork_main" && -n "$pending_integration" && "$fork_main" != "$pending_integration" ]]; then
    log "The fork's main moved past the pending release; building the newer source instead."
    pending_superseded=true
  fi
fi
if [[ "$pending_superseded" == false && -f "$state_file" ]] && [[ "$(node -e 'const s=require(process.argv[1]); process.stdout.write(s.deploymentStatus ?? "")' "$state_file")" == "pending" ]]; then
  version="$(node -e 'const s=require(process.argv[1]); process.stdout.write(s.version ?? "")' "$state_file")"
  if [[ ! "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+-[0-9A-Za-z.-]+$ ]]; then
    log "The pending deployment does not record a valid release version."
    exit 1
  fi
  integration_sha="$(node -e 'process.stdout.write(require(process.argv[1]).integrationSha ?? "")' "$state_file")"
  main_sha="$(node -e 'process.stdout.write(require(process.argv[1]).mainSha ?? "")' "$state_file")"
  nightly_tag="$(node -e 'process.stdout.write(require(process.argv[1]).nightlyTag ?? "")' "$state_file")"
  workflow_url="$(node -e 'process.stdout.write(require(process.argv[1]).workflowUrl ?? "")' "$state_file")"
  overlay_shas_json="$(node -e 'process.stdout.write(JSON.stringify(require(process.argv[1]).overlays ?? []))' "$state_file")"
  current_stage="deploying fleet"
  log "Retrying the incomplete fleet deployment for ${version}."
  run_deployment "$version"
  mark_deployment_complete
  current_stage="complete"
  write_health "healthy" "" "The pending T3 Code release was deployed successfully."
  exit 0
fi

if [[ ! -d "$source_repo/.git" ]]; then
  log "Cloning the personal T3 Code fork."
  git clone "$fork_url" "$source_repo"
  git -C "$source_repo" remote add upstream "$upstream_url"
fi

if [[ -n "$(git -C "$source_repo" status --porcelain)" ]]; then
  log "The channel source checkout is dirty: $source_repo"
  write_health "failed" "dirty-checkout" "The T3 Code channel source checkout is dirty."
  exit 1
fi

if ! git -C "$source_repo" remote get-url upstream >/dev/null 2>&1; then
  git -C "$source_repo" remote add upstream "$upstream_url"
fi

log "Fetching the fork, upstream main, and configured pull-request overlays."
nightly_tag="$(gh api repos/pingdotgg/t3code/releases --jq '[.[] | select(.draft == false and (.tag_name | contains("-nightly.")))] | sort_by(.published_at) | last | .tag_name')"
if [[ ! "$nightly_tag" =~ ^v[0-9]+\.[0-9]+\.[0-9]+-nightly\.[0-9]{8}\.[0-9]+$ ]]; then
  log "No valid published official nightly was found."
  exit 1
fi
git -C "$source_repo" fetch origin main --tags
git -C "$source_repo" fetch upstream "+refs/heads/main:refs/remotes/upstream/main"
git -C "$source_repo" checkout main
git -C "$source_repo" merge --ff-only origin/main
git -C "$source_repo" config rerere.enabled true
git -C "$source_repo" config rerere.autoupdate true

previous_integration_sha=""
previous_version=""
previous_deployment_status="complete"
if [[ -f "$state_file" ]]; then
  previous_integration_sha="$(node -e 'const s=require(process.argv[1]); process.stdout.write(s.integrationSha ?? "")' "$state_file")"
  previous_version="$(node -e 'const s=require(process.argv[1]); process.stdout.write(s.version ?? "")' "$state_file")"
  previous_deployment_status="$(node -e 'const s=require(process.argv[1]); process.stdout.write(s.deploymentStatus ?? "complete")' "$state_file")"
fi

if [[ "$previous_deployment_status" != "complete" && "$previous_deployment_status" != "pending" ]]; then
  log "The channel state contains an invalid deployment status: $previous_deployment_status"
  exit 1
fi

main_sha="$(git -C "$source_repo" rev-parse refs/remotes/upstream/main^{commit})"
origin_sha="$(git -C "$source_repo" rev-parse origin/main)"
integration_base_sha="$(git -C "$source_repo" rev-parse HEAD)"

restore_integration_base() {
  git -C "$source_repo" merge --abort >/dev/null 2>&1 || true
  git -C "$source_repo" reset --hard "$integration_base_sha" >/dev/null 2>&1 || return 1
}

# Resolves the conflicts an agent would only resolve mechanically, and only
# when every conflicted file is one of them: pnpm-lock.yaml is regenerated from
# the merged manifests, and upstream's own files under docs/ take upstream's
# version, since the fork keeps its documentation identical to upstream.
# Anything else, or any failure, leaves the merge to an agent.
resolve_routine_conflicts() {
  local unresolved="$1" file merge_base package_manager
  local regenerate_lockfile=0
  local -a upstream_docs=()
  merge_base="$(git -C "$source_repo" merge-base HEAD MERGE_HEAD)" || return 1
  while IFS= read -r file; do
    [[ -z "$file" ]] && continue
    if [[ "$file" == "pnpm-lock.yaml" ]]; then
      regenerate_lockfile=1
    elif [[ "$file" == docs/*.md ]] && git -C "$source_repo" cat-file -e "$merge_base:$file" 2>/dev/null; then
      upstream_docs+=("$file")
    else
      return 1
    fi
  done <<<"$unresolved"
  if ((${#upstream_docs[@]} > 0)); then
    git -C "$source_repo" checkout --theirs -- "${upstream_docs[@]}" || return 1
    git -C "$source_repo" add -- "${upstream_docs[@]}" || return 1
    log "Took upstream's version of conflicted docs: ${upstream_docs[*]}"
  fi
  if [[ "$regenerate_lockfile" == "1" ]]; then
    package_manager="$(node -p 'require(process.argv[1]).packageManager ?? ""' "$source_repo/package.json")"
    [[ "$package_manager" == pnpm@* ]] || return 1
    git -C "$source_repo" checkout --theirs -- pnpm-lock.yaml || return 1
    (cd "$source_repo" && COREPACK_ENABLE_DOWNLOAD_PROMPT=0 corepack "$package_manager" install --lockfile-only --ignore-scripts) || return 1
    git -C "$source_repo" add -- pnpm-lock.yaml || return 1
    log "Regenerated the conflicted pnpm-lock.yaml with ${package_manager}."
  fi
  # Regeneration must not touch anything else in the merge.
  [[ -z "$(git -C "$source_repo" diff --name-only)" ]] \
    && [[ -z "$(git -C "$source_repo" ls-files --others --exclude-standard)" ]]
}

current_stage="fetching pull-request overlays"
overlay_shas_json="[]"
while IFS=$'\t' read -r overlay_repo overlay_number overlay_label overlay_commit; do
  [[ -z "$overlay_repo" ]] && continue
  # Anyone can push to a pull request, so only a reviewed commit, pinned in
  # the manifest, is built; newer commits wait for review.
  if [[ ! "$overlay_commit" =~ ^[0-9a-f]{40}$ ]]; then
    log "Overlay $overlay_repo#$overlay_number has no reviewed commit pinned in $overlay_manifest."
    write_health "blocked" "overlay-unpinned:$overlay_repo:$overlay_number" "A pull-request overlay needs a reviewed commit pinned in the overlay manifest."
    exit 1
  fi
  overlay_ref="refs/remotes/overlay/${overlay_repo//\//-}-$overlay_number"
  git -C "$source_repo" fetch "https://github.com/$overlay_repo.git" "+refs/pull/$overlay_number/head:$overlay_ref"
  overlay_head="$(git -C "$source_repo" rev-parse "$overlay_ref")"
  if ! git -C "$source_repo" cat-file -e "$overlay_commit^{commit}" 2>/dev/null; then
    git -C "$source_repo" fetch "https://github.com/$overlay_repo.git" "$overlay_commit" || {
      log "The pinned commit $overlay_commit of overlay $overlay_repo#$overlay_number is no longer available."
      write_health "blocked" "overlay-pin-missing:$overlay_repo:$overlay_number:$overlay_commit" "A pull-request overlay's pinned commit is no longer available."
      exit 1
    }
  fi
  if [[ "$overlay_head" != "$overlay_commit" ]]; then
    log "Overlay $overlay_repo#$overlay_number is at $overlay_head, past the reviewed $overlay_commit; building the reviewed commit. Review the new commits and update the pin to take them."
  fi
  overlay_sha="$overlay_commit"
  previous_overlay_sha="$(node -e 'const s=require(process.argv[1]); const [repo,n]=process.argv.slice(2); process.stdout.write(s.overlays?.find(x=>x.repository===repo&&String(x.number)===n)?.sha??"")' "$state_file" "$overlay_repo" "$overlay_number" 2>/dev/null || true)"
  if [[ -n "$previous_overlay_sha" && "$previous_overlay_sha" != "$overlay_sha" ]] \
    && ! git -C "$source_repo" merge-base --is-ancestor "$previous_overlay_sha" "$overlay_sha" \
    && ! git -C "$source_repo" merge-base --is-ancestor "$overlay_sha" "$origin_sha"; then
    log "Overlay $overlay_repo#$overlay_number was rewritten; manual integration is required."
    write_health "blocked" "overlay-rewrite:$overlay_repo:$overlay_number:$overlay_sha" "A configured pull-request overlay was rewritten and needs manual integration."
    exit 1
  fi
  overlay_shas_json="$(node -e 'const [json,repo,n,label,sha]=process.argv.slice(1); const a=JSON.parse(json); a.push({repository:repo,number:Number(n),label,sha}); process.stdout.write(JSON.stringify(a))' "$overlay_shas_json" "$overlay_repo" "$overlay_number" "$overlay_label" "$overlay_sha")"
done < <(node -e 'const fs=require("node:fs"); for(const x of JSON.parse(fs.readFileSync(process.argv[1],"utf8"))) console.log([x.repository,x.number,x.label??`PR #${x.number}`,x.commit??""].join("\t"))' "$overlay_manifest")

source_digest="$(printf '%s\n%s\n' "$main_sha" "$overlay_shas_json" | sha256sum | cut -d' ' -f1)"
merge_incident_key="merge-conflict:${origin_sha}:${source_digest}"
if health_has_incident "$merge_incident_key"; then
  log "The same source merge is still blocked; suppressing a repeated failed run."
  # A conflict waits before it calls an agent, so a later run may be the one to send it.
  node "$script_dir/alert.mjs" "$health_file" || true
  exit 0
fi

current_stage="merging upstream main"
integration_active=1
write_health "updating" "" "Checking upstream main and configured pull-request overlays."
if ! git -C "$source_repo" merge --no-edit "$main_sha"; then
  unresolved_files="$(git -C "$source_repo" diff --name-only --diff-filter=U)"
  if [[ -n "$unresolved_files" ]] && resolve_routine_conflicts "$unresolved_files"; then
    unresolved_files=""
  fi
  if [[ -z "$unresolved_files" ]] && git -C "$source_repo" rev-parse --verify MERGE_HEAD >/dev/null 2>&1; then
    log "Committing the upstream merge with recorded or routine conflict resolutions."
    git -C "$source_repo" commit --no-edit
  else
    if ! restore_integration_base; then
      log "Could not restore the source checkout after the upstream merge conflict."
      exit 1
    fi
    log "Upstream main conflicts with the personal changes. The running release was not changed."
    if [[ -n "$unresolved_files" ]]; then
      log "Conflicted files: $(tr '\n' ' ' <<<"$unresolved_files")"
    fi
    write_health "blocked" "$merge_incident_key" "Upstream main conflicts with the personal changes and needs a manual resolution."
    exit 1
  fi
fi

while IFS=$'\t' read -r overlay_repo overlay_number overlay_label overlay_sha; do
  [[ -z "$overlay_repo" ]] && continue
  if ! git -C "$source_repo" merge --no-edit "$overlay_sha"; then
    unresolved_files="$(git -C "$source_repo" diff --name-only --diff-filter=U)"
    if [[ -z "$unresolved_files" ]] && git -C "$source_repo" rev-parse --verify MERGE_HEAD >/dev/null 2>&1; then
      log "Reusing recorded conflict resolutions for overlay $overlay_repo#$overlay_number."
      git -C "$source_repo" commit --no-edit
    else
      if ! restore_integration_base; then
        log "Could not restore the source checkout after the overlay merge conflict."
        exit 1
      fi
      log "Overlay $overlay_repo#$overlay_number conflicts with the personal changes. Manual integration is required."
      write_health "blocked" "$merge_incident_key" "A configured pull-request overlay conflicts and needs manual integration."
      exit 1
    fi
  fi
done < <(node -e 'for(const x of JSON.parse(process.argv[1])) console.log([x.repository,x.number,x.label??`PR #${x.number}`,x.sha].join("\t"))' "$overlay_shas_json")

integration_sha="$(git -C "$source_repo" rev-parse HEAD)"
if [[ -n "$previous_integration_sha" && "$integration_sha" == "$previous_integration_sha" ]]; then
  if [[ "$previous_deployment_status" == "pending" ]]; then
    if [[ -z "$previous_version" ]]; then
      log "The pending deployment does not record a release version."
      exit 1
    fi
    log "Retrying the incomplete fleet deployment for ${previous_version}."
    run_deployment "$previous_version"
    mark_deployment_complete
    current_stage="complete"
    write_health "healthy" "" "The T3 Code release channel is healthy."
    log "Fleet release ${previous_version} is complete."
    exit 0
  fi
  current_stage="complete"
  write_health "healthy" "" "The T3 Code release channel is healthy and already current."
  log "No source changes since the last successful fleet release."
  exit 0
fi

version="$(node "$script_dir/release-version.mjs" "$nightly_tag" "$(git -C "$source_repo" tag --list 'personal-v*')")"
workflow_inputs_file="$state_dir/workflow-inputs.json"
# Canis is a laptop and is often off. Its iOS and macOS arm64 jobs would queue
# forever with no online runner, so build them on GitHub's macOS runner then.
ios_runner="canis-ios"
if ! gh api "repos/${fork_repo}/actions/runners" --jq '.runners[] | select(.status == "online" and any(.labels[]; .name == "canis-ios")) | .name' | grep -q .; then
  ios_runner="macos-26"
  log "The canis runner is offline; building the iOS app and macOS arm64 CLI on GitHub's ${ios_runner}."
fi
node -e '
  const fs = require("node:fs");
  const [output, version, expectedSha, mainSha, overlays, iosRunner] = process.argv.slice(1);
  fs.writeFileSync(output, `${JSON.stringify({version, expected_sha: expectedSha, source_manifest: JSON.stringify({mainSha, overlays: JSON.parse(overlays)}), ios_runner: iosRunner})}\n`, {mode: 0o600});
' "$workflow_inputs_file" "$version" "$integration_sha" "$main_sha" "$overlay_shas_json" "$ios_runner"

log "Publishing integration ${integration_sha:0:12} as ${version}."
if [[ "${T3CODE_CHANNEL_DRY_RUN:-0}" == "1" ]]; then
  current_stage="complete"
  write_health "healthy" "" "The T3 Code release channel dry run completed successfully."
  log "Dry run complete; no remote branch, tag, release, or machine was changed."
  exit 0
fi
current_stage="publishing integration branch"
git -C "$source_repo" push origin main
integration_active=0
# GitHub resolves --ref main when the dispatch arrives, and right after a push it
# can still answer with the previous commit, which the workflow then refuses.
for attempt in $(seq 1 24); do
  [[ "$(gh api "repos/${fork_repo}/git/ref/heads/main" --jq .object.sha 2>/dev/null || true)" == "$integration_sha" ]] && break
  sleep 5
done
dispatch_output="$(gh workflow run "personal-release.yml" --repo "$fork_repo" --ref main --json < "$workflow_inputs_file")"
printf '%s\n' "$dispatch_output"
# A retry of an unchanged integration shares its commit with the earlier failed
# run, so wait on the run gh reports for this dispatch when it reports one.
dispatched_run_id=""
if [[ "$dispatch_output" =~ /actions/runs/([0-9]+) ]]; then
  dispatched_run_id="${BASH_REMATCH[1]}"
fi

log "Waiting for the personal release workflow."
current_stage="waiting for release workflow"
workflow_completed=0
workflow_attempts="${T3CODE_CHANNEL_WORKFLOW_ATTEMPTS:-120}"
workflow_sleep_seconds="${T3CODE_CHANNEL_WORKFLOW_SLEEP_SECONDS:-30}"
for attempt in $(seq 1 "$workflow_attempts"); do
  runs_json="$(gh run list --repo "$fork_repo" --workflow "personal-release.yml" --limit 30 \
    --json databaseId,event,headSha,status,conclusion,url)"
  run_line="$(node -e '
    let input = "";
    process.stdin.on("data", (chunk) => { input += chunk; });
    process.stdin.on("end", () => {
      const [sha, runId] = process.argv.slice(1);
      const run = JSON.parse(input).find((item) =>
        runId
          ? String(item.databaseId) === runId
          : item.headSha === sha && item.event === "workflow_dispatch",
      );
      if (run) process.stdout.write([run.databaseId, run.status, run.conclusion ?? "", run.url].join("|"));
    });
  ' "$integration_sha" "$dispatched_run_id" <<<"$runs_json")"
  if [[ -z "$run_line" ]]; then
    sleep "$workflow_sleep_seconds"
    continue
  fi

  IFS='|' read -r run_id run_status run_conclusion workflow_url <<<"$run_line"
  if [[ "$run_status" == "completed" ]]; then
    if [[ "$run_conclusion" != "success" ]]; then
      log "Release workflow failed: $workflow_url"
      write_health "failed" "workflow:${integration_sha}:${run_id}" "The T3 Code release workflow failed."
      exit 1
    fi
    workflow_completed=1
    break
  fi
  sleep "$workflow_sleep_seconds"
done

if [[ "$workflow_completed" != "1" ]]; then
  log "Timed out waiting for release workflow: ${workflow_url:-not found}"
  write_health "failed" "workflow-timeout:${integration_sha}" "The T3 Code release workflow did not appear or finish in time."
  exit 1
fi

log "Release workflow succeeded: $workflow_url"
write_release_state "pending"
current_stage="deploying fleet"
run_deployment "$version"
mark_deployment_complete
current_stage="complete"
write_health "healthy" "" "The T3 Code release channel is healthy."
log "Fleet release ${version} is complete."
