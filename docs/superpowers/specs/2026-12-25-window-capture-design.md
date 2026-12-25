# Live window capture: design

Status: approved by the owner on 2026-12-25. Plan: `docs/superpowers/plans/2026-12-25-window-capture.md`.

## 1. Goal and why

Show a live window from the laptop's desktop on the glasses, through the same path a film takes: a large
head-tracked screen, in 2D or in 3D from estimated depth. xrdome opens files, photos, and links today. A window
adds everything that has to stay interactive, games first.

Web video is already covered. The owner checked on 2026-12-25 that `xrdome URL` plays YouTube and other sites
through mpv, so this design does not serve video that a link can open.

**Success:** the owner plays a windowed or fullscreen game on the laptop with its keyboard, mouse, or gamepad, sees
it on the glasses in 3D, and does not have to give xrdome the keyboard focus (section 8 has one exception).

### Goals

- Any ordinary X11 window: games (native and Proton), emulators, and desktop applications.
- The newest contents of the window in every frame drawn. The picture never waits for depth.
- The application keeps the focus, its input, and its sound.
- File, photo, and link playback behave exactly as before.

### Not in this version

- Steam Deck Game Mode, native Wayland windows, whole-desktop capture, and several windows at once.
- Holding a picture until its own depth is ready. That is a separate piece of work for files and links, where mpv
  owns the sound and can delay it.
- Browser-only video services. A window that the browser blacks out stays black; nothing works around DRM.
- Sending input from the glasses' view to the window, and settings remembered per application.

### What would make it a failure

- A torn or stuttering picture, or a slower film path.
- xrdome taking the focus, or crashing when the captured window goes away.
- Captured pixels written to disk or sent off the machine. They go only to the GPU and to the local depth helper,
  through the existing shared-memory ring (mode 0600).

## 2. Constraints

- Linux with X11 on EGL, as xrdome already requires. The reference machine is the laptop: Gentoo, OpenRC, MATE on
  Xorg, Radeon 860M, 3840x1080 at 60 Hz on the glasses.
- macOS, Windows, and Android must keep building and passing their tests. There, `--capture` fails with
  "window capture needs Linux with X11".
- No root, no systemd, and no new runtime service.
- xrdome is GPL-2.0-or-later. OBS and picom may be read for facts; no code is copied from either.
- `CLAUDE.md` of this repository: the gate runs before every commit, and CI is green on every platform.

## 3. Approaches

| | What it is | Trade-off |
|---|---|---|
| A. Links only | mpv opens web video | Works today with no change, but shows nothing interactive |
| **B. Window capture, always live** | The newest picture, with the newest depth there is | One simple mode; edges can smear in fast motion |
| C. Window capture with watch and play modes | Watch holds each frame for its own depth | Must also delay another program's sound |

**Chosen: B.** Links cover web video, and the owner does not need browser-only services, so C's watch mode has no
use left. Interactive use wants the lowest delay, which is B.

## 4. What the owner sees

```
xrdome --capture pick          click the window to show
xrdome --capture "title"       the one window whose title contains the text (any case)
xrdome --capture 0x3a00007     by X window id
```

`--capture` replaces the file argument; giving both is an error. (`--window` would be too close to the
existing `--windowed`, `--window-size`, and `--window-eye`.)

- **Choosing.** The window is chosen before the glasses switch to SBS, because the switch can move windows. A title
  that matches no window, or several, prints the candidates with their ids and exits 1. The desktop itself and
  xrdome's own window are refused. Escape or a right click cancels `pick`, exit 1.
- **Start.** One line: `capture: "TITLE" 1920x1080 (egl)`. It opens flat, mono, and in 2D, and the captured window
  has the focus.
- **3D.** `D` starts the depth helper, as it does for a film. Strength and plane start at their defaults.
- **Other formats.** `--proj` and `--layout`, and the `P` and `M` keys, work as for a file, so a window that already
  shows side-by-side or VR180 can be viewed as such. A capture always opens flat and mono unless a flag says
  otherwise. Once VR180 is asked for without a layout, the layout comes from the window's shape, as for a file.
- **Pointer.** Drawn into the picture while it is over the window. A program that hides its pointer shows none.

