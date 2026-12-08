package io.github.sdnick484.xrdome.play

/**
 * The glasses' display modes and the SBS switch's rules (plan Task 9, spec 5.5), for
 * [io.github.sdnick484.xrdome.NativeBridge.displayMode] and `setDisplayMode`. A mode is the size
 * and the refresh rate in one value (src/pose/pose.h, `XRD_DISPLAY_MODE_*`).
 *
 * The flow the player follows (wired with the playback state, plan Task 6):
 * 1. Read the mode with `displayMode` before playing and keep it.
 * 2. If [needsSwitch], `setDisplayMode(SBS_3840)`, then wait up to [SWITCH_TIMEOUT_MS] for the
 *    3840x1080 display ([DisplayPicker]); if it does not come, show [SWITCH_FAILED].
 * 3. When playback stops (Stop, Home, a call, the screen locking), `setDisplayMode(restoreTo(read))`
 *    when that is not null, before the USB device is released.
 */
object DisplayMode {
    /** 1920x1080 at 60 Hz, 2D: `XRD_DISPLAY_MODE_1080`. */
    const val MODE_1080 = 0x31

    /** 3840x1080 at 60 Hz, side by side: `XRD_DISPLAY_MODE_SBS_3840`. What the player asks for. */
    const val SBS_3840 = 0x32

    /** 1920x1080 at 90 Hz, 2D: `XRD_DISPLAY_MODE_1080_90`. */
    const val MODE_1080_90 = 0x33

    /** 1920x1080 at 120 Hz, 2D: `XRD_DISPLAY_MODE_1080_120`. */
    const val MODE_1080_120 = 0x34

    /** 3840x1080 at 90 Hz, side by side: `XRD_DISPLAY_MODE_SBS_3840_90`. */
    const val SBS_3840_90 = 0x35

    /** `displayMode`: the glasses did not answer or refused. */
    const val ERROR = -1

    /** `displayMode`: the pose source has no display-mode command. */
    const val UNSUPPORTED = -2

    /** How long the player waits for the 3840x1080 display after asking for it. */
    const val SWITCH_TIMEOUT_MS = 10_000L

    /** What the phone shows when the 3840x1080 display did not come in time. */
    const val SWITCH_FAILED = "The glasses did not switch to 3D"

    private val MODES_2D = setOf(MODE_1080, MODE_1080_90, MODE_1080_120)

    /**
     * The mode read at play is a 2D one (any refresh rate): ask for [SBS_3840]. SBS modes,
     * unreadable and unknown modes are left alone.
     */
    fun needsSwitch(read: Int): Boolean = read in MODES_2D

    /**
     * The mode to put back when playback stops, given the one read at play: exactly that mode
     * when the app changed it, null when there is nothing to restore (already SBS, unreadable,
     * unknown, or unsupported).
     */
    fun restoreTo(read: Int): Int? = if (needsSwitch(read)) read else null
}
