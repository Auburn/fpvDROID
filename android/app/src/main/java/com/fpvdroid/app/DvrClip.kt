package com.fpvdroid.app

import android.content.Context
import android.media.MediaCodec
import android.media.MediaMuxer
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.view.Surface
import java.io.FileDescriptor
import java.time.LocalDateTime
import java.time.format.DateTimeFormatter
import java.util.concurrent.CompletableFuture
import java.util.concurrent.CompletionException
import kotlin.concurrent.thread

/**
 * One clip's pictures on the native side (native/jni/dvr.cpp): the decoder's pictures go to the clip from the first
 * [open] that succeeds until [detach], or until the radio sends the picture elsewhere. Only the input worker calls
 * [open], [run] and [close].
 */
internal object DvrInput {
    /** A clip of the decoder's pictures, [width] x [height], with what lies over them (HDZero's OSD) in it if [osd]
     * (0: none could be made). */
    external fun begin(width: Int, height: Int, osd: Boolean): Long
    /** The clip takes no more pictures; its input worker draws out those queued. Again: nothing more. */
    external fun detach(handle: Long)
    /** Detached, by [detach] or by the radio. */
    external fun stopped(handle: Long): Boolean
    /** The input worker's EGL context on the encoder's [surface] (its raster [width] x [height]); false: not usable. */
    external fun open(handle: Long, surface: Surface, width: Int, height: Int): Boolean
    /** The input worker: every picture into the encoder, at the time it was captured (CLOCK_MONOTONIC), until the clip
     * ends. 0: ended, -1: a graphics error. */
    external fun run(handle: Long): Int
    external fun close(handle: Long)
    /** After both workers: the clip's native side let go. Returns the pictures dropped (the queue full). */
    external fun dispose(handle: Long): Int
    /** The calling thread out of the way of the radio's: nice 10, on the slow cores (kp::calm_thread). */
    external fun calmThread(what: String)
}

/** EGL is thread-affine. The worker that validates the candidate keeps its context and feeds the
 * accepted surface. A rejected worker has finished all native teardown before the next trial. */
internal fun startDvrInput(open: () -> Boolean, feed: () -> Unit, close: () -> Unit): Thread {
    val ready = CompletableFuture<Unit>()
    val worker = thread(name = "DVR input") {
        try {
            check(open()) { "Cannot draw to DVR encoder surface" }
            ready.complete(Unit)
            feed()
        } catch (e: Throwable) {
            if (!ready.completeExceptionally(e)) throw e
        } finally { close() }
    }
    try {
        ready.join()
    } catch (e: CompletionException) {
        worker.join()
        throw IllegalStateException("Cannot start DVR input", e.cause)
    }
    return worker
}

/** The first of [candidates] to start; null: none does (logcat has each one's reason). */
internal fun <T : Any> startDvrCandidate(candidates: List<DvrCandidate>, start: (DvrCandidate) -> T): T? {
    for (candidate in candidates) {
        try {
            return start(candidate)
        } catch (e: Exception) {
            android.util.Log.w("fpvDROID", "DVR: ${candidate.encoder.name} rejected ${candidate.output}", e)
        }
    }
    return null
}

/** One foreground recording. The main thread starts and stops it, the input worker (native: [DvrInput.run]) puts
 * the pictures into the encoder, and a second worker drains the encoder to disk, with the selected stereo audio source ([DvrAudioInput]). A full codec surface can block its submitter: draining on a separate thread lets
 * the encoder keep returning output even during a slow swap.
 */
