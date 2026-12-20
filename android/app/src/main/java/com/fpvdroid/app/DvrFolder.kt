package com.fpvdroid.app

import android.content.Context
import android.content.res.Resources
import android.os.Environment
import android.os.StatFs
import android.provider.MediaStore
import android.provider.MediaStore.MediaColumns

/** The clips in the folder: how many, their bytes and their length (0 for one the media scanner has not read yet);
 * [free]: the bytes free on the phone's shared storage, where they are (-1: not known). */
data class DvrClips(val count: Int, val bytes: Long, val millis: Long, val free: Long = -1) {
    /** "3 clips · 412 MB · 9 min 12 s", or "No clips", in the language of [res]. */
    fun summary(res: Resources): String {
        if (count == 0) return res.getString(R.string.dvr_no_clips)
        val clips = res.getQuantityString(R.plurals.dvr_clips, count, count)
        val size = sizeWords(res, bytes)
        val s = (millis + 500) / 1000
        val length = when {
            s < 60 -> res.getString(R.string.length_s, s)
            s < 3600 -> res.getString(R.string.length_min_s, s / 60, s % 60)
            else -> res.getString(R.string.length_h_min, s / 3600, s % 3600 / 60)
        }
        return listOf(clips, size, length).joinToString(SEP)
    }
}

/** Where [DvrClip] saves clips: Movies/fpvDROID on the phone's shared storage. */
internal object DvrFolder {
    const val PATH = "Movies/fpvDROID"
    val shared = SharedFolder(PATH, MediaStore.Video.Media.EXTERNAL_CONTENT_URI, Environment.DIRECTORY_MOVIES,
        R.string.dvr_cannot_create, R.string.dvr_cannot_publish)

    /** The clips there that this app can see. It asks for no media permission, so these are the clips it made since
     * it was installed: those of an earlier install, or of another build, are in the folder but not counted. */
    fun clips(context: Context): DvrClips {
        var count = 0
        var bytes = 0L
        var millis = 0L
        shared.query(context, arrayOf(MediaColumns.SIZE, MediaColumns.DURATION)) { c ->
            count++
            bytes += c.getLong(0)
            millis += c.getLong(1)
        }
        return DvrClips(count, bytes, millis, freeBytes(context))
    }

    /** The bytes free where the clips are saved: the app's own folder on shared storage is on the same volume. */
    private fun freeBytes(context: Context): Long =
        try { StatFs(context.dataDir().path).availableBytes } catch (_: IllegalArgumentException) { -1 }

    /**
     * The oldest clips of this install's deleted until the rest come to at most [keepBytes] (the newest is kept even
     * when it alone is more). A clip still being saved is not seen ([SharedFolder.query] leaves out pending files).
     * Returns what was deleted (its length not counted: 0).
     */
    fun keep(context: Context, keepBytes: Long): DvrClips {
        val saved = ArrayList<SavedClip>()
        shared.query(context, arrayOf(MediaColumns._ID, MediaColumns.SIZE, MediaColumns.DATE_ADDED, MediaColumns.DISPLAY_NAME)) { c ->
            saved += SavedClip(c.getLong(0), c.getLong(1), c.getLong(2), c.getString(3) ?: "")
        }
        var count = 0
        var bytes = 0L
        for (clip in oldestBeyond(saved, keepBytes)) if (shared.delete(context, clip.id)) {
            count++
            bytes += clip.bytes
        }
        return DvrClips(count, bytes, 0)
    }
}

/** A clip saved, for [oldestBeyond]: its MediaStore id, its bytes, when it was added (s) and its name (the app's
 * names hold the time to the millisecond: they order clips added in the same second). */
data class SavedClip(val id: Long, val bytes: Long, val added: Long, val name: String)

/** The oldest of [clips] to delete so that the rest come to at most [keepBytes]: oldest first. The newest is never
 * among them, even when it alone is more than [keepBytes]. */
fun oldestBeyond(clips: List<SavedClip>, keepBytes: Long): List<SavedClip> {
    val byAge = clips.sortedWith(compareBy<SavedClip> { it.added }.thenBy { it.name })
    var total = byAge.sumOf { it.bytes }
    val gone = ArrayList<SavedClip>()
    for (clip in byAge.dropLast(1)) {
        if (total <= keepBytes) break
        gone += clip
        total -= clip.bytes
    }
    return gone
}
