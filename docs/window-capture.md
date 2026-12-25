# Window capture

`xrdome --capture` shows a live window from the desktop instead of a file: on the same flat screen
as a film, in 2D, or in 3D from estimated depth. It is for what has to stay interactive (games,
emulators, desktop applications). The application keeps the keyboard focus, its input, and its
sound.

It is not in release 0.1.0: build `main`. It is tested under Xvfb with software GL only, and has not
been run on a real GPU or on the glasses (see [STATUS.md](STATUS.md)).

It needs Linux with X11, and a build with the XCB libraries (see [Build and run](setup.md#build-and-run)).
A Linux build without them says `this xrdome was built without window capture`. On macOS and
Windows, `--capture` fails with `window capture needs Linux with X11`.

## Video on the web: give xrdome the link

For anything that has a link, do not capture a browser. Give mpv the link, which decodes the video
itself and can pause and seek:

```sh
xrdome --proj flat 'https://www.youtube.com/watch?v=VIDEO_ID'
```

This needs `yt-dlp` on `PATH` (Gentoo: `net-misc/yt-dlp`; Arch: `yt-dlp`). `--proj flat` is needed
for an ordinary video: the format of a link is not probed, so without the flag it opens as VR180
side by side. `--capture` is for everything that has no link.

## Choosing a window

`--capture` takes the place of the file argument; giving both is an error.

```sh
xrdome --capture pick          # click the window to show
xrdome --capture "title"       # the one window whose title contains the text
xrdome --capture 0x3a00007     # by X window id (xwininfo shows it)
```

- `pick` prints `capture: click the window to show (right button or Escape cancels)`. Cancelling
  exits 1.
- A title matches without regard to the case of ASCII letters. When no window matches, or several
  do, xrdome lists the candidates with their ids and exits 1.
- The desktop, a panel, and xrdome's own window are refused.

The window is chosen before the glasses switch to side-by-side mode, because the switch can move
windows. Add `--windowed` to try it in a desktop window without glasses.

## What you see at the start

On a GPU that can share the window's picture directly, stderr shows:

```
capture: "TITLE" 1920x1080 (egl)
```

`(copy)` in place of `(egl)`, after `xrdome: warning: capture: copying through the CPU`, is the
slower path: every changed picture is copied through main memory. `--capture-copy` forces it, for
diagnosis. So far only this path has run.

A window opens flat, mono, and in 2D, and has the keyboard focus. A window that is minimized at the
start gets a note, and appears once it is shown. Nothing is remembered for a window: each run starts
from the defaults, the [config file](usage.md#config-file), and the flags.

The pointer is drawn into the picture while it is over the window, about one frame behind.

## 3D

`D` turns 3D on and off, as for a film (see [Depth for films](photos.md#depth-for-films)). It needs
the depth helper: run [`xrdome-tools setup depth`](tools.md#setup) once, and have `xrdome-tools` on
`PATH`. The packages do not install it, so from a source tree give
`--depth-helper /path/to/xrdome/tools/xrdome-tools`. Without a helper the window stays 2D, with an
`xrdome: note: depth helper:` line.

Depth needs a flat mono picture: otherwise `D` prints `depth: flat mono windows only`. When the
window stops changing, the frames to the helper stop after half a second.

## Other formats

A window that already shows side-by-side 3D or VR180 can be viewed as such, with `--proj` and
`--layout`, or with the `P` and `M` keys. It always opens flat and mono unless a flag says otherwise.
For VR180 without `--layout`, the layout comes from the window's shape.

## Shortcuts while the other window has the focus

| Shortcut | Action |
|---|---|
| Ctrl+Super+D | 3D on or off |
| Ctrl+Super+- / = | Depth strength down / up |
| Ctrl+Super+R | Recenter, yaw only |
| Ctrl+Super+[ / ] | Zoom out / in |
| Ctrl+Super+L | Lock the screen to the head, or fix it |
| Ctrl+Super+Q | Quit |

They work only during a capture, also with Num Lock and Caps Lock on. When another program already
holds one, xrdome prints `xrdome: note: capture: Ctrl+Super+D is taken by another program` (with
that shortcut's name) and goes on. A key that the keyboard layout gives only with Shift or AltGr
gets a `not on this keyboard layout` note instead.

While xrdome's own window has the focus, the [usual keys](usage.md#keys) work, among them `,` and
`.` for the screen plane, which have no shortcut. Pause, seek, and debanding print
`capture: no such control for a live window`.

The flags for mpv and for files (`--mpv-profile`, `--mpv-opt`, `--mpv-log`, `--mpv-scale`,
`--hwdec`, `--require-hwdec`, `--deband`, `--fbo-format`, and `--resume`) have no effect on a
window.

## When the window changes

| Event | Result |
|---|---|
| Resized or made fullscreen | Followed; the last picture stays up until the new size has one |
| Minimized, or on another workspace | The last picture stays, and depth stops |
| Shown again | Continues |
| Closed, and the same application opened a new window within 3 s before or after | That window is followed |
| Closed, and no such window appears | xrdome exits 0, and switches the glasses back as after a film |
| A launcher stays open beside the game's window | Not followed: capture the game's window |

Some games replace their window when they go fullscreen, which is why a closed window is not yet
the end. "The same application" means the same process id (`_NET_WM_PID`) or the same `WM_CLASS`,
and an ordinary visible window; the largest wins. A window that was already open when xrdome started
is never picked, so closing one browser window does not show another.

## Known limits

- The direct (`egl`) path has not run on real hardware yet, so tearing, frame timing, and the
  focus under a real desktop are unchecked.
- A program that hides its pointer with `XFixesHideCursor` still shows one in the picture, because
  the X server does not report it. A program that hides it with an empty cursor shows none.
- Native Wayland windows cannot be captured.
- Protected video may show black. xrdome does nothing to work around DRM.
- Nothing is remembered per window.
- Menus, tooltips, and dialogs that an application opens as windows of their own do not appear on
  the glasses, only on the computer's screen.
- The shortcuts are ordinary X key grabs, so they do not fire while a program holds the whole
  keyboard, as some fullscreen games do.
- The game, the depth model, and xrdome share one GPU. A heavy game will lower the depth rate, its
  own frame rate, or both.
- Depth is estimated to trail the picture by 50 to 85 ms. This has not been measured.
- Text and game HUDs get estimated depth like everything else, so letters near an edge can bend.
- Capturing a fullscreen game may cost it direct scanout on the computer's own panel.

The captured pixels go to the GPU and, with 3D on, to the local depth helper through shared memory
(mode 0600). Nothing is written to disk or sent off the machine.
