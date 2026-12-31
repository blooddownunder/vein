# Making a release

The release command dispatches the reviewed `main` commit to GitHub-hosted runners. A draft and publication require separate commands. A push alone runs checks. A published release never triggers a later upload of missing packages.

## Credentials and controls

Use repository environments restricted to `main`. Require a reviewer for `publication` and protect the signing environments. Keep credentials out of the repository, build directories, logs and command history.

| Environment | Required configuration |
|---|---|
| `ci` | No credentials. The regular build exercises the unsigned Windows installer, Apple compilation and an ad hoc Mac image. |
| `windows-signing` | Secrets `VEIN_WINDOWS_PFX` (base64 PFX with one code-signing identity) and `VEIN_WINDOWS_PASSWORD`. Requires an identity accepted by Windows and permission to use it on a disposable runner. The SDK signs and timestamps all four programs, then the MSI. If the issuer requires a hardware or hosted signer, integrate that provider before using this job. |
| `apple-signing` | Secrets `VEIN_APPLE_P12` (base64 PKCS#12 containing Developer ID Application and Apple Distribution identities), `VEIN_APPLE_PASSWORD`, `VEIN_APPLE_PROFILE` (base64 App Store profile for `co.upcastr.vein`) and `VEIN_APPLE_API_KEY` (base64 App Store Connect `.p8` with notarisation access). Variables `VEIN_TEAM`, `VEIN_MAC_IDENTITY`, `VEIN_KEY_ID`, `VEIN_ISSUER`, `VEIN_IPA_RECIPIENT` (an `age1…` public recipient). Keep its private identity offline. |
| `publication` | Required reviewers. The job uses GitHub's scoped workflow token. No signing keys are needed. |

Enable Actions and artifact attestations. Protect `main` and release tags. Check that the Apple identifiers, team, provisioning profile and App Store Connect record belong to the publisher. Ensure the distribution and export compliance declarations are accurate. The Apple release job sends the Mac image to Apple's notarisation service. It exports the iPhone package privately for TestFlight. It does not submit the iPhone app or publish the website.

## Before requesting a draft

1. Set `VERSION` and the matching `version` in `libs/codec/package.blood` and `libs/embedded/package.blood`. Update `docs/RELEASE.md` and the package examples. Check `docs/STATUS.md` against actual tests. For an upgrade baseline change, pin the prior MSI URL and SHA-256 in the build workflow and the Linux archive in `tests/upgrade.sh`.
2. Review the clean source tree, including untracked files, and merge through the normal review process. The command requires a clean `main` at the exact GitHub commit. Sign in with `gh` using a maintainer account that can dispatch and watch Actions runs.
3. Check space on the NanoKVM runner. The pinned Sipeed SDK expands to about 12 GB. Docker, compiler bootstrap, emulation and packaging require additional scratch space. Keep release archives, rollback data and signing identities separate from temporary builds.

For an **offline local candidate** put only the tested Linux, Windows and NanoKVM packages in a dedicated directory. Include both scripts, the matching GPL source and its checksum. The Mac image is optional here:

```sh
./tools/release.sh 0.2.0 --candidate build/candidates/v0.2.0
```

This generates and checks a candidate manifest and checksum list. Run it on Linux with Python 3.9+ and `dpkg-deb`. It checks the Debian file lists, launchers, links, permissions, dependencies, installation scripts and VM units against the checkout. It matches the portable programs to their Debian copies and verifies that the Linux and Windows viewers embed the current HTML, JavaScript, CSS and fonts. It also checks the NanoKVM installer, installed-file checksums and corresponding sources, including the prepared board tree. It verifies the executable headers for Linux x86-64, Windows x64 GUI and NanoKVM RISC-V with the double-float ABI. A changed source or guide can require rebuilding a package even when `VERSION` is unchanged. The command has no network, signing or publication step. Candidate metadata cannot pass the publication gate.

To preview these downloads, run `python3 build.py --candidate ../vein/build/candidates/v0.2.0` in the sibling website checkout. The preview includes a separately checksummed [Apple source ZIP](../apple) for local builds with Xcode. The regular Mac CI job extracts the same source layout and builds and tests the apps from it. Keep the ZIP outside the candidate package directory and the public website.

## Prepare and review

```sh
./tools/release.sh 0.2.0
```

The workflow rejects a different version or commit, an existing tag or a duplicate draft. Linux runs codec, package and interoperability checks, including real sessions in Chromium, Firefox and WebKit. The packaged Linux client and server must interoperate with the published 0.1.1 binaries on a private Sway desktop. The viewer must discover all 15 VM displays on isolated IPv4, IPv6 and dual-stack networks. Windows builds the native programs, tests a signed upgrade from 0.1.1, reinstall and removal, and compares the standalone ZIP with the installed files. Apple builds all three targets, checks pairing, saved reconnect and an explicit handover between a Mac client and a disposable iOS simulator, signs the apps, notarises and staples the DMG and exports the IPA. NanoKVM builds and emulates the RISC-V package, tests recovery and includes the corresponding GPL source.

Before creating the draft, a job with read-only access runs the packaged Linux viewer against a test server built from that GPL source. WebKit must decode real HEVC pictures, recover from packet loss, share the display with a second viewer and reconnect using saved access.

The final job accepts only the expected downloads. It checks package metadata, both embedded installer checksums and contents, generates `release.json` and `SHA256SUMS.txt`, and signs provenance for the set. It creates a draft targeting the exact commit, downloads every file again and verifies checksums, provenance, source revision and workflow identity. An interrupted upload can leave a partial draft. Inspect it on GitHub; the command will never replace one automatically.

Review the draft notes and assets. Verify `SHA256SUMS.txt` independently with `gh attestation verify SHA256SUMS.txt --repo blooddownunder/vein --signer-workflow blooddownunder/vein/.github/workflows/release.yml --source-digest "$(git rev-parse HEAD)"`. Compare its SHA-256 with the run summary. Test clean installation and upgrade on supported hardware. Pair two devices, watch, transfer control, interrupt a connection, revoke one device and check the other still works.

The encrypted `testflight-encrypted` artifact expires after seven days. On a trusted Mac, download it, use `age -d -i IDENTITY -o Vein.ipa vein-0.2.0-iphone.ipa.age` in private storage, and verify the signed archive and build number. Upload through Apple's Transporter only with separate approval. Verify the build on a physical iPhone before inviting testers. Never attach the IPA or any Apple keys to a release.

## Approve publication

Pass the **64-character digest of the reviewed checksum file** printed in the draft run summary:

```sh
./tools/release.sh 0.2.0 --publish SHA256_OF_REVIEWED_SUMS
```

The publication job checks `main` and the draft again, re-downloads the assets and repeats verification against that digest. It publishes the existing draft without rebuilding and confirms the tag resolves to the reviewed commit. If checks fail, investigate before retrying. Do not reuse or move a published tag.

After publication, refresh the [website](https://github.com/blooddownunder/website) with `python3 vein_downloads.py --refresh`, verify its snapshot and build, then deploy through the website's normal approval process. Link TestFlight or the App Store only once the invitation or listing is public.
