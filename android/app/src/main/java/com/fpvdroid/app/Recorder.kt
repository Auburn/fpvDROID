package com.fpvdroid.app

import android.content.Context

/**
 * What the DVR asks of the phone: its hardware encoders, the clips saved, and a clip made. In the app
 * [PhoneRecorder] (MediaCodec, MediaStore and the native DVR input); a test, which has none of those, sets
 * [standIn]. [formats], [clips], [delete] and [free] may be slow (vendor services, MediaStore): not on the UI thread.
 */
interface Recorder {
    /** The hardware encoders by picture format ([DvrEncoders.byFormat]). */
    fun formats(): Map<DvrFormat, List<DvrEncoder>>
    /** The clips in the DVR's folder that this app can see ([DvrFolder.clips]). */
    fun clips(): List<SavedClip>
    /** One of those clips deleted ([DvrFolder.delete]); false: it was not. */
    fun delete(clip: SavedClip): Boolean
    /** The bytes free where the clips are saved ([DvrFolder.free]; null: not known). */
    fun free(): Long?
    /**
     * Start a clip of the picture, in [std], shown at 16:9 if [wide], with HDZero's OSD in it if [osd] (an analog
     * OSD is part of the picture) and the selected [audio] source (Device on left, mono VTX on right; Both keeps them in separate channels). [done] says on the UI thread what became of it
     * (saved, or what failed). Throws when no clip could be started.
     */
    fun start(std: VideoStd, wide: Boolean, osd: Boolean, audio: DvrAudioSource, bitrate: DvrBitrate,
              deviceGain: Float, vtxGain: Float, done: (String) -> Unit): Clip

    companion object {
        @Volatile var standIn: Recorder? = null
        fun get(context: Context): Recorder = standIn ?: PhoneRecorder(context.applicationContext)
    }
}

/**
 * A clip being made: the decoder's pictures, each at the time it was captured, and the sound up to the last of them if
 * the selected audio source is recorded. So over a loss of the picture a player holds the last one, and a clip stopped during a
 * loss ends with its last picture.
 */
interface Clip {
    /** It takes no more pictures and is saved ([Recorder.start]'s done follows). */
    fun stop()
    /** Stopped, by [stop] or by the radio (the picture went elsewhere: another channel, a scan, the radio closed), and being saved. */
    val stopping: Boolean
}

private class PhoneRecorder(private val context: Context) : Recorder {
    override fun formats() = DvrEncoders.byFormat
    override fun clips() = DvrFolder.clips(context)
    override fun delete(clip: SavedClip) = DvrFolder.delete(context, clip)
    override fun free() = DvrFolder.free(context)
    override fun start(std: VideoStd, wide: Boolean, osd: Boolean, audio: DvrAudioSource, bitrate: DvrBitrate,
                       deviceGain: Float, vtxGain: Float, done: (String) -> Unit): Clip =
        DvrClip(context, std, wide, osd, audio, bitrate, deviceGain, vtxGain).also { it.start(done) }
}
