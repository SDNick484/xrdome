package io.github.sdnick484.xrdome.play

import java.io.File
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class DisplayModeTest {
    /** The values match the core's XRD_DISPLAY_MODE_* in src/pose/pose.h. */
    @Test
    fun valuesMatchPoseHeader() {
        val meson = System.getProperty("xrdome.mesonBuild")
        assertNotNull("xrdome.mesonBuild is set by app/build.gradle.kts", meson)
        val header = File(File(meson!!).parentFile, "src/pose/pose.h").readText()
        fun define(name: String): Int {
            val m = Regex("""#define\s+$name\s+0x([0-9A-Fa-f]+)\b""").find(header)
            assertNotNull("$name in pose.h", m)
            return m!!.groupValues[1].toInt(16)
        }
        assertEquals(define("XRD_DISPLAY_MODE_1080"), DisplayMode.MODE_1080)
        assertEquals(define("XRD_DISPLAY_MODE_SBS_3840"), DisplayMode.SBS_3840)
        assertEquals(define("XRD_DISPLAY_MODE_1080_90"), DisplayMode.MODE_1080_90)
        assertEquals(define("XRD_DISPLAY_MODE_1080_120"), DisplayMode.MODE_1080_120)
        assertEquals(define("XRD_DISPLAY_MODE_SBS_3840_90"), DisplayMode.SBS_3840_90)
    }

    /** Every 2D mode is switched, whatever its refresh rate (the Pro XR read 0x34 once). */
    @Test
    fun switchesFrom2dModes() {
        assertTrue(DisplayMode.needsSwitch(DisplayMode.MODE_1080))
        assertTrue(DisplayMode.needsSwitch(DisplayMode.MODE_1080_90))
        assertTrue(DisplayMode.needsSwitch(DisplayMode.MODE_1080_120))
        assertFalse(DisplayMode.needsSwitch(DisplayMode.SBS_3840))
        assertFalse(DisplayMode.needsSwitch(DisplayMode.SBS_3840_90))
        assertFalse(DisplayMode.needsSwitch(DisplayMode.ERROR))
        assertFalse(DisplayMode.needsSwitch(DisplayMode.UNSUPPORTED))
        assertFalse(DisplayMode.needsSwitch(0x36))
        assertFalse(DisplayMode.needsSwitch(0x41))
    }

    /** What the player puts back on Stopped: exactly the mode read at play, only if it changed it. */
    @Test
    fun restoresModeOnStop() {
        assertEquals(DisplayMode.MODE_1080, DisplayMode.restoreTo(DisplayMode.MODE_1080))
        assertEquals(DisplayMode.MODE_1080_90, DisplayMode.restoreTo(DisplayMode.MODE_1080_90))
        assertEquals(DisplayMode.MODE_1080_120, DisplayMode.restoreTo(DisplayMode.MODE_1080_120))
        assertNull(DisplayMode.restoreTo(DisplayMode.SBS_3840))
        assertNull(DisplayMode.restoreTo(DisplayMode.SBS_3840_90))
        assertNull(DisplayMode.restoreTo(DisplayMode.ERROR))
        assertNull(DisplayMode.restoreTo(DisplayMode.UNSUPPORTED))
        assertNull(DisplayMode.restoreTo(0x41))
    }

    @Test
    fun switchTimeoutAndMessage() {
        assertEquals(10_000L, DisplayMode.SWITCH_TIMEOUT_MS)
        assertEquals("The glasses did not switch to 3D", DisplayMode.SWITCH_FAILED)
    }
}
