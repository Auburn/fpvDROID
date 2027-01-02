package com.fpvdroid.app

import android.graphics.Color
import com.fpvdroid.app.FakeEngine.Pilot
import com.fpvdroid.app.UsbLink.State
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotSame
import org.junit.Assert.assertNull
import org.junit.Assert.assertSame
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import org.robolectric.annotation.GraphicsMode

/**
 * What a scan finds, against the fake native side: found signals that are only what the scan lists now, their pictures on
 * the channels' tiles, the scan that is owed after one was cut short, and a transmitter off the channel grid.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], qualifiers = AppHarness.PHONE, shadows = [RecordingUsbManager::class])
class ScanResultScenariosTest : MenuScenarioSteps() {
    private fun picker(label: Int) = views(menu).filterIsInstance<Segmented>().first { it.isShown && it.label == str(label) }
    private fun chip(says: String) = views(menu).filterIsInstance<FoundChip>().first { it.contentDescription == says }

    /** A first run, scanning. */
    private fun scanning() {
        plug(adapter(), broadcast = false)
        launch()
        assertEquals(listOf(call("scan", 0.0)), fake.calls("scan"))
        advance(300)
    }

    /** A picture all of one grey (a PC's bitmaps have red and blue the other way round than Android's), 4:3 or [rows] high. */
    private fun grey(level: Int, rows: Int = 180) = ByteArray(ScanStills.WIDTH * rows * 4) { if (it % 4 == 3) -1 else level.toByte() }

    // ------------------------------------------------------------------------------------------ what is found
    @Test
    fun whatAScanFoundStaysAfterItAndIsGoneWithTheNext() {
        scanning()
        fake.scanFinds(Pilot(5769.2, "R4", 31.0), Pilot(5760.4, "F2", 12.0))
        advance(300)
        assertEquals(listOf("R4", "F2"), chips())
        assertTrue("bars on R4", tile("R4").bars > 0)
        click(pill(R.string.scan_stop))
        advance(10_000)
        assertEquals("idle", fake.mode)
        assertEquals("what it found, after Stop", listOf("R4", "F2"), chips())
        // while that stands, the channel is tuned where its transmitter was measured, and tuned there again for a setting
        layOut()
        fake.clearCalls()
        click(tile("R4"))
        showTab(R.string.tab_signal)
        pickRate(SampleRate.R20)
        assertEquals(listOf(call("watch", 5769.2e6, true), call("watch", 5769.2e6, false)), fake.calls("watch"))
        showTab(R.string.tab_channel)
        assertEquals(listOf("R4", "F2"), chips())

        advance(10_000)   // the pilots age: the radio last saw them 20 s ago
        click(pill(R.string.scan))
        advance(300)
        assertEquals("no chips from the scan before", emptyList<String>(), chips())
        assertEquals("no bars on R4", 0, tile("R4").bars)
        fake.scanFinds()
        advance(300)
        fake.clearCalls()
        layOut()
        click(tile("R4"))
        assertEquals("the nominal frequency, not the old transmitter's", listOf(call("watch", 5769e6, true)), fake.calls("watch"))
    }

    /** The radio lists a strong transmitter's copy until it comes to the transmitter, and then takes it back (pilots.h). */
    @Test
    fun whatTheRadioTakesBackIsGone() {
        scanning()
        fake.stills[1] = grey(90)
        repeat(3) {
            fake.scanFinds(Pilot(5757.0, "F2", 18.0, still = 1))
            advance(300)
            assertEquals(listOf("F2"), chips())
            fake.scanFinds(Pilot(5769.0, "R4", 31.0, still = 1))
            advance(300)
            assertEquals(listOf("R4"), chips())
        }
        pick(picker(R.string.picker_band), Channels.indexOf('F'), Channels.bands.size)
        assertNull(tile("F2").still)
        assertEquals(0, tile("F2").bars)
    }

    /** A scan measures its finds again and again. A chip that says the same as before is the same one: a finger may be on it. */
    @Test
    fun aChipStaysWhileItSaysTheSame() {
        scanning()
        fake.scanFinds(Pilot(5769.2, "R4", 31.0), Pilot(5843.0, "R6", 22.0))
        advance(300)
        val r4 = chip("R4")
        fake.scanFinds(Pilot(5769.4, "R4", 29.5, still = 1), Pilot(5843.1, "R6", 21.0))
        advance(300)
        assertSame(r4, chip("R4"))
        fake.scanFinds(Pilot(5769.4, "R4", 12.0), Pilot(5843.1, "R6", 21.0))
        advance(300)
        assertNotSame("other bars, and another place", r4, chip("R4"))
        assertEquals(listOf("R6", "R4"), chips())
    }

    // ------------------------------------------------------------------------------------------ the pictures
    @Test @GraphicsMode(GraphicsMode.Mode.NATIVE)   // (bitmaps that hold their pixels as Android's do)
    fun aTileShowsThePictureOfWhatIsOnItsChannel() {
        scanning()
        fake.stills[7] = grey(120)
        fake.scanFinds(Pilot(5769.2, "R4", 31.0, still = 7), Pilot(5843.0, "R6", 22.0))
        advance(1000)
        val first = checkNotNull(tile("R4").still)
        assertEquals(240 to 180, first.width to first.height)
        assertEquals(Color.rgb(120, 120, 120), first.getPixel(100, 100))
        assertNull("none yet", tile("R6").still)
        assertEquals("read once", 1, fake.count("still"))
        // its next one, in HDZero's other shape or not, takes its place; the watch keeps it
        fake.stills[8] = grey(200, rows = 135)
        fake.scanFinds(Pilot(5769.2, "R4", 31.0, still = 8))
        advance(300)
        assertEquals(135, tile("R4").still?.height)
        click(tile("R4"))
        advance(1000)
        assertEquals("watch", fake.mode)
        assertEquals(135, tile("R4").still?.height)
        assertEquals(2, fake.count("still"))
        // gone by the time it is asked for: no picture, and it is asked for again
        click(pill(R.string.scan))
        fake.scanFinds(Pilot(5769.2, "R4", 31.0, still = 9))
        advance(300)
        assertNull(tile("R4").still)
        fake.stills[9] = grey(50)
        advance(300)
        assertEquals(180, tile("R4").still?.height)
    }

    /** HDZero on R5 is no picture that the analog tile R5 would tune to, though the channel is taken all the same. */
    @Test
    fun aTileShowsNoPictureOfTheOtherSystem() {
        scanning()
        fake.stills[3] = grey(90)
        fake.scanFinds(Pilot(5806.0, "R5", 31.0, "HDZero", hdz = true, still = 3))
        advance(300)
        assertNull(tile("R5").still)
        assertTrue(tile("R5").bars > 0)
        pick(picker(R.string.picker_system), 1, 2)
        assertEquals(180, tile("R5").still?.height)
        assertEquals("scan", fake.mode)
    }

    // ------------------------------------------------------------------------------------------ a scan cut short
    @Test
    fun scanCutShortByALongAbsenceRunsWhenTheRadioIsBackAndNotAgainAfterAShortTrip() {
        running()
        click(pill(R.string.scan))
        assertEquals(listOf(call("scan", f2)), fake.calls("scan"))
        advance(300)
        controller.pause().stop()
        settle()
        advance(MainActivity.BACKGROUND_CLOSE_MS + 1000)
        assertEquals("the adapter was let go", 1, fake.count("close"))

        fake.clearCalls()
        controller.restart().resume()
        waitUntil("the radio up again") { link.state == State.RUNNING }
        settle()
        assertEquals("the owed scan runs", listOf(call("scan", f2)), fake.calls("scan"))
        advance(300)
        click(pill(R.string.scan_stop))

        fake.clearCalls()
        controller.pause().stop()
        settle()
        advance(2000)
        controller.restart().resume()
        settle()
        advance(500)
        assertEquals("no scan is owed any more", 0, fake.count("scan"))
        assertEquals(listOf(call("watch", f2, true)), fake.calls("watch"))
    }

    /** The app closed in the middle of a scan: the channel chosen before it is the one it comes back to. */
    @Test
    fun aScanLeavesTheSavedChannelAlone() {
        running()
        click(pill(R.string.scan))
        advance(300)
        controller.pause().stop().destroy()
        settle()
        assertEquals(5760, savedSettings().channelMhz)
    }

    // ------------------------------------------------------------------------------------------ off-grid transmitter
    @Test
    fun offGridTransmitterIsSavedShownAndTunedByItsOwnFrequency() {
        scanning()
        fake.scanFinds(Pilot(5653.0, "R1", 30.0))   // 5 MHz below R1 (5658): on no channel
        advance(300)
        click(chip("5653"))
        assertEquals(5653, savedSettings().channelMhz)
        assertFalse("R1 is not chosen", tile("R1").chosen)
        assertTrue("no tile is chosen", views(menu).filterIsInstance<ChannelTile>().none { it.chosen })
        assertEquals(listOf("5653"), chips())

        controller.pause().stop().destroy()
        settle()
        fake.clearCalls()
        launch()
        assertEquals(State.RUNNING, link.state)
        assertEquals(listOf(call("watch", 5653e6, true)), fake.calls("watch"))
        assertEquals(0, fake.count("scan"))
    }
}
