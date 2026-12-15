package com.fpvdroid.app

import com.fpvdroid.app.FakeEngine.Call
import com.fpvdroid.app.UsbLink.State
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/** The Spectrum tab, against the fake native side: when the radio sweeps, and what the tab shows and tunes. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], qualifiers = AppHarness.PHONE, shadows = [RecordingUsbManager::class])
class SpectrumScenariosTest : AppHarness() {
    private val main = 5635e6 to 5955e6   // the span of every band but L
    private val low = 5340e6 to 5640e6

    private fun running(mhz: Int = 5760, band: Char = 'F') {
        saveChannel(mhz, band)
        plug(adapter(), broadcast = false)
        launch()
        assertEquals(State.RUNNING, link.state)
        advance(300)
        assertEquals("watch", fake.mode)
    }

    private fun call(name: String, vararg args: Any?) = Call(name, args.toList())
    private fun sweep(span: Pair<Double, Double>) = call("sweep", span.first, span.second)

    private val graph: SpectrumView get() = views(menu).filterIsInstance<SpectrumView>().single()

    /** The chips under the graph: what the tab says is on the air (the Wi-Fi networks' say whether in use: [wifiChips]). */
    private fun chips(): List<FoundChip> = views(graph.parent.parent as android.view.View).filterIsInstance<FoundChip>()

    private fun used(): List<String> = chips().filter { it.note == null }.map { it.contentDescription.toString() }

    private fun usedChip(name: String): FoundChip = chips().first { it.note == null && it.contentDescription == name }

    private fun closeTheMenu() {
        click(preview())   // the picture at the rail's foot closes the menu
        advance(300)
    }

    @Suppress("DEPRECATION")
    private fun openTheMenu() {
        activity.onBackPressed()   // from the picture, Back opens the menu
        advance(300)
    }

    // ------------------------------------------------------------------------------------------ when it sweeps
    @Test
    fun openingTheTabSweepsAndLeavingItWatchesTheChannelAgain() {
        running()
        fake.clearCalls()
        showTab("Spectrum")
        assertEquals(listOf(sweep(main)), fake.radioCalls().filter { it.name in setOf("sweep", "watch", "scan", "idle") })
        assertEquals("sweep", fake.mode)
        advance(300)
        assertEquals("Spectrum", headline)
        assertTrue(detail, detail.contains("paused"))
        assertEquals("Sweeping", pill("Sweeping").text.toString())
        assertFalse(pill("Sweeping").isEnabled)

        fake.clearCalls()
        showTab("Channel")
        assertEquals(listOf(call("watch", 5760e6, true)), fake.radioCalls().filter { it.name in setOf("sweep", "watch") })
        assertEquals("watch", fake.mode)
        advance(1000)
        assertEquals(0, fake.count("sweep"))   // and it stays on the channel
    }

    @Test
    fun closingTheMenuEndsTheSweepAndOpeningItAgainDoesNotStartOne() {
        running()
        showTab("Spectrum")
        assertEquals("sweep", fake.mode)
        fake.clearCalls()
        closeTheMenu()
        assertEquals(call("watch", 5760e6, true), fake.last("watch"))
        assertEquals("watch", fake.mode)

        fake.clearCalls()
        openTheMenu()
        assertEquals(Tab.SPECTRUM, menu.tab)   // back where it was
        advance(1000)
        assertEquals(0, fake.count("sweep"))
        assertEquals("watch", fake.mode)
        assertTrue(pill("Sweep").isEnabled)

        click(pill("Sweep"))
        assertEquals(sweep(main), fake.last("sweep"))
        assertEquals("sweep", fake.mode)
    }

    @Test
    fun theLowBandIsSweptOnItsOwn() {
        running()
        showTab("Spectrum")
        assertEquals(sweep(main), fake.last("sweep"))
        val bands = Channels.bands.map { it.first }
        pick(views(menu).filterIsInstance<Segmented>().first { it.isShown && it.label == "Band" }, bands.indexOf('L'), bands.size)
        assertEquals(sweep(low), fake.last("sweep"))
        assertEquals('L', savedSettings().band)
        assertEquals('L', graph.band)
        assertEquals(5340 to 5640, graph.plan.span)
    }

    @Test
    fun aScanUnderWayFinishesBeforeTheSweepStarts() {
        plug(adapter(), broadcast = false)
        launch()   // first run: no channel yet, so it scans
        assertEquals("scan", fake.mode)
        showTab("Spectrum")
        advance(1000)
        assertEquals(0, fake.count("sweep"))
        assertEquals("scan", fake.mode)
        assertFalse(pill("Sweep").isEnabled)

        fake.finishScan(listOf(FakeEngine.Pilot(5769.2, "R4", 31.0)))
        advance(600)
        assertEquals(sweep(main), fake.last("sweep"))
        assertEquals("sweep", fake.mode)
        assertEquals(5769, savedSettings().channelMhz)   // the channel the scan chose is kept for afterwards
    }

    @Test
    fun backFromTheBackgroundTheSweepGoesOn() {
        running()
        showTab("Spectrum")
        controller.pause().stop()
        assertEquals("idle", fake.mode)
        fake.clearCalls()
        controller.start().resume()
        advance(300)
        assertEquals(listOf(sweep(main)), fake.radioCalls().filter { it.name in setOf("sweep", "watch", "scan") })
    }

    // ------------------------------------------------------------------------------------------ what it shows
    @Test
    fun liveRetuneMarkerMovesInEitherDirectionWithoutChangingTheSelectedCentre() {
        running()
        showTab("Spectrum")
        val g = graph
        g.chosenMhz = 5769.2
        g.sweepPositionMhz = 5768.2
        assertEquals(5768.2, g.sweepPositionMhz!!, 0.000001)
        assertEquals(5769.2, g.chosenMhz, 0.000001)

        // The live marker is a presentation of the current candidate, not a monotonic counter:
        // bounded plans or future scan strategies may visit candidates in either direction.
        g.sweepPositionMhz = 5770.2
        assertEquals(5770.2, g.sweepPositionMhz!!, 0.000001)
        g.sweepPositionMhz = 5767.2
        assertEquals(5767.2, g.sweepPositionMhz!!, 0.000001)
        assertEquals(5769.2, g.chosenMhz, 0.000001)
        g.sweepPositionMhz = null
        assertNull(g.sweepPositionMhz)
    }

    @Test
    fun selectingFoundAnalogFrequencyDoesNotTuneUntilRetuneIsPressed() {
        running()
        fake.carriers += Carrier(5769.2, 12.0, 31f)   // R4
        fake.carriers += Carrier(5712.0, 10.0, 12f)   // between channels: by its frequency
        showTab("Spectrum")
        advance(300)
        assertEquals(listOf("5712", "R4"), used())
        assertTrue(graph.spectrum!!.carriers.size == 2)

        fake.clearCalls()
        click(usedChip("R4"))
        assertEquals(0, fake.count("watch"))
        assertEquals("sweep", fake.mode)
        assertEquals(5760, savedSettings().channelMhz) // selection alone does not alter the tuned channel
        assertTrue(graph.chosenMhz > 0.0) // selection updates the spectrum marker; channel snapping is covered by the dedicated chip test

        // The single Retune action starts a bounded one-shot sweep and evaluates decoded video, not RF power.
        fake.locked = true
        fake.staticNoise = 0.12
        click(pill("Retune"))
        assertEquals(call("watch", 5768.2e6, true), fake.last("watch"))
        assertEquals("the live marker follows the first evaluated candidate", 5768.2, graph.sweepPositionMhz!!, 0.000001)
        assertEquals("the selected centre remains independent", 5769.2, graph.chosenMhz, 0.000001)
        advanceUntil("best retune candidate", 20_000) {
            views(menu).any { it is android.widget.TextView && it.isShown &&
                it.text.toString().contains("Best picture:") }
        }
        assertEquals("watch", fake.mode)
        assertEquals(5768.2, savedSettings().exactFrequencyMhz, 0.000001)
        assertNull("transient sweep marker is cleared after completion", graph.sweepPositionMhz)
        assertEquals(5768.2, graph.chosenMhz, 0.000001)
        assertTrue(views(menu).any { it is android.widget.TextView && it.isShown &&
            it.text.toString().contains("Best picture: 5768.20 MHz") })
        assertEquals(listOf("5712", "R4"), used())   // the last spectrum sweep remains visible
    }

    @Test
    fun configuredRetuneRangeIsUsedAroundTheSelectedCentre() {
        running()
        fake.carriers += Carrier(5769.2, 12.0, 31f)
        showTab("Signal")
        val range = control("Spectrum retune range") as Segmented
        click(range) // default ±1 MHz -> ±2 MHz
        assertTrue(range.contentDescription.toString().contains("±2 MHz"))

        showTab("Spectrum")
        advance(300)
        click(usedChip("R4"))
        fake.clearCalls()
        click(pill("Retune"))
        assertEquals(call("watch", 5767.2e6, true), fake.last("watch"))

        showTab("Channel") // interrupt and verify the selected centre is restored
        assertEquals(call("watch", 5769.2e6, true), fake.last("watch"))
    }

    @Test
    fun finalRetuneMustReacquireVideoOrRestoreTheSelectedCentre() {
        running()
        fake.carriers += Carrier(5769.2, 12.0, 31f)
        showTab("Spectrum")
        advance(300)
        click(usedChip("R4"))
        fake.watchLockOverride = { hz, count ->
            !(kotlin.math.abs(hz - 5768.2e6) < 1.0 && count >= 2)
        }
        click(pill("Retune"))
        advanceUntil("failed final reacquisition restores selected centre", 30_000) {
            views(menu).any { it is android.widget.TextView && it.isShown &&
                it.text.toString().contains("Best candidate did not reacquire; restored") }
        }
        assertEquals(call("watch", 5769.2e6, true), fake.last("watch"))
        assertEquals(5769.2, savedSettings().exactFrequencyMhz, 0.000001)
        assertFalse(views(menu).any { it is android.widget.TextView && it.isShown &&
            it.text.toString().contains("Best picture:") })
    }

    @Test
    fun retuneWithNoUsableVideoRestoresTheSelectedCentre() {
        running()
        fake.carriers += Carrier(5769.2, 12.0, 31f)
        showTab("Spectrum")
        advance(300)
        click(usedChip("R4"))
        fake.clearCalls()
        click(pill("Retune"))
        advanceUntil("no usable retune candidate fallback", 20_000) {
            views(menu).any { it is android.widget.TextView && it.isShown &&
                it.text.toString().contains("No usable video; restored") }
        }
        assertEquals(call("watch", 5769.2e6, true), fake.last("watch"))
        assertEquals(5769.2, savedSettings().exactFrequencyMhz, 0.000001)
        assertTrue(views(menu).any { it is android.widget.TextView && it.isShown &&
            it.text.toString().contains("No usable video; restored 5769.20 MHz") })
    }

    @Test
    fun leavingSpectrumCancelsRetuneAndRestoresTheSelectedCentre() {
        running()
        fake.carriers += Carrier(5769.2, 12.0, 31f)
        showTab("Spectrum")
        advance(300)
        click(usedChip("R4"))
        click(pill("Retune"))
        assertEquals(5768.2e6, (fake.last("watch")!!.args[0] as Double), 1.0)

        showTab("Channel")
        assertEquals(call("watch", 5769.2e6, true), fake.last("watch"))
        assertEquals("watch", fake.mode)
        assertNull("interruption clears the transient marker", graph.sweepPositionMhz)
    }

    @Test
    fun aTapOnTheGraphSelectsCarrierOrNearestChannelForRetuneWithoutTuning() {
        running(5658, 'R')
        fake.carriers += Carrier(5806.4, 12.0, 25f)   // R5
        showTab("Spectrum")
        advance(300)
        val g = graph
        assertTrue("the graph is laid out", g.width > 0)
        fun x(mhz: Double) = ((mhz - 5635) / (5955 - 5635) * g.width).toFloat()

        fake.clearCalls()
        tap(g, x(5810.0), g.height * 0.3f)   // near the carrier: select its measured frequency
        assertEquals(0, fake.count("watch"))
        assertEquals(5658, savedSettings().channelMhz)
        assertTrue("Retune is enabled for a graph-selected carrier", pill("Retune").isEnabled)
        assertEquals(5806.0, g.chosenMhz, 0.000001)

        tap(g, x(5885.0), g.height * 0.3f)   // no carrier: select nearest R channel (R7, 5880)
        assertEquals(0, fake.count("watch"))
        assertEquals(5658, savedSettings().channelMhz)
        assertTrue("Retune remains available for a graph-selected channel", pill("Retune").isEnabled)
        assertEquals(5880.0, g.chosenMhz, 0.000001)
    }

    /**
     * Two close carriers can belong to the same channel but have different peak heights. A tap near their shared
     * frequency must use the finger's vertical position too, so the adjacent sharp peak cannot steal the taller one.
     */
    @Test
    fun graphPeakHitTestingUsesBothFrequencyAndHeightForNearbyCarriers() {
        running()
        fake.carriers += Carrier(5806.4, 12.0, 18f)   // lower adjacent peak, R5
        fake.carriers += Carrier(5809.0, 12.0, 31f)   // taller peak, also R5
        showTab("Spectrum")
        advance(300)
        pick(segmented("Tune"), 1, 2)   // preserve the measured carrier frequency for an observable assertion

        val g = graph
        assertTrue("the graph is laid out", g.width > 0)
        // Use the graph's own transforms so the tap stays aligned with the plotted peak if the band span or layout changes.
        val x = g.xOf(5807.5) // slightly closer to the lower peak
        var selected: Spot? = null
        g.onPick = { selected = it }
        g.pick(x, g.yOf(31f)) // visually on the taller peak, not the closer lower one
        assertEquals("tall carrier selected", 5809.0, selected?.mhz ?: -1.0, 0.000001)

        g.pick(x, g.yOf(18f)) // the lower peak remains independently selectable
        assertEquals("lower carrier selected", 5806.4, selected?.mhz ?: -1.0, 0.000001)
    }

    @Test
    fun exactFrequencyModeGraphSelectionMakesRetuneAvailableWithoutChangingTheTune() {
        running()
        fake.carriers += Carrier(5807.4, 12.0, 25f)   // measured off-centre from nominal R5
        showTab("Spectrum")
        advance(300)
        pick(segmented("Tune"), 1, 2)
        fake.clearCalls()

        // The graph marker snaps to R5, while the pending retune target remains the measured carrier.
        val g = graph
        assertTrue("the graph is laid out", g.width > 0)
        val x = ((5807.4 - 5635) / (5955 - 5635) * g.width).toFloat()
        tap(g, x, g.height * 0.3f)
        assertEquals(0, fake.count("watch"))
        assertEquals(5760, savedSettings().channelMhz)
        assertEquals(0.0, savedSettings().exactFrequencyMhz, 0.000001)
        assertTrue(savedSettings().exactFrequencyMode)
        assertEquals(5806.0, g.chosenMhz, 0.000001)
        assertTrue(views(menu).any { it is android.widget.TextView && it.isShown &&
            it.text.toString().contains("Selected 5807.40 MHz") })
        assertTrue("Retune is enabled in exact-frequency mode too", pill("Retune").isEnabled)
    }

    @Test
    fun exactFrequencyCorrectionIsClampedForEachNewPeakAtBothBandEdges() {
        val settings = savedSettings()
        settings.frequencyCorrectionMhz = 5f
        settings.chooseExactFrequency(5998.0, null)
        assertEquals(2f, settings.frequencyCorrectionMhz, 0.0001f)
        assertEquals(6000.0, settings.exactFrequencyMhz + settings.frequencyCorrectionMhz, 0.0001)

        settings.frequencyCorrectionMhz = -5f
        settings.chooseExactFrequency(5302.0, null)
        assertEquals(-2f, settings.frequencyCorrectionMhz, 0.0001f)
        assertEquals(5300.0, settings.exactFrequencyMhz + settings.frequencyCorrectionMhz, 0.0001)

        // An invalid measurement must not replace the last valid target or correction.
        settings.chooseExactFrequency(5299.0, null)
        assertEquals(5302.0, settings.exactFrequencyMhz, 0.0001)
        assertEquals(-2f, settings.frequencyCorrectionMhz, 0.0001f)
    }

    // ------------------------------------------------------------------------------------------ digital systems
    private fun segmented(label: String) = views(menu).filterIsInstance<Segmented>().first { it.isShown && it.label == label }

    private fun pickSystem(system: ChannelSystem) = pick(segmented("Channels"), system.ordinal, ChannelSystem.entries.size)

    @Test
    fun djiChannelsAreMarkedAndNamedButNotTuned() {
        running()
        fake.carriers += Carrier(5735.2, 19.0, 28f)   // DJI V1/V2 CH3
        fake.carriers += Carrier(5789.6, 19.0, 25f)   // DJI O4 CH2
        showTab("Spectrum")
        advance(300)
        assertEquals(listOf("B1", "B4"), used())   // as analog channels first

        pickSystem(ChannelSystem.DJI)
        advance(300)
        assertEquals(ChannelSystem.DJI, savedSettings().spectrumSystem)
        assertEquals("DJI V1/V2", graph.plan.title)
        assertEquals(listOf("CH3", "B4"), used())   // off the V1/V2 channels: named as analog
        assertEquals(sweep(main), fake.last("sweep"))   // the same span: the sweep goes on as it was
        assertEquals(1, fake.count("sweep"))

        pick(segmented("DJI"), Plans.djiModels.indexOf("O4"), Plans.djiModels.size)
        advance(300)
        assertEquals("DJI O4", graph.plan.title)
        assertEquals(listOf("B1", "CH2"), used())

        fake.clearCalls()
        click(usedChip("CH2"))   // a DJI channel: there is no picture to be had from it
        assertEquals(0, fake.count("watch"))
        assertEquals("sweep", fake.mode)
        assertTrue(views(menu).any { it is android.widget.TextView && it.isShown && it.text.toString() == "Only analog and HDZero video can be shown" })
        advance(3500)
        assertFalse(views(menu).any { it is android.widget.TextView && it.isShown && it.text.toString() == "Only analog and HDZero video can be shown" })

        fake.clearCalls()
        click(usedChip("B1"))   // an analog frequency chip is selected without interrupting the sweep
        assertEquals(0, fake.count("watch"))
        assertEquals("sweep", fake.mode)
        assertEquals(ChannelSystem.DJI, savedSettings().spectrumSystem)   // the tab still marks DJI's channels
    }

    @Test
    fun djiSignalsAreNumberedByTheModeTheirWidthSays() {
        running()
        fake.carriers += Carrier(5695.4, 39.0, 22f)   // V1/V2 at 50 Mbps: its CH1, on the 25 Mbps CH2's frequency
        fake.carriers += Carrier(5735.2, 19.5, 28f)   // V1/V2 at 25 Mbps: CH3
        showTab("Spectrum")
        pickSystem(ChannelSystem.DJI)
        advance(300)
        assertEquals(listOf("CH1 50M", "CH3"), used())
        val names = graph.shownNames()
        assertTrue(names.toString(), "CH1 50M" in names && "CH2" !in names)   // the 50 Mbps name in the 25 Mbps one's place
        assertEquals(listOf("CH1", "CH1 50M", "CH3", "CH4", "CH5", "CH8", "CH6", "CH7"), names)

        // narrow again (the pilot went back to 25 Mbps): the 25 Mbps name is back
        fake.carriers[0] = Carrier(5695.4, 19.0, 22f)
        advance(300)
        assertEquals(listOf("CH2", "CH3"), used())
        assertEquals(listOf("CH1", "CH2", "CH3", "CH4", "CH5", "CH8", "CH6", "CH7"), graph.shownNames())

        // O4: the wide channel and CH2 are 5 MHz apart; the width tells them apart where the centre alone would not
        pick(segmented("DJI"), Plans.djiModels.indexOf("O4"), Plans.djiModels.size)
        fake.carriers.clear()
        fake.carriers += Carrier(5792.4, 40.0, 20f)
        advance(300)
        assertEquals(listOf("40/60M"), used())
        fake.carriers[0] = Carrier(5792.4, 19.0, 20f)
        advance(300)
        assertEquals(listOf("CH2"), used())
    }

    /** Off-plan analog chips keep their measured carrier frequency as the pending retune target. */
    @Test
    fun aChipSelectsItsAnalogFrequencyWithoutTuning() {
        running(5658, 'R')
        fake.carriers += Carrier(5802.5, 12.0, 25f)   // 2.5 MHz from F4, 3.5 from R5, on none of the O4's
        showTab("Spectrum")
        pickSystem(ChannelSystem.DJI)
        pick(segmented("DJI"), Plans.djiModels.indexOf("O4"), Plans.djiModels.size)
        advance(300)
        assertEquals(listOf("F4"), used())

        fake.clearCalls()
        click(usedChip("F4"))
        assertEquals(0, fake.count("watch"))
        assertEquals("sweep", fake.mode)
        assertEquals(5658, savedSettings().channelMhz)
        assertEquals(5800.0, graph.chosenMhz, 0.000001) // marker snaps to the channel; Retune still uses the measured carrier
    }

    /**
     * HDZero's channels are marked in the two bands its goggles pick between: Raceband (R1-R8, E1, F1, F2, F4) over the
     * span of every band but L, its Lowband (L1-L8) over the low band's. Its band is the band's own: on the low band
     * the Lowband is marked, and Raceband moves the sweep off it (to R). One of HDZero's channels picked with them
     * marked is watched as HDZero, on that channel (R7 at 5880 MHz, not F8).
     */
    @Test
    fun hdzeroChannelsAreMarkedInItsTwoBandsAndChoosingOneWatchesItAsHdzero() {
        val l5 = Carrier(5510.4, 17.0, 22f)   // HDZero L5
        val f4 = Carrier(5800.2, 17.0, 24f)   // HDZero F4
        val r7 = Carrier(5880.3, 17.0, 23f)   // HDZero R7, where F8 is too
        fun onTheAir(c: Carrier) {            // what the sweep of the span shown finds (the fake gives all it holds)
            fake.carriers.clear()
            fake.carriers += c
        }
        running(5436, 'L')
        onTheAir(l5)
        showTab("Spectrum")
        assertEquals(sweep(low), fake.last("sweep"))
        pickSystem(ChannelSystem.HDZERO)
        assertEquals(1, fake.count("sweep"))   // its Lowband, on the same span: the sweep goes on as it was
        advance(300)
        assertEquals("HDZero Lowband", graph.plan.title)
        assertEquals(listOf("L1", "L2", "L3", "L4", "L5", "L6", "L7", "L8"), graph.plan.markers.map { it.name })
        assertEquals(listOf("L5"), used())
        assertEquals(0.0, graph.chosenMhz, 0.0)   // the analog channel watched is not marked on HDZero's plan

        pick(segmented("HDZero band"), 0, HdzBand.entries.size)   // Raceband
        assertEquals(sweep(main), fake.last("sweep"))
        assertEquals('R', savedSettings().band)
        onTheAir(f4)
        advance(300)
        assertEquals("HDZero Raceband", graph.plan.title)
        assertEquals(listOf("R1", "R2", "E1", "R3", "F1", "F2", "R4", "F4", "R5", "R6", "R7", "R8"), graph.plan.markers.map { it.name })
        assertEquals(listOf("F4"), used())

        fake.clearCalls()
        click(usedChip("F4"))   // one of HDZero's channels, with HDZero's marked: watched as HDZero, on that channel
        assertEquals(call("watch", 5800e6, true, "hdzero"), fake.last("watch"))
        assertEquals('F', savedSettings().band)
        assertEquals(5800, savedSettings().channelMhz)
        assertTrue(savedSettings().hdzero)

        // R7 shares 5880 MHz with F8: picked on the band F, HDZero's channel there is its own, R7 (as a scan's chip has it)
        showTab("Channel")
        showTab("Spectrum")
        assertEquals("HDZero Raceband", graph.plan.title)
        onTheAir(r7)
        advance(300)
        assertEquals(listOf("R7"), used())
        fake.clearCalls()
        click(usedChip("R7"))
        assertEquals(call("watch", 5880e6, true, "hdzero"), fake.last("watch"))
        assertEquals('R', savedSettings().band)
        assertEquals(5880, savedSettings().channelMhz)

        // from R the Lowband is the low band; and one of its channels picked is watched as HDZero likewise
        showTab("Channel")
        showTab("Spectrum")
        pick(segmented("HDZero band"), 1, HdzBand.entries.size)
        assertEquals(sweep(low), fake.last("sweep"))
        assertEquals('L', savedSettings().band)
        onTheAir(l5)
        advance(300)
        assertEquals(listOf("L5"), used())
        fake.clearCalls()
        click(usedChip("L5"))
        assertEquals(call("watch", 5510e6, true, "hdzero"), fake.last("watch"))
        assertEquals('L', savedSettings().band)
        assertEquals(5510, savedSettings().channelMhz)
        assertTrue(savedSettings().hdzero)
    }

    /**
     * A signal the radio judged HDZero on the low band, with the analog Lowband marked, is watched as HDZero on the
     * HDZero channel it is on (as one on its Raceband is: [whatTheRadioJudgesDigitalSaysSoOnItsChipAndIsNotTuned]).
     */
    @Test
    fun hdzeroJudgedOnTheLowBandIsWatchedAsHdzero() {
        running(5436, 'L')
        fake.carriers += Carrier(5584.6, 27.0, 21f, SignalKind.HDZERO)   // L7
        showTab("Spectrum")
        advance(300)
        assertEquals("Lowband", graph.plan.title)
        assertEquals(listOf("HDZero L7"), used())
        fake.clearCalls()
        click(usedChip("HDZero L7"))
        assertEquals(call("watch", 5584e6, true, "hdzero"), fake.last("watch"))
        assertEquals('L', savedSettings().band)
        assertEquals(5584, savedSettings().channelMhz)
        assertTrue(savedSettings().hdzero)
    }

    // ------------------------------------------------------------------------------------------ told apart by the radio
    /**
     * What the radio judged digital by itself ("kind" in the spectrum) says so before the channel's name, whose ever
     * channels are marked, and picking it tunes nothing, unless it is HDZero: that is watched as HDZero, in either band.
     * An analog signal beside it is selected for the one-shot retune as usual.
     */
    @Test
    fun whatTheRadioJudgesDigitalSaysSoOnItsChipAndIsNotTuned() {
        running()
        fake.carriers += Carrier(5695.2, 18.5, 26f, SignalKind.DJI)              // on R2, DJI V1/V2 CH2
        fake.carriers += Carrier(5769.1, 27.0, 20f, SignalKind.HDZERO)           // on R4, DJI V1/V2 CH4
        fake.carriers += Carrier(5806.3, 12.0, 25f)                              // analog, R5
        fake.carriers += Carrier(5843.0, 17.0, 18f, SignalKind.HDZERO_NARROW)    // R6, 3 MHz from F6
        fake.carriers += Carrier(5745.0, 18.0, 15f, SignalKind.DIGITAL)          // A7: something else digital
        showTab("Spectrum")
        advance(300)
        assertEquals(SignalKind.DJI, graph.spectrum!!.carriers.first { it.mhz == 5695.2 }.kind)   // parsed from the radio's JSON
        assertEquals(null, graph.spectrum!!.carriers.first { it.mhz == 5806.3 }.kind)
        assertEquals(Signal(5695.2 - 18.5 / 2, 5695.2 + 18.5 / 2, SignalKind.DJI, "DJI"), graph.spectrum!!.signals.first())   // and the signals
        assertEquals(4, graph.spectrum!!.signals.size)
        // the F band is marked: a signal on one of its channels is named by it, the others by the analog channel they are on
        assertEquals(listOf("DJI R2", "Digital A7", "HDZero R4", "R5", "HDZero narrow F6"), used())

        fake.clearCalls()
        click(usedChip("DJI R2"))
        assertEquals(0, fake.count("watch"))
        assertEquals("sweep", fake.mode)
        assertTrue(views(menu).any { it is android.widget.TextView && it.isShown && it.text.toString() == "Only analog and HDZero video can be shown" })

        // a tap on the graph over it: the same
        val g = graph
        tap(g, ((5696.0 - 5635) / (5955 - 5635) * g.width).toFloat(), g.height * 0.3f)
        assertEquals(0, fake.count("watch"))

        // the system picker still names the channels: the radio's verdict goes before
        pickSystem(ChannelSystem.DJI)
        advance(300)
        assertEquals(listOf("DJI CH2", "Digital A7", "HDZero CH4", "CH5", "HDZero narrow R6"), used())
        pickSystem(ChannelSystem.HDZERO)
        advance(300)
        assertEquals(listOf("DJI R2", "Digital A7", "HDZero R4", "R5", "HDZero narrow R6"), used())

        pickSystem(ChannelSystem.ANALOG)
        advance(300)
        click(usedChip("HDZero R4"))   // judged HDZero: watched as that, on HDZero's channel (5769.1 is on R4)
        assertEquals(call("watch", 5769e6, true, "hdzero"), fake.last("watch"))
        assertTrue(savedSettings().hdzero)
        fake.clearCalls()
        click(usedChip("R5"))   // not judged: an analog candidate, selected but not tuned yet
        assertEquals(0, fake.count("watch"))
        assertEquals("watch", fake.mode) // selection does not change the active HDZero watch
        assertTrue(savedSettings().hdzero)
        pickSystem(ChannelSystem.HDZERO)
        advance(300)
        click(usedChip("HDZero narrow R6"))   // the narrow band's: HDZero too, on its channel
        assertEquals(call("watch", 5843e6, true, "hdzero"), fake.last("watch"))
        assertTrue(savedSettings().hdzero)
    }

    /** A verdict that goes (the radio no longer says it) takes the name back to the channel alone, and tuning with it. */
    @Test
    fun aSignalNoLongerJudgedDigitalIsTunedAgain() {
        running()
        fake.carriers += Carrier(5769.1, 18.0, 22f, SignalKind.DJI)
        showTab("Spectrum")
        advance(300)
        assertEquals(listOf("DJI R4"), used())
        fake.carriers[0] = Carrier(5769.1, 14.0, 22f)
        advance(300)
        assertEquals(listOf("R4"), used())
        fake.clearCalls()
        click(usedChip("R4"))
        assertEquals(0, fake.count("watch"))
        assertEquals("sweep", fake.mode)
    }

    /** The radio's signals as the app reads them: each kind it knows, with its span, label and whether it is active; a kind it does not know yet is left out. */
    @Test
    fun theSignalsOfTheSpectrumAreReadAndAnUnknownKindIsSkipped() {
        val sp = Spectrum.parse("""{"first_mhz":5735.0,"bin_mhz":0.5,"db":[0,0,0],"carriers":[{"mhz":5745.0,"width":16.5,"snr":12.0,"kind":"later"}],
            "signals":[{"lo_mhz":5726.0,"hi_mhz":5744.0,"kind":"dji","label":"DJI","active":true},
            {"lo_mhz":5735.0,"hi_mhz":5755.0,"kind":"later","label":"Later 149","active":false},
            {"lo_mhz":5755.4,"hi_mhz":5782.5,"kind":"hdzero","label":"HDZero","active":false}]}""")!!
        assertEquals(listOf(Signal(5726.0, 5744.0, SignalKind.DJI, "DJI"), Signal(5755.4, 5782.5, SignalKind.HDZERO, "HDZero", active = false)),
            sp.signals)
        assertEquals(null, sp.carriers.single().kind)
        assertTrue(Spectrum.parse("""{"first_mhz":5735.0,"bin_mhz":0.5,"db":[0],"carriers":[]}""")!!.signals.isEmpty())
    }

    // ------------------------------------------------------------------------------------------ Wi-Fi
    private fun wifiChips(): List<String> = chips().filter { it.note != null }.map { it.contentDescription.toString() }

    private fun wifiChip(words: String): FoundChip = chips().first { it.note != null && it.contentDescription == words }

    private fun says(words: String) = views(menu).any { it is android.widget.TextView && it.isShown && it.text.toString() == words }

    /**
     * The networks the radio has seen: named on the graph and in chips of their own after the others, never tuned. The
     * carrier a busy one makes (tagged "wifi" by the radio) has no chip of its own beside the network's, and is not said
     * apart from it; a tap on it tunes nothing either.
     */
    @Test
    fun wifiNetworksAreNamedButNotTuned() {
        running()
        fake.carriers += Carrier(5769.2, 12.0, 31f)   // R4
        fake.carriers += Carrier(5745.3, 17.5, 20f, SignalKind.WIFI)   // the network on 149, in use: on the air, on A7's frequency
        fake.signals += Signal(5735.0, 5755.0, SignalKind.WIFI, "Wi-Fi 149", active = true)
        fake.signals += Signal(5855.0, 5895.0, SignalKind.WIFI, "Wi-Fi 173\u2013177", active = false)   // 40 MHz, only its beacons heard
        showTab("Spectrum")
        advance(300)
        assertEquals(listOf("R4"), used())   // no "A7" beside "Wi-Fi 149"
        assertEquals(listOf("Wi-Fi 149, in use", "Wi-Fi 173\u2013177, idle"), wifiChips())
        assertEquals(listOf("Wi-Fi 149", "Wi-Fi 173\u2013177"), graph.wifi.map { it.label })
        assertEquals(SignalKind.WIFI, graph.onAir.first { it.carrier.mhz == 5745.3 }.spot.kind)
        val words = graph.contentDescription.toString()
        assertTrue(words, words.endsWith("In use: R4. Wi-Fi: Wi-Fi 149, in use, Wi-Fi 173\u2013177, idle"))
        assertTrue(says("In use"))

        fake.clearCalls()
        click(wifiChip("Wi-Fi 173\u2013177, idle"))   // there is no picture to be had from it
        assertEquals(0, fake.count("watch"))
        assertEquals("sweep", fake.mode)
        assertTrue(says("Only analog and HDZero video can be shown"))
        val g = graph
        tap(g, ((5745.3 - 5635) / (5955 - 5635) * g.width).toFloat(), g.height * 0.3f)   // the network's carrier on the graph
        assertEquals(0, fake.count("watch"))

        // the low band's span holds none of them
        val bands = Channels.bands.map { it.first }
        pick(segmented("Band"), bands.indexOf('L'), bands.size)
        advance(300)
        assertEquals(emptyList<String>(), wifiChips())
        assertTrue(graph.wifi.isEmpty())
    }

    /** With nothing on the air but networks only heard sending their beacons, the tab does not say "In use". */
    @Test
    fun onlyIdleNetworksAreNotInUse() {
        running()
        fake.signals += Signal(5735.0, 5755.0, SignalKind.WIFI, "Wi-Fi 149", active = false)
        showTab("Spectrum")
        advance(300)
        assertEquals(listOf("Wi-Fi 149, idle"), wifiChips())
        assertTrue(says("Only idle Wi-Fi"))
        assertFalse(says("In use"))
    }

    /** Names and tags packed in two rows: a third label that would run into both goes where the rows end sooner. */
    @Test
    fun labelsArePackedInTwoRows() {
        assertEquals(listOf(0, 1, 0), SpectrumView.twoRows(listOf(100f to 10f, 112f to 10f, 124f to 10f), 6f))   // was 0, 1, 1
        assertEquals(listOf(0, 0, 1), SpectrumView.twoRows(listOf(100f to 10f, 130f to 10f, 140f to 10f), 6f))
        assertEquals(listOf(0, 1, 1), SpectrumView.twoRows(listOf(100f to 30f, 110f to 10f, 140f to 10f), 6f))
    }

    /** The radio's networks as it sends them: signals of kind "wifi", the label as it is (an en dash), a broken one left out. */
    @Test
    fun theRadiosNetworksAreReadAsSent() {
        val sp = Spectrum.parse("""{"first_mhz":5635,"bin_mhz":0.5,"db":[0,null],"carriers":[],"signals":[""" +
            """{"lo_mhz":5490.0,"hi_mhz":5570.0,"kind":"wifi","label":"Wi-Fi 100\u2013112","active":true},""" +
            """{"lo_mhz":5600,"hi_mhz":5580,"kind":"wifi","label":"Wi-Fi 120","active":false}]}""")
        assertEquals(listOf(Signal(5490.0, 5570.0, SignalKind.WIFI, "Wi-Fi 100\u2013112", true)), sp!!.signals)
    }

    @Test
    fun withNoRadioTheTabSaysSo() {
        launch()
        advance(300)
        showTab("Spectrum")
        advance(300)
        assertEquals(0, fake.count("sweep"))
        assertTrue(graph.emptyText, graph.emptyText.contains("radio"))
        assertFalse(pill("Sweep").isEnabled)
    }
}
