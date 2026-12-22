package com.fpvdroid.app

import android.content.Context
import android.os.Environment
import android.provider.MediaStore
import android.provider.MediaStore.MediaColumns
import java.io.FileOutputStream
import java.io.IOException
import java.io.OutputStream

/**
 * Where the Signal tab's Developer options put what they save (IQ captures, logs): Download/fpvDROID on the phone's
 * shared storage ([SHARED]; the app's own folder, Android/data/com.fpvdroid.app, is closed to the phone's other apps
 * from Android 11 on). [PhoneDevFolder] on the phone; a test, which has no MediaStore, sets [standIn]. Both calls may
 * be slow (a capture is gigabytes): not on the UI thread.
 */
interface DevFolder {
    /**
     * A new file there named [name], of type [mime], written by [write]: visible to other apps once [write] has
     * returned, and gone if it throws (which this does again). Its bytes, all of them on the phone's storage by then,
     * none still to be written from Android's cache.
     */
    fun put(name: String, mime: String, write: (OutputStream) -> Unit): Long
    /** The files of this install's there. */
    fun count(): Int

    companion object {
        const val PATH = "Download/fpvDROID"
        internal val SHARED = SharedFolder(PATH, MediaStore.Downloads.EXTERNAL_CONTENT_URI,
            Environment.DIRECTORY_DOWNLOADS, R.string.dev_cannot_create, R.string.dev_cannot_publish)
        @Volatile var standIn: DevFolder? = null
        fun get(context: Context): DevFolder = standIn ?: PhoneDevFolder(context.applicationContext)
    }
}

private class PhoneDevFolder(private val context: Context) : DevFolder {
    override fun put(name: String, mime: String, write: (OutputStream) -> Unit): Long =
        DevFolder.SHARED.put(context, name, mime) { uri ->
            val out = checkNotNull(context.contentResolver.openOutputStream(uri)) {
                context.getString(R.string.dev_cannot_create)
            }
            Counted(out).use {
                write(it)
                it.flush()
                // (storage that cannot be asked this writes the file in its own time)
                try { (out as? FileOutputStream)?.fd?.sync() } catch (_: IOException) {}
                it.bytes
            }
        }

    override fun count(): Int {
        var n = 0
        DevFolder.SHARED.query(context, arrayOf(MediaColumns._ID)) { n++ }
        return n
    }
}

/** [out], counting the bytes written to it. */
private class Counted(private val out: OutputStream) : OutputStream() {
    var bytes = 0L
        private set

    override fun write(b: Int) {
        out.write(b)
        bytes++
    }

    override fun write(b: ByteArray, off: Int, len: Int) {
        out.write(b, off, len)
        bytes += len
    }

    override fun flush() = out.flush()
    override fun close() = out.close()
}
