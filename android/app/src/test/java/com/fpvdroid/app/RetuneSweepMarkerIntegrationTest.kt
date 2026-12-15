package com.fpvdroid.app

import android.widget.TextView
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/** End-to-end coverage for the transient spectrum marker during the real retune state machine. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], qualifiers = AppHarness.PHONE, shadows = [RecordingUsbManager::class])
class RetuneSweepMarkerIntegrationTest : AppHarness() {
    private val graph: SpectrumView get() = views(menu).filterIsInstance<SpectrumView>().single()

    private fun startRetuneScenario(usable: Boolean = true) {
        saveChannel(5760, 'F')
        plug(adapter(), broadcast = false)
        launch()
        advance(300)
        fake.carriers += Carrier(5769.2, 12.0, 31f)
        showTab("Spectrum")
        advance(300)
        val r4 = views(menu).filterIsInstance<FoundChip>()
            .first { it.contentDescription?.toString() == "R4" }
        click(r4)
        fake.locked = usable
        fake.staticNoise = 0.12
        click(pill("Retune"))
        assertEquals(5768.2, graph.sweepPositionMhz!!, 0.000001)
    }

    private fun bestPictureShown() = views(menu).any {
        it is TextView && it.isShown && it.text.toString().contains("Best picture:")
    }

    private fun statusShown(text: String) = views(menu).any {
        it is TextView && it.isShown && it.text.toString().contains(text)
    }

    @Test
    fun markerTracksEachRealCandidateAndReturnsToBestCandidate() {
        startRetuneScenario()
        val visited = mutableListOf<Double>()
        var attempts = 0
        while (!bestPictureShown() && attempts++ < 80) {
            advance(250)
            val marker = graph.sweepPositionMhz
            if (marker != null) {
                val tuned = fake.watchHz / 1e6
                assertEquals("marker must match the candidate actually being evaluated", tuned, marker, 0.000001)
                if (visited.lastOrNull() != marker) visited += marker
            }
        }

        assertTrue("the real sweep must expose multiple candidate transitions: $visited", visited.size >= 4)
        val finalBestIndex = visited.indexOfLast { it == visited.first() }
        assertTrue("the best candidate is reacquired after the upward sweep: $visited", finalBestIndex > 0)
        val sweepCandidates = visited.take(finalBestIndex)
        assertTrue("candidate scan progresses upward: $visited",
            sweepCandidates.zipWithNext().all { (a, b) -> b > a })
        assertTrue("final best-candidate reacquisition moves back down the sweep: $visited",
            visited.zipWithNext().any { (a, b) -> b < a })
        assertTrue("retune reaches a terminal result", bestPictureShown())
        assertNull("transient marker is cleared after successful completion", graph.sweepPositionMhz)
    }

    @Test
    fun markerIsClearedWhenNoCandidateHasUsableVideo() {
        startRetuneScenario(usable = false)
        advanceUntil("no usable video restoration", 20_000) {
            statusShown("No usable video; restored")
        }
        assertNull("no-video restore clears transient marker", graph.sweepPositionMhz)
        assertEquals(5769.2, savedSettings().exactFrequencyMhz, 0.000001)
    }

    @Test
    fun markerIsClearedWhenFinalBestCandidateCannotReacquire() {
        startRetuneScenario()
        fake.watchLockOverride = { hz, count ->
            !(kotlin.math.abs(hz - 5768.2e6) < 1.0 && count >= 2)
        }
        advanceUntil("failed final reacquisition restoration", 30_000) {
            statusShown("Best candidate did not reacquire; restored")
        }
        assertNull("failed final reacquisition clears transient marker", graph.sweepPositionMhz)
        assertEquals(5769.2, savedSettings().exactFrequencyMhz, 0.000001)
    }
}
