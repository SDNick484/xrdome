# Live window capture: implementation plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** `xrdome --capture pick|TITLE|0xID` shows a live X11 window on the glasses, in 2D or with estimated depth.

**Architecture:** `main.c` draws from a small picture-source interface with two implementations: mpv, and a captured
window. The capture has its own XCB connection, imports the window's pixmap as an EGLImage (or copies it through
MIT-SHM), and draws it into a texture that meets the renderer's existing contract. Renderer, frame ring, and depth
helper do not change.

**Tech Stack:** C, meson, SDL2, libepoxy (GL 3.3 core on EGL), XCB with composite, damage, xfixes, and shm; cmocka and
Xvfb for tests.

**Spec:** `docs/superpowers/specs/2026-12-25-window-capture-design.md`. Section numbers below are the spec's.

Each task is one PR against `main`, and one prompt issue. On 2026-12-25 the owner chose to build Tasks 2 to 5 before
Task 1's laptop result is in. Task 3 therefore uses the direct import and keeps it behind one function, so that a
variant from Task 1 Step 6 can replace it. If every variant tears, the owner decides what happens to the feature.

```
2 source interface -> 3 capture source -> 4 pointer, shortcuts, focus -> 5 docs, packages -.
1 tearing test (owner) --------------------------------------------------------------------+-> 6 glasses run (owner)
#74 (owner) -------------------------------------------------------------------------------'
```

## Global Constraints

- Gate before every commit: `meson setup build -Dwerror=true && meson compile -C build && meson test -C build
  --print-errorlogs` and `python3 -m pytest tools/tests -q`. CI is green on every platform before a task is done.
- File, photo, and link playback do not change: no existing test is edited to make it pass.
- `renderer_gl.c`, `src/render/shaders/`, `framesink.c`, and `tools/xrdome_depth/` are not modified.
- Linux with X11 only. Elsewhere `--capture` fails with `window capture needs Linux with X11`.
- An X error on the capture's connection is returned as a value. It never ends xrdome.
- Captured pixels go to the GPU and the existing ring only. Nothing is written to disk except by `--dump-frame`.
- OBS and picom may be read for facts. No code is copied from either.
- Settling time 0.5 s; replaced-window time 3 s before or after; shortcuts are Ctrl+Super plus the existing key.
- No systemd, no root, no new service.

## Review Focus

Inputs the spec implies but does not name. Each has its test in the task given.

1. A window that painted once before xrdome started and never again: it must show, not wait for a change (Task 3).
2. A shortcut held down: Ctrl+Super+D must act once, not flicker 3D on and off (Task 4).
3. A window covered by another one, or partly off the screen: its own contents show whole (Task 3).
4. A title with control characters: printed without them, so it cannot drive the terminal (Task 3).
5. A window shrunk to a pixel or so: treated as hidden, no crash and no zero-size texture (Task 3).

## Files

| File | Responsibility |
|---|---|
| `src/video/source.h` | The picture-source interface |
| `src/video/source_mpv.c` | `xrd_player` behind it |
| `src/capture/capture.h` | The capture's public functions |
| `src/capture/rules.{h,c}` | Pure decisions: argument, titles, follow, settle, states, shortcuts. No X or GL |
| `src/capture/capture_x11.c` | XCB: choosing, redirect, events, pointer, key grabs |
| `src/capture/capture_gl.{h,c}`, `capture.frag` | Import or upload, copy pass, pointer, mipmaps |
| `src/capture/capture_stub.c` | Built instead where the feature is off |
| `tests/test_capture_rules.c` | Unit tests of the rules |
| `tests/capture_client.c`, `tests/smoke_capture.sh` | A scripted X client, and the Xvfb test that captures it |

---

### Task 1: Tearing test on the laptop (needs the owner)

Throwaway code, outside the repository, in `~/src/capture-tearing/`. Only its result is kept (spec 6, step 1).

**Files:** Modify: `docs/STATUS.md`

