# Building the Apple apps

One Xcode project, made by XcodeGen from `project.yml`, holds the iPhone client, the Mac client and Vein Server.

On a Mac with Xcode, [XcodeGen](https://github.com/yonaskolb/XcodeGen) and [Blood](https://github.com/anomalyco/blood/releases/tag/v0.0.27) 0.0.27:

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

To sign with your own team, also change the `co.upcastr` identifiers in `project.yml` and the scripts.

The apps share one look, in `libs/apple/BloodTheme.swift` and `libs/apple/Blood.metal`: black, blood red, Anton and OpenMono (both OFL, licences in the app), after blood-lang.org. The moving parts are shaders. They pause during a session and stand still with Reduce Motion. On the Mac, the window decorations play one 3.2-second cycle when focused, then stop refreshing. `apple/icon.swift` draws the icon.

After building `mac-debug` and `server-debug`, run `swift apple/tools/idle.swift` on a Mac with Reduce Motion off. It opens each debug window with sharing off, simulates focus for the animations and checks that idle CPU stays below 2% of one core.

`apple/tools/probe.sh` builds the same client code without a window for macOS. It prints rates and can save the picture.
