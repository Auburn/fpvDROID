package com.fpvdroid.app

import android.media.AudioRecord
import android.media.AudioTimestamp
import android.media.MediaCodec
import android.media.MediaFormat
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import org.robolectric.annotation.Implementation
import org.robolectric.annotation.Implements
import org.robolectric.annotation.RealObject
import org.robolectric.shadows.ShadowMediaCodec
import java.nio.ByteBuffer
import java.util.concurrent.ConcurrentLinkedQueue

/** The phone's microphone, which the JVM has not: it hears the blocks it is given ([hear]), one after the other from
 * time 0 on, and then nothing until it is stopped. */
@Implements(AudioRecord::class)
class ShadowMic {
    @RealObject private lateinit var record: AudioRecord

    @Implementation
    fun native_start(event: Int, session: Int): Int {
        started = record
        return AudioRecord.SUCCESS
    }

    @Implementation
    fun native_read_in_direct_buffer(buffer: Any, bytes: Int, blocking: Boolean): Int {
        while (record.recordingState != AudioRecord.RECORDSTATE_STOPPED) {
            val block = blocks.poll()
            if (block != null) {
                (buffer as ByteBuffer).put(0, block)
                return bytes
            }
            Thread.sleep(1)
        }
        return 0
    }

    @Implementation
    fun native_get_timestamp(stamp: AudioTimestamp, base: Int): Int {
        stamp.framePosition = 0
        stamp.nanoTime = readings.poll() ?: 0
        return AudioRecord.SUCCESS
    }

    companion object {
        private val blocks = ConcurrentLinkedQueue<Byte>()
        /** When the phone says, at each block, that the first of them was heard (none left: at 0). */
        val readings = ConcurrentLinkedQueue<Long>()
        private var started: AudioRecord? = null
        val on get() = started?.recordingState == AudioRecord.RECORDSTATE_RECORDING

        /** The microphone hears a block of each of [sounds], and the encoder makes a frame of one byte of it, that. */
        fun hear(vararg sounds: Byte) {
            blocks += sounds.toList()
        }

        /** What it was to hear is in the encoder, but for the last block, which may be on its way there. */
        fun heard() {
            while (blocks.isNotEmpty()) Thread.sleep(1)
        }

        fun reset() {
            blocks.clear()
            readings.clear()
            started = null
            encoder { sound, frame -> frame.put(sound.get(0)) }
        }

        fun encoder(encode: (ByteBuffer, ByteBuffer) -> Unit) =
            ShadowMediaCodec.addEncoder(MediaFormat.MIMETYPE_AUDIO_AAC, ShadowMediaCodec.CodecConfig(2048, 2048, encode))
    }
}

/** An encoder that notes the time each block is given to it with. */
@Implements(MediaCodec::class)
class ShadowTimedCodec : ShadowMediaCodec() {
    @Implementation
    override fun native_queueInputBuffer(index: Int, offset: Int, size: Int, presentationTimeUs: Long, flags: Int) {
        times += presentationTimeUs
        super.native_queueInputBuffer(index, offset, size, presentationTimeUs, flags)
    }

    companion object {
        val times = ConcurrentLinkedQueue<Long>()
    }
}

/** The microphone and its encoder, and what becomes of them when something fails ([MicSound]). */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], shadows = [ShadowDvrInput::class, ShadowMic::class])
class MicSoundTest {
    @Before
    fun up() = ShadowMic.reset()

    private fun listening() = checkNotNull(MicSound.start()).also { while (!ShadowMic.on) Thread.sleep(1) }

    @Test
    fun aClipWaitsForTheFirstSound() {
        val sound = listening()
        ShadowMic.hear(1)
        assertTrue(sound.ready())
        sound.close()
        assertFalse(ShadowMic.on)
        assertFalse(sound.failed)
    }

    /** The clip goes on without it, and the phone does not show it as in use all that time. */
    @Test
    fun aMicrophoneThatHearsNothingIsLetGoOf() {
        val sound = listening()
        assertFalse(asTimeGoesBy(sound::ready))
        assertTrue(sound.failed)
        assertFalse(ShadowMic.on)
        sound.close()
    }

    /** ... and so is one whose encoder fails on the way. */
    @Test
    fun aMicrophoneWhoseEncoderFailsIsLetGoOf() {
        ShadowMic.encoder { sound, frame -> frame.put(sound.get(0).also { check(it < 3) }) }
        val sound = listening()
        ShadowMic.hear(1)
        assertTrue(sound.ready())
        ShadowMic.hear(2, 3, 4)
        while (!sound.failed) Thread.sleep(1)
        while (ShadowMic.on) Thread.sleep(1)
        sound.upTo(100_000)
        sound.end(100_000)
    }

    /** From Android 11 on, Android's own encoder moves a block that begins before the last one's end to there: sound that
     * is to come earlier would not. So it is not asked to, whatever the readings do. */
    @Test
    @Config(shadows = [ShadowDvrInput::class, ShadowMic::class, ShadowTimedCodec::class])
    fun theEncoderIsGivenBlocksThatDoNotOverlap() {
        ShadowTimedCodec.times.clear()
        ShadowMic.readings += listOf(9_000_000L, 0, 5_000_000, 0, 0, 0)
        ShadowMic.hear(1, 2, 3, 4, 5, 6)
        val sound = listening()
        assertTrue(sound.ready())
        ShadowMic.heard()
        sound.close()
        val times = ShadowTimedCodec.times.toList()
        assertTrue("$times", times.size >= 5 && times.zipWithNext().all { (a, b) -> b - a >= 1024 * 1_000_000 / 48_000 })
        assertEquals(0L, times[0])
    }
}
