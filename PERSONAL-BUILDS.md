# Personal Wolf image builds

The maintained branch of this downstream fork is `main`. Its existing
upstream-compatible Dockerfile, upstream GStreamer base, downstream Wolf
source and downstream DMA-BUF isolation are used unchanged.

The independent **Personal Wolf image** workflow runs format/source checks,
the existing Linux test matrix (both architectures and supported compiler
configurations), then builds and smoke-tests a linux/amd64 image against a
resolved upstream base digest, with fresh build/runtime package stages.
Only the exact successful tested image is packaged for a separate, least-
privilege publisher; no rebuilding occurs in the publisher.

Pull requests and the initial `ci/personal-ghcr` maintenance branch run checks
without exporting or publishing a package. Successful, current `main`
pushes, manual runs and scheduled runs can publish:

- `ghcr.io/joshcollis/wolf:main` (current successful maintained image)
- `ghcr.io/joshcollis/wolf:sha-<full-source-sha>-<run-id>-<attempt>`
  (an immutable build identity even when dependencies change at the same SHA)

The upstream Docker build/release workflows remain separate. Only the exact
personal repository and maintained main ref can publish this image. There are
no PATs, upstream credentials, alpha tags, or new upstream base publications.
The package uses the repository's `GITHUB_TOKEN` and an OCI source label for
this repository. Package visibility and Actions package access must be checked
after first publication; a public repository does not establish a public
GHCR package. No package visibility settings are changed here.

The recurring schedule is Monday 04:13 UTC. GitHub only runs scheduled
workflows from its default branch and requires a workflow file on the default
branch for manual dispatch. The fork uses the maintained `main` as its default branch, verified on
2026-12-23. This enables the recurring and manual workflows once this workflow
is merged into main. A main push can also build and publish. Do not copy the workflow to inherited beta or rewrite
branch history to work around GitHub's default-branch requirement.

The smoke checks verify boot, binaries, dynamic libraries, software codecs,
and the downstream plugin. They are not native GPU/Moonlight/SDR Main10
acceptance, which remains separately gated as documented in
[the SDR10 acceptance notes](docker/sdr10/acceptance.md). Publishing does not
pull onto a host, restart a Wolf session, or authorize native feature rollout.
Pin a tested digest or immutable run identity for a deployment.
