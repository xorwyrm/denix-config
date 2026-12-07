# Official Mullvad utility to negotiate a post-quantum ephemeral WireGuard peer
# (Classic McEliece 460896 Round3 + ML-KEM-1024 PSK) over Mullvad's in-tunnel
# gRPC API (10.64.0.1:1337) on a standalone WireGuard interface.
{
  buildGoModule,
  fetchFromGitHub,
  lib,
}:
buildGoModule (finalAttrs: {
  pname = "mullvad-upgrade-tunnel";
  version = "1.0.6-unstable-2026-10-22";

  src = fetchFromGitHub {
    owner = "mullvad";
    repo = "wgephemeralpeer";
    rev = "1c88fc427873a589186318eddb953ed9b2bacd61";
    hash = "sha256-FReqUI/V5otyPGaeXsAgEhzDJsPCtE8CAsiSFwK5GfA=";
  };

  # Upstream vendors all Go module dependencies in vendor/.
  vendorHash = null;

  subPackages = ["cmd/mullvad-upgrade-tunnel"];
  env.CGO_ENABLED = 0;

  ldflags = [
    "-s"
    "-w"
    "-X main.VERSION=${finalAttrs.version}"
  ];

  # Tests exercise network/WireGuard mocks; skip in the Nix build sandbox.
  doCheck = false;

  meta = {
    description = "Negotiate a post-quantum Mullvad WireGuard ephemeral peer and PSK";
    homepage = "https://github.com/mullvad/wgephemeralpeer";
    license = lib.licenses.gpl3Only;
    mainProgram = "mullvad-upgrade-tunnel";
    platforms = lib.platforms.linux;
  };
})
