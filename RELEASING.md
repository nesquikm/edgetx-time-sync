# Releasing

Binary releases are built by GitHub Actions only ([release.yml](.github/workflows/release.yml)). A build from
your own computer is never published: its images embed your computer's paths (your home folder) and its local
build time.

## Cutting a release

1. On `main`, bump `TSYNC_FW_VERSION` in [src/config.h](src/config.h) to the new `X.Y.Z`, give
   [CHANGELOG.md](CHANGELOG.md) its `## X.Y.Z` section (the release notes link to it; packaging refuses a version
   without one), update or remove the version's own note under *Changes since the last release* in
   [.github/release-notes.md](.github/release-notes.md), and merge it. CI must be green on that commit.
2. Tag that commit of `main` and push the tag:

   ```sh
   git switch main && git pull --ff-only
   git tag -a vX.Y.Z -m "TimeSync X.Y.Z"
   git push origin vX.Y.Z
   ```

3. The *Release* workflow builds the four environments from the tagged commit and publishes a GitHub
   release with the release set: `merged-<env>.bin` (the first install over USB, at 0x0) and
   `update-<env>.bin` (an update over USB that keeps the settings, at 0xe000) for all four environments,
   `firmware-<env>.bin` for the two NMEA ones (`xiao_esp32c3`, `supermini_esp32c3`), `TimeSync-lua-X.Y.Z.zip`
   (the radio's scripts as on the SD card: the tool in `SCRIPTS/TOOLS/TimeSync/` and the LUA-only route's
   background clock `SCRIPTS/FUNCTIONS/tsync.lua`) and `SHA256SUMS`, with
   [.github/release-notes.md](.github/release-notes.md) as its text. Check the release page when it's done.

## What the workflow checks

- The tag is `v` + `TSYNC_FW_VERSION`, and the tagged commit is on `main` (`git merge-base --is-ancestor`).
- No `secrets.h` (any case) in the tree. The toolchain is a fresh install: no cache, the PlatformIO version
  pinned in the workflow, the platform and library versions pinned in [platformio.ini](platformio.ini). Builds run
  in UTC.
- [tools/package_release.sh](tools/package_release.sh): [CHANGELOG.md](CHANGELOG.md) has a `## X.Y.Z` section,
  every app image's descriptor is `TSYNC-IMAGE 1 <board> <variant> X.Y.Z+<commit>` for its environment (no
  `-dirty`, no other commit, board or variant), every merged image holds exactly its build's app at 0x10000, every update image is byte for byte
  its merged image from 0xe000 to the end of the app, no file has the private-build marker or a path from
  outside the runner, and the set is exactly the files above. The workflow re-checks the descriptors, the
  update images, the marker, a clean tree, the file list and the checksums on its own.
- Before publishing: no release exists for the tag yet, and the tag still names the commit that was built.
- Every action in both workflows is pinned by commit SHA (Dependabot proposes updates).

The workflow can't control who pushes tags. Protect them with a tag ruleset (*Settings → Rules → Rulesets*,
target tags `v*`: restrict creation, updates and deletions to maintainers, and block force pushes).

## Dry run

*Actions → Release → Run workflow* (`workflow_dispatch`) runs the same build and checks and uploads the set as
the workflow artifact *release*, without publishing anything. From a branch other than `main` it warns instead of
failing.

Locally, `tools/package_release.sh X.Y.Z dist/release --repo-url https://github.com/<owner>/<repo>` builds and
checks the set the same way, but refuses its own images because of the local paths in them. Add
`--allow-local-paths` to see the set anyway: it ends with `LOCAL DRY RUN`, and those files must not be published.

## Recovery

- **The build job failed** (any check, the build, the packaging): nothing was published. Fix the cause on
  `main`, then delete the tag and tag the fixed commit (if `TSYNC_FW_VERSION` changed, use the new version's tag):

  ```sh
  git push origin :refs/tags/vX.Y.Z && git tag -d vX.Y.Z
  git tag -a vX.Y.Z -m "TimeSync X.Y.Z" <fixed commit> && git push origin vX.Y.Z
  ```

  If the cause was outside the repo (a runner or network failure), *Re-run all jobs* is enough.
- **The release job failed**: `gh release create` makes a draft, uploads the files, then publishes it, so a failed
  upload leaves a draft or a release with only some of the files. Re-running stops at "a release for vX.Y.Z
  exists already" until it's gone. Delete it (keep the tag), then *Re-run failed jobs*:

  ```sh
  gh release delete vX.Y.Z --yes
  ```

  If the tag was moved after the build, the job refuses ("the tag now names ..."): a re-run always builds the
  run's original commit, so don't re-run it. Pushing the moved tag started a run of its own, for the commit
  the tag names now.
- **A release went out with a mistake**: don't replace its files. Delete the release (`gh release delete vX.Y.Z
  --yes --cleanup-tag`) only if nobody can have downloaded it yet; otherwise bump the version and release again.
