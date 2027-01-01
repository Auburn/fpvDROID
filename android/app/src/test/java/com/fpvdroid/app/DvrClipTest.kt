package com.fpvdroid.app

import android.graphics.SurfaceTexture
import android.media.MediaCodec
import android.media.MediaFormat
import android.media.MediaMuxer
import android.view.Surface
import org.junit.After
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config
import org.robolectric.annotation.Implementation
import org.robolectric.annotation.Implements
import org.robolectric.shadows.ShadowMediaCodec
import org.robolectric.shadows.ShadowStatFs
import org.robolectric.shadows.ShadowSystemClock
import java.io.File
import java.io.FileDescriptor
import java.io.FileOutputStream
import java.nio.ByteBuffer
import java.time.Duration
import java.util.concurrent.atomic.AtomicBoolean

/** The clip's native side (jni/dvr.cpp), which the JVM has not: how [run] ends, and what [detach] does. */
@Implements(DvrInput::class)
class ShadowDvrInput {
    @Implementation fun begin(width: Int, height: Int, osd: Boolean) = 1L
    @Implementation fun detach(handle: Long) { if (!detached) { detached = true; onDetach() } }
    @Implementation fun stopped(handle: Long) = detached
    @Implementation fun run(handle: Long) = answer
    @Implementation fun calmThread(what: String) {}

    companion object {
        var detached = false
        var answer = 0
        var onDetach = {}
    }
}

/** A codec whose process was killed: Android has it uninitialized from then on, and refuses to stop it. */
@Implements(MediaCodec::class)
class ShadowKilledCodec : ShadowMediaCodec() {
    @Implementation fun native_stop(): Unit = throw IllegalStateException()
}

/** A file that takes no sound, its second track. */
@Implements(MediaMuxer::class)
class ShadowDeafMuxer {
    companion object {
        private var tracks = 0
        private var pictures = 0

        /** How many tracks and pictures it has been given since it was last asked. */
        fun took() = (tracks to pictures).also { tracks = 0; pictures = 0 }

        @Implementation
        @JvmStatic
        fun nativeSetup(file: FileDescriptor, format: Int) = 1L

        @Implementation
        @JvmStatic
        fun nativeAddTrack(muxer: Long, keys: Array<String>, values: Array<Any>) = tracks++

        @Implementation
        @JvmStatic
        fun nativeWriteSampleData(muxer: Long, track: Int, data: ByteBuffer, offset: Int, size: Int, us: Long, flags: Int) {
            check(track == 0)
            pictures++
        }
    }
}

/** [work], with the phone's clock going on by itself meanwhile, faster than the real one. */
fun <T> asTimeGoesBy(work: () -> T): T {
    val over = AtomicBoolean()
    val time = Thread { while (!over.get()) { ShadowSystemClock.advanceBy(Duration.ofMillis(100)); Thread.sleep(1) } }
        .apply { start() }
    try {
        return work()
    } finally {
        over.set(true)
        time.join()
    }
}

