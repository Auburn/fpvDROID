package com.fpvdroid.app

import com.fpvdroid.app.FakeEngine.Pilot
import com.fpvdroid.app.UsbLink.State
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/**
 * What a scan leaves, against the fake native side: found signals that are only what the last scan saw, the scan
 * that is owed after one was cut short, and a transmitter off the channel grid.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], qualifiers = AppHarness.PHONE, shadows = [RecordingUsbManager::class])
class ScanResultScenariosTest : MenuScenarioSteps() {
    @Test
    fun scanSnapshotIsFetchedLazilyOnChannelTabAndBoundToItsTile() {
        fake.snapshotBytes = ByteArray(240 * 180 * 4).also { pixels ->
            for (i in 3 until pixels.size step 4) pixels[i] = 0xff.toByte()
        }
        plug(adapter(), broadcast = false)
        launch()
        showTab(R.string.tab_spectrum)
        advance(300)
        assertEquals("do not fetch tile images while another tab is visible", 0, fake.count("snapshot"))

        // Return to Channel before the scan result arrives; the snapshot request is lazy and tab-scoped.
        showTab(R.string.tab_channel)
        fake.finishScan(listOf(Pilot(5769.0, "R4", 31.0, picId = 42L)))
        advance(300)
        waitUntil("the scan snapshot is loaded") { tile("R4").snapshot != null }
        assertEquals(listOf(call("snapshot", 42L)), fake.calls("snapshot"))
        assertTrue("the matching channel tile owns the loaded snapshot", tile("R4").snapshot != null)

        // Two misses followed by a sighting reset the miss count for this channel.
        repeat(2) {
            fake.finishScan(emptyList())
            advance(300)
            assertTrue("keep the still through two missed sweeps", tile("R4").snapshot != null)
        }
        fake.finishScan(listOf(Pilot(5769.1, "R4", 29.0, picId = 43L)))
        advance(300)
        assertTrue("a new sighting refreshes the still", tile("R4").snapshot != null)
        repeat(2) {
            fake.finishScan(emptyList())
            advance(300)
            assertTrue("keep the refreshed still through two misses", tile("R4").snapshot != null)
        }
        // After the third complete miss, both the stale result and its still must disappear.
        fake.finishScan(emptyList())
        advance(300)
        assertTrue("expire the still after three missed sweeps", tile("R4").snapshot == null)
        assertFalse("expire the stale detection chip too", "R4" in chips())
    }

    @Test
    fun delayedSnapshotCannotRestoreStillAfterItsChannelExpires() {
        fake.snapshotBytes = ByteArray(240 * 180 * 4).also { pixels ->
            for (i in 3 until pixels.size step 4) pixels[i] = 0xff.toByte()
        }
        fake.holdSnapshot()
        plug(adapter(), broadcast = false)
        launch()
        fake.finishScan(listOf(Pilot(5769.0, "R4", 31.0, picId = 52L)))
        advance(300)
        waitUntil("snapshot fetch is in flight") { fake.count("snapshot") == 1 }
        repeat(3) {
            fake.finishScan(emptyList())
            advance(300)
        }
        assertTrue("the expired tile is empty before the fetch completes", tile("R4").snapshot == null)
        fake.releaseSnapshot()
        waitUntil("the delayed native snapshot returns") { fake.snapshotsReturned == 1 }
        advance(300)
        assertTrue("a late snapshot cannot resurrect an expired tile", tile("R4").snapshot == null)
        assertFalse("the expired detection is gone", "R4" in chips())
    }

    @Test
    fun usbStreamTestTakingOverScanDoesNotCountAsACompletedSweep() {
        fake.snapshotBytes = ByteArray(240 * 180 * 4).also { pixels ->
            for (i in 3 until pixels.size step 4) pixels[i] = 0xff.toByte()
        }
        plug(adapter(), broadcast = false)
        launch()
        fake.finishScan(listOf(Pilot(5769.0, "R4", 31.0, picId = 57L)))
        advance(300)
        waitUntil("the scan still is loaded") { tile("R4").snapshot != null }
        showTab(R.string.tab_channel)

        click(pill(R.string.scan))
        assertTrue("manual scan started", fake.mode == "scan")
        activity.onUsbCheck()
        assertTrue("USB stream test takes over the radio", fake.mode == "test")
        fake.finishStreamTest(40.0, seconds = 1.0)
        advance(300)
        assertTrue("a stream-test takeover is not a missed sweep", tile("R4").snapshot != null)
    }

    @Test
    fun interruptedScanDoesNotCountAsAMissedSweep() {
        fake.snapshotBytes = ByteArray(240 * 180 * 4).also { pixels ->
            for (i in 3 until pixels.size step 4) pixels[i] = 0xff.toByte()
        }
        plug(adapter(), broadcast = false)
        launch()
        fake.finishScan(listOf(Pilot(5769.0, "R4", 31.0, picId = 61L)))
        advance(300)
        waitUntil("the scan still is loaded") { tile("R4").snapshot != null }
        showTab(R.string.tab_channel)

        click(pill(R.string.scan))
        assertTrue("manual scan started", fake.mode == "scan")
        controller.pause().stop()
        settle()
        controller.restart().resume()
        waitUntil("the radio resumes") { link.state == State.RUNNING }
        settle()
        fake.finishScan(emptyList())
        advance(300)
        assertTrue("an interrupted pass is not a missed sweep", tile("R4").snapshot != null)
    }

    // ------------------------------------------------------------------------------------------ stale scan results
    @Test
    fun discoveryKeepsResultsUntilSelectionAndManualScanCanReplaceThem() {
        plug(adapter(), broadcast = false)
        launch()
        assertEquals(listOf(call("scan", 0.0)), fake.calls("scan"))
        advance(300)
        fake.finishScan(listOf(Pilot(5769.2, "R4", 31.0), Pilot(5760.4, "F2", 12.0)))
        advance(300)
        assertEquals("automatic discovery does not choose a channel", 0, savedSettings().channelMhz)
        assertEquals(setOf("R4", "F2"), chips().toSet())
        assertTrue("bars on R4", tile("R4").bars > 0)
        // A result chip explicitly selects the measured transmitter frequency.
        val chip = views(menu).filterIsInstance<FoundChip>().first { it.contentDescription == "R4" }
        fake.clearCalls()
        click(chip)
        assertEquals(5769, savedSettings().channelMhz)
        assertEquals(listOf(call("watch", 5769.2e6, true)), fake.calls("watch"))

        // Manual Scan clears that selection; an empty pass leaves the picker scanning with no stale chips.
        fake.clearCalls()
        click(pill(R.string.scan))
        assertEquals(0, savedSettings().channelMhz)
        assertEquals(listOf(call("scan", 0.0)), fake.calls("scan"))
        fake.finishScan(emptyList())
        advance(300)
        assertTrue("manual scan continues", fake.mode == "scan")
        assertEquals(emptyList<String>(), chips())
        assertEquals("no bars on R4", 0, tile("R4").bars)

        fake.clearCalls()
        layOut()
        click(tile("R4"))
        assertEquals("the nominal frequency after an empty scan", listOf(call("watch", 5769e6, true)), fake.calls("watch"))
    }

    // ------------------------------------------------------------------------------------------ a scan cut short
    @Test
    fun manualScanResumesAfterBackgroundAndStopsOnlyAfterAChannelIsSelected() {
        running()
        click(pill(R.string.scan))
        assertEquals(listOf(call("scan", 0.0)), fake.calls("scan"))
        advance(300)
        controller.pause().stop()
        settle()
        advance(MainActivity.BACKGROUND_CLOSE_MS + 1000)
        assertEquals("the adapter was let go", 1, fake.count("close"))

        fake.clearCalls()
        controller.restart().resume()
        waitUntil("the radio up again") { link.state == State.RUNNING }
        settle()
        assertEquals("the owed scan runs", listOf(call("scan", 0.0)), fake.calls("scan"))
        advance(300)
        fake.finishScan(emptyList())
        advance(300)
        assertTrue("manual discovery keeps scanning", fake.mode == "scan")

        // Selecting a channel ends the manual scan and clears the owed work.
        click(tile("F2"))
        fake.clearCalls()
        controller.pause().stop()
        settle()
        advance(2000)
        controller.restart().resume()
        settle()
        advance(500)
        assertEquals("no scan is owed after selection", 0, fake.count("scan"))
        assertEquals(listOf(call("watch", f2, true)), fake.calls("watch"))
    }

    // ------------------------------------------------------------------------------------------ off-grid transmitter
    @Test
    fun offGridTransmitterCanBeSelectedByItsOwnFrequency() {
        plug(adapter(), broadcast = false)
        launch()
        advance(300)
        fake.finishScan(listOf(Pilot(5653.0, "R1", 30.0)))   // 5 MHz below R1 (5658): on no channel
        advance(300)
        assertEquals("automatic discovery does not auto-select", 0, savedSettings().channelMhz)
        assertFalse("R1 is not chosen", tile("R1").chosen)
        assertTrue("no tile is chosen", views(menu).filterIsInstance<ChannelTile>().none { it.chosen })
        assertEquals(listOf("5653"), chips())

        val chip = views(menu).filterIsInstance<FoundChip>().first { it.contentDescription == "5653" }
        click(chip)
        assertEquals(5653, savedSettings().channelMhz)
        controller.pause().stop().destroy()
        settle()
        fake.clearCalls()
        launch()
        assertEquals(State.RUNNING, link.state)
        assertEquals(listOf(call("watch", 5653e6, true)), fake.calls("watch"))
        assertEquals(0, fake.count("scan"))
    }
}
