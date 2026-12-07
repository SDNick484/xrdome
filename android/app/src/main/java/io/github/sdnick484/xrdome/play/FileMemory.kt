package io.github.sdnick484.xrdome.play

import java.io.File

/**
 * Per-file memory (spec 5.7): where the records live, and the file a [RenderThread] remembers.
 * The records are the core's filestate files ("<key>.ini", the Linux format), in the app's
 * private files directory, so uninstalling the app removes them.
 */
object FileMemory {
    /** The records' directory: `filesDir/files` (created by the first save). */
    fun dir(filesDir: File): File = File(filesDir, "files")

    /** The phone's message for a restored settings line; null when nothing was restored. */
    fun restoredMessage(line: String): String? =
        line.takeIf { it.isNotBlank() }?.let { "settings: restored $it" }
}

/**
 * The open file as per-file memory needs it: [fd] stays open (owned by the caller's
 * ParcelFileDescriptor) until [RenderThread.finish] has returned.
 */
data class RememberedFile(val fd: Int, val label: String, val dir: String)
