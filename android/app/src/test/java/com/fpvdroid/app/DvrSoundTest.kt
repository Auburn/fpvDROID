package com.fpvdroid.app

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import kotlin.math.abs

/** The clips' sound in time with the pictures: the pure parts of DvrSound.kt. */
class DvrSoundTest {
    private val ms = 1_000_000L
    private val blockNs = 1024 * 1_000_000_000L / 48_000
    private val boot = 3600_000 * ms   // the phone has been on for an hour

    /** How far the sound is from where it was heard, in ns, block by block: block i was heard at [heard], and the phone
     * says it was at [reading]. */
    private fun off(blocks: Int, heard: (Int) -> Long, reading: (Int) -> Long = heard): List<Long> {
        val clock = SoundClock()
        return List(blocks) { i ->
            clock.heard(i * blockNs, boot + reading(i))
            i * blockNs + clock.aheadNs - (boot + heard(i))
        }
    }
    private fun blocks(seconds: Int) = (seconds * 1000 * ms / blockNs).toInt()

    @Test
    fun soundFollowsOnThroughReadingsThatWander() {
        val off = off(1000, { it * blockNs }, { it * blockNs + (if (it % 2 == 0) 5 else -5) * ms })
        for ((a, b) in off.zipWithNext()) assertTrue("a step of ${b - a} ns", abs(b - a) <= blockNs / 1000)
        assertTrue("it went off by ${off.last() - off.first()} ns", abs(off.last() - off.first()) < ms)
    }

    /** 100 parts in a million, for half an hour: counted samples alone would end 180 ms early or late. */
    @Test
    fun aMicrophoneClockThatRunsOffIsFollowedOverALongClip() {
        for (ppm in listOf(-100, 100)) {
            val off = off(blocks(1800), { it * (blockNs - blockNs * ppm / 1_000_000) })
            assertTrue("$ppm ppm: off by up to ${off.maxOf { abs(it) }} ns", off.all { abs(it) < ms })
        }
    }

    @Test
    fun aReadingThatComesLateIsMadeUpFor() {
        for (late in listOf(0, 500)) {   // the first, and one on the way
            val off = off(blocks(120), { it * blockNs }, { it * blockNs + if (it == late) 60 * ms else 0L })
            assertEquals(60 * ms, off[late])
            assertTrue("block $late late: still off by ${off.last()} ns", abs(off.last()) < ms)
        }
    }

    @Test
    fun lostSamplesLeaveAGap() {
        val heard = { i: Int -> i * blockNs + if (i < 100) 0L else 300 * ms }
        assertEquals(List(200) { 0L }, off(200, heard))
    }

    private fun frame(us: Long) = SoundFrame(byteArrayOf(1), us)
    private fun SoundFrames.upTo(pictureUs: Long) = buildList { upTo(pictureUs) { _, us -> add(us) } }
    private fun SoundFrames.end(pictureUs: Long) = buildList { end(pictureUs) { _, us -> add(us) } }

    @Test
    fun soundGoesInUpToThePictureLastWritten() {
        val frames = SoundFrames()
        assertTrue(frames.none)
        for (us in 100L..600L step 100) frames.add(frame(us))
        // of the sound before the first picture, the frame it came in, which goes to the clip's start
        assertEquals(listOf(350L), frames.upTo(350))
        assertEquals(emptyList<Long>(), frames.upTo(350))
        assertEquals(listOf(400L, 500L), frames.upTo(599))
        assertEquals(emptyList<Long>(), frames.upTo(600))   // the newest stays
        frames.add(frame(700))
        assertEquals(listOf(600L), frames.upTo(600))
    }

    /** The picture was lost at 1 s, and the clip ends 10 s later: the wait is not in it. */
    @Test
    fun aClipThatEndsInALossHasNoSoundOfTheWait() {
        val frames = SoundFrames()
        val written = mutableListOf<Long>()
        for (us in 0L..11_000_000L step 20_000) {
            frames.add(frame(us))
            written += frames.upTo(minOf(us, 1_000_000))
        }
        written += frames.end(1_000_000)
        assertEquals((0L..1_000_000L step 20_000).toList(), written)
    }

    /** The picture is back after 10 s: what was heard meanwhile is in the clip, at its own times. */
    @Test
    fun theSoundOfALossGoesInWhenThePictureIsBack() {
        val frames = SoundFrames()
        for (us in 0L..10_000_000L step 20_000) frames.add(frame(us))
        assertEquals(listOf(0L), frames.upTo(0))
        assertEquals((20_000L until 10_000_000L step 20_000).toList(), frames.upTo(10_000_000))
    }

    @Test
    fun aPictureThatStaysAwayFillsNoMemory() {
        val frames = SoundFrames()
        frames.upTo(0)
        for (us in 1L..100_000L) frames.add(frame(us))
        val kept = frames.upTo(100_000)
        assertEquals(SoundFrames.MOST - 1, kept.size)   // (the newest stays)
        assertEquals(99_999L, kept.last())
    }

    @Test
    fun aClipOverBeforeAnySoundOfItsOwnStillHasAFrame() {
        val frames = SoundFrames()
        frames.add(frame(100))
        frames.add(frame(200))
        assertEquals(emptyList<Long>(), frames.upTo(5000))
        assertEquals(listOf(5000L), frames.end(5000))
        assertTrue(frames.none)
    }

    /** As on the G7: the encoder gives a frame from before the first picture, and a newer one from before it later. */
    @Test
    fun soundFromBeforeTheClipThatComesLateDoesNotPileUpAtItsStart() {
        val frames = SoundFrames()
        frames.add(frame(100))
        assertEquals(emptyList<Long>(), frames.upTo(130))
        frames.add(frame(121))
        assertEquals(emptyList<Long>(), frames.upTo(147))
        frames.add(frame(142))
        assertEquals(listOf(130L), frames.upTo(164))
        frames.add(frame(163))
        assertEquals(listOf(142L), frames.upTo(180))
        assertEquals(listOf(163L), frames.end(180))
    }

    @Test
    fun theFilesTimesOnlyGoUp() {
        val frames = SoundFrames()
        for (us in listOf(1000L, 3000L, 3000L, 2500L, 4000L)) frames.add(frame(us))
        assertEquals(listOf(1000L), frames.upTo(1000))
        assertEquals(listOf(3000L, 3001L, 3002L), frames.upTo(4000))
        assertEquals(listOf(4000L), frames.end(4000))
    }
}
