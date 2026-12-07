# Windows 11 desktop hardware run (issue #82)

Run 2026-12-07 on the owner's desktop: Windows 11 Pro 10.0.26200, AMD Ryzen 7 9800X3D (16 logical
cores), NVIDIA GeForce RTX 5070 Ti (driver 32.0.16.2140), on mains power. Glasses: the Viture Pro XR
and the XREAL Air 2 Pro, both over USB-C DisplayPort, both switched to SBS with their own buttons.
The build is CI's `xrdome-win64` artifact from `main` at `fe9a1ba` (`xrdome-0.1.0-win64.zip`),
unzipped to a folder whose path has a space and a non-ASCII letter (`...\xrdome-hw\xrdome tëst\`).
The session drove `xrdome.exe` from WSL2 through interop; the owner was not at the glasses for the
runs, so window placement was checked from screen captures, not by eye.

Files: `test_4k_h264_vr.mp4` (H.264, 4320x2160, 60 fps, 15.2 Mbit/s) and `test_2k_av1_vr.mkv`
(AV1, 2880x1440, 60 fps, 2.0 Mbit/s), both VR180 side by side. Both were symbolic links to the
real files, which is how the per-file key defect below was found.

## Start-up and displays

`xrdome.exe --version` prints `xrdome 0.1.0` from the non-ASCII path (the UTF-8 manifest works).

`Get-CimInstance -Namespace root\wmi -ClassName WmiMonitorID` (manufacturer, name, product code,
year):

```
GSM | LG ULTRAGEAR+ | 780D | year 2025
CVT | VITURE        | 3132 | year 2018
MRG | Air 2 Pro     | 3135 | year 2023
```

With both glasses in 1080p, xrdome refuses to start and lists what it saw (exit 1):

```
xrdome: no 3840x1080 output was found; switch the glasses to SBS mode
xrdome: outputs: VITURE (1920x1080), LG ULTRAGEAR+ (3440x1440), Air 2 Pro (1920x1080)
```

In SBS mode both report 3840x1080. With no `--output`, xrdome took the first 3840x1080 display (the
Viture). `--output VITURE` and `--output "Air 2 Pro"` (with `--device xreal-air2pro`) each filled
their own display, both eye views side by side, and left the other display showing the desktop.
The glasses' display scale was not checked; placement was right at whatever it was.

## Timing runs

`xrdome.exe --pose null --frames 3600 --hwdec H --timing-log F.csv FILE`, Viture unless noted.
Missed: swap intervals over 20 ms, of 3600. Intervals in ms.

| File | `--hwdec` | mpv decoded with | Missed | p50 | p99 | Max |
|---|---|---|---|---|---|---|
| H.264 4320x2160 | `d3d11va-copy` (default) | `d3d11va-copy` | 0 | 16.64 | 17.26 | 18.02 |
| H.264 4320x2160 | `nvdec-copy` | `nvdec-copy` | 0 | 16.62 | 17.18 | 17.91 |
| H.264 4320x2160 | `d3d11va` | `no` (software) | 1 | 16.64 | 17.21 | 92.14 |
| H.264 4320x2160 | `nvdec` | `no` (software) | 1 | 16.62 | 17.34 | 92.92 |
| AV1 2880x1440 | `d3d11va-copy` (default) | `d3d11va-copy` | 0 | 16.63 | 17.20 | 18.27 |
| AV1 2880x1440 | `nvdec-copy` | `nvdec-copy` | 0 | 16.64 | 17.17 | 18.31 |
| AV1 2880x1440 | `d3d11va` | `no` (software) | 1 | 16.64 | 17.18 | 85.98 |
| AV1 2880x1440 | `nvdec` | `no` (software) | 1 | 16.62 | 17.22 | 82.65 |
| H.264, XREAL | `d3d11va-copy` | `d3d11va-copy` | 0 | 16.64 | 17.25 | 17.76 |
| AV1, XREAL | `d3d11va-copy` | `d3d11va-copy` | 0 | 16.64 | 17.20 | 17.66 |

Each software run's one miss is frame 1 (the first interval, 83 to 93 ms), before playback settles.
Pose-to-swap stayed under 0.25 ms in every run. The laptop baseline (Xorg, AC) is 0 missed of 3600,
so the copy decoders on this desktop match it.

Zero-copy is not available under WGL: asked for `d3d11va` or `nvdec`, libmpv's GL render API does
not use them and decodes in software (`hwdec: no`). xrdome prints the warning and plays on.

## Load

Windows performance counters for the xrdome process, averaged over 15 s of each run (`\GPU
Engine(pid_N*)\Utilization Percentage` summed per engine type, `\Process(xrdome)\% Processor Time`,
where 100 is one logical core):

| File | `--hwdec` | CPU (% of a core) | GPU 3D % | GPU video decode % | GPU copy % |
|---|---|---|---|---|---|
| H.264 | `d3d11va-copy` | 27 | 12.1 | 10.2 | 0.0 |
| H.264 | `nvdec-copy` | 14 | 7.4 | 9.8 | 4.6 |
| H.264 | `d3d11va` (software) | 62 | 7.4 | 0.0 | 0.0 |
| AV1 | `d3d11va-copy` | 8 | 7.2 | 4.4 | 0.1 |
| AV1 | `d3d11va` (software) | 20 | 4.6 | 0.0 | 0.0 |

The software H.264 figure (0.6 of a core for 4320x2160 at 60 fps) is low enough that mpv may be
dropping decoded frames; the timing log counts presented swaps, not dropped video frames, and nobody
watched those runs. `nvdec-copy` halves the CPU cost of the copy against `d3d11va-copy` on this GPU.

## Per-file memory

`--zoom 1.33` for 600 frames printed `settings: saved zoom=1.33 proj=hequirect`; the next run
without the flag printed `settings: restored zoom=1.33 proj=hequirect`. The record was written to
`%LOCALAPPDATA%\xrdome\files\` as expected, but its name was `0-cbf29ce484222325.ini`: size 0 and
the FNV-1a hash of no bytes. Windows' C runtime `stat()` describes a symbolic link itself (size 0),
not its target, so every symlinked video shared that one record. Fixed in this PR: the key takes
the size from `fstat()` on the opened file, which follows the link. The keys (`[`, `]`, `Q`) were
not tried on the glasses.

## Not run

- Anything by eye: smoothness, the software runs' dropped frames, the 3D picture, keys.
- Head tracking (checklist step 7): `xrdome-pose-viture` is built only against VITURE's SDK, which
  CI does not have, so it is not in the zip.
- The glasses' display scale was not checked, so whether a scale other than 100% misplaces the
  window is still open.
