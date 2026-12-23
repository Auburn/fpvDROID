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
    /** The input worker: every picture into the encoder until the clip ends. 0: ended, -1: a graphics error. */
    external fun run(handle: Long): Int
    external fun close(handle: Long)
    /** When the clip's first picture was captured, where its times count from (System.nanoTime's clock); -1: none yet. */
    external fun firstPictureNs(handle: Long): Long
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
 * the pictures into the encoder, and a second worker drains the encoder to disk. A full codec surface can block
 * its submitter: draining on a separate thread lets the encoder keep returning output even during a slow swap.
 * That second worker writes the sound too, where the clip has it ([mic]: [MicSound], listening only during the clip).
 */
internal class DvrClip(private val context: Context, private val std: VideoStd, private val wide: Boolean,
                       private val osd: Boolean, private val mic: Boolean, private val policy: DvrBitrate) : Clip {
    @Volatile private var abandoned = false   // the encoder failed or the file could not be written: no end of stream
    @Volatile private var inputError: Exception? = null
    @Volatile private var eosAt = 0L
    private var handle = 0L

    /** On the main thread, as is [done]. The handle stays valid until both workers have returned. */
    fun start(done: (String) -> Unit) {
        handle = DvrInput.begin(std.width, std.height, osd)
        check(handle != 0L) { str(R.string.dvr_no_input) }
        val main = Handler(Looper.getMainLooper())
        thread(name = "DVR output") {
            // First, so that the codec's and the muxer's threads, which this one starts, inherit its cores.
            DvrInput.calmThread("DVR output")
            val result = try {
                saveClip()
            } catch (e: Exception) {
                context.getString(R.string.dvr_failed, e.message ?: e.javaClass.simpleName)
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

    /** An empty clip or a failed codec, write or finalization leaves no broken gallery entry ([SharedFolder.put]). */
    private fun saveClip(): String {
        val name = "fpvDROID-" + LocalDateTime.now().format(DateTimeFormatter.ofPattern("yyyyMMdd-HHmmss-SSS")) + ".mp4"
        val sound = if (mic) MicSound.start() else null   // (first: it takes a moment to be heard, as the file to be made)
        try {
            DvrFolder.shared.put(context, name, "video/mp4") { uri ->
                checkNotNull(context.contentResolver.openFileDescriptor(uri, "rw")).use { encode(it.fileDescriptor, sound) }
            }
        } finally { sound?.close() }
        val saved = context.getString(R.string.dvr_saved, "${DvrFolder.PATH}/$name")
        return if (mic && (sound == null || sound.failed != null)) context.getString(R.string.dvr_mic_failed, saved) else saved
    }

    private data class Started(val codec: MediaCodec, val surface: Surface, val output: DvrFormat, val input: Thread)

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
                Started(codec, surface, output, input)
            } catch (e: Exception) {
                // Release this vendor instance before trying another. No samples have entered the MP4.
                try { surface?.release() } finally { codec?.release() }
                throw e
            }
        } ?: error(str(R.string.dvr_no_encoder))
    }

    private fun encode(fd: FileDescriptor, mic: MicSound?) {
        val sound = mic?.takeIf { it.ready() }
        val (codec, surface, output, input) = startEncoder()
        try {
            try {
                val mux = MediaMuxer(fd, MediaMuxer.OutputFormat.MUXER_OUTPUT_MPEG_4)
                try { drain(codec, mux, sound) } finally { mux.release() }
            } finally {
                // The clip ends here, saved or not: no end of stream into a codec about to stop. Stopping it frees a
                // swap blocked on its surface, including on disk errors, before its worker is joined.
                abandoned = true
                stop()
                try { codec.stop() } finally { input.join() }
            }
        } finally {
            try { surface.release() } finally { codec.release() }
        }
    }

    private fun feed(codec: MediaCodec) {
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

    private fun drain(codec: MediaCodec, mux: MediaMuxer, sound: MicSound?) {
        val info = MediaCodec.BufferInfo()
        var track = -1
        var soundTrack = -1
        // the sound so far: into the file once that has begun and a picture says where its times count from
        fun hear(over: Boolean = false) {
            if (sound == null) return
            val startUs = DvrInput.firstPictureNs(handle).takeIf { it >= 0 }?.div(1000)
            sound.pull(startUs)
            if (soundTrack >= 0 && startUs != null)
                sound.write(startUs, over) { data, frame -> mux.writeSampleData(soundTrack, data, frame) }
        }
        var samples = 0
        var lastOutput = 0L
        var stopAt = 0L
        while (true) {
            inputError?.let { throw it }
            hear()
            val index = codec.dequeueOutputBuffer(info, 20_000)
            if (index == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) {
                track = mux.addTrack(codec.outputFormat)
                if (sound != null) soundTrack = mux.addTrack(sound.format)
                mux.start()
            } else if (index >= 0) {
                lastOutput = SystemClock.elapsedRealtime()
                try {
                    if (info.size > 0 && info.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG == 0) {
                        mux.writeSampleData(track, checkNotNull(codec.getOutputBuffer(index)), info)
                        samples++
                    }
                } finally { codec.releaseOutputBuffer(index, false) }
                if (info.flags and MediaCodec.BUFFER_FLAG_END_OF_STREAM != 0) break
            } else {
                // Include a producer stuck submitting its last frame, before it could send EOS. Once the clip
                // has stopped, five seconds without output is a codec failure; release it and discard the file.
                if (stopAt == 0L && DvrInput.stopped(handle)) stopAt = SystemClock.elapsedRealtime()
                val finishing = maxOf(stopAt, eosAt)
                if (finishing > 0 && SystemClock.elapsedRealtime() - maxOf(finishing, lastOutput) > 5000)
                    error(str(R.string.dvr_encoder_stuck))
            }
        }
        check(samples > 0) { str(R.string.dvr_no_pictures) }
        hear(over = true)   // (a sound track with nothing in it would fail the file: a frame is written if none has been)
        sound?.close()   // the clip is over: the microphone is not kept while the file is finished
        mux.stop()  // finalizes the MP4 before the pending MediaStore entry is published
    }
}