- [ ] **Step 1: Write `tear_client.c`.** An SDL2 GL window, 1920x1080 or fullscreen with `-f`, swap interval 1. Frame
  `n` is drawn as 64 horizontal strips in one colour: R = n & 255, G = (n >> 8) & 255, B = 255 - R.
- [ ] **Step 2: Write `tear_read.c WINDOW_ID`.** A 1920x540 window with a GL 3.3 core context on EGL, swap interval 1.
  Redirect the window (`XCB_COMPOSITE_REDIRECT_AUTOMATIC`), name its pixmap, import it with `EGL_NATIVE_PIXMAP_KHR` and
  `glEGLImageTargetTexStorageEXT`. Each loop: on damage, subtract it first, then copy the image into an own texture,
  then read the first, middle, and last rows of that texture. After 3600 swaps print the frames copied, the frames
  whose rows differ (torn), and the share of swap intervals over 20 ms.
- [ ] **Step 3: Build both on the desktop** with `-Wall -Wextra` to catch mistakes. Software GL there has no pixmap
  import, so `tear_read` must stop with a clear message, not crash.
- [ ] **Step 4: Owner runs it on the laptop**, windowed and then fullscreen.
  Pass: 0 torn, and under 1% of intervals over 20 ms, in both.
- [ ] **Step 5: Owner points `tear_read` at a real game** and looks for tearing in its window.
- [ ] **Step 6: If frames tear,** retry with an X sync fence triggered after the damage and waited on before the copy.
  If they still tear, retry with the X server copying the pixmap into one of ours (`xcb_copy_area`) before the
  import. Record which variant passes; the capture's import function changes to it. If none passes, stop and return to the owner.
- [ ] **Step 7: Record** the numbers, the variant, and the Mesa and Xorg versions in `docs/STATUS.md`. Open the PR.

---

### Task 2: The source interface (spec 5.1)

**Files:**
- Create: `src/video/source.h`, `src/video/source_mpv.c`
- Modify: `src/main.c`, `meson.build` (`front_sources`)
- Test: `tests/test_player.c`, and the existing smoke tests

**Interfaces:**
- Produces, in `source.h`:

```c
typedef struct {
    int (*update)(void *self);              /* once per loop; <0 is fatal, text via error */
    bool (*finished)(const void *self);
    void (*after_swap)(void *self);
    unsigned (*texture)(const void *self);  /* 0 until the first picture; renderer_gl.h's contract */
    void (*texture_size)(const void *self, int *w, int *h);
    int (*texture_bits)(const void *self);  /* 8 or 10; 0 before the texture exists */
    void (*picture_size)(const void *self, int *w, int *h);
    unsigned long (*frame_serial)(const void *self);
    bool (*shown)(const void *self);        /* the texture holds the current picture */
    void (*set_mipmaps)(void *self, bool want);
    bool (*mipmapped)(const void *self);
    const char *(*error)(const void *self);
} xrd_source_ops;
typedef struct { const xrd_source_ops *ops; void *self; } xrd_source;
xrd_source xrd_source_mpv(xrd_player *p);   /* borrows p; the caller still frees it */
```

- [ ] **Step 1: Record the baseline.** `meson test -C build` passes. Keep the stderr of each smoke test's runs.
- [ ] **Step 2: Failing test** in `test_player.c`: `source_mpv_fills_every_op` asserts that no member of
  `xrd_source_mpv((xrd_player *)&dummy).ops` is NULL and that `self` is the pointer given. It fails to compile.
- [ ] **Step 3: Implement** `source_mpv.c`: one static wrapper per op, each a single `xrd_player_*` call.
- [ ] **Step 4: Move `main.c` over.** `xrd_app` gains `xrd_source src`. The twelve operations above go through
  `a->src`. Everything else stays on `a->p`, which is now allowed to be NULL; each such use sits behind `if (a->p)`:
  subtitles, aspect warning, `--mpv-scale`, hwdec report, pause, seek, deband, position, and duration.
- [ ] **Step 5: Verify.** The gate passes, and the smoke runs' stderr matches Step 1 apart from times and pids.
- [ ] **Step 6: Commit and open the PR.** Owner check: a film's `--timing-log` on the laptop before and after.

