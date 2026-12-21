# CIDEditor-SDK

Everything needed to build CIDEditor from source, kept out of the source repo.

| Folder | What's in it |
| --- | --- |
| `setup/` | **CIDE-DevSetup.exe**, the one-window setup app. Plain C++ (Win32, DirectX 11, Dear ImGui), so it uses none of the toolchain it installs. |
| `bundle/` | `make-bundle.sh`, which freezes a working toolchain into `cide-sdk-windows.zip`. |
| `out/` | What those make (not in git). |

## Setting up a computer

Run `CIDE-DevSetup.exe` and pick an empty folder (or an existing CIDEditor-Source folder). It:

1. installs Visual Studio's C++ build tools if they're missing (Microsoft's own installer, C++ workload only)
2. puts a portable Git in `.sdk\git` if Git is missing
3. downloads CIDEditor-Source - it's private, so a browser window asks you to sign in to a GitHub account with access
4. unpacks the frozen bundle: Haxe and Neko into `.sdk\`, the libraries into `.haxelib\`
5. adds `.sdk\bin\cide.bat` to your PATH, so `cide` works in any new terminal
6. starts the first build in its own terminal window

If `cide-sdk-windows.zip` is in the same folder as the app, it's used instead of downloading one.
Otherwise the app downloads it from this repo's latest release. Closing the app stops whatever it was
doing, except the first build.

## Making a new bundle

After updating libraries in CIDEditor-Source and checking a build works, from Git Bash:

```
bash bundle/make-bundle.sh
```

It reads `../../CIDEditor-Source` (next to `CIDEditor_Development`), or the folder in `CIDE_SOURCE`, and
writes `out/cide-sdk-windows.zip`, its `.sha256` and `sdk.json`. It leaves out git history, build
leftovers, Lime's C++ sources and unused libraries.

Publish both files on a release of this repo so the app can download them:

```
gh release create sdk-YYYY-MM-DD out/cide-sdk-windows.zip out/cide-sdk-windows.zip.sha256 -R C-I-D-E-LABS/CIDEditor-SDK --title "SDK YYYY-MM-DD"
```

## Building the app

Run `setup\build.bat` (needs Visual Studio's C++ tools). It writes `out\CIDE-DevSetup.exe`.
Dear ImGui is in `setup\imgui` with its license.
