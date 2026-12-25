package com.fpvdroid.app

import android.content.ActivityNotFoundException
import android.content.ContentUris
import android.content.ContentValues
import android.content.Context
import android.content.Intent
import android.content.res.Resources
import android.database.Cursor
import android.net.Uri
import android.provider.DocumentsContract
import android.provider.MediaStore.MediaColumns
import java.io.File

/**
 * A folder of the app's on the phone's shared storage ([path]: "Movies/fpvDROID"), through MediaStore's [collection]:
 * the phone's file app shows it, and what is saved there can be shared or copied off. The app asks for no storage
 * permission, so it sees only the files this install put there. MediaStore makes the folder with its first file; until
 * then [open] shows [parent]. [cannotCreate] and [cannotPublish]: what a file that cannot be made, or published, says.
 * [put], [create] and [query] may be slow (a file may be gigabytes): not on the UI thread.
 */
internal class SharedFolder(
    val path: String,
    private val collection: Uri,
    private val parent: String,
    private val cannotCreate: Int,
    private val cannotPublish: Int,
) {
    /**
     * A new file there named [name], of type [mime], written by [write] (given its uri): visible to other apps once
     * [write] has returned, and gone if anything here throws (which this does again), so that a failed write leaves
     * no broken entry in the file app or the gallery. [write]'s answer.
     */
    fun <T> put(context: Context, name: String, mime: String, write: (Uri) -> T): T {
        val file = create(context, name, mime)
        var published = false
        try {
            val answer = write(file.uri)
            file.publish()
            published = true
            return answer
        } finally {
            if (!published) file.discard()
        }
    }

    /** A new file there named [name], of type [mime], that other apps do not see before it is [NewFile.publish]ed. */
    fun create(context: Context, name: String, mime: String): NewFile {
        val values = ContentValues().apply {
            put(MediaColumns.DISPLAY_NAME, name)
            put(MediaColumns.MIME_TYPE, mime)
            put(MediaColumns.RELATIVE_PATH, path)
            put(MediaColumns.IS_PENDING, 1)
        }
        return NewFile(context, checkNotNull(context.contentResolver.insert(collection, values)) { context.getString(cannotCreate) })
    }

    inner class NewFile(private val context: Context, val uri: Uri) {
        fun publish() {
            val values = ContentValues().apply { put(MediaColumns.IS_PENDING, 0) }
            check(context.contentResolver.update(uri, values, null, null) == 1) { context.getString(cannotPublish) }
        }

        /** The file goes, whatever is in it. */
        fun discard() {
            context.contentResolver.delete(uri, null, null)
        }
    }

    /** Each file of this install's there, [columns] of it at the cursor [each] is given. */
    fun query(context: Context, columns: Array<String>, each: (Cursor) -> Unit) {
        context.contentResolver.query(collection, columns, "${MediaColumns.RELATIVE_PATH} = ?", arrayOf("$path/"), null)
            ?.use { c -> while (c.moveToNext()) each(c) }
    }

    /** The file of this install's there with MediaStore id [id] deleted; false: it was not (gone already, or not
     * this install's to delete). */
    fun delete(context: Context, id: Long): Boolean = try {
        context.contentResolver.delete(ContentUris.withAppendedId(collection, id), null, null) == 1
    } catch (_: SecurityException) {
        false
    }

    /**
     * Show the folder in the phone's file app: Android's own (DocumentsUI, Google's build or AOSP's) by name, as other
     * apps also offer to view folders and the phone would ask which; any that will, after that. [made]: the folder
     * exists (a file has been saved there); if not known to, [parent] is shown. False: no app here shows folders.
     */
    fun open(context: Context, made: Boolean): Boolean {
        val uri = DocumentsContract.buildDocumentUri("com.android.externalstorage.documents",
            "primary:" + if (made) path else parent)
        for (app in listOf("com.google.android.documentsui", "com.android.documentsui", null)) {
            val view = Intent(Intent.ACTION_VIEW).setDataAndType(uri, DocumentsContract.Document.MIME_TYPE_DIR)
            try {
                context.startActivity(view.setPackage(app))
                return true
            } catch (_: ActivityNotFoundException) {
            }
        }
        return false
    }
}

/**
 * Where the log and the recordings go: the app's folder on shared storage (Android/data/com.fpvdroid.app/files,
 * readable over USB without root), or its private folder when shared storage is not there. Android answers null
 * then, which happens: for the first seconds after a boot, and whenever the volume is not mounted.
 */
internal fun Context.dataDir(): File = getExternalFilesDir(null) ?: filesDir

/** The size of what is saved, in the language of [res]: "412 MB", "1.4 GB", "800 kB". */
fun sizeWords(res: Resources, bytes: Long): String = when {
    bytes >= 1_000_000_000 -> res.getString(R.string.size_gb, bytes / 1e9)
    bytes >= 1_000_000 -> res.getString(R.string.size_mb, (bytes + 500_000) / 1_000_000)
    else -> res.getString(R.string.size_kb, (bytes + 500) / 1000)
}
