# Building the Apple apps

One Xcode project, made by XcodeGen from `project.yml`, holds the iPhone client, the Mac client and Vein Server.

## Try a local build

Use an Apple silicon Mac with Xcode 26 or newer. Open Xcode once and install its Metal toolchain. Install [XcodeGen](https://github.com/yonaskolb/XcodeGen) with `brew install xcodegen`. For iPhone, also install iOS platform support in Xcode.

From a checkout or the extracted **Apple source ZIP**, open Terminal in the folder containing `apple/`. If using the ZIP, compare `shasum -a 256 vein-0.2.0-apple-source.zip` with the builder’s digest before opening it. Choose one command:

```sh
bash apple/quickstart.sh mac       # build the Mac viewer and sharing app
bash apple/quickstart.sh iphone    # prepare the iPhone project and open Xcode
```

The script uses Blood 0.0.30 if installed. Otherwise it downloads a temporary copy from GitHub and checks its SHA-256. It ignores personal connection presets.

- **Mac:** open `build/vein-0.2.0-macos-arm64-local.dmg`. Drag **Vein** to Applications to connect and **Vein Server** to share. This image uses ad hoc signing for local testing. Distribution requires notarisation.
- **iPhone:** connect your iPhone with Developer Mode enabled. Choose the **Vein** scheme and the phone as your destination. On the **Vein** target’s **Signing & Capabilities** tab, choose your Apple developer team and a unique bundle identifier. Select **Product → Run**. Use the same identifier for later builds to keep your settings.

The local ZIP contains only the sources for the Apple apps and their tests. It has its own checksum, separate from the installer checksums. To create it from the project checkout, run `python3 apple/source.py build/apple-source` with an empty output directory.

## Build from the full repository

On an Apple silicon Mac with Xcode 26 or newer (Apple Clang 17+), the iOS SDK and Metal toolchain, [XcodeGen](https://github.com/yonaskolb/XcodeGen) and [Blood](https://github.com/anomalyco/blood/releases/tag/v0.0.30) 0.0.30:

```sh
./build.sh codec && ./build.sh ios           # once, in the main folder
cp apple/local.env.example apple/local.env   # then put your Apple team in it
```

| Command | What |
|---|---|
| `apple/deploy.sh DEVICE-UDID` | The iPhone app, installed on your phone |
| `apple/deploy-mac.sh` | The Mac client, into Applications |
| `apple/deploy-server.sh` | Vein Server, into Applications |
| `apple/build.sh mac-debug`, `server-debug`, `sim` | Builds that need no Apple team |
| `apple/package.sh check` | All three apps, simulator and device builds, pairing tests and a local ad hoc Mac disk image |

To sign with your own team, also change the `co.upcastr` identifiers in `project.yml` and the scripts.

Run `VEIN_TEST_SIMULATOR=1 apple/package.sh check` to create a disposable iOS 26 simulator and a loopback display. A second client on the Mac holds control while the phone pairs and reconnects as a viewer. The phone then replaces its invitation, encounters the busy screen, takes over explicitly and reconnects from Keychain. The Mac must receive the handover and be able to rejoin as a viewer. On Macs with Metal, the tests also check the first picture, gesture help and the option to request control while watching. The script deletes its simulator after the tests.

Packaging reads `VERSION` and excludes personal presets in `local.env`. Only `apple/package.sh release` creates a distribution image and an App Store Connect export. It requires the signing identities, provisioning profile and notarisation credentials in [Making a release](../docs/RELEASING.md). Keep iPhone exports private for TestFlight.

The iPhone [privacy manifest](../clients/ios/PrivacyInfo.xcprivacy) covers app-only preferences and elapsed-time measurements. Packaging checks the bundled manifest against the source. Review the Xcode privacy report and App Store Connect disclosures before submitting a build, especially after changing storage, networking or dependencies.

The apps share one look, in `libs/apple/BloodTheme.swift` and `libs/apple/Blood.metal`: black, blood red, Anton and OpenMono (both OFL, licences in the app), after blood-lang.org. The moving parts are shaders. They pause during a session and stand still with Reduce Motion. On the Mac, the window decorations play one 3.2-second cycle when focused, then stop refreshing. `apple/icon.swift` draws the icon.

After building `mac-debug` and `server-debug`, run `swift apple/tools/idle.swift` on a Mac with Reduce Motion off. It opens each debug window with sharing off, simulates focus for the animations and checks that idle CPU stays below 2% of one core.

`apple/tools/probe.sh` builds the same client code without a window for macOS. It prints rates and can save the picture.
