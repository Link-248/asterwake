# Releasing

**Actions → release → Run workflow** on `main` runs [release.yml](../.github/workflows/release.yml). It builds and signs the version in [app/release.properties](../app/release.properties) and leaves it as a draft release:

| Job | What it does |
|---|---|
| Version | checks [app/release.properties](../app/release.properties), and that `versionCode` is higher than the last release's |
| Build | builds the unsigned APK, the source archive and the manifest, with no key and no cache |
| Sign | waits for the maintainer's approval, checks the package and version, signs and checks the certificate; it runs no code from the repository |
| Draft | writes the checksums, records the build provenance and makes the draft with its changes |

Nothing is public until the draft is published by hand. That creates the tag `v<version>` on the commit the draft was built from, and [discord-release.yml](../.github/workflows/discord-release.yml) announces it.

## Each release

1. In [app/release.properties](../app/release.properties), set `version`, `versionCode` (higher than the last) and `kind` (`major`, `hotfix`, `critical` or `preview`) on `main`.
2. Run the workflow, and approve the Sign job when the build is done.
3. Install the draft's APK on a device and check it. If something is wrong, delete the draft, fix it on `main` and run the workflow again: no tag exists yet, so the version number stays free.
4. Edit the draft's text and publish it. The changes it lists are the titles of the commits since the last release that start with `feat`, `fix` or `perf`.
5. Keep the run's `symbols` artifact: crash reports of this release need it, and GitHub deletes it after 90 days.

On another branch only the first two jobs run, which tries out the build: the environment that holds the key refuses the Sign job.

## Set up once

These need the repository's admin and the [GitHub CLI](https://cli.github.com). `R` is the repository, as `owner/name`.

1. **The `release` environment**, open to `main` only, with the maintainer's approval for each run:

   ```sh
   gh api -X PUT "repos/$R/environments/release" --input - <<JSON
   {"reviewers": [{"type": "User", "id": $(gh api user -q .id)}], "deployment_branch_policy": {"protected_branches": false, "custom_branch_policies": true}}
   JSON
   gh api -X POST "repos/$R/environments/release/deployment-branch-policies" -f name=main -f type=branch
   ```

2. **The signing key**, as secrets of that environment. It is the key the published app is signed with; its password opens both the store and the key.

   ```sh
   base64 < release.keystore | gh secret set NX_SIGN_STORE_BASE64 --env release -R "$R"
   printf %s "<alias>" | gh secret set NX_SIGN_ALIAS --env release -R "$R"
   gh secret set NX_SIGN_PASS --env release -R "$R"   # asks for the value
   ```

3. **The address of the problem reports**, the one the app is built with:

   ```sh
   gh variable set NX_REPORT_URL -R "$R" --body "https://<host>"
   ```

The announcement uses the repository secret `DISCORD_RELEASE_WEBHOOK` and the variables `DISCORD_ANNOUNCEMENTS_CHANNEL_ID` and `DISCORD_MEMBER_ROLE_ID`.

## Parts built elsewhere

The Turnip drivers, Mesa's OpenGL archive, the FSR 4.1 Lite shaders and the lsfg-hexagon DSP library come from the published APK that `INPUTS_URL` and `INPUTS_SHA256` in [release.yml](../.github/workflows/release.yml) name. [SOURCES.md](../platform/android/SOURCES.md) lists where they come from. When one of them changes, put the new file in a release of its own, whose tag must not start with `v` so that neither the app's updater nor the announcement takes it for a version, and fetch it in the Inputs step with its SHA-256. Once a version with the new part is published, point `INPUTS_URL` at its APK instead.

The versions of the build tools are at the top of [release.yml](../.github/workflows/release.yml); the Gradle version and its checksum are in [gradle-wrapper.properties](../app/gradle/wrapper/gradle-wrapper.properties).

## Checking a download

```sh
shasum -a 256 -c SHA256SUMS.txt
apksigner verify --print-certs asterwake-<version>.apk
gh attestation verify asterwake-<version>.apk -R "$R" --signer-workflow "$R/.github/workflows/release.yml" --deny-self-hosted-runners
```

The certificate is the one the manifest names. The attestation shows that this workflow built the file, and from which commit.