/** What becomes of a clip under way when something goes wrong ([DvrClip.drain]): the file is finished with what it has. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], shadows = [ShadowDvrInput::class, ShadowMic::class])
class DvrClipTest {
    @get:Rule val folder = TemporaryFolder()
    private val app get() = RuntimeEnvironment.getApplication()
    private val clip by lazy {
        DvrClip(app, VideoStd.NTSC, wide = false, osd = false, mic = false,
            DvrBitrate(DvrQuality.BALANCED, DEFAULT_DVR_BITRATE))
    }
    private val codec = MediaCodec.createByCodecName("test")   // (Robolectric's: what goes in comes out)
    private lateinit var file: File
    private lateinit var mux: MediaMuxer
    private var sound: MicSound? = null

    @Before
    fun up() {
        free(10_000)
        ShadowDvrInput.detached = false
        ShadowDvrInput.answer = 0
        ShadowDvrInput.onDetach = { put(end = true) }
        codec.configure(MediaFormat.createVideoFormat("video/hevc", 646, 484), null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
        codec.start()
        file = folder.newFile()
        mux = MediaMuxer(FileOutputStream(file).fd, MediaMuxer.OutputFormat.MUXER_OUTPUT_MPEG_4)
    }

    @After
    fun down() {
        sound?.close()
        mux.release()
        codec.release()
        ShadowStatFs.reset()
    }

    /** [megabytes] free on the phone. */
    private fun free(megabytes: Int) {
        val blocks = megabytes * (1_000_000 / ShadowStatFs.BLOCK_SIZE)
        ShadowStatFs.registerStats(app.dataDir().path, 100 * blocks, blocks, blocks)
    }

    /** The encoder is given a picture of these [bytes], captured at [us], or is told that there are no more. */
    private fun put(vararg bytes: Byte, us: Long = 0, end: Boolean = false) {
        val i = codec.dequeueInputBuffer(0)
        checkNotNull(codec.getInputBuffer(i)).put(bytes)
        codec.queueInputBuffer(i, 0, bytes.size, us, if (end) MediaCodec.BUFFER_FLAG_END_OF_STREAM else 0)
    }

    /** The microphone has heard a block of each of [sounds] (21.3 ms each, from 0 on), and the encoder has made its frames. */
    private fun hear(vararg sounds: Byte) {
        ShadowMic.reset()
        ShadowMic.hear(*sounds, 0)   // (the last may not have come as far)
        sound = MicSound.start()
        assertTrue(sound!!.ready())
        ShadowMic.heard()
    }

    private fun assertFinishedWith(vararg bytes: Byte) {
        assertArrayEquals(bytes, file.readBytes())
        assertThrows(IllegalStateException::class.java) { mux.stop() }  // it has been, by drain()
    }

    @Test
    fun aClipThatIsStoppedIsWhole() {
        put(1); put(2); put(end = true)
        assertNull(clip.drain(codec, mux, sound))
        assertFinishedWith(1, 2)
    }

    /** The encoder's surface fails (a graphics error) with two pictures written: they are the clip, and it says why. */
    @Test
    fun anErrorKeepsWhatWasWritten() {
        put(1); put(2)
        ShadowDvrInput.answer = -1
        val worker = Thread { while (file.length() < 2) Thread.sleep(1); clip.feed(codec) }.apply { start() }
        assertEquals(str(R.string.dvr_encoder_refused), clip.drain(codec, mux, sound)?.text(app))
        worker.join()
        assertFinishedWith(1, 2)
    }

    /** ... also when it was the encoder that failed, which then cannot be stopped: that is no error of the clip's. */
    @Test
    @Config(shadows = [ShadowDvrInput::class, ShadowKilledCodec::class])
    fun anEncoderThatWasKilledCostsNoClip() {
        assertThrows(IllegalStateException::class.java) { codec.stop() }
        val worker = Thread { while (!ShadowDvrInput.detached) Thread.sleep(1) }.apply { start() }
        clip.end(codec, Surface(SurfaceTexture(0)), worker)
        assertFalse(worker.isAlive)
    }

    @Test
    fun anErrorBeforeTheFirstPictureIsNoClip() {
        ShadowDvrInput.answer = -1
        clip.feed(codec)
        assertEquals(str(R.string.dvr_encoder_refused),
            assertThrows(IllegalStateException::class.java) { clip.drain(codec, mux, sound) }.message)
    }

    /** The clip goes on while there is room, and ends by itself before the phone is full. */
    @Test
    fun aClipEndsWhileThereIsStillRoom() {
        put(1)
        var wentOn = false
        val filling = Thread {
            while (file.length() < 1) Thread.sleep(1)
            ShadowSystemClock.advanceBy(Duration.ofSeconds(5))
            Thread.sleep(50)
            put(2)
            for (i in 1..500) if (file.length() < 2) Thread.sleep(10)
            wentOn = file.length() == 2L
            free(299)
            ShadowSystemClock.advanceBy(Duration.ofSeconds(1))
        }.apply { start() }
        assertEquals(str(R.string.dvr_storage_low), clip.drain(codec, mux, sound)?.text(app))
        filling.join()
        assertTrue(wentOn)
        assertFinishedWith(1, 2)
    }

    /** ... also before its first picture: what is said is that, not that there were no pictures. */
    @Test
    fun aFullPhoneIsNoClip() {
        free(299)
        assertEquals(str(R.string.dvr_storage_low),
            assertThrows(IllegalStateException::class.java) { asTimeGoesBy { clip.drain(codec, mux, sound) } }.message)
    }

    /** The picture was lost at 50 ms, and the microphone went on: a player would show the last picture meanwhile. */
    @Test
    fun theSoundEndsWithTheLastPicture() {
        hear(101, 102, 103, 104, 105)
        put(1); put(2, us = 50_000); put(end = true)
        assertNull(clip.drain(codec, mux, sound))
        assertFinishedWith(1, 101, 2, 102, 103)
        assertFalse(sound!!.failed)
    }

    /** A sound track with nothing in it would cost the clip its file: it has the frame from before the clip, at least. */
    @Test
    fun aClipCutAfterItsFirstPictureHasSomeSound() {
        hear(101)
        put(1, us = 1_000_000)
        ShadowDvrInput.answer = -1
        val worker = Thread { while (file.length() < 1) Thread.sleep(1); clip.feed(codec) }.apply { start() }
        assertEquals(str(R.string.dvr_encoder_refused), clip.drain(codec, mux, sound)?.text(app))
        worker.join()
        assertEquals(2, file.length())
        assertEquals(1, file.readBytes().first().toInt())
    }

    @Test
    @Config(shadows = [ShadowDvrInput::class, ShadowMic::class, ShadowDeafMuxer::class])
    fun soundThatCannotBeWrittenCostsNoPictures() {
        ShadowDeafMuxer.took()
        hear(101, 102, 103)
        put(1); put(2, us = 50_000); put(3, us = 100_000); put(end = true)
        assertNull(clip.drain(codec, mux, sound))
        assertEquals(2 to 3, ShadowDeafMuxer.took())
        assertTrue(sound!!.failed)
    }
}
