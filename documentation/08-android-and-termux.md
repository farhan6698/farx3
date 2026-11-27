# Farx on Android

Farx runs on your phone in two ways: a ready-made APK app, or building
from source in Termux.

## Option A — the Farx mobile app (APK)

The `android/` directory contains a complete Android Studio project that
embeds the Farx VM through JNI. GitHub Actions builds the APK on every
push to `main` and attaches it to the **Farx-Mobile** release.

1. Open <https://github.com/farhan6698/farx/releases>
2. Download `farx-mobile.apk` (debug-signed, installable)
3. Allow "install from unknown sources" when prompted
4. Open **Farx**, write code in the editor, press ▶ Run

The app runs the full language — classes, closures, async, stdlib —
entirely on-device, with no network needed.

### Building the APK yourself

```sh
cd android
gradle assembleDebug        # requires Android SDK + NDK
# output: app/build/outputs/apk/debug/app-debug.apk
```

The NDK build compiles the same C sources as the desktop binary
(`compiler/`, `runtime/`, etc.) via CMake — see
`android/app/src/main/jni/CMakeLists.txt`.

## Option B — Termux

```sh
pkg update && pkg install git clang make
git clone https://github.com/farhan6698/farx.git
cd farx
make
./farx run examples/hello.fx
```

Everything works in Termux, including the REPL and the package manager.
Note: `http`/`net` need network permission (Termux grants it by default).

## Files

```
android/
├── app/
│   ├── build.gradle              # NDK + CMake wiring, Java 8+
│   ├── src/main/
│   │   ├── AndroidManifest.xml
│   │   ├── java/com/farx/lang/
│   │   │   ├── MainActivity.java # editor + console UI (dark theme)
│   │   │   └── FarxEngine.java   # JNI bridge
│   │   └── jni/
│   │       ├── CMakeLists.txt    # compiles the Farx core for Android
│   │       └── farx_jni.c        # run-source + output capture
├── build.gradle, settings.gradle, gradle.properties
```

## CI

`.github/workflows/android.yml` builds the APK on ubuntu-latest with the
preinstalled Android SDK/NDK, uploads it as a workflow artifact and
publishes it on the `Farx-Mobile` release.
