package com.fpvdroid.app

import android.content.ContentValues
import android.content.Context
import android.provider.MediaStore
import java.io.IOException
import java.io.OutputStream

/**
 * Where the Signal tab's Developer options put what they save (IQ captures, logs): Download/fpvDROID on the phone's
 * shared storage, through MediaStore, where the phone's file app shows it and it can be shared or copied off. (The
 * app's own folder, Android/data/com.fpvdroid.app, is closed to the phone's other apps from Android 11 on.) It asks
 * for no permission: it sees only the files this install put there. [PhoneDevFolder] on the phone; a test, which has
 * no MediaStore, sets [standIn]. Both calls may be slow (a capture is gigabytes): not on the UI thread.
 */
interface DevFolder {
    /**
     * A new file there named [name], of type [mime], written by [write]: visible to other apps once [write] has
     * returned, and gone if it throws (which this does again). Its bytes.
     */
    fun put(name: String, mime: String, write: (OutputStream) -> Unit): Long
    /** The files of this install's there. */
    fun count(): Int

    companion object {
        const val PATH = "Download/fpvDROID"
        @Volatile var standIn: DevFolder? = null
        fun get(context: Context): DevFolder = standIn ?: PhoneDevFolder(context.applicationContext)
    }
}

private class PhoneDevFolder(private val context: Context) : DevFolder {
    override fun put(name: String, mime: String, write: (OutputStream) -> Unit): Long {
        val resolver = context.contentResolver
        val values = ContentValues().apply {
            put(MediaStore.Downloads.DISPLAY_NAME, name)
            put(MediaStore.Downloads.MIME_TYPE, mime)
            put(MediaStore.Downloads.RELATIVE_PATH, DevFolder.PATH)
            put(MediaStore.Downloads.IS_PENDING, 1)
        }
        val uri = resolver.insert(MediaStore.Downloads.EXTERNAL_CONTENT_URI, values)
            ?: throw IOException("MediaStore made no entry for $name")
        try {
            val counted = resolver.openOutputStream(uri)?.let(::Counted) ?: throw IOException("cannot open $name")
            counted.use(write)
            values.clear()
            values.put(MediaStore.Downloads.IS_PENDING, 0)
            resolver.update(uri, values, null, null)
            return counted.bytes
        } catch (e: Throwable) {
            resolver.delete(uri, null, null)
            throw e
        }
    }

    override fun count(): Int = context.contentResolver.query(MediaStore.Downloads.EXTERNAL_CONTENT_URI,
        arrayOf(MediaStore.Downloads._ID), "${MediaStore.Downloads.RELATIVE_PATH} = ?", arrayOf("${DevFolder.PATH}/"),
        null)?.use { it.count } ?: 0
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
