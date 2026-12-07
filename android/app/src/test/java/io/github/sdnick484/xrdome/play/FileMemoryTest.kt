package io.github.sdnick484.xrdome.play

import java.io.File
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class FileMemoryTest {
    @Test
    fun dirIsFilesUnderFilesDir() {
        assertEquals(File("/data/x/files", "files"), FileMemory.dir(File("/data/x/files")))
    }

    @Test
    fun restoredMessage() {
        assertNull(FileMemory.restoredMessage(""))
        assertEquals(
            "settings: restored zoom=0.75 swap=yes",
            FileMemory.restoredMessage("zoom=0.75 swap=yes"),
        )
    }
}
