package io.github.sdnick484.xrdome

import android.view.Surface
import io.github.sdnick484.xrdome.play.DisplayMode

/** The JNI surface of libxrdome_jni.so. Later tasks add functions here. */
object NativeBridge {
    init {
        System.loadLibrary("xrdome_jni")
    }

    /** XRD_VERSION from meson.build's project(version:), compiled into the core. */
    external fun version(): String

    /**
     * GL_RENDERER, GL_VERSION, GL_SHADING_LANGUAGE_VERSION and the essl3 OES extension, as
     * "NAME: value" lines, read from a throwaway pbuffer ES 3.0 context (gl_info.c). One
     * "error: ..." line if no such context could be made.
     */
    external fun glInfo(): String

    /** The core's diagonal FOV for a built-in device name ("viture-pro"), 0 if it has none. */
    external fun deviceFov(name: String): Float

    // The render loop (render_loop.c). Every call below runs on the render thread
    // (play/RenderThread.kt), which keeps the EGL context current.

    /**
     * Makes an EGL ES 3.0 context and a window surface on [surface] (the glasses' Presentation,
     * [w] x [h]), the shared renderer, the OES texture and the copy pass. Returns the handle, or 0
     * on failure with the reason in [lastError].
     */
    external fun create(surface: Surface, w: Int, h: Int, fovDiag: Float): Long

    /** The GL_TEXTURE_EXTERNAL_OES texture name for SurfaceTexture(name). */
    external fun oesTexture(h: Long): Int

    /** The decoder's output size: the copy target is made this size on the next new frame. */
    external fun setVideoSize(h: Long, w: Int, height: Int)

    /** Draw the static SBS test pattern instead of the video from now on. */
    external fun showPattern(h: Long)

    /**
     * One vsync: with [newFrame] (updateTexImage was just called) copy the OES texture through
     * [stMatrix] (SurfaceTexture.getTransformMatrix) into the RGB10_A2 copy target, draw both
     * eyes, swap. False when the copy or the swap failed (the reason in [lastError]).
     */
    external fun draw(h: Long, newFrame: Boolean, stMatrix: FloatArray, frameTimeNs: Long): Boolean

    // Per-file memory (spec 5.7): the core's filestate records, keyed as on Linux by the file's
    // size and first and last 64 KiB, read through [fd] (the picker's descriptor; its offset is
    // left alone). [dir] is FileMemory.dir (filesDir/files), [label] the picker's display name.

    /**
     * Reads the file's record and applies its zoom, swap-eyes and content FOV to the render loop.
     * Returns the restored settings line ("zoom=0.75 swap=yes content-fov=120x90"), "" if none.
     */
    external fun loadRecord(h: Long, fd: Int, dir: String, label: String): String

    /**
     * Writes the file's record with the render loop's zoom, swap-eyes and content FOV when they
     * differ from what [loadRecord] read (or nothing was read and they differ from the defaults).
     * Call before [destroy].
     */
    external fun saveRecord(h: Long, fd: Int, dir: String, label: String)

    /** Releases the context, the surface and everything [create] made. 0 is accepted. */
    external fun destroy(h: Long)

    /** The reason the last [create], [draw] or [poseOpen] on this thread failed. */
    external fun lastError(): String

    // The glasses' USB control channel (plan Task 9): a pose source of its own, opened before
    // the Presentation, because switching the display mode is what makes the glasses' 3840x1080
    // display appear. Every call below blocks on USB (up to about 1 s each): call them on a
    // worker thread, never the main or the render thread, and not concurrently with [poseClose].
    // See play/DisplayMode.kt for the values and the flow.

    /**
     * Opens the pose source [spec] ("viture-usb:fd=N" with the UsbManager descriptor, interfaces
     * 0 and 1 claimed). Returns the handle, or 0 with the reason in [lastError].
     */
    external fun poseOpen(spec: String): Long

    /** Stops the source (IMU off). The descriptor stays the caller's to close. 0 is accepted. */
    external fun poseClose(p: Long)

    /**
     * The glasses' display mode (a [DisplayMode] value such as [DisplayMode.MODE_1080_120] or
     * [DisplayMode.SBS_3840], or a byte this app does not know), or [DisplayMode.ERROR], or
     * [DisplayMode.UNSUPPORTED] for a source without a display-mode command. Right after
     * [setDisplayMode] the glasses may not answer; the mode asked for is returned then.
     */
    external fun displayMode(p: Long): Int

    /**
     * Switches the glasses to [mode] (one of the five [DisplayMode] modes; any other value is
     * refused and nothing is sent). 0 when sent (whether it took shows as the new display mode
     * appearing), -1 on an error, 1 when the source has no display-mode command.
     */
    external fun setDisplayMode(p: Long, mode: Int): Int
}
