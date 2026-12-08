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
            val m = Regex("""#define\s+$name\s+0x([0-9A-Fa-f]+)""").find(header)
            assertNotNull("$name in pose.h", m)
            return m!!.groupValues[1].toInt(16)
        }
        assertEquals(define("XRD_DISPLAY_MODE_1080"), DisplayMode.MODE_1080)
        assertEquals(define("XRD_DISPLAY_MODE_SBS_3840"), DisplayMode.SBS_3840)
    }

    @Test
    fun switchesOnlyFrom1080() {
        assertTrue(DisplayMode.needsSwitch(DisplayMode.MODE_1080))
        assertFalse(DisplayMode.needsSwitch(DisplayMode.SBS_3840))
        assertFalse(DisplayMode.needsSwitch(DisplayMode.ERROR))
        assertFalse(DisplayMode.needsSwitch(DisplayMode.UNSUPPORTED))
        assertFalse(DisplayMode.needsSwitch(0x33))
    }

    /** What the player puts back on Stopped: the mode read at play, only when it changed it. */
    @Test
    fun restoresModeOnStop() {
        assertEquals(DisplayMode.MODE_1080, DisplayMode.restoreTo(DisplayMode.MODE_1080))
        assertNull(DisplayMode.restoreTo(DisplayMode.SBS_3840))
        assertNull(DisplayMode.restoreTo(DisplayMode.ERROR))
        assertNull(DisplayMode.restoreTo(DisplayMode.UNSUPPORTED))
    }

    @Test
    fun switchTimeoutAndMessage() {
        assertEquals(10_000L, DisplayMode.SWITCH_TIMEOUT_MS)
        assertEquals("The glasses did not switch to 3D", DisplayMode.SWITCH_FAILED)
    }
}