---

### Task 3: The capture source (spec 4, 5.2, 5.3)

**Files:**
- Create: `src/capture/*` as in the table, `tests/test_capture_rules.c`, `tests/capture_client.c`,
  `tests/smoke_capture.sh`
- Modify: `src/config.{h,c}`, `src/detect/detect.{h,c}`, `src/main.c`, `meson.build`, `meson.options`,
  `.github/workflows/ci.yml` (Ubuntu: `libxcb1-dev libxcb-composite0-dev libxcb-damage0-dev libxcb-xfixes0-dev
  libxcb-shm0-dev libxcb-xtest0-dev`; Arch: `libxcb`)
- Test: `tests/test_config.c`, `tests/test_detect.c`

**Interfaces:**
- Consumes: `xrd_source` (Task 2); `xrd_mip_state`, `xrd_video_size_fits` (`player_mpv.h`)
- Produces, in `rules.h`:

```c
#define XRD_CAP_FOLLOW_NS 3000000000ull
#define XRD_CAP_SETTLE_NS  500000000ull
typedef enum { XRD_CAP_PICK, XRD_CAP_ID, XRD_CAP_TITLE } xrd_cap_kind;
typedef struct { xrd_cap_kind kind; uint32_t id; char title[256]; } xrd_cap_spec;
int  xrd_cap_parse(const char *arg, xrd_cap_spec *out, char *err, size_t errlen);
bool xrd_cap_title_matches(const char *title, const char *want); /* substring, ASCII case ignored */
void xrd_cap_title_clean(char *title);                           /* bytes < 0x20 and 0x7f become '?' */
typedef struct {
    uint32_t id, pid;       /* pid 0: unknown */
    char wm_class[128], title[256];
    int w, h;
    bool normal, visible;   /* an ordinary top-level window; mapped */
    uint64_t opened_ns;     /* 0: already open when xrdome started */
} xrd_cap_win;
int  xrd_cap_follow(const xrd_cap_win *w, size_t n, const xrd_cap_win *gone, uint64_t gone_ns); /* index or -1 */
typedef struct { uint64_t last_ns; bool active; } xrd_cap_settle;
bool xrd_cap_settle_step(xrd_cap_settle *s, bool changed, uint64_t now_ns); /* true: raise the serial */
typedef enum { XRD_CAP_LIVE, XRD_CAP_HIDDEN, XRD_CAP_GONE, XRD_CAP_DONE } xrd_cap_state;
typedef enum { XRD_CAP_EV_SHOWN, XRD_CAP_EV_HIDDEN, XRD_CAP_EV_CLOSED, XRD_CAP_EV_FOLLOWED, XRD_CAP_EV_TICK } xrd_cap_event;
xrd_cap_state xrd_cap_next(xrd_cap_state s, xrd_cap_event ev, uint64_t gone_ns, uint64_t now_ns);
```

- Produces, in `capture.h`:

```c
typedef struct xrd_capture xrd_capture;
xrd_capture *xrd_capture_open(const xrd_cap_spec *spec, char *err, size_t errlen); /* chooses; needs no GL */
int  xrd_capture_start(xrd_capture *c, bool force_copy, char *err, size_t errlen);  /* GL context current */
void xrd_capture_window_size(const xrd_capture *c, int *w, int *h);
const char *xrd_capture_title(const xrd_capture *c);  /* cleaned */
const char *xrd_capture_path(const xrd_capture *c);   /* "egl" or "copy" */
xrd_source xrd_capture_source(xrd_capture *c);
void xrd_capture_free(xrd_capture *c);                /* GL context current if started; NULL is fine */
```

- Produces, in `detect.h`:
  `void xrd_detect_capture(const xrd_detect_given *flags, double frame_aspect, xrd_detect *out);`

**The rules**

