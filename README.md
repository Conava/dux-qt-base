# dux-qt-runtime

Shared QML runtime for Dux apps. Based on
[quickshell](https://quickshell.outfoxxed.me) by outfoxxed, with changes for
loading the runtime into an app's own process. Apps such as dms use
`libdux-qt-runtime.so.0` to run their UI under their own name without installing
`qs`.

The upstream QML imports, config format, pragmas, IPC commands, runtime paths
and plugin support are retained. Use the quickshell docs for those APIs.
The additions below are specific to this fork.

Linux and the BSDs get every module. Windows and macOS get the portable ones,
see [Windows and macOS](#windows-and-macos).

The upstream base is `9b0f339b`, after v0.3.2. See [UPSTREAM.md](UPSTREAM.md)
for the included patches and modification history.

## Build

Requires Qt 6.8 or later. See [BUILD.md](BUILD.md) for dependencies and
packaging details.

```sh
cmake -GNinja -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCMAKE_INSTALL_PREFIX=/usr -DCMAKE_INSTALL_LIBDIR=lib -DDISTRIBUTOR=yourname
cmake --build build
cmake --install build
```

Installs the shared library, C header and `dux-qt-runtime.pc`. QML modules are
built into the library. There is no separate QML install, desktop entry, icon
or `qs` symlink. The internal CMake target is named `quickshell`.

jemalloc is disabled by default. The crash handler is on by default on Linux
and needs `cpptrace`; `-DCRASH_HANDLER=OFF` builds without it. Set
`-DBUILD_EXECUTABLE=ON` to also build a standalone executable named
`dux-qt-runtime`.

## Use

The C API is declared in `include/dux-qt-runtime/dux_qt_runtime.h`:

```c
#include <dux-qt-runtime/dux_qt_runtime.h>

int dqr_main(int argc, char** argv);
const char* dqr_version(void);
const char* dqr_git_revision(void);
```

Pass the quickshell command line to `dqr_main`, including `argv[0]`. It returns
the command's exit status. Run it on the main thread, once per process.
`dqr_version` and `dqr_git_revision` return the library's build version and
commit.

### Wrappers

A wrapper passes its command line to `dqr_main`. [example](example) has four,
with a `shell.qml` to run. The full set, with Go, Rust, LuaJIT and Bun, is at
[duxlabs.dev/docs/qtruntime/wrappers](https://duxlabs.dev/docs/qtruntime/wrappers).

In C, with the header and `dux-qt-runtime.pc` installed:

```c
#include <dux-qt-runtime/dux_qt_runtime.h>

int main(int argc, char** argv) { return dqr_main(argc, argv); }
```

```sh
cc example/main.c $(pkg-config --cflags --libs dux-qt-runtime) -o hello
./hello -p example/shell.qml
```

Without a compiler, with only the library installed:

```python
#!/usr/bin/env python3
import ctypes
import signal
import sys

signal.signal(signal.SIGINT, signal.SIG_DFL)

lib = ctypes.CDLL("libdux-qt-runtime.so.0")
lib.dqr_main.argtypes = [ctypes.c_int, ctypes.POINTER(ctypes.c_char_p)]
lib.dqr_main.restype = ctypes.c_int

args = [arg.encode() for arg in sys.argv]
argv = (ctypes.c_char_p * (len(args) + 1))(*args, None)
sys.exit(lib.dqr_main(len(args), argv))
```

```sh
example/run.py -p example/shell.qml
```

`example/run.rb` does the same with Ruby's `fiddle`. `example/run.sh` is a bash
script that hands the call to `python3`, as bash cannot call into a library.

Python and Ruby install their own signal handlers, and those did not run while
`dqr_main` was running: Ctrl+C had no effect on either, nor SIGTERM on Ruby.
The wrappers put the default handlers back first.

For Go, use `github.com/duxlabs-dev/dux-go/qtruntime`. The package starts another
instance of the app with the `qs` subcommand, then loads the library using
purego. It requires no cgo. Other commands do not load Qt.

Library lookup order:

1. An embedded library extracted by the app.
2. `libdux-qt-runtime.so.0` in the executable's directory.
3. `../lib/<binary name>/libdux-qt-runtime.so.0`, relative to that directory.
4. `libdux-qt-runtime.so.0` through the system loader.

If none loads, it falls back to the old `libdux-qt-base.so.0` and its `dqb_*`
functions.

## Renamed from dux-qt-base

This library was `dux-qt-base` with `dqb_*` functions. The `dux-qt-runtime`
packages provide and replace `dux-qt-base`, so apps built before the rename
need a rebuild against `libdux-qt-runtime`.

## Windows and macOS

The build leaves out Wayland, X11, DBus and the system services, so the QML
modules are `Quickshell`, `Quickshell.Io` and `Quickshell.Widgets`. A config
that imports a service module does not load there.

`Quickshell.Wayland` stays importable with the two types apps use, so the same
QML runs everywhere. Any build without Wayland gets this version of the module:

- `ToplevelManager` lists the windows of the app itself as `Toplevel`s, with
  the same properties and functions as on Wayland. `activate()` restores,
  raises and focuses the window.
- `BackgroundEffect.blurRegion` is accepted and has no effect. There is no
  blur outside of Wayland yet.

The library is `dux-qt-runtime.dll` with the import library `libdux-qt-runtime.a` on
Windows. On macOS CMake names it `libdux-qt-runtime.0.dylib`.

What differs from Linux:

- Runtime files go to `XDG_RUNTIME_DIR` if it is set, otherwise to the user's
  temp dir. Nothing clears that dir at logout, so old instance dirs stay.
- Named configs are looked up in `~/.config/quickshell`, then in Qt's
  generic config locations.
- `Socket` and `SocketServer` are named pipes on Windows. The instance IPC
  socket is one too.
- Windows has no signals. `Process.running = false` kills the process, and
  `Process.signal()` only acts on SIGTERM and SIGKILL, by killing it.
- `--daemonize` is not available.
- `RenderControl` and `DiskCache` are accepted and do nothing. Render control
  is Wayland only and the disk cache needs a runtime dir in memory.
- On Windows the `tooling` command links files into the config dir, which needs
  an account that may create symbolic links.
- Icon lookup still follows the XDG layout: `XDG_DATA_DIRS`, `~/.icons` and
  Qt's generic data location.

Windows is built with llvm-mingw and tested under Wine. MSVC is untested. The
macOS build is compile checked only so far.

## QML additions

- Icon lookup: `Quickshell.iconTheme`, `Quickshell.iconIndexRevision` and
  `Quickshell.iconFile()`. A background task indexes the theme.
  `iconFile()` reads that index without filesystem access.
- Icon theme changes: `Quickshell.iconTheme` follows the system's icon theme
  while none is set, and `Quickshell.iconThemeRevision` increases when it changes.
  `image://icon/` URLs take `rev` as their last parameter, as in
  `Quickshell.iconPath("folder") + "?rev=" + Quickshell.iconThemeRevision`,
  so an image reloads when the theme changes. A platform theme that swaps
  the icon theme without a theme or palette event (qt6ct, icons alone) is
  noticed at the next such event, or when a window is shown.
- Icon colors: `color=rrggbb` before `rev` in an `image://icon/` URL, as in
  `?color=e6e9ef&rev=1`, replaces the `ColorScheme-Text` color in the
  `current-color-scheme` stylesheet of the icon theme's plain SVGs. Check for it
  with `Quickshell.hasVersion(0, 4, ["icon-color"])`.
- String storage: `Quickshell.createStringMap()` stores entries outside the
  JavaScript heap.
- Animation timing: `Quickshell.frameDelta()`, `Quickshell.springCoefficients()`
  and `Quickshell.springFrameCoefficients()`.
- Window properties: `FloatingWindow.appId`, `FloatingWindow.foreignParent`
  and `inputOnly`.
- Layer focus: `WlrLayershell.focusOnMap` and
  `WlrLayershell.releaseKeyboardFocus()`.

`inputOnly` and the layer focus additions require `RenderControl`.
Without it, `frameDelta()` returns the supplied frame time unchanged.

The notification server sends `ActivationToken` before `ActionInvoked`.

Add `//@ pragma DiskCache` to load a config through the VFS mirror and enable
the QML disk cache. The runtime also frees unused render buffers, respects
requested image sizes and delays creating the preprocessing engine until it
is needed. On glibc, startup sets the malloc mmap and trim thresholds unless
they have been configured through the environment.

Ten seconds after a config loads, the runtime collects JavaScript garbage,
drops unused compiled components and returns freed heap pages to the system.
It also unmaps the resident pages of the host executable and of LLVM, which
startup touched and which come back from the page cache if they are needed.

## Rendering

Add `//@ pragma RenderControl` for offscreen rendering with partial damage
on OpenGL or Vulkan. This requires `WAYLAND_RENDER_CONTROL`, which is enabled
in the default build.

Each window gets a render thread and graphics device. To render on the GUI
thread, set `QS_RENDER_THREAD=0`. Hiding a window releases its surface buffers.
Its thread and device stay for the next window to show, one pair at most.
Windows with `inputOnly` use a transparent pixel scaled to the window size.

A window that has not drawn for three seconds keeps one buffer and frees its
render targets and depth buffer. An `inputOnly` window frees its scene and
device after the same time. Two seconds later the device allocates and frees a
small texture, which is when Mesa drops the buffers it cached from those frees.

On OpenGL a frame redraws only its damaged part. Set `QS_NO_PARTIAL_REPAINT=1`
to redraw whole frames.

For frame timing logs, set:

```sh
export QS_FRAME_TRACE=1
export QT_LOGGING_RULES='quickshell.wayland.rendercontrol.frame.debug=true;quickshell.wayland.rendercontrol.presentation.debug=true'
```

The frame log records CPU time for polish, sync and rendering, plus buffer
allocations. The presentation log records compositor feedback, refresh
intervals and time since the frame request and the window's last input event.
Match entries by frame serial. GPU execution time is not measured.
Presentation logging requires compositor support for `wp_presentation`.

Build and contribution policies are in [HACKING.md](HACKING.md) and
[CONTRIBUTING.md](CONTRIBUTING.md).

## License

LGPL-3.0-only. The license texts are [LICENSE](LICENSE) and
[LICENSE-GPL](LICENSE-GPL); the modification notice is in
[UPSTREAM.md](UPSTREAM.md). When distributing an app linked to this library,
include both licenses and a notice of its use under the LGPL. See section 4
of [LICENSE](LICENSE) for the full terms.
