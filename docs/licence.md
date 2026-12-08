# Licence

GPL-2.0-or-later, the same terms as mpv built with its GPL files (see `Copyright` in the
[mpv repository](https://github.com/mpv-player/mpv)); xrdome links libmpv. The full text is in
`LICENSE`. The sharpening filter in `src/render/shaders/sharpen.frag` is a port of AMD FidelityFX
CAS and stays under AMD's MIT licence, whose notice is in that file (and in the shader text
compiled into the program); MIT is compatible with the GPL. `helpers/xrdome-pose-viture/` is a separate
program under the MIT licence (its own `LICENSE`); it shares no source with xrdome and never contains
VITURE's SDK, which is proprietary and is loaded from the user's own copy.

The VITURE Pro XR's USB protocol in `src/pose/viture_proto.c` and the `viture-usb` pose backend in
`src/pose/pose_viture_usb.c` are ported from `viture_connection.c` of Michael Gschwandtner's
[viture_virtual_display](https://github.com/mgschwan/viture_virtual_display) (MIT; its notice is in
both files). That file says it reimplements the protocol from a **decompiled VITURE SDK**: xrdome
contains none of VITURE's code or headers, but the protocol knowledge comes from that decompilation.
The project accepts this provenance for now; if VITURE asks for the code's removal, it is removed and
replaced by option B of the Android design (`docs/superpowers/specs/2026-11-25-android-vr180-design.md`,
section 4.1): a separate MIT companion app holding VITURE's own Android SDK and sending the pose to
xrdome as OpenTrack UDP. The Viture code is kept in its own files, which nothing else depends on, so
that switch is cheap. Not legal advice.

The Pro XR's display-mode commands in the same two files (read the mode, `0x07`; set it, `0x08`,
with `0x31` for 1920x1080 and `0x32` for 3840x1080 side by side) are not in mgschwan's file. They
are taken as protocol facts from `src/core/transports/viture.cpp` of
[obs-nyan-real-3dof](https://github.com/8796n/obs-nyan-real-3dof) by 8796n (that file MIT, per its
SPDX header; the repository GPL-2.0); its author says they come from **disassembling VITURE's
Linux SDK 1.0.7**, with no SDK code used. xrdome copies no code from that file; the commands are
written from the facts, and both files credit it. The provenance is the same kind as mgschwan's,
the project accepted it on 2026-12-07 (issue #110), and option B above covers it too.

The table of display-mode values (`0x31` 1920x1080 at 60 Hz, `0x32` 3840x1080 SBS at 60 Hz, `0x33`
1920x1080 at 90 Hz, `0x34` 1920x1080 at 120 Hz, `0x35` 3840x1080 SBS at 90 Hz) in
`src/pose/viture_proto.h` and `src/pose/pose.h` comes from `PROTOCOL.md` of
[viture-v2](https://github.com/elasticjava/viture-v2) by elasticjava (MIT), which documents the
constants of VITURE's public protocol header. Only the values are used; no code is copied. The
Pro XR returned `0x31`, `0x32` and `0x34` on 2026-12-07.

The XREAL Air 2 Pro's USB protocol in `src/pose/xreal_proto.c` and the `xreal-usb` pose backend in
`src/pose/pose_xreal_usb.c` are written from the protocol facts of `src/nreal_air.rs` and
`src/util.rs` in Alex Badics's [ar-drivers-rs](https://github.com/badicsalex/ar-drivers-rs) (MIT;
its notice is in `xreal_proto.c`), which credits thejackimonster's
[nrealAirLinuxDriver](https://gitlab.com/TheJackiMonster/nrealAirLinuxDriver). No code of the crate
is copied (it is Rust); the frames, CRC, commands, mode bytes, IMU layout and axes were
reimplemented in C from it. The gyro calibration and the orientation filter are xrdome's own. No
XREAL SDK and no XRLinuxDriver source is used. Not legal advice.

## The Android app

The Android APK (`android/`, built by the `android` CI workflow) is GPL-3.0-or-later as a whole. It
contains the xrdome core, which is GPL-2.0-or-later ("or later" lets it combine with Apache-2.0
code under GPLv3), and AndroidX Media3, which is Apache-2.0 and which later tasks add; Apache-2.0 is
compatible with GPLv3 but not with GPLv2-only. The APK carries no vendor SDK, AAR or header. The
sources stay under their own licences; only the combined work is GPLv3-or-later. The app's about
text repeats this once it has one.