### Shortcuts while another window has the focus

Ctrl+Super plus the key xrdome already uses, active only during a capture:

| Shortcut | Action |
|---|---|
| Ctrl+Super+D | 3D on or off |
| Ctrl+Super+- / = | Depth strength down / up |
| Ctrl+Super+R | Recenter |
| Ctrl+Super+[ / ] | Zoom out / in |
| Ctrl+Super+L | Head-locked or fixed screen |
| Ctrl+Super+Q | Quit |

They work with Num Lock and Caps Lock on. When another program already holds one, xrdome prints a line naming it and
goes on. Every existing key still works while xrdome's own window has the focus, except pause, seek, and debanding,
which print `capture: no such control for a live window`.

### When the window changes

| Event | Result |
|---|---|
| Resized or made fullscreen | Followed; the last picture stays up until the new size has one |
| Minimized, or on another workspace | The last picture stays, and depth stops |
| Shown again | Continues |
| Closed, and the same application opened a new window within 3 s before or after | That window is followed |
| Closed, and no such window appears | xrdome exits 0 and restores the glasses' mode |
| A launcher stays open beside the game's window | Not followed; capture the game's window |

Some games replace their window when they go fullscreen, so a closed window is not yet the end. "The same
application" means the same process id (`_NET_WM_PID`) or the same `WM_CLASS`, and an ordinary visible top-level
window; the largest wins. A window that was already open longer is never picked, so closing one browser window does
not show another. The last picture stays up during the wait, and the glasses stay in SBS.

## 5. Architecture

```
captured window -> pixmap (XComposite) -> EGLImage -> copy pass + pointer -> picture texture
                   XDamage: "changed"                                         |          |
                                                             eye pass <-------'          '-> frame ring
                                                             (unchanged)     depth <- helper (unchanged)
```

### 5.1 One interface, two sources

`main.c` calls `xrd_player_*` directly today. A new `src/video/source.h` holds only what a picture source must do:

- update once per loop (negative on a fatal error, with the text), finished, and after-swap
- the picture texture, its size and bit depth, and the picture's own size
- the frame serial, whether the current picture is shown, and mipmaps on or off and valid

mpv is one implementation, wrapping the present player without changing it. The capture is the other. What only a
film has (pause, seek, position, codec, hardware decoding, debanding, subtitles, `--mpv-scale`) stays on the player
and is reached only when there is one. Per-file memory, resume, and the probe are off for a capture.

The texture keeps the renderer's contract (`renderer_gl.h`): GL-oriented, linear, clamped to the edge, with
mipmaps up to level 3 when asked.

### 5.2 The capture source

- **Its own X connection.** SDL and mpv share a connection whose events and errors are SDL's. The capture uses a
  separate XCB one, so an error such as BadWindow comes back as a value and can never end xrdome.
- **Pixels.** Redirect the application's own window, not the window manager's frame, so there is no title bar. Name
  its pixmap, import it as an EGLImage (`EGL_NATIVE_PIXMAP_KHR`), and draw it into xrdome's own RGBA8 texture. That
  pass flips the rows, ignores alpha, and leaves a stable copy. The pixmap is named again after every size change
  and every time the window is shown.
- **Changes.** XDamage says when the window changed. No change means no copy.
- **Settling.** The helper blends each depth map half and half with the one before, and the ring may skip a frame when
  it is busy, so stopping at the last change would leave part of the old depth on a still picture. After the last
  change the source keeps raising the frame serial for 0.5 s, then stops, and the helper goes idle.
- **Pointer.** XFixes gives the shape and the X server the position. A pointer that only moved redraws the picture
  but does not count as a new frame, so a window that has settled costs no inference.
- **Fallback.** Where the pixmap import is missing or fails, pixels come through MIT-SHM and a texture upload, with
  `xrdome: warning: capture: copying through the CPU`. CI uses this path, because Mesa does not offer the import with
  software GL. A development flag forces it.

Unchanged: `renderer_gl.c`, the shaders, `framesink.c`, the ring, the depth helper, and head tracking.

### 5.3 Build

