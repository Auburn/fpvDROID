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

/** The Record button, as [DvrControl.state] has it; [feed]: what a clip would be, or is, recorded of. */
sealed interface RecordState {
    val feed: DvrFeed? get() = null

    /** Nothing to record: no button. */
    data object Off : RecordState
    data class Ready(override val feed: DvrFeed) : RecordState
    data class Recording(override val feed: DvrFeed) : RecordState
    /** The clip takes no more pictures and is being saved. */
    data class Saving(override val feed: DvrFeed) : RecordState
}

/** The shape a [feed]'s picture is shown at, and so its clip's: 16:9 (else 4:3), as View sets it for an analog
 * camera, or as an HDZero VTX last said ([Settings.hdzWide]). */
internal fun Settings.wideFor(feed: DvrFeed) = if (feed.hdzero) hdzWide else wide

/**
 * When the DVR records: the Record button and Auto-record (README's Recording), a clip at a time, made by the
 * [Recorder]. The activity tells it at each status poll the feed the decoder has locked to (an analog standard or an
 * HDZero mode) and whether a channel is watched on screen ([update]), and when a channel is tuned ([tuned]). The clip ends by itself when
 * the radio sends the picture elsewhere (another channel, a scan, the radio closed: [Engine]); Auto-record also ends
 * it when the picture is lost, by the [PictureFeed], also when it came back between two polls. It also asks the
 * [Recorder] for the DVR tab's figures, off the UI thread: the encoders ([findEncoders]) and the clips ([countClips]).
 */
internal class DvrControl(
    private val engine: Engine,
    private val recorder: Recorder,
    private val settings: Settings,
    private val ui: Handler,
    /** A clip has been saved, or has failed while it was made: what to say (already in the log). */
    private val finished: (String) -> Unit,
    /** No clip could be started: what to say (null: the failure did not say why). */
    private val refused: (String?) -> Unit,
    private val encodersFound: (Map<DvrFormat, List<DvrEncoder>>) -> Unit,
    private val clipsCounted: (DvrClips) -> Unit,
) {
    private class Making(val clip: Clip, val of: DvrFeed, val feed: PictureFeed)

    private var offered: DvrFeed? = null      // what a clip would be recorded of now (null: Record is not offered)
    private var making: Making? = null
    private var feed = PictureFeed.NONE       // at the last poll
    private var lockSince = 0L
    // One automatic attempt per picture feed and what it is of, including encoder failures and clips stopped by hand. A channel
    // switch re-arms it ([tuned]) even when the new picture replaces the old between screen draws.
    private var attempted: Pair<PictureFeed, DvrFeed>? = null
    private var closed = false

    val state: RecordState
        get() {
            val m = making ?: return offered?.let { RecordState.Ready(it) } ?: RecordState.Off
            return if (m.clip.stopping) RecordState.Saving(m.of) else RecordState.Recording(m.of)
        }

    /** The Record button. [watching]: a channel is watched on screen. */
    fun toggle(watching: Boolean) {
        val m = making
        if (m != null) {
            // The operator may have kept one clip running across several outages with Auto-record off.
            // Suppress a restart on the feed they actually stopped, even if the clip began on an earlier one.
            attempted = PictureFeed(engine.pictureGeneration()) to (offered ?: m.of)
            m.clip.stop()
        } else if (watching) {
            val s = offered ?: return
            if (PictureFeed(engine.pictureGeneration()) == feed) start(s)
        }
    }

    /** At each status poll: [locked], what the decoder has locked to of a watched picture. */
    fun update(locked: DvrFeed?, watching: Boolean) {
        val feed = if (watching) PictureFeed(engine.pictureGeneration()) else PictureFeed.NONE
        val eligible = locked.takeIf { feed.live }
        val now = SystemClock.elapsedRealtime()
        if (feed != this.feed || eligible != offered || !settings.autoRecord) lockSince = 0L
        this.feed = feed
        offered = eligible
        val m = making
        if (watching && m != null && settings.autoRecord && m.feed != feed) m.clip.stop()
        if (!settings.autoRecord || eligible == null) return
        if (lockSince == 0L) lockSince = now
        if (m == null && attempted != (feed to eligible) && now - lockSince >= 1000L) start(eligible)
    }

    /** A tune: after a new channel Auto-record may start a clip on the new feed; after any tune, Record waits for the
     * next poll to say what is there. (The radio has ended a clip of the old channel.) */
    fun tuned(newFeed: Boolean) {
        if (newFeed) {
            attempted = null
            lockSince = 0L
        }
        offered = null
    }

    /** The hardware encoders, asked of the phone once. */
    fun findEncoders() = offUi("DVR formats", recorder::formats, {
        engine.log("DVR: encoder discovery failed ($it)")
        emptyMap()
    }, encodersFound)

    /** The clips counted again: when the app comes back (the file app may have deleted some), when the DVR tab
     * opens, when a clip has been saved. */
    fun countClips() = offUi("DVR clips", recorder::clips, {
        engine.log("DVR: clips not counted ($it)")
        null
    }) { clips -> clips?.let(clipsCounted) }

    /** The activity has gone: nothing more is said of what comes back. */
    fun close() {
        closed = true
    }

    private fun start(s: DvrFeed) {
        attempted = feed to s
        try {
            making = Making(recorder.start(s, settings.wideFor(s), settings.recordingBitrate) { result ->
                making = null
                engine.log(result)
                if (!closed) {
                    finished(result)
                    countClips()
                }
            }, s, feed)
        } catch (e: Exception) {
            refused(e.message)
        }
    }

    private fun <T> offUi(name: String, ask: () -> T, failed: (RuntimeException) -> T, then: (T) -> Unit) {
        Thread({
            val answer = try { ask() } catch (e: RuntimeException) { failed(e) }
            ui.post { if (!closed) then(answer) }
        }, name).start()
    }
}
