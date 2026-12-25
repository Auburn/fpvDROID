package com.fpvdroid.app

import android.os.ParcelFileDescriptor
import org.json.JSONObject
import java.io.File
import java.io.OutputStream

/**
 * All that the IQ capture [name] puts on the phone: its .zip in the [shelf] ([CaptureZip]), hidden there until it is
 * whole, and what the radio writes for it beside the samples, NAME.json and NAME.seq in [dir]. It ends in [save] or in
 * [drop], and nothing of it is left behind but the zip saved. [begin], [save] and [drop] may be slow: not on the UI
 * thread. They may come on different threads, one waiting for the other: a capture given up while its zip is still
 * being begun is dropped once it has been.
 */
internal class CaptureFiles(private val shelf: DevFolder, private val dir: File, val name: String) {
    /** A path without endings: what the radio is given ([Engine.record]), and names the recording by. */
    val prefix: String = File(dir, name).absolutePath

    /** The radio has been asked for the samples (the UI thread's). */
    var asked = false

    private val json = File("$prefix.json")
    private val seq = File("$prefix.seq")
    private var file: DevFolder.NewFile? = null
    private var zip: CaptureZip? = null
    private var dropped = false

    /** The zip begun: the file the radio is to write the samples into, from where it stands. */
    @Synchronized fun begin(): ParcelFileDescriptor {
        check(!dropped) { "$name was given up" }
        clearLeftovers()
        val new = shelf.create("$name.zip", "application/zip")
        file = new
        zip = CaptureZip("$name.pk48", new.descriptor.fileDescriptor)
        return new.descriptor
    }

    /** The radio has written all of it: the zip ended, [log] writing its last entry, and published. Nothing is left of
     * the capture if this throws. */
    @Synchronized fun save(log: (OutputStream) -> Unit): CaptureState.Saved {
        try {
            // the radio's own account of it (recording.h): its samples' length and CRC-32, its banks, whether it was
            // cut short, the banks it left out
            val meta = JSONObject(json.readText())
            val rest = listOf(json, seq).filter { it.exists() }
                .map { f -> f.readBytes().let { bytes -> CaptureZip.Part(f.name) { it.write(bytes) } } }
            zip!!.end(meta.getLong("pk48_bytes"), meta.getLong("pk48_crc32"), rest + CaptureZip.Part("$name-log.txt", log))
            val bytes = file!!.publish()
            json.delete()
            seq.delete()
            return CaptureState.Saved("$name.zip", bytes, !meta.optBoolean("cut_short"), DevTools.leftOutPercent(meta))
        } catch (e: Exception) {
            drop()
            throw e
        }
    }

    /** Nothing of it is kept. */
    @Synchronized fun drop() {
        dropped = true
        json.delete()
        seq.delete()
        file?.discard()
        file = null
    }

    /** What the radio wrote for a capture that the app was closed during: it ends its files after the app has let go of
     * the capture. (A .pk48 beside them: a recording kept by 1.2.2 or before, whose save had failed.) */
    private fun clearLeftovers() {
        dir.listFiles { f -> LEFTOVER.matches(f.name) && !File(dir, "${f.nameWithoutExtension}.pk48").exists() }
            ?.forEach { it.delete() }
    }

    private companion object {
        /** A capture's .json or .seq by its name ([DevTools]); the "record" debug extra's have no date in theirs. */
        val LEFTOVER = Regex("""rec-\d{8}-\d{6}(-\d+)?\.(json|seq)""")
    }
}
