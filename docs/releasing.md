# Releasing

Pushing a tag `v<version>` runs [release.yml](../.github/workflows/release.yml), which publishes the release:

| Job | What it does |
|---|---|
| Version | checks the tag against [android/release.properties](../android/release.properties) and that `versionCode` is higher than the last release's |
| Build | builds the unsigned APK, the source archive and the manifest, with no key and no cache |
| Sign | checks the package and version, signs and checks the certificate; it runs no code from the repository |
| Release | writes the checksums, records the build provenance and publishes the release with its changes |
| Announce | posts the release to Discord ([discord-release.yml](../.github/workflows/discord-release.yml)) |

The tests run in [tests.yml](../.github/workflows/tests.yml) on pull requests and on `main`.

## Set up once

These need the repository's admin and the [GitHub CLI](https://cli.github.com). `R` is the repository, as `owner/name`.

1. **The `release` environment**, open to version tags only:

   ```sh
   gh api -X PUT "repos/$R/environments/release" --input - <<JSON
   {"deployment_branch_policy": {"protected_branches": false, "custom_branch_policies": true}}
   JSON
   gh api -X POST "repos/$R/environments/release/deployment-branch-policies" -f name='v*' -f type=tag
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

4. **The build inputs.** The Turnip drivers, Mesa's OpenGL archive, the FSR 4.1 Lite shaders and the lsfg-hexagon DSP library are taken as published. Pack them from a published APK and put them in a release tagged `build-inputs-2`, which the in-app updater ignores:

   ```sh
   mkdir -p inputs/fsr4/fsr412_lite inputs/fsr4/adsp
   unzip -j asterwake-<version>.apk 'assets/thor/*.zip' assets/gl/mesa-gl.zip -d inputs
   unzip -j asterwake-<version>.apk 'assets/fsr4/fsr412_lite/*' -d inputs/fsr4/fsr412_lite
   unzip -j asterwake-<version>.apk assets/fsr4/adsp/libthorflow_skel.so -d inputs/fsr4/adsp
   tar -czf build-inputs-2.tar.gz -C inputs .
   gh release create build-inputs-2 build-inputs-2.tar.gz -R "$R" --prerelease --latest=false --title "Release build inputs 2" --notes "Sources and licences: android/SOURCES.md and android/NOTICE.md."
   shasum -a 256 build-inputs-2.tar.gz   # goes in release.yml, INPUTS_SHA256
   ```

   Put the hash in `INPUTS_SHA256` in [release.yml](../.github/workflows/release.yml). When a driver or another of these parts changes, repeat this step with a new tag (`build-inputs-3`), and set `INPUTS_TAG` and `INPUTS_SHA256` before tagging the release.

5. **Protections.** A ruleset that lets only admins create, move or delete `v*` tags, and **Settings → General → Immutable releases**, which fixes a release's files and tag once it is published.

The announcement uses the repository secret `DISCORD_RELEASE_WEBHOOK` and the variables `DISCORD_ANNOUNCEMENTS_CHANNEL_ID` and `DISCORD_MEMBER_ROLE_ID`.

## Each release

1. In [android/release.properties](../android/release.properties), set `version`, `versionCode` (higher than the last) and `kind` (`major`, `hotfix`, `critical` or `preview`), and merge that into `main`.
2. Tag that commit and push the tag:

   ```sh
   git tag v<version> && git push origin v<version>
   ```

3. The release is published when the run in **Actions** finishes.

The changes listed in the release are the titles of the commits since the last one that start with `feat`, `fix` or `perf`. The text can be edited on the release's page.

The announcement is posted by the run that publishes the release, once.

## Checking a download

```sh
shasum -a 256 -c SHA256SUMS.txt
apksigner verify --print-certs asterwake-<version>.apk
gh attestation verify asterwake-<version>.apk -R "$R" --signer-workflow "$R/.github/workflows/release.yml" \
  --source-ref refs/tags/v<version> --deny-self-hosted-runners
```

The certificate is the one the manifest names. The attestation shows that the file was built by this workflow from this tag.

## Tool versions

They are variables at the top of [release.yml](../.github/workflows/release.yml); the Gradle version and its checksum are in [gradle-wrapper.properties](../android/app/gradle/wrapper/gradle-wrapper.properties).
