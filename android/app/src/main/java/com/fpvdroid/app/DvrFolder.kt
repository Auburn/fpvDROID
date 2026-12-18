package com.fpvdroid.app

import android.content.Context
import android.content.res.Resources
import android.os.Environment
import android.provider.MediaStore
import android.provider.MediaStore.MediaColumns

/** The clips in the folder: how many, their bytes and their length (0 for one the media scanner has not read yet). */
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
        return DvrClips(count, bytes, millis)
    }
}
