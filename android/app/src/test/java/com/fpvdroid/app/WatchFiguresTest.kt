package com.fpvdroid.app

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/**
 * The info section's figures, one status poll at a time (InfoLineScenariosTest has them in the app). Robolectric only
 * for org.json, which RadioStatus reads with.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35])
class WatchFiguresTest {
    private val window = WatchFigures.WINDOW_MS

    // ------------------------------------------------------------------------------------------ a share of the last window
    @Test
    fun aShareIsOfWhatTheWindowAdded() {
        val s = RecentShare(window)
        assertNull("the first count has nothing to be measured from", s.update(1000, 0, 0))
        assertEquals(1.0, s.update(2000, 0, 250)!!, 1e-12)
        assertEquals("1800 of 2000", 0.9, s.update(2800, 200, 500)!!, 1e-12)
        assertNull("nothing came, nothing was lost", RecentShare(window).run { update(5, 5, 0); update(5, 5, 250) })
    }

    @Test
    fun whatIsOlderThanTheWindowNoLongerCounts() {
        val s = RecentShare(window)
        s.update(0, 0, 0)
        assertEquals(0.5, s.update(100, 100, 250)!!, 1e-12)   // a bad quarter of a second
        var t = 250L
        var good = 100L
        // ... stays in the share, ever smaller, for as long as the window reaches back to it
        while (t < window) {
            t += 250
            good += 100
            assertEquals("at $t ms: still counted", good / (good + 100.0), s.update(good, 100, t)!!, 1e-12)
        }
        // measured from the count after it: clean
        assertEquals(1.0, s.update(good + 100, 100, t + 250)!!, 1e-12)
    }

    @Test
    fun aCountGoneDownOrNotHeardOfForAWindowStartsOver() {
        val s = RecentShare(window)
        s.update(1000, 50, 0)
        assertEquals(0.5, s.update(1050, 100, 250)!!, 1e-12)
        assertNull("the adapter was opened again: its counts begin at 0", s.update(10, 0, 500))
        assertEquals(1.0, s.update(20, 0, 750)!!, 1e-12)
        assertNull("nobody polled for longer than the window", s.update(5000, 4000, 750 + window + 1))
        assertEquals(1.0, s.update(5010, 4000, 1000 + window + 1)!!, 1e-12)
        s.clear()
        assertNull(s.update(5020, 4000, 1250 + window + 1))
    }

    @Test
    fun aMeanIsOfThePollsOfTheWindow() {
        val m = RecentMean(window)
        assertEquals(1.0, m.update(1.0, 0)!!, 1e-9)
        assertEquals(0.75, m.update(0.5, 250)!!, 1e-9)
        assertEquals("the first two are out", 0.2, m.update(0.2, 250 + window)!!, 1e-9)
        m.clear()
        assertEquals(0.4, m.update(0.4, 300 + window)!!, 1e-9)
    }

    // ------------------------------------------------------------------------------------------ a watch's figures
    private fun analog(banks: Long, lost: Long, lock: Double, locked: Boolean = true, antennas: String = "", more: String = "") =
        RadioStatus.parse("""{"mode":"watch","kind":"analog","watch_hz":5769.2e6,"banks":$banks,"stream_dropped":$lost,
           "snr_db":27,"video":{"locked":$locked,"lock":$lock,"std":"${if (locked) "NTSC" else ""}"}$antennas$more}""")

    /** An HDZero watch's status: [blocks] decoded so far, [bad] of them received corrupt (null: none counted, hiding off). */
    private fun hdzero(blocks: Long, bad: Long?) = RadioStatus.parse(
        """{"mode":"watch","kind":"hdzero","watch_hz":5800e6,"banks":0,"stream_dropped":0,"snr_db":21,
           "video":{"locked":true,"lock":1,"std":"HDZero 720p60"},
           "antennas":{"diversity":"combine","active":0,"snr_a":21,"snr_b":17},
           "hdz":{"mode":"720p60","decoded":true,"frames":10${
            if (bad == null) "" else ",\"blocks\":$blocks,\"bad_blocks\":$bad"}}}""")

    @Test
    fun anAnalogWatchSaysItsLinesLockedAndItsStreamsBlocks() {
        val f = WatchFigures()
        assertEquals(WatchInfo("R4", 5769, format = "NTSC", snrA = 27.0, reception = Reception.Lock(90), load = 0),
            f.update(analog(1000, 0, 0.9), "R4", 5769, null, 0))
        // the stream lost 10 blocks of 1000; of the two polls' lines 80 % were locked
        val next = f.update(analog(1990, 10, 0.7), "R4", 5769, null, 250)
        assertEquals(99, next.usb)
        assertEquals(Reception.Lock(80), next.reception)
        // another channel: what the last one counted is no measure of it
        f.clear()
        val other = f.update(analog(3000, 500, 1.0), "R5", 5806, null, 500)
        assertNull(other.usb)
        assertEquals(Reception.Lock(100), other.reception)
    }

    @Test
    fun noPictureLockedHasNoFormatAndItsLinesAreNotLocked() {
        val info = WatchFigures().update(analog(1000, 0, 0.04, locked = false), null, 5772, null, 0)
        assertNull("on no channel: the frequency chosen alone", info.channel)
        assertEquals(5772, info.mhz)
        assertNull(info.format)
        assertEquals(Reception.Lock(4), info.reception)
    }

    @Test
    fun twoAntennasEachHaveTheirFigureAndBestSaysWhichIsInUse() {
        fun antennas(diversity: String, active: Int) =
            ""","antennas":{"diversity":"$diversity","active":$active,"snr_a":24,"snr_b":19,"snr_c":26}"""
        val best = WatchFigures().update(analog(1, 0, 1.0, antennas = antennas("best", 1)), "R4", 5769, null, 0)
        assertEquals(listOf(24.0, 19.0), listOf(best.snrA, best.snrB))
        assertEquals(1, best.using)
        val combine = WatchFigures().update(analog(1, 0, 1.0, antennas = antennas("combine", 0)), "R4", 5769, null, 0)
        assertEquals(listOf(24.0, 19.0), listOf(combine.snrA, combine.snrB))
        assertNull("both are in use", combine.using)
        // one path (the radio's "off"): the watch's own figure is antenna A's
        val one = WatchFigures().update(analog(1, 0, 1.0, antennas = antennas("off", 0)), "R4", 5769, null, 0)
        assertEquals(listOf(27.0, null), listOf(one.snrA, one.snrB))
        assertNull(one.using)
    }

    private fun corrupt(info: WatchInfo) = (info.reception as Reception.Corrupt?)?.share

    /** An HDZero watch's blocks received corrupt: their share of all the window's. */
    @Test
    fun anHdzeroWatchSaysItsBlocksReceivedCorrupt() {
        val f = WatchFigures()
        val first = f.update(hdzero(21600, 0), "F4", 5800, null, 0)
        assertEquals(listOf("F4", 5800, "HDZero 720p60"), listOf(first.channel, first.mhz, first.format))
        assertNull("none counted yet, and no lines on HDZero", first.reception)
        // 15 frames more, 540 of their blocks corrupt: 1 in 600
        assertEquals(540.0 / (15 * 21600), corrupt(f.update(hdzero(16 * 21600L, 540), "F4", 5800, null, 250))!!, 1e-12)
        // a new watch counts from 0 again
        assertNull(corrupt(f.update(hdzero(21600, 0), "F4", 5800, null, 500)))
        assertEquals(0.0, corrupt(f.update(hdzero(2 * 21600L, 0), "F4", 5800, null, 750))!!, 0.0)
        // no picture lately (nothing decoded in the window), or hiding off (nothing judged): none
        assertNull(corrupt(f.update(hdzero(2 * 21600L, 0), "F4", 5800, null, 3000)))
        assertNull(WatchFigures().run { update(hdzero(0, null), "F4", 5800, null, 0); update(hdzero(0, null), "F4", 5800, null, 250) }.reception)
    }

    /** Where the radio measures the VTX, against the channel's own frequency: a mean of the window, none once it is out. */
    @Test
    fun theVtxsOffsetIsWhereTheRadioMeasuresItLessTheChannel() {
        val f = WatchFigures()
        fun at(mhz: Double?, t: Long) =
            f.update(analog(1, 0, 1.0, more = mhz?.let { ",\"carrier_mhz\":$it" } ?: ""), "R4", 5769, null, t).offsetMhz
        assertNull("not measured", at(null, 0))
        assertEquals(1.4, at(5770.4, 250)!!, 1e-9)
        assertEquals("a mean of the window", 1.2, at(5770.0, 500)!!, 1e-9)
        assertEquals("a poll with no measure leaves it", 1.2, at(null, 750)!!, 1e-9)
        assertEquals(-0.5, at(5768.5, 2700)!!, 1e-9)
        assertNull("none measured in the window", at(null, 4800))
        // an HDZero VTX's, by its carrier loop, the same way
        assertEquals(0.12, f.update(RadioStatus.parse("""{"mode":"watch","kind":"hdzero","carrier_mhz":5800.12}"""), "F4",
            5800, null, 6000).offsetMhz!!, 1e-9)
    }

    @Test
    fun theRateIsSaidWhateverItIsAndTheGainOnlyWhenAutomatic() {
        val f = WatchFigures()
        val plain = f.update(analog(1, 0, 1.0, more = ""","watch_msps":40,"gain_db":30,"dsp_load":0.46"""), "R4", 5769, null, 0)
        assertEquals(listOf(40, false, null, 46), listOf(plain.rateMsps, plain.fellBack, plain.gainDb, plain.load))
        val fell = f.update(analog(1, 0, 1.0, more = ""","watch_msps":20,"fallback":true,"gain_auto":true,"gain_db":29.6,
            "dsp_load":0.2,"decode_load":0.91"""), "R4", 5769, PhoneReading(54, 36.2), 250)
        assertEquals(listOf(20, true, 30, 91), listOf(fell.rateMsps, fell.fellBack, fell.gainDb, fell.load))
        assertEquals("the phone as read", PhoneReading(54, 36.2), fell.phone)
    }

    // ------------------------------------------------------------------------------------------ amber and red
    @Test
    fun eachFigureTurnsAmberThenRedWhereItShould() {
        assertEquals(listOf(Level.OK, Level.LOW, Level.LOW, Level.BAD), listOf(90, 89, 50, 49).map(Levels::lock))
        assertEquals(listOf(Level.OK, Level.LOW, Level.LOW, Level.BAD), listOf(0.009, 0.01, 0.099, 0.1).map(Levels::corrupt))
        assertEquals("the info section's percentage", listOf("0", "<1", "<1", "1", "10", "15"),
            listOf(0.0, 0.0004, 0.0049, 0.005, 0.0996, 0.15).map(InfoLine::percent))
        assertEquals(listOf(Level.OK, Level.LOW, Level.LOW, Level.BAD), listOf(100, 98, 95, 94).map(Levels::usb))
        assertEquals(listOf(Level.OK, Level.LOW, Level.BAD), listOf(84, 85, 95).map(Levels::load))
        assertEquals(listOf(Level.OK, Level.LOW, Level.LOW), listOf(1.9, 2.0, -2.4).map(Levels::offset))
        assertEquals(listOf(Level.OK, Level.LOW, Level.BAD), listOf(21, 20, 10).map(Levels::battery))
        fun heat(c: Double, status: Int = android.os.PowerManager.THERMAL_STATUS_NONE) = Levels.heat(PhoneReading(50, c, status))
        assertEquals(listOf(Level.OK, Level.LOW, Level.LOW, Level.BAD), listOf(heat(37.9), heat(38.0),
            heat(30.0, android.os.PowerManager.THERMAL_STATUS_LIGHT), heat(30.0, android.os.PowerManager.THERMAL_STATUS_SEVERE)))
        assertEquals("the info section's signed offset", listOf("+1.3", "\u22120.4", "\u00B10.0", "\u00B10.0"),
            listOf(1.26, -0.42, 0.04, -0.04).map(InfoLine::signed))
    }
}