- [ ] **Step 1: Failing tests** in `test_capture_rules.c`:
  - `parse`: `"pick"` gives PICK; `"0x3a00007"` gives ID 0x3a00007; `"Doom"` gives TITLE; `""`, `"0x"`, `"0xzz"`, and
    `"0x1ffffffff"` return -1 with a message naming `--capture`.
  - `title_matches`: `("Super Doom 3", "doom")` true; `("Doom", "doom 3")` false.
  - `title_clean`: `"a\x1b[31mb\n"` becomes `"a?[31mb?"`; UTF-8 bytes are kept.
  - `follow`, for a window gone at t = 10 s: same pid opened at 9 s, 12 s, and 13 s is followed; at 6.9 s, at 13.1 s,
    and with `opened_ns` 0 is not. Same `wm_class` with another pid is followed. Two unknown pids (0) with different
    classes do not match, nor do two empty classes. Hidden or non-normal windows never match. The largest area wins.
  - `settle`: a change at t raises the serial at t, t + 0.1 s, and t + 0.5 s, not at t + 0.51 s; a new change starts
    over; before any change it returns false.
  - `next`: LIVE with HIDDEN gives HIDDEN; HIDDEN with SHOWN gives LIVE; LIVE or HIDDEN with CLOSED gives GONE; GONE
    with FOLLOWED gives LIVE; GONE with TICK gives GONE until 3 s have passed, then DONE; DONE never changes.
- [ ] **Step 2: Run** `meson test -C build capture_rules`. It fails to build.
- [ ] **Step 3: Implement `rules.c`.** Run again: PASS. Commit.

**Arguments and format**

- [ ] **Step 4: Failing tests.**
  `test_config.c`: `--capture pick` needs no file and leaves `file` empty; `--capture pick film.mp4` fails with
  `--capture takes no input file`; `--windowed` and `--window-size` still parse as before; `--capture-copy` sets
  `capture_copy`.
  `test_detect.c`, `xrd_detect_capture`: no flags gives flat, mono, source FALLBACK, for aspects 1.78 and 3.56; proj
  hequirect at 2.0 gives sbs-lr from the shape, and at 1.0 mono; a layout flag always wins.
- [ ] **Step 5: Implement.** `xrd_config` gains `char capture[256]` and `bool capture_copy` (development, listed with
  `--mipmap-force`). Run both tests: PASS. Commit.

**Pixels**

- [ ] **Step 6: Build files.** `option('capture', type : 'feature', value : 'auto')`. When the XCB modules are found on
  Linux, build the real files; otherwise `capture_stub.c`, whose `xrd_capture_open` fails with `window capture needs
  Linux with X11`, or on Linux `this xrdome was built without window capture`.
- [ ] **Step 7: Write `tests/capture_client.c`.** `capture_client [--title T] [--class C] [--size WxH] [--static]
  [ACTION@MS ...]`. It paints four quadrants (red, green, blue, white, from top left, by rows) every 16 ms, or once
  with `--static`. Actions: `resize=WxH`, `move=X,Y`, `unmap`, `map`, `close`, `cover` (an opaque black window on
  top), `replace` (destroy, then a new window 200 ms later), `stop` (stop painting).
- [ ] **Step 8: Write `tests/smoke_capture.sh`** in the style of `smoke_depth_video.sh`, exit 77 without its tools.
  Every xrdome run has `--windowed --pose null --capture-copy`. Checks:
  1. Four quadrants, the right way up, in a `--dump-frame`. The same with `--static` painted before xrdome starts.
  2. Covered by another window, and moved half off the screen: the dump is unchanged.
  3. `resize=800x600` while running: stderr reports the new texture size, and the dump is whole.
  4. `resize=1x1` and back: no error, and the picture returns.
  5. `unmap`, then `map`: the picture before the unmap stays, then painting continues.
  6. `close`: exit 0, between 3 s and 5 s later. `replace`: xrdome goes on, and prints the new window's id.
  7. `close` with an older window of the same class open: that window is not followed, exit 0.
  8. A title that matches nothing, and one that matches two windows: exit 1, the candidates listed with their ids.
  9. With `fake_depth_helper.py` and `--press D`: the eyes are shifted. Of two runs of 300 frames, the one
     whose client does `stop@1000` reports under half the `frames out` of the other (`depth: video stopped:` line).
  10. An id whose window is destroyed at start: exit 1 with a message, no crash.
