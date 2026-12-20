package com.fpvdroid.app

import android.content.Context

/**
 * What the DVR asks of the phone: its hardware encoders, the clips saved, and a clip made. In the app
 * [PhoneRecorder] (MediaCodec, MediaStore and the native DVR input); a test, which has none of those, sets
 * [standIn]. [formats], [clips] and [keep] may be slow (vendor services, a MediaStore query): not on the UI thread.
 */
interface Recorder {
    /** The hardware encoders by picture format ([DvrEncoders.byFormat]). */
    fun formats(): Map<DvrFormat, List<DvrEncoder>>
    /** The clips in the DVR's folder that this app can see ([DvrFolder.clips]). */
    fun clips(): DvrClips
    /** The oldest of those clips deleted until the rest come to at most [bytes] ([DvrFolder.keep]): what was deleted. */
    fun keep(bytes: Long): DvrClips
    /**
     * Start a clip of the picture, in [std], shown at 16:9 if [wide], with HDZero's OSD in it if [osd] (an analog
     * OSD is part of the picture); [done] says on the UI thread what became of it (saved, or what failed). Throws when
     * no clip could be started.
     */
    fun start(std: VideoStd, wide: Boolean, osd: Boolean, bitrate: DvrBitrate, done: (String) -> Unit): Clip

    companion object {
        @Volatile var standIn: Recorder? = null
        fun get(context: Context): Recorder = standIn ?: PhoneRecorder(context.applicationContext)
    }
}

/** A clip being made. */
interface Clip {
    /** It takes no more pictures and is saved ([Recorder.start]'s done follows). */
    fun stop()
    /** Stopped, by [stop] or by the radio (the picture went elsewhere: another channel, a scan, the radio closed), and being saved. */
    val stopping: Boolean
}

private class PhoneRecorder(private val context: Context) : Recorder {
    override fun formats() = DvrEncoders.byFormat
    override fun clips() = DvrFolder.clips(context)
    override fun keep(bytes: Long) = DvrFolder.keep(context, bytes)
    override fun start(std: VideoStd, wide: Boolean, osd: Boolean, bitrate: DvrBitrate, done: (String) -> Unit): Clip =
        DvrClip(context, std, wide, osd, bitrate).also { it.start(done) }
}