XCB and its composite, damage, xfixes, and shm libraries, behind a meson feature `capture` (default `auto`, Linux
only). The Gentoo, Arch, and Debian packages gain the dependencies, and the ebuild a USE flag.

## 6. Order of work

1. **Throwaway test, on the laptop.** Everything rests on whether pixels arrive whole. A small test client paints
   each frame in one colour that encodes its number. A bare capture loop reads the top, middle, and bottom rows
   through the EGLImage. **Pass:** over 3600 frames at 60 Hz no frame mixes two colours, and under 1% of swap
   intervals exceed 20 ms. It runs windowed and fullscreen, then once by eye with a real game.
   If frames tear, try an X sync fence and then a copy made by the X server, in that order. If all fail, stop and
   return to the owner. The test's code is not kept.
2. **The source interface**, with mpv behind it and no change in behaviour.
3. **The capture source**: choosing, pixels, changes, window events, and the fallback.
4. **Pointer, shortcuts, and focus.**
5. **Documentation and packages.**
6. **Glasses run with the owner.** Issue #74 comes before this step, so that video depth is known good on a film.

Each of 2 to 5 is one PR. On 2026-12-25 the owner chose to build 2 to 5 before step 1's laptop result.

## 7. Tests

- **Unit:** option parsing, title matching, the shortcut table, and the window-state decisions (resized, hidden,
  shown, replaced, closed) as pure functions.
- **Under Xvfb, with the fallback path:** a small X client is captured, and a dumped frame has its colours the right
  way up. Then a resize, a hide and show, a close (exit 0 after the wait), a window replaced by
  a new one of the same application, an older window of the same application (not followed), a window that disappears during start, and a pointer over
  and off the window. With `fake_depth_helper.py`, 3D shifts the eyes, and a still window stops sending frames after the settling time, with its depth matching the last picture.
- **Regression:** the existing smoke tests pass unchanged after step 2, and a film's `--timing-log` on the laptop
  matches the one before.
- **On the glasses, 10 minutes each, one light game and one desktop application, 3D on:** under 1% of swap intervals
  over 20 ms, the focus never lost, and the helper's rate, the depth's age, and the game's own frame rate recorded in
  `docs/STATUS.md`. How much smear is acceptable is the owner's call by eye.

## 8. Known limits

- The game, the depth model, and the eye pass share one GPU. The model alone took 22 to 24 ms a frame on this laptop
  (depth 3D design, section 2). A heavy game will lower the depth rate, its own frame rate, or both.
- Depth is estimated to trail the picture by 50 to 85 ms. This has not been measured.
- Text and game HUDs get estimated depth like everything else, so letters near an edge can bend.
- Redirecting a fullscreen game may cost it direct scanout on the laptop's panel.
- Menus, tooltips, and dialogs that an application opens as windows of their own do not appear on the glasses, only
  on the laptop's screen. Showing them would mean compositing several windows.
- The shortcuts are ordinary X key grabs, so they do not fire while a program holds the whole keyboard, as some
  fullscreen games do. Reading every key press instead was rejected: xrdome has no business seeing them.

## 9. What was checked, and what was not

- Read at source on 2026-12-25: picom's EGL backend and OBS both import window pixmaps with `EGL_NATIVE_PIXMAP_KHR`,
  OBS redirects the application's window, and Mesa's DRI3 path implements the import and lists
  `GL_OES_EGL_image` and `GL_EXT_EGL_image_storage` for core contexts. Mesa offers the import only on a hardware
  driver, and only when the GPU that renders also drives the display, as on the laptop.
- Not checked: the import on this laptop, tearing, MATE's window manager (marco) with a second redirect, whether
  Ctrl+Super is free in MATE, and any timing with a real game.

## 10. Left to the builder

File layout inside `src/`, the exact function names, XCB helper libraries, how the focus is kept at start, the
pointer's drawing method, and the wording of messages not quoted here.

## 11. Calls made for the owner to check

Settled while writing, not decided by the owner: the name `--capture`, the Ctrl+Super shortcuts, the CPU fallback,
following a replaced window for up to 3 s, the 0.5 s settling time, leaving popups out, plain key grabs, and no
settings remembered per application.
