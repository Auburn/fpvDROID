package com.fpvdroid.app

import android.content.Context
import android.content.res.Resources
import android.os.Environment
import android.os.StatFs
import android.provider.MediaStore
import android.provider.MediaStore.MediaColumns

/** A clip in the folder: its MediaStore id, its bytes, its length (0 for one the media scanner has not read yet), when
 * it was added (s) and its name (the app's names hold the time to the millisecond: they order clips added in the same
 * second). */
data class SavedClip(val id: Long, val bytes: Long, val millis: Long, val added: Long, val name: String)

/** Clips summed up: how many, their bytes and their length. */
data class DvrClips(val count: Int, val bytes: Long, val millis: Long) {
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

    internal companion object {
        fun of(clips: Collection<SavedClip>) = DvrClips(clips.size, clips.sumOf { it.bytes }, clips.sumOf { it.millis })
    }
}

/** Where [DvrClip] saves clips: Movies/fpvDROID on the phone's shared storage. */
internal object DvrFolder {
    const val PATH = "Movies/fpvDROID"
    val shared = SharedFolder(PATH, MediaStore.Video.Media.EXTERNAL_CONTENT_URI, Environment.DIRECTORY_MOVIES,
        R.string.dvr_cannot_create, R.string.dvr_cannot_publish)

    /** The clips there that this app can see. It asks for no media permission, so these are the clips it made since
     * it was installed: those of an earlier install, or of another build, are in the folder but not counted. A clip
     * still being saved is not seen either ([SharedFolder.query] leaves out pending files). */
    fun clips(context: Context): List<SavedClip> {
        val saved = ArrayList<SavedClip>()
        val columns = arrayOf(MediaColumns._ID, MediaColumns.SIZE, MediaColumns.DURATION, MediaColumns.DATE_ADDED,
            MediaColumns.DISPLAY_NAME)
        shared.query(context, columns) { c ->
            saved += SavedClip(c.getLong(0), c.getLong(1), c.getLong(2), c.getLong(3), c.getString(4) ?: "")
        }
        return saved
    }

    /** [clip] deleted; false: it was not (gone already, or not this install's to delete). */
    fun delete(context: Context, clip: SavedClip) = shared.delete(context, clip.id)

    /** The bytes free where the clips are saved (null: not known): the app's own folder on shared storage is on the
     * same volume. */
    fun free(context: Context): Long? =
        try { StatFs(context.dataDir().path).availableBytes } catch (_: IllegalArgumentException) { null }
}

/** [gb] (0: all) as the most bytes the clips may come to: no limit for all. */
internal fun keepBytes(gb: Int) = if (gb == 0) Long.MAX_VALUE else gb * 1_000_000_000L

/** The oldest of [clips] to delete so that the rest come to at most [keepBytes]: oldest first. The newest is never
 * among them, even when it alone is more than [keepBytes]. */
internal fun oldestBeyond(clips: List<SavedClip>, keepBytes: Long): List<SavedClip> {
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
