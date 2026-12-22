package com.fpvdroid.app

import android.content.Context
import android.os.Environment
import android.provider.MediaStore
import android.provider.MediaStore.MediaColumns
import java.io.FileOutputStream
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
            checkNotNull(context.contentResolver.openFileDescriptor(uri, "w")) {
                context.getString(R.string.dev_cannot_create)
            }.use { file ->
                write(FileOutputStream(file.fileDescriptor))
                file.fileDescriptor.sync()   // (throws where the storage has not taken all of it)
                file.statSize
            }
        }

    override fun count(): Int {
        var n = 0
        DevFolder.SHARED.query(context, arrayOf(MediaColumns._ID)) { n++ }
        return n
    }
}
