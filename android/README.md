# SUB Pocket for Android

[Download the signed Android prerelease](https://github.com/subhobhai943/SUB-LANG/releases/tag/v1.0.13-alpha) and choose the APK under Assets.

Write and run SUB programs on Android 9 or later. The APK includes the SUB
interpreter, bytecode VM and standard library sources. No Termux installation,
network connection, compiler download or sign-in is needed on the phone.

## Run a program

1. Open **SUB Pocket** and tap **Run** to print a greeting and a table of squares.
2. Choose **Examples → Ask a question** to try `input()`. Run the program,
   type into **Program input** and tap **Send**. Use **Stop** to interrupt a run.
3. Try **Examples → Fibonacci** to import the bundled `math` module.
4. Use **Open** to load a UTF-8 source file. **Save as** writes a copy through
   Android's document picker. The current draft is also stored privately on
   the phone. Export a copy before replacing it or uninstalling the app.

The app runs one source file at a time. Opening a document does not import
neighboring files. Each run starts a fresh interpreter in the app's private
files directory, with the source named `main.sb`. Files written there by a
program can persist between runs. Run trusted programs only. The interpreter
process has the same app permissions as the editor. There is no separate
sandbox for scripts. The app requests no storage or network permissions.

The editor accepts files up to 256 KiB. Syntax highlighting pauses for large
documents. A run stops at 65,536 console characters. Features that depend on
external language runtimes, desktop system tools or optional shared libraries
are not bundled. This is an interpreter app and does not produce APKs.

## Build on Linux x86-64

Use JDK 17, Bash, the Android SDK platform 35, Build Tools 35.0.0 and the
Android NDK r27d. With Android command-line tools on PATH, run from the repo
root with `ANDROID_HOME` set to the SDK directory.

```sh
sdkmanager "platforms;android-35" "build-tools;35.0.0" "ndk;27.3.13750724" "platform-tools"
./android/build.sh
adb -d install -r android/build/sub-pocket.apk
```

The default build includes ARMv7, ARM64 and x86-64. For a smaller device build
use `SUB_ABIS=armeabi-v7a ./android/build.sh` or set `SUB_ABIS=arm64-v8a`.
Set `ANDROID_NDK_HOME` if your NDK is installed outside the SDK directory.
A local debug key is generated in `android/build`. Keep the key for future
updates. For your own signing key, set `SUB_KEYSTORE` to a single-key keystore
and `SUB_STORE_PASS` to its password. Signed release builds use
`dev.sublang.android` while debug builds use `dev.sublang.pocket`. The two
installations have separate private data and can coexist on one phone.
Keep the release key and password outside the repository. Updates must use
the same key and an increasing version code.

The build packages an Android PIE executable as `lib/<abi>/libsubi.so` for
installation in Android's native library directory. The Java editor starts
it with `ProcessBuilder` and communicates through standard input and output.
It uses SUB's portable C runtime helpers. No Android build tools are needed
by the normal desktop Makefile.

## Tests

Build the desktop interpreter with `make interpreter` and run
`./android/test.sh` to exercise the same Java process runner with imports,
UTF-8 input, interruption and output limits. On the device, check the three
examples, an intentional syntax error, Stop during input, and a Save as/Open
round trip. The desktop tests do not verify Android UI or device ABI support.
