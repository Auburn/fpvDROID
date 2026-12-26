package com.fpvdroid.app

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import kotlin.math.PI
import kotlin.math.abs
import kotlin.math.sin

class AudioGapFillerTest {
    @Test fun fillsNearSilentGapFromRecentAudio() {
        val filler = AudioGapFiller(sampleRate = 1_000, historyMs = 100, maxGapMs = 1_000)
        filler.process(FloatArray(100) { if (it % 2 == 0) 0.2f else -0.2f }, 100, enabled = true)

        val gap = FloatArray(100)
        filler.process(gap, gap.size, enabled = true)

        assertTrue(gap.any { abs(it) > 0.01f })
    }

    @Test fun loopHasNoLargeStepAtRepeatedSeamsForSineWave() {
        val rate = 48_000
        val filler = AudioGapFiller(sampleRate = rate, historyMs = 120, maxGapMs = 1_000)
        val history = FloatArray(rate * 120 / 1_000) {
            (0.2 * sin(2.0 * PI * 437.0 * it / rate)).toFloat()
        }
        filler.process(history, history.size, enabled = true)

        val period = history.size - rate / 100
        val gap = FloatArray(period * 2 + 2)
        filler.process(gap, gap.size, enabled = true)

        assertTrue("first loop seam: ${abs(gap[period] - gap[period - 1])}",
            abs(gap[period] - gap[period - 1]) < 0.02f)
        val second = period * 2
        assertTrue("second loop seam: ${abs(gap[second] - gap[second - 1])}",
            abs(gap[second] - gap[second - 1]) < 0.02f)
    }

    @Test fun crossfadesToRealAudioAsSoonAsItReturns() {
        val filler = AudioGapFiller(sampleRate = 1_000, historyMs = 100, maxGapMs = 1_000)
        filler.process(FloatArray(100) { 0.2f }, 100, enabled = true)
        val gap = FloatArray(100)
        filler.process(gap, gap.size, enabled = true)
        val lastSynthetic = gap.last()

        val resumed = FloatArray(100) { 0.15f }
        filler.process(resumed, resumed.size, enabled = true)
        assertEquals(lastSynthetic, resumed[0], 0.0001f)
        assertEquals(0.15f, resumed[9], 0.0001f)
        assertEquals(0.15f, resumed[10], 0.0001f)

        val nextGap = FloatArray(100)
        filler.process(nextGap, nextGap.size, enabled = true)
        assertTrue(nextGap.any { abs(it) > 0.01f })
    }

    @Test fun trimsDecoderCarrierLossFadeBeforeBuildingTheLoop() {
        val filler = AudioGapFiller(sampleRate = 1_000, historyMs = 30, maxGapMs = 1_000)
        filler.process(FloatArray(30) { 0.2f }, 30, enabled = true)

        // AudioDemod's 10 ms gain ramp at carrier loss must not be replayed as part of the loop.
        val fadedTail = FloatArray(10) { 0.2f * (1f - (it + 1) / 10f) }
        filler.process(fadedTail, fadedTail.size, enabled = true)

        val gap = FloatArray(50)
        filler.process(gap, gap.size, enabled = true)
        assertTrue("the loop after its 10 ms fade-in should contain only steady history",
            gap.drop(10).all { abs(it - 0.2f) < 0.01f })
    }

    @Test fun trimsHistoryOnlyOnceWhileWaitingForEnoughAudio() {
        val filler = AudioGapFiller(sampleRate = 1_000, historyMs = 30, maxGapMs = 1_000)
        filler.process(FloatArray(25) { 0.2f }, 25, enabled = true)

        // The first gap leaves only 15 ms, below the 20 ms minimum; another silent block must not trim again.
        filler.process(FloatArray(100), 100, enabled = true)
        filler.process(FloatArray(100), 100, enabled = true)
        filler.process(FloatArray(20) { 0.2f }, 20, enabled = true)

        val nextGap = FloatArray(100)
        filler.process(nextGap, nextGap.size, enabled = true)
        assertTrue("the 20 ms history available after recovery is sufficient to fill",
            nextGap.drop(10).any { abs(it) > 0.01f })
    }

    @Test fun doesNotRetainMutedTailFromBlockThatStraddlesDropout() {
        val rate = 48_000
        val filler = AudioGapFiller(sampleRate = rate, historyMs = 30, maxGapMs = 1_000)
        filler.process(FloatArray(1_440) { 0.2f }, 1_440, enabled = true)
        val straddling = FloatArray(480) { if (it < 240) 0.2f else 0f }
        filler.process(straddling, straddling.size, enabled = true)

        val period = 1_440 - rate / 100
        val gap = FloatArray(period + rate / 200 + 1)
        filler.process(gap, gap.size, enabled = true)
        assertTrue("muted tail must not enter the loop; sample at seam=${gap[period + 240]}",
            gap[period + 240] > 0.15f)
    }

    @Test fun doesNotFillWhenDisabled() {
        val filler = AudioGapFiller(sampleRate = 1_000, historyMs = 100, maxGapMs = 1_000)
        filler.process(FloatArray(100) { 0.2f }, 100, enabled = true)
        val gap = FloatArray(100)
        filler.process(gap, gap.size, enabled = false)
        assertTrue(gap.all { it == 0f })
    }

    @Test fun passesStaticNoiseInsteadOfLoopingIt() {
        val filler = AudioGapFiller(sampleRate = 1_000, historyMs = 100, maxGapMs = 1_000)
        filler.process(FloatArray(100) { if (it % 2 == 0) 0.03f else -0.03f }, 100, enabled = true)
        val next = FloatArray(100) { if (it % 2 == 0) 0.02f else -0.02f }
        filler.process(next, next.size, enabled = true)
        assertEquals(0.02f, next[0], 0.0001f)
        assertEquals(-0.02f, next[1], 0.0001f)
    }

    @Test fun stopsFillingAfterOneSecondWithoutCounterOverflow() {
        val filler = AudioGapFiller(sampleRate = 1_000, historyMs = 100, maxGapMs = 100)
        filler.process(FloatArray(100) { 0.2f }, 100, enabled = true)
        val longGap = FloatArray(20_000)
        filler.process(longGap, longGap.size, enabled = true)
        assertTrue(longGap.drop(100).all { it == 0f })
        val furtherGap = FloatArray(20_000)
        filler.process(furtherGap, furtherGap.size, enabled = true)
        assertTrue(furtherGap.all { it == 0f })
    }

    @Test fun resetDropsHistoryFromPreviousChannel() {
        val filler = AudioGapFiller(sampleRate = 1_000, historyMs = 100, maxGapMs = 1_000)
        filler.process(FloatArray(100) { 0.2f }, 100, enabled = true)
        filler.reset()
        val gap = FloatArray(100)
        filler.process(gap, gap.size, enabled = true)
        assertTrue(gap.all { it == 0f })
    }

    @Test fun waitsUntilEnoughRealAudioHasBeenSeen() {
        val filler = AudioGapFiller(sampleRate = 1_000, historyMs = 100, maxGapMs = 1_000)
        filler.process(FloatArray(10) { 0.2f }, 10, enabled = true)
        val gap = FloatArray(20)
        filler.process(gap, gap.size, enabled = true)
        assertTrue(gap.all { it == 0f })
    }
}
