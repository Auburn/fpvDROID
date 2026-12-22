package com.fpvdroid.app

import android.os.Handler
import android.os.SystemClock

/**
 * The picture on screen as the DVR reads it ([Engine.pictureGeneration]): whether there is one ([live]; else the
 * colour bars), and which stretch of picture or of bars this is. Two looks that find the same feed have seen one
 * unbroken stretch between them, even when the picture went and came back in between.
 */
@JvmInline
value class PictureFeed(private val generation: Long) {
    val live: Boolean get() = generation % 2 == 1L

    companion object {
        /** No channel watched on screen. */
        val NONE = PictureFeed(0)
    }
}

/** The Record button, as [DvrControl.state] has it; [std]: what a clip would be, or is, recorded in. */
sealed interface RecordState {
    val std: VideoStd? get() = null

    /** Nothing to record: no button. */
    data object Off : RecordState
    data class Ready(override val std: VideoStd) : RecordState
    /** [since]: when the clip was started (SystemClock.elapsedRealtime), for how long it has run. */
    data class Recording(override val std: VideoStd, val since: Long) : RecordState
    /** The clip takes no more pictures and is being saved. */
    data class Saving(override val std: VideoStd) : RecordState
}

/** The shape a picture in [std] is shown at, and so its clip's: 16:9 (else 4:3), as View sets it for an analog
 * camera, or as an HDZero VTX last said ([Settings.hdzWide]). */
internal fun Settings.wideFor(std: VideoStd) = if (std.hdzero) hdzWide else wide

/**
 * When the DVR records: the Record button and Auto-record (README's Recording), a clip at a time, made by the
 * [Recorder]. The activity tells it at each status poll what the decoder has locked to (an analog standard or an
 * HDZero mode: [VideoStd]) and whether a channel is watched on screen ([update]), and when a channel is tuned
 * ([tuned]). The clip ends by itself when the radio sends the picture elsewhere (another channel, a scan, the radio
 * closed: [Engine]). Auto-record also ends it once the picture has been lost for [OUTAGE_MS], and at once when it is
 * back in another standard or mode; back sooner in the same one, the clip goes on. (Only pictures go into a clip, at
 * the times they came: a player holds the last one through a gap, and a clip that ends in a loss ends with its last
 * picture, not with the wait.) It also asks the [Recorder] for the DVR tab's figures, off the UI thread: the encoders
 * ([findEncoders]) and the clips ([keepAndCountClips]).
 */
