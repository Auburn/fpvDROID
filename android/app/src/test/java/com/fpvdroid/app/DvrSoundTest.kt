package com.fpvdroid.app

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import kotlin.math.abs

/** The clips' sound in time with the pictures: the pure parts of DvrSound.kt. */
class DvrSoundTest {
    private val rate = 48_000
    private val block = 1024
    private val blockNs = block * 1_000_000_000L / rate
    private val ms = 1_000_000L

    @Test
    fun blocksFollowOnThroughReadingsThatWander() {
        val clock = SoundClock(rate)
        var last = clock.time(0, block)
        assertEquals(0, last)
        for (i in 1..1000) {
            val at = clock.time(i * blockNs + (if (i % 2 == 0) 5 else -5) * ms, block)
            assertTrue("block $i: ${at - last} ns after the last", abs(at - last - blockNs) <= blockNs / 1000)
            assertTrue("block $i: off by ${at - i * blockNs} ns", abs(at - i * blockNs) < ms)
            last = at
        }
    }

    @Test
    fun aMicrophoneClockThatRunsOffIsFollowedOverALongClip() {
        // 100 parts in a million slow, for half an hour: counted samples alone would end 180 ms early
        val clock = SoundClock(rate)
        val blocks = (30 * 60 * 1_000_000_000L / blockNs).toInt()
        for (i in 0..blocks) {
            val heard = i * (blockNs + blockNs / 10_000)
            assertTrue("block $i", abs(clock.time(heard, block) - heard) < ms)
        }
    }

    @Test
    fun lostSamplesLeaveAGapAndTimeNeverGoesBack() {
        val clock = SoundClock(rate)
        clock.time(0, block)
        val after = blockNs + 300 * ms
        assertEquals(after, clock.time(after, block))
        // a reading from long before: the sound goes on from where it is
        val next = clock.time(0, block)
        assertTrue(next > after && next <= after + blockNs)
    }

    private fun frame(us: Long) = SoundFrame(byteArrayOf(1), us)
    private fun SoundFrames.times(startUs: Long, over: Boolean = false) = buildList { take(startUs, over) { _, us -> add(us) } }

    @Test
    fun ofTheSoundBeforeTheFirstPictureOnlyTheNewestFrameIsKept() {
        val frames = SoundFrames()
        assertTrue(frames.none)
        for (us in 0L..900_000L step 21_333) frames.add(frame(us), null)
        // the first picture came at 500 ms, but was not known of until now: nothing but the newest was kept
        assertEquals(listOf(895_986L - 500_000L), frames.times(500_000))

        // known of in time: from the frame it came in, which goes to the clip's start
        val known = SoundFrames()
        for (us in listOf(0L, 100L, 200L)) known.add(frame(us), null)
        for (us in listOf(300L, 400L, 500L)) known.add(frame(us), 350)
        assertEquals(listOf(0L, 50L, 150L), known.times(350))
        known.add(frame(600), 350)
        assertEquals(listOf(250L), known.times(350))
        assertTrue(known.none)
    }

    @Test
    fun aClipOverBeforeAnySoundOfItsOwnStillHasAFrame() {
        val frames = SoundFrames()
        frames.add(frame(100), null)
        frames.add(frame(200), 5000)
        assertEquals(listOf(0L), frames.times(5000, over = true))
    }

    /** As on the G7: the encoder gives a frame from before the first picture, and a newer one from before it later. */
    @Test
    fun soundFromBeforeTheClipThatComesLateDoesNotPileUpAtItsStart() {
        val frames = SoundFrames()
        frames.add(frame(100), null)
        assertEquals(emptyList<Long>(), frames.times(130))
        frames.add(frame(121), 130)
        assertEquals(emptyList<Long>(), frames.times(130))
        frames.add(frame(142), 130)
        assertEquals(listOf(0L, 12L), frames.times(130))
        frames.add(frame(163), 130)
        assertEquals(listOf(33L), frames.times(130))
    }

    @Test
    fun theFilesTimesOnlyGoUp() {
        val frames = SoundFrames()
        for (us in listOf(1000L, 3000L, 3000L, 2500L, 4000L)) frames.add(frame(us), 1000)
        assertEquals(listOf(0L, 2000L, 2001L, 2002L, 3000L), frames.times(1000))
    }
}
