package com.fpvdroid.app

import com.fpvdroid.app.UsbLink.State
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/** fpvOS on the Channel tab: picking it, its channels, binding, the air unit's settings. Against the fake native side. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], qualifiers = AppHarness.PHONE, shadows = [RecordingUsbManager::class])
class FpvosScenariosTest : MenuScenarioSteps() {
    private fun system() = views(menu).filterIsInstance<Segmented>().first { it.label == "System" }

    private fun called(name: String) = fake.calls(name)

    private fun pickFpvos() {
        running()
        showTab("Channel")
        pick(system(), 2, 3)
        advance(500)
    }

    @Test
    fun pickingItOpensTheAdapterAgainForItAndTunesNothingElse() {
        running()
        showTab("Channel")
        val opens = called("open").size
        val watches = called("watch").size
        pick(system(), 2, 3)
        advance(500)
        assertTrue(savedSettings().fpvos)
        assertEquals("fpvos", called("setFpvos").last().args[0])
        assertEquals(opens + 1, called("open").size)
        assertEquals(State.RUNNING, link.state)
        assertEquals(watches, called("watch").size)
        assertEquals(listOf<Any?>(5839, 0, -1), called("fpvosSet").last().args)
    }

    @Test
    fun itsChannelsAndTheSearchAreSaidToTheRadio() {
        pickFpvos()
        click(tile("CH1"))
        assertEquals(listOf<Any?>(5475, 0, -1), called("fpvosSet").last().args)
        assertEquals(5475, savedSettings().fpvosMhz)
        click(pill("Find it"))
        assertEquals(listOf<Any?>(0, 0, -1), called("fpvosSet").last().args)
    }

    @Test
    fun theAirUnitsPowerAndStandbyAreSaid() {
        pickFpvos()
        layOut()
        val power = control("Air unit's power") as Segmented
        pick(power, 2, 5)
        val standby = control("Standby while disarmed") as Segmented
        pick(standby, 1, 3)
        assertEquals(listOf<Any?>(5839, 100, 0), called("fpvosSet").last().args)
    }

    @Test
    fun theBindButtonBindsAndCanBeStopped() {
        pickFpvos()
        click(pill("Bind air unit"))
        advance(600)
        assertEquals(1, called("fpvosBind").size)
        assertTrue(detail.contains("bind button"))
        click(pill("Stop binding"))
        advance(600)
        assertEquals(2, called("fpvosBind").size)
        assertTrue(pill("Bind air unit").isShown)
    }

    @Test
    fun withoutItsFilesThereIsNothingToBindAndItSaysSo() {
        fake.fpvosCanBind = false
        fake.fpvosState = "error"
        fake.fpvosError = "/sdcard/fpvos/wifi.layout is missing"
        pickFpvos()
        assertFalse(pill("Bind air unit").isEnabled)
        assertTrue(detail.contains("files are missing"))
    }

    @Test
    fun aRadioThatStopsHearingIsOpenedAgainForFpvos() {
        pickFpvos()
        val opens = called("open").size
        fake.freezeBanks = true
        advance(5000)
        fake.freezeBanks = false
        advance(15000)
        assertTrue(called("open").size > opens)
        assertEquals(State.RUNNING, link.state)
        assertEquals("fpvos", called("setFpvos").last().args[0])
    }

    @Test
    fun backToAnalogOpensTheRadioAgainAndTunesTheChannel() {
        pickFpvos()
        val watches = called("watch").size
        pick(system(), 0, 3)
        advance(500)
        assertFalse(savedSettings().fpvos)
        assertEquals("", called("setFpvos").last().args[0])
        assertEquals(State.RUNNING, link.state)
        assertTrue(called("watch").size > watches)
    }

    @Test
    fun inTheBackgroundTheAdapterIsClosedWithinSecondsAndOpenedOnReturn() {
        pickFpvos()
        val closes = called("close").size
        val opens = called("open").size
        controller.pause().stop()
        advance(MainActivity.FPVOS_CLOSE_MS + 500)
        assertTrue(called("close").size > closes)
        controller.restart().start().resume()
        advance(1000)
        assertTrue(called("open").size > opens)
        assertEquals(State.RUNNING, link.state)
        assertEquals("fpvos", called("setFpvos").last().args[0])
    }

    @Test
    fun tenMegahertzOpensTheAdapterAgainForItAndStaysOnItsChannel() {
        pickFpvos()
        layOut()
        val opens = called("open").size
        pick(control("Link width") as Segmented, 1, 4)
        advance(500)
        assertTrue(savedSettings().fpvosWide)
        assertTrue(fake.fpvosWide)
        assertEquals(opens + 1, called("open").size)
        assertEquals(State.RUNNING, link.state)
        val said = called("fpvosSet").size
        click(tile("CH1"))
        assertEquals(said, called("fpvosSet").size)
        pick(control("Link width") as Segmented, 0, 4)
        advance(500)
        assertFalse(fake.fpvosWide)
    }

    @Test
    fun itStaysPickedForTheNextStart() {
        app.getSharedPreferences("settings", 0).edit().putBoolean("channel_fpvos", true).commit()
        running()
        assertEquals("fpvos", called("setFpvos").last().args[0])
        assertTrue(called("watch").isEmpty())
        assertTrue(called("scan").isEmpty())
    }

    @Test
    fun linkProfileMaxMcsStripsAndAutoHopAreSent() {
        pickFpvos()
        layOut()
        pick(control("Link profile") as Segmented, 1, 3)   // Low latency
        pick(control("Max MCS") as Segmented, 2, 6)        // MCS 6
        pick(control("Strips") as Segmented, 2, 4)         // 3 strips
        assertEquals(listOf<Any?>(1, 6, 3), called("fpvosLink").last().args)
        click(pill("Auto hop"))
        assertEquals(1, called("fpvosAutoHop").size)
    }

    @Test
    fun bindResultStatesAndForeignAirUnitAreShown() {
        pickFpvos()
        fake.fpvosBindState = "ok"
        advance(600)
        assertTrue(detail.contains("paired"))
        fake.fpvosBindState = "failed"
        advance(600)
        assertTrue(detail.contains("No pairing air unit"))
        fake.fpvosBindState = "idle"
        fake.fpvosForeign = true
        advance(600)
        assertTrue(detail.contains("another receiver"))
    }

    @Test
    fun cameraSettingsAreSentAndGatedByCapabilities() {
        fake.fpvosModel = "Ascent Lite+"
        fake.fpvosHas = FpvosAirSet.CAM_EV or FpvosAirSet.CAM_WB or FpvosAirSet.AIR_PWR400
        fake.fpvosFinePower = true
        pickFpvos()
        layOut()
        val ev = control("Exposure (EV)") as Segmented
        pick(ev, 1, 8)   // -1.0 -> -10
        assertTrue(called("fpvosAirSet").any { it.args == listOf<Any?>(FpvosAirSet.EV, -10) })
        // Model-aware power list for Ascent Lite+ with finePower + PWR400 includes 500 mW (8 items: Keep..500)
        val power = control("Air unit's power") as Segmented
        pick(power, 7, 8)   // 500 mW
        assertEquals(listOf<Any?>(5839, 500, -1), called("fpvosSet").last().args)
    }

    @Test
    fun fortyMegahertzStaysSelectableAndPersists() {
        pickFpvos()
        layOut()
        pick(control("Link width") as Segmented, 3, 4)   // Up to 40 MHz
        advance(500)
        assertEquals(40, savedSettings().fpvosWidth)
        assertEquals(40, called("setFpvos").last().args[1])
        pick(control("Link width") as Segmented, 2, 4)   // Up to 20 MHz
        advance(500)
        assertEquals(20, savedSettings().fpvosWidth)
        assertEquals(20, called("setFpvos").last().args[1])
    }
}
