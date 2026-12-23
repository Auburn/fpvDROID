package com.fpvdroid.app

import android.annotation.SuppressLint
import android.media.AudioFormat
import android.media.AudioRecord
import android.media.AudioTimestamp
import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaFormat
import android.media.MediaRecorder
import android.os.SystemClock
import android.util.Log
import java.nio.ByteBuffer
import kotlin.concurrent.thread

/**
 * The phone's microphone as a clip's sound (the DVR tab's Record microphone): mono AAC. It listens from when it is made
 * until [close]. A thread of its own puts what the microphone hears into the encoder; everything else is called by the
 * clip's output worker, which writes the file: [ready], [pull], [write], [close].
 *
 * It never costs the clip its pictures: what fails here is kept in [failed], and the clip goes on without (more) sound.
 */
internal class MicSound private constructor(private val record: AudioRecord, private val codec: MediaCodec) {
    @Volatile private var closing = false
    /** Why there is no (more) sound; null: nothing has failed. */
    @Volatile var failed: Exception? = null
        private set
    /** The track's format, once [ready]. */
    lateinit var format: MediaFormat
        private set
    private val frames = SoundFrames()
    private val info = MediaCodec.BufferInfo()
    private val listener = thread(name = "DVR mic") {
        DvrInput.calmThread("DVR mic")
        try {
            listen()
        } catch (e: Exception) {
            if (!closing) fail(e)
        }
    }

    private fun fail(e: Exception) {
        Log.w("fpvDROID", "DVR: no more sound from the microphone", e)
        failed = e
    }

    private fun listen() {
        val clock = SoundClock(RATE)
        val stamp = AudioTimestamp()
        var heard = 0L   // samples read so far
        record.startRecording()
        while (!closing) {
            val index = codec.dequeueInputBuffer(WAIT_US)
            if (index < 0) continue
            val buffer = checkNotNull(codec.getInputBuffer(index))
            val bytes = record.read(buffer, minOf(buffer.capacity(), BLOCK * 2))
            if (closing) return
            check(bytes > 0) { "AudioRecord.read: $bytes" }
            // when the first of these samples was heard, on the pictures' clock: as the phone says, but no later than
            // they came, which is all there is to go by where it cannot say
            val came = System.nanoTime() - lengthNs(bytes / 2L, RATE)
            val at = if (record.getTimestamp(stamp, AudioTimestamp.TIMEBASE_MONOTONIC) == AudioRecord.SUCCESS)
                minOf(came, stamp.nanoTime + lengthNs(heard - stamp.framePosition, RATE))
            else came
            heard += bytes / 2
            codec.queueInputBuffer(index, 0, bytes, clock.time(at, bytes / 2) / 1000, 0)
        }
    }

    /**
     * The microphone is heard: its first sound has come out of the encoder, waited for here ([START_MS] at most).
     * Asked before the clip takes pictures, as the MP4 needs both tracks before its first picture, and a track that
     * then stays empty would fail the whole file ([SoundFrames] always has one frame to write).
     */
    fun ready(): Boolean {
        val until = SystemClock.elapsedRealtime() + START_MS
        while (frames.none && failed == null) {
            if (SystemClock.elapsedRealtime() > until) fail(IllegalStateException("nothing heard in $START_MS ms"))
            else pull(null, WAIT_US)
        }
        if (failed == null && !::format.isInitialized) fail(IllegalStateException("sound without a format"))
        return failed == null
    }

    /** What the encoder has finished, taken from it. [startUs]: the clip's first picture's time (null: none yet). */
    fun pull(startUs: Long?, waitUs: Long = 0) {
        if (failed != null) return
        try {
            while (true) {
                val index = codec.dequeueOutputBuffer(info, waitUs)
                if (index == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) format = codec.outputFormat
                else if (index >= 0) {
                    if (info.size > 0 && info.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG == 0) {
                        val data = ByteArray(info.size)
                        checkNotNull(codec.getOutputBuffer(index)).apply { position(info.offset) }.get(data)
                        frames.add(SoundFrame(data, info.presentationTimeUs), startUs)
                    }
                    codec.releaseOutputBuffer(index, false)
                    if (waitUs > 0) return
                } else return
            }
        } catch (e: Exception) {
            fail(e)
        }
    }

    /** What has been pulled, to the file by [sample], timed from the clip's first picture at [startUs]. [over]: the clip
     * is, and this is the last of it. */
    fun write(startUs: Long, over: Boolean, sample: (ByteBuffer, MediaCodec.BufferInfo) -> Unit) =
        frames.take(startUs, over) { data, us ->
            info.set(0, data.size, us, MediaCodec.BUFFER_FLAG_KEY_FRAME)
            sample(ByteBuffer.wrap(data), info)
        }