- [ ] **Step 9: Register** both in `meson.build`, the client and `smoke_capture` only when `xcb-xtest` is found, and
  run. They fail.
- [ ] **Step 10: Implement `capture_x11.c`.** Decisions that matter:
  - Windows come from `_NET_CLIENT_LIST`; without a window manager, from the root's mapped children that have a name.
    `opened_ns` is set when a window first appears after start.
  - Refused: the root, windows with this process's pid, and windows of type desktop or dock.
  - `pick` grabs the pointer with a crosshair; the left button chooses, the right button or Escape cancels.
  - Redirect the client window itself. Watch its structure events and its damage (report level NonEmpty).
  - A window under 2x2 counts as hidden. A size that `xrd_video_size_fits` refuses is a fatal error with its text.
- [ ] **Step 11: Implement `capture_gl.c`.** Decisions that matter:
  - Name the pixmap at start, after every size change, and every time the window is shown. Finish a round trip on the
    capture's connection before the import, because EGL uses SDL's connection.
  - Import directly with `eglGetCurrentDisplay()`, in one function that a variant from Task 1 can replace. If the extensions are missing or the import
    fails, warn once with the spec's text and use MIT-SHM (depth 24 and 32 only; else a fatal error naming the depth).
  - Subtract the damage first, then copy, so that a change during the copy is not lost.
  - The first copy happens at once, without waiting for damage. After a resize, copy at the first damage or after
    100 ms, whichever is sooner; the last picture stays up until then.
  - The copy pass flips rows and writes alpha 1 into an RGBA8 texture set up as `attach_texture` in `player_mpv.c`
    does. Mipmaps follow `xrd_mip_state`.
  - `frame_serial` changes when `xrd_cap_settle_step` says so. `texture_bits` is 8.
- [ ] **Step 12: Wire up `main.c`.** `xrd_capture_open` runs right after the config is read, before the pose source,
  SDL, and the SBS switch. `xrd_capture_start` runs where the player is opened, and `a->p` stays NULL. Format comes
  from `xrd_detect_capture`. Memory, resume, the probe, and the photo directory are off. On start print
  `capture: "TITLE" WxH (egl|copy)`. Space, the arrows, and B print `capture: no such control for a live window`. `I`
  prints `info: window: TITLE` in place of the file, codec, hwdec, mpv scale, and deband lines. Depth messages say
  "window" where they say "film".
- [ ] **Step 13: Run the gate.** All pass, the earlier smoke tests included. Commit in pieces and open the PR.
  Owner check on the laptop: the start line says `(egl)`, and a game shows in `--windowed`.

---

### Task 4: Pointer, shortcuts, and focus (spec 4)

**Files:**
- Modify: `src/capture/rules.{h,c}`, `capture_x11.c`, `capture_gl.c`, `capture.h`, `src/main.c`
- Test: `tests/test_capture_rules.c`, `tests/capture_client.c`, `tests/smoke_capture.sh`

**Interfaces:**
- Produces, in `rules.h`:

```c
typedef struct { uint32_t keysym; const char *label; } xrd_cap_shortcut; /* the keysym is also SDL's keycode */
extern const xrd_cap_shortcut xrd_cap_shortcuts[];   /* d - = r [ ] l q; labels "Ctrl+Super+D" ... */
extern const size_t xrd_cap_shortcuts_len;
/* X autorepeat arrives as a release and a press with the same key and time. */
bool xrd_cap_key_is_repeat(uint8_t rel_key, uint32_t rel_time, uint8_t key, uint32_t time);
```

- Produces, in `capture.h`:
  `bool xrd_capture_next_key(xrd_capture *c, int32_t *sdl_key, bool *repeat);` and
  `void xrd_capture_give_focus(xrd_capture *c);`

