package com.fpvdroid.app

import android.widget.TextView
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/**
 * An HDZero VTX in a mode the decoder does not take (1080p30, 720p50 and the rest): the radio learns it from the VTX's
 * own status packet, holds the frames back and names the mode (native/radio/hdz_watch.cpp; which modes:
 * native/dsp/hdz/mode.h). The status line says so, instead of looking for a picture that will not come. Against the
 * fake native side. (How an HDZero picture names its mode: MainActivityScenariosTest.)
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], qualifiers = AppHarness.PHONE, shadows = [RecordingUsbManager::class])
class HdzeroModeScenariosTest : MenuScenarioSteps() {
    private fun statsText(): String =
        (MenuView::class.java.getDeclaredField("stats").apply { isAccessible = true }.get(menu) as TextView).text.toString()

    @Test
    fun aVtxInAModeNotDecodedIsNamedInsteadOfLookedFor() {
        running()
        fake.watchHdz = true
        advance(500)
        assertEquals("Looking for a picture…", detail)

        // the front end locks; the data link says 1080p30
        fake.locked = true
        fake.hdzUndecoded = "1080p30"
        advance(500)
        val advice = MainActivity.undecodedModeAdvice("1080p30")
        assertEquals(advice, detail)
        assertTrue(advice, advice.contains("1080p30") && advice.contains("can't show"))
        assertTrue("no picture: the headline stays ($headline)", headline.contains("HDZero") && headline.contains("F2"))
        assertTrue("again on the Signal tab: ${statsText()}", statsText().startsWith("$advice\n"))

        // the VTX set to a mode the decoder takes: its picture
        fake.hdzUndecoded = null
        advance(500)
        assertTrue(detail, detail.startsWith("HDZero 720p60 ·"))
        assertTrue(statsText(), !statsText().contains(advice))
    }
}