internal class DvrClip(private val context: Context, private val std: VideoStd, private val wide: Boolean,
                       private val osd: Boolean, private val audio: DvrAudioSource, private val policy: DvrBitrate,
                       private val deviceGain: Float = 1f, private val vtxGain: Float = 1f) : Clip {
    @Volatile private var abandoned = false   // the encoder failed or the file could not be written: no end of stream
    @Volatile private var inputError: Exception? = null
    @Volatile private var eosAt = 0L
    private var handle = DvrInput.begin(std.width, std.height, osd)   // 0: none could be made

    /** On the main thread, as is [done]. The handle stays valid until both workers have returned. */
    fun start(done: (String) -> Unit) {
        check(handle != 0L) { str(R.string.dvr_no_input) }
        val main = Handler(Looper.getMainLooper())
        thread(name = "DVR output") {
            // First, so that the codec's and the muxer's threads, which this one starts, inherit its cores.
            DvrInput.calmThread("DVR output")
            val result = try {
                saveClip()
            } catch (e: Exception) {
                context.getString(R.string.dvr_failed, words(e))
            }
            main.post {
                stop()
                val drops = DvrInput.dispose(handle)
                handle = 0
                done(if (drops == 0) result
                    else context.resources.getQuantityString(R.plurals.dvr_frames_dropped, drops, result, drops))
            }
        }
    }

    override fun stop() {
        if (handle != 0L) DvrInput.detach(handle)
    }

    override val stopping: Boolean get() = handle != 0L && DvrInput.stopped(handle)

    /** What went wrong, said to the user by a toast (a failure of Android's own says it in Android's words). */
    private fun str(id: Int): String = context.getString(id)
    private fun words(e: Exception): String = e.message ?: e.javaClass.simpleName

    /** An empty clip or one that cannot be finalized leaves no broken gallery entry ([SharedFolder.put]). */
    private fun saveClip(): String {
        checkRoom()
        val name = "fpvDROID-" + LocalDateTime.now().format(DateTimeFormatter.ofPattern("yyyyMMdd-HHmmss-SSS")) + ".mp4"
        val sound = DvrAudioInput.start(context, Engine.get(), audio, deviceGain, vtxGain)   // capture starts before the first picture
        val cut = try {
            DvrFolder.shared.put(context, name, "video/mp4") { uri ->
                checkNotNull(context.contentResolver.openFileDescriptor(uri, "rw")).use { encode(it.fileDescriptor, sound?.takeIf { it.ready() }) }
            }
        } finally { sound?.close() }
        val path = "${DvrFolder.PATH}/$name"
        val said = if (cut == null) context.getString(R.string.dvr_saved, path)
            else context.getString(R.string.dvr_cut_short, cut, path)
        return if (audio != DvrAudioSource.OFF && (sound == null || sound.failed)) context.getString(R.string.dvr_audio_failed, said) else said
    }

    /** Throws where there is too little room left to go on: a clip must end, and be finalized, while there is still some.
     * Android 10's muxer does not even say that a write failed. */
    private fun checkRoom() =
        check((DvrFolder.free(context) ?: Long.MAX_VALUE) >= LEAST_FREE) { str(R.string.dvr_storage_low) }

    private data class Started(val codec: MediaCodec, val surface: Surface, val input: Thread)

    private fun startEncoder(): Started {
        val candidates = DvrEncoders.candidates(DvrEncoders.byFormat, std, wide, policy)
        return startDvrCandidate(candidates) { (output, encoder, bitrate) ->
            var codec: MediaCodec? = null
            var surface: Surface? = null
            try {
                codec = MediaCodec.createByCodecName(encoder.name)
                val format = output.mediaFormat(encoder.mime, bitrate)
                codec.configure(format, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
                surface = codec.createInputSurface()
                codec.start()
                val input = startDvrInput({ DvrInput.open(handle, surface, output.width, output.height) },
                    { feed(codec) }, { DvrInput.close(handle) })
                Started(codec, surface, input)
            } catch (e: Exception) {
                // Release this vendor instance before trying another. No samples have entered the MP4.
                try { surface?.release() } finally { codec?.release() }
                throw e
            }
        } ?: error(str(R.string.dvr_no_encoder))
    }

    /** The clip into [fd]; [drain]'s answer. It takes pictures once the audio encoder is ready, or was not in time. */
    private fun encode(fd: FileDescriptor, sound: DvrAudioTrack?): String? {
        val (codec, surface, input) = startEncoder()
        try {
            val mux = MediaMuxer(fd, MediaMuxer.OutputFormat.MUXER_OUTPUT_MPEG_4)
            return try { drain(codec, mux, sound) } finally { mux.release() }
        } finally { end(codec, surface, input) }
    }

    /**
     * The clip ends here, saved or not: no end of stream into a codec about to stop. Stopping it frees a swap blocked on
     * its surface, including on disk errors, before its worker is joined. A codec that has failed (its process killed)
     * refuses to be stopped, with an exception that would cost the clip its file: that one is let go of at once.
     */
    internal fun end(codec: MediaCodec, surface: Surface, input: Thread) {
        abandoned = true
        stop()
        try { codec.stop() } catch (_: IllegalStateException) { codec.release() }
        input.join()
        surface.release()
        codec.release()   // (again: nothing more)
    }

    internal fun feed(codec: MediaCodec) {
        try {
            val ended = DvrInput.run(handle)
            if (abandoned) return
            check(ended == 0) { str(R.string.dvr_encoder_refused) }
            eosAt = SystemClock.elapsedRealtime()
            codec.signalEndOfInputStream()
        } catch (e: Exception) {
            inputError = e
        }
    }

    /**
     * The encoder's output into the MP4, until its end, and the [sound] up to each picture after it. What has been
     * written is kept: an error after the first picture, or the phone's storage running low, only ends the clip there.
     * The answer says why it did (null: it was stopped).
     */
    internal fun drain(codec: MediaCodec, mux: MediaMuxer, sound: DvrAudioTrack?): String? {
        val info = MediaCodec.BufferInfo()
        var track = -1
        var lastUs = -1L   // when the last picture written was captured (-1: none yet)
        var lastOutput = 0L
        var stopAt = 0L
        var looked = SystemClock.elapsedRealtime()
        val cut = try {
            while (true) {
                inputError?.let { throw it }
                val now = SystemClock.elapsedRealtime()
                if (now - looked >= 1000) {
                    looked = now
                    checkRoom()
                }
                sound?.upTo(lastUs)
                val index = codec.dequeueOutputBuffer(info, 20_000)
                if (index == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) {
                    track = mux.addTrack(codec.outputFormat)
                    sound?.joinTo(mux)
                    mux.start()
                } else if (index >= 0) {
                    lastOutput = SystemClock.elapsedRealtime()
                    try {
                        if (info.size > 0 && info.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG == 0) {
                            mux.writeSampleData(track, checkNotNull(codec.getOutputBuffer(index)), info)
                            lastUs = info.presentationTimeUs
                        }
                    } finally { codec.releaseOutputBuffer(index, false) }
                    if (info.flags and MediaCodec.BUFFER_FLAG_END_OF_STREAM != 0) break
                } else {
                    // Include a producer stuck submitting its last frame, before it could send EOS. Once the clip
                    // has stopped, five seconds without output is a codec failure.
                    if (stopAt == 0L && DvrInput.stopped(handle)) stopAt = SystemClock.elapsedRealtime()
                    val finishing = maxOf(stopAt, eosAt)
                    if (finishing > 0 && SystemClock.elapsedRealtime() - maxOf(finishing, lastOutput) > 5000)
                        error(str(R.string.dvr_encoder_stuck))
                }
            }
            null
        } catch (e: Exception) {
            if (lastUs < 0) throw e
            words(e)
        }
        check(lastUs >= 0) { str(R.string.dvr_no_pictures) }
        sound?.end(lastUs)
        mux.stop()  // finalizes the MP4 before the pending MediaStore entry is published
        return cut
    }

    private companion object {
        /** The bytes left free on the phone when a clip ends by itself ([checkRoom]): half a minute's even at 80 Mb/s, so
         * a look a second comes in time, and room for the MP4's index. */
        const val LEAST_FREE = 300_000_000L
    }
}