- [ ] **Step 1: Failing unit tests.** The table holds exactly the eight keys of spec 4. `key_is_repeat`: same key and
  time true; another key, or another time, false.
- [ ] **Step 2: Implement both.** PASS. Commit.
- [ ] **Step 3: Extend the client** with `pointer=X,Y` (warp, relative to its window), `hide-pointer` (an empty
  cursor), `key=NAME` and `hold-key=NAME,MS` (XTEST, with Ctrl and Super), `grab-key=NAME`, and `print-focus`.
- [ ] **Step 4: Failing smoke checks:**
  1. The pointer over the window changes the dump at that place; outside it, or hidden, the dump is unchanged.
  2. A pointer moving over a window stopped at 1 s: `frames out` stays under half of a painting window's, as in
     Task 3.
  3. `key=d` prints `depth: on`; `hold-key=d,1500` prints it once; `hold-key=bracketright,1500` prints several `zoom:`
     lines. `key=q` exits 0.
  4. The same with Num Lock and Caps Lock on.
  5. `grab-key=l` before xrdome starts: `xrdome: note: capture: Ctrl+Super+L is taken by another program`, and the
     other shortcuts still work.
  6. `print-focus` after xrdome's first frame reports the client's window.
- [ ] **Step 5: Implement.** Grab each key on the root with Control+Mod4, in the four combinations of Lock and Mod2,
  and map keysyms with the core keyboard mapping (no new library). `main.c` feeds the keys to `handle_key`. Draw the
  XFixes cursor image (premultiplied) over the copied picture; a pointer that only moved copies and draws again but
  does not raise the serial. Set `SDL_HINT_WINDOW_NO_ACTIVATION_WHEN_SHOWN`, and after the first swap ask for the focus
  back with `_NET_ACTIVE_WINDOW`, or `SetInputFocus` without a window manager.
- [ ] **Step 6: Run the gate, commit, and open the PR.** Owner check on MATE: every shortcut works, none is taken, and
  a game keeps the focus from start to finish.

---

### Task 5: Documentation and packages (spec 5.3, 8)

**Files:**
- Create: `docs/window-capture.md`
- Modify: `README.md`, `docs/usage.md`, `docs/setup.md`, `docs/STATUS.md`, `CLAUDE.md` (one line on `src/capture/`),
  `packaging/gentoo/media-video/xrdome/xrdome-9999.ebuild` and `metadata.xml`, `packaging/arch/PKGBUILD` and
  `.SRCINFO`, `packaging/debian/control`

- [ ] **Step 1: `docs/window-capture.md`:** the three ways to choose a window, the shortcut table, what happens when the
  window changes, spec 8's limits, and `xrdome URL` as the way to watch web video (needs `yt-dlp`). The Keys table in
  `docs/usage.md` keeps its rows, since `test_controls` compares it with the key list; link to the new page below it.
- [ ] **Step 2: Packages.** Gentoo: `IUSE="capture test"`, `capture? ( x11-libs/libxcb )`, `$(meson_feature capture)`,
  and the flag described in `metadata.xml`; the 0.1.0 ebuild is not touched. Arch: `libxcb`. Debian: the five
  `libxcb*-dev` packages of Task 3 without xtest, with `-Dcapture=enabled`.
- [ ] **Step 3: Verify.** The gate, the packaging CI jobs, and `python3 -m pytest tools/tests -q`. Open the PR.

---

### Task 6: Glasses run (needs the owner, after #74)

**Files:** Modify: `docs/STATUS.md`

- [ ] **Step 1:** On the laptop with the Viture Pro XR, run a light game and then a desktop application for 10 minutes
  each with 3D on, using `--timing-log`.
- [ ] **Step 2:** Pass: under 1% of swap intervals over 20 ms, and the focus never lost. Record as well the helper's
  `video:` lines, the depth's age, and the game's frame rate with and without xrdome.
- [ ] **Step 3:** The owner judges smear, text, and pointer by eye, and the default strength for games.
- [ ] **Step 4:** Record it in `docs/STATUS.md` with what each limit in spec 8 looked like. Open the PR.
