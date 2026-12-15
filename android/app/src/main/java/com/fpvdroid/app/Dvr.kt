package com.fpvdroid.app

import android.content.ContentValues
import android.content.Context
import android.os.Handler
import android.os.Looper
import android.provider.MediaStore
import java.time.LocalDateTime
import java.time.format.DateTimeFormatter
import kotlin.concurrent.thread

/**
 * One clip of the picture (fpvOS: with the flight controller's OSD drawn into it), encoded and written by the native
 * side (native/jni/clip_record.h).
 */
internal object Dvr {
    /** fpvOS's [MenuState.recordStd] while there is a picture to record (analog and HDZero: their standard). */
    const val STD = "fpvOS"

    /** The returned action stops the clip; [done] then runs on the main thread. [record] and [finish] are the radio's. */
    fun start(context: Context, record: (Int) -> Boolean, finish: () -> Int, done: (String) -> Unit): () -> Unit {
        val resolver = context.contentResolver
        val name = "fpvDROID-" + LocalDateTime.now().format(DateTimeFormatter.ofPattern("yyyyMMdd-HHmmss-SSS")) + ".mp4"
        val values = ContentValues().apply {
            put(MediaStore.Video.Media.DISPLAY_NAME, name)
            put(MediaStore.Video.Media.MIME_TYPE, "video/mp4")
            put(MediaStore.Video.Media.RELATIVE_PATH, "Movies/fpvDROID")
            put(MediaStore.Video.Media.IS_PENDING, 1)
        }
        val uri = checkNotNull(resolver.insert(MediaStore.Video.Media.EXTERNAL_CONTENT_URI, values)) { "Cannot create DVR file" }
        var started = false
        try {
            // (the native side keeps its own duplicate of the descriptor)
            checkNotNull(resolver.openFileDescriptor(uri, "rw")).use { started = record(it.fd) }
            check(started) { "Cannot start DVR" }
        } finally {
            if (!started) resolver.delete(uri, null, null)
        }
        var stopped = false
        return stop@{
            if (stopped) return@stop
            stopped = true
            val main = Handler(Looper.getMainLooper())
            thread(name = "DVR output") {
                val result = try {
                    val pictures = finish()
                    if (pictures > 0) {
                        values.clear()
                        values.put(MediaStore.Video.Media.IS_PENDING, 0)
                        check(resolver.update(uri, values, null, null) == 1) { "Cannot publish DVR file" }
                        "Saved Movies/fpvDROID/$name"
                    } else {
                        resolver.delete(uri, null, null)
                        if (pictures == 0) "DVR: No complete pictures to save" else "DVR: The clip could not be written"
                    }
                } catch (e: Exception) {
                    resolver.delete(uri, null, null)
                    "DVR: ${e.message ?: e.javaClass.simpleName}"
                }
                main.post { done(result) }
            }
        }
    }
}