internal class DvrControl(
    private val engine: Engine,
    private val recorder: Recorder,
    private val settings: Settings,
    ui: Handler,
    /** A clip has been saved, or has failed while it was made: what to say (already in the log). */
    private val finished: (String) -> Unit,
    /** No clip could be started: what to say (null: the failure did not say why). */
    private val refused: (String?) -> Unit,
    private val encodersFound: (Map<DvrFormat, List<DvrEncoder>>) -> Unit,
    /** The clips in the folder, and the bytes [free] where they are (null: not known). */
    private val clipsCounted: (clips: DvrClips, free: Long?) -> Unit,
    /** The oldest clips were deleted, [gone], to keep the rest within [keepGb] ([Settings.dvrKeepGb]). */
    private val oldestDeleted: (gone: DvrClips, keepGb: Int) -> Unit,
) {
    private class Making(val clip: Clip, val std: VideoStd, val since: Long = SystemClock.elapsedRealtime())
    /** What [keepAndCountClips] found: the clips left, the bytes free, and the oldest deleted. */
    private class Counted(val clips: DvrClips, val free: Long?, val gone: DvrClips)

    private var std: VideoStd? = null         // what a clip would be recorded in now (null: Record is not offered)
    private var making: Making? = null
    private var feed = PictureFeed.NONE       // at the last poll
    private var feedSince = 0L                // when a poll first found it
    private var lockSince = 0L
    // One automatic attempt per feed and standard, including encoder failures. A channel switch re-arms it ([tuned])
    // even when the new picture replaces the old between screen draws.
    private var attempted: Pair<PictureFeed, VideoStd>? = null
    // What a clip stopped by hand was of: Auto-record starts none of it until the picture has been away for as long as
    // ends a clip, or another channel is tuned. A shorter loss, which a clip would have gone on through, is not enough.
    private var stoppedByHand: VideoStd? = null
    private val offUi = OffUi(ui)

    val state: RecordState
        get() {
            val m = making ?: return std?.let { RecordState.Ready(it) } ?: RecordState.Off
            return if (m.clip.stopping) RecordState.Saving(m.std) else RecordState.Recording(m.std, m.since)
        }

    /** The Record button. [watching]: a channel is watched on screen. */
    fun toggle(watching: Boolean) {
        val m = making
        if (m != null) {
            stoppedByHand = std ?: m.std
            m.clip.stop()
        } else if (watching) {
            val s = std ?: return
            if (PictureFeed(engine.pictureGeneration()) == feed) start(s)
        }
    }

    /** At each status poll: [locked], the standard (or HDZero mode) of a watched picture the decoder has locked to. */
    fun update(locked: VideoStd?, watching: Boolean) {
        val feed = if (watching) PictureFeed(engine.pictureGeneration()) else PictureFeed.NONE
        val eligible = locked.takeIf { feed.live }
        val now = SystemClock.elapsedRealtime()
        if (feed != this.feed) feedSince = now
        if (feed != this.feed || eligible != std || !settings.autoRecord) lockSince = 0L
        this.feed = feed
        std = eligible
        val gone = !feed.live && now - feedSince >= OUTAGE_MS
        if (gone || !watching) stoppedByHand = null
        if (!settings.autoRecord) return
        val m = making
        val another = m != null && eligible != null && eligible != m.std
        if (m != null && watching && (gone || another)) m.clip.stop()
        if (eligible == null) return
        if (lockSince == 0L) lockSince = now
        if (m == null && stoppedByHand != eligible && attempted != (feed to eligible) && now - lockSince >= 1000L)
            start(eligible)
    }

    /** A tune: after a new channel Auto-record may start a clip on the new feed; after any tune, Record waits for the
     * next poll to say what is there. (The radio has ended a clip of the old channel.) */
    fun tuned(newFeed: Boolean) {
        if (newFeed) {
            attempted = null
            stoppedByHand = null
            lockSince = 0L
        }
        std = null
    }

    /** The hardware encoders, asked of the phone once. */
    fun findEncoders() = offUi.run("DVR formats", recorder::formats, {
        engine.log("DVR: encoder discovery failed ($it)")
        emptyMap()
    }, encodersFound)

    /** The clips kept within the space set for them ([Settings.dvrKeepGb]: the oldest beyond it deleted), then
     * counted: when the app comes back (the file app may have deleted some), when the DVR tab opens, when a clip has
     * been saved, when that space changes. */
    fun keepAndCountClips() {
        val keepGb = settings.dvrKeepGb
        val keepBytes = settings.dvrKeepBytes
        offUi.run("DVR clips", {
            val saved = recorder.clips()
            val gone = oldestBeyond(saved, keepBytes).filter(recorder::delete)
            Counted(DvrClips.of(saved - gone.toSet()), recorder.free(), DvrClips.of(gone))
        }, {
            engine.log("DVR: clips not counted ($it)")
            null
        }) { counted ->
            if (counted == null) return@run
            if (counted.gone.count > 0) oldestDeleted(counted.gone, keepGb)
            clipsCounted(counted.clips, counted.free)
        }
    }

    /** The activity has gone: nothing more is said of what comes back. */
    fun close() = offUi.close()

    private fun start(s: VideoStd) {
        attempted = feed to s
        stoppedByHand = null
        try {
            making = Making(recorder.start(s, settings.wideFor(s), settings.dvrOsd, settings.recordingBitrate) { result ->
                making = null
                engine.log(result)
                if (!offUi.closed) {
                    finished(result)
                    keepAndCountClips()
                }
            }, s)
        } catch (e: Exception) {
            refused(e.message)
        }
    }

    private companion object {
        /** How long Auto-record keeps a clip open with the picture lost (dvr_auto_record_detail and the README say it). */
        const val OUTAGE_MS = 10_000L
    }
}
