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
import java.io.FileOutputStream
import java.time.Duration
import java.util.concurrent.atomic.AtomicBoolean

/** The clip's native side (jni/dvr.cpp), which the JVM has not: how [run] ends, and what [detach] does. */
@Implements(DvrInput::class)
class ShadowDvrInput {
    @Implementation fun begin(width: Int, height: Int, osd: Boolean) = 1L
    @Implementation fun detach(handle: Long) { if (!detached) { detached = true; onDetach() } }
    @Implementation fun stopped(handle: Long) = detached
    @Implementation fun run(handle: Long) = answer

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

/** What becomes of a clip under way when something goes wrong ([DvrClip.drain]): the file is finished with what it has. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], shadows = [ShadowDvrInput::class])
class DvrClipTest {
    @get:Rule val folder = TemporaryFolder()
    private val app get() = RuntimeEnvironment.getApplication()
    private val clip by lazy {
        DvrClip(app, VideoStd.NTSC, wide = false, osd = false, DvrBitrate(DvrQuality.BALANCED, DEFAULT_DVR_BITRATE))
    }
    private val codec = MediaCodec.createByCodecName("test")   // (Robolectric's: what goes in comes out)
    private lateinit var file: File
    private lateinit var mux: MediaMuxer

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
        mux.release()
        codec.release()
        ShadowStatFs.reset()
    }

    /** [megabytes] free on the phone. */
    private fun free(megabytes: Int) {
        val blocks = megabytes * (1_000_000 / ShadowStatFs.BLOCK_SIZE)
        ShadowStatFs.registerStats(app.dataDir().path, 100 * blocks, blocks, blocks)
    }

    /** The encoder is given a picture of these [bytes], or is told that there are no more. */
    private fun put(vararg bytes: Byte, end: Boolean = false) {
        val i = codec.dequeueInputBuffer(0)
        checkNotNull(codec.getInputBuffer(i)).put(bytes)
        codec.queueInputBuffer(i, 0, bytes.size, 0, if (end) MediaCodec.BUFFER_FLAG_END_OF_STREAM else 0)
    }

    private fun assertFinishedWith(vararg bytes: Byte) {
        assertArrayEquals(bytes, file.readBytes())
        assertThrows(IllegalStateException::class.java) { mux.stop() }  // it has been, by drain()
    }

    @Test
    fun aClipThatIsStoppedIsWhole() {
        put(1); put(2); put(end = true)
        assertNull(clip.drain(codec, mux))
        assertFinishedWith(1, 2)
    }

    /** The encoder's surface fails (a graphics error) with two pictures written: they are the clip, and it says why. */
    @Test
    fun anErrorKeepsWhatWasWritten() {
        put(1); put(2)
        ShadowDvrInput.answer = -1
        val worker = Thread { while (file.length() < 2) Thread.sleep(1); clip.feed(codec) }.apply { start() }
        assertEquals(str(R.string.dvr_encoder_refused), clip.drain(codec, mux))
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
            assertThrows(IllegalStateException::class.java) { clip.drain(codec, mux) }.message)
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
        assertEquals(str(R.string.dvr_storage_low), clip.drain(codec, mux))
        filling.join()
        assertTrue(wentOn)
        assertFinishedWith(1, 2)
    }

    /** ... also before its first picture: what is said is that, not that there were no pictures. */
    @Test
    fun aFullPhoneIsNoClip() {
        free(299)
        val over = AtomicBoolean()
        val time = Thread { while (!over.get()) { ShadowSystemClock.advanceBy(Duration.ofMillis(100)); Thread.sleep(1) } }
            .apply { start() }
        val said = assertThrows(IllegalStateException::class.java) { clip.drain(codec, mux) }.message
        over.set(true)
        time.join()
        assertEquals(str(R.string.dvr_storage_low), said)
    }
}