    /** The microphone let go of. Again: nothing more. */
    fun close() {
        if (closing) return
        closing = true
        runCatching { record.stop() }   // ends a read under way
        listener.join(STOP_MS)
        runCatching { record.release() }
        runCatching { codec.stop() }
        runCatching { codec.release() }
    }

    companion object {
        private const val RATE = 48_000
        private const val BITRATE = 96_000
        private const val BLOCK = 1024              // samples: an AAC frame's
        private const val WAIT_US = 20_000L
        private const val START_MS = 2000L
        private const val STOP_MS = 1000L

        /** The microphone listening; null: it could not be opened (logcat has why). */
        @SuppressLint("MissingPermission")   // the setting is on only while Android allows it (MainActivity)
        fun start(): MicSound? = try {
            val pcm = AudioFormat.Builder().setSampleRate(RATE).setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                .setChannelMask(AudioFormat.CHANNEL_IN_MONO).build()
            // room for a second: the thread that reads it is a slow one, out of the radio's way
            val record = AudioRecord.Builder().setAudioSource(MediaRecorder.AudioSource.MIC).setAudioFormat(pcm)
                .setBufferSizeInBytes(RATE * 2).build()
            var codec: MediaCodec? = null
            try {
                codec = MediaCodec.createEncoderByType(MediaFormat.MIMETYPE_AUDIO_AAC)
                codec.configure(MediaFormat.createAudioFormat(MediaFormat.MIMETYPE_AUDIO_AAC, RATE, 1).apply {
                    setInteger(MediaFormat.KEY_AAC_PROFILE, MediaCodecInfo.CodecProfileLevel.AACObjectLC)
                    setInteger(MediaFormat.KEY_BIT_RATE, BITRATE)
                }, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
                codec.start()
                MicSound(record, codec)
            } catch (e: Exception) {
                record.release()
                codec?.release()
                throw e
            }
        } catch (e: Exception) {
            Log.w("fpvDROID", "DVR: the microphone cannot be opened", e)
            null
        }
    }
}

private fun lengthNs(samples: Long, rate: Int) = samples * 1_000_000_000L / rate

/**
 * The time of each block of samples, from when the phone says it was heard. Those readings wander by a little, and
 * sound cut to them would click; counting samples alone would drift from the pictures' clock over a long clip. So the
 * blocks follow on from one another, drawn towards the readings by a thousandth of their length at most. Where the
 * readings are [JUMP_NS] ahead samples were lost: the block then goes where it was heard. Times never go back.
 */
internal class SoundClock(private val rate: Int) {
    private var next: Long? = null   // where the block after the last one goes

    /** The time of a block of [samples] whose first was heard at [heardNs]. */
    fun time(heardNs: Long, samples: Int): Long {
        val length = lengthNs(samples.toLong(), rate)
        val due = next
        val at = if (due == null || heardNs - due > JUMP_NS) heardNs
            else due + (heardNs - due).coerceIn(-length / 1000, length / 1000)
        next = at + length
        return at
    }

    companion object {
        /** Sound this far from its picture begins to be noticed. */
        const val JUMP_NS = 40_000_000L
    }
}

/** An encoded piece of sound, heard at [atUs] on the pictures' clock. */
internal class SoundFrame(val data: ByteArray, val atUs: Long)

/**
 * The encoded sound on its way to the file. The microphone is heard before the clip's first picture: of what came
 * before that only the newest frame is kept, which reaches into the clip and is written at its start. So once there is
 * a frame there is one to write, however short the clip.
 */
internal class SoundFrames {
    private val waiting = ArrayDeque<SoundFrame>()
    private var writtenUs = -1L

    val none get() = waiting.isEmpty()

    /** [startUs]: the clip's first picture's time (null: none yet). */
    fun add(frame: SoundFrame, startUs: Long?) {
        waiting += frame
        trim(startUs ?: Long.MAX_VALUE)
    }

    /** The frames waiting, given to [write] with their times in the clip that begins at [startUs], each after the last.
     * The one from before it waits for one from within it: the encoder is behind the microphone, so that a newer one
     * from before it may be to come, and two at the clip's start would make all the sound after them late. Unless the
     * clip is [over]: then it is all there is. */
    fun take(startUs: Long, over: Boolean, write: (ByteArray, Long) -> Unit) {
        trim(startUs)
        if (!over && waiting.lastOrNull()?.let { it.atUs <= startUs } == true) return
        while (true) {
            val frame = waiting.removeFirstOrNull() ?: return
            writtenUs = maxOf(frame.atUs - startUs, writtenUs + 1)
            write(frame.data, writtenUs)
        }
    }

    private fun trim(startUs: Long) {
        while (waiting.size > 1 && waiting[1].atUs <= startUs) waiting.removeFirst()
    }
}
