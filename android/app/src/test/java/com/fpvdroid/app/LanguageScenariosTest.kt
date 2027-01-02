package com.fpvdroid.app

import android.content.res.Configuration
import com.fpvdroid.app.UsbLink.State
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotSame
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config
import org.robolectric.shadows.ShadowToast

/**
 * The app on a phone in another language than English (Chinese, which no English text can be taken for): the screen is in
 * that language, and what is sent with a bug report, the log and the USB check's report, in English ([Saying]).
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], qualifiers = "zh-rCN-" + AppHarness.PHONE, shadows = [RecordingUsbManager::class])
class LanguageScenariosTest : MenuScenarioSteps() {
    private fun isChinese(text: String) = text.any { Character.UnicodeScript.of(it.code) == Character.UnicodeScript.HAN }
    private fun log() = fake.calls("log").map { it.args[0] as String }

    /** In [log] as it is, and nothing else there is in Chinese either. */
    private fun assertLogged(line: String) {
        assertTrue("$line, in ${log()}", line in log())
        assertEquals(emptyList<String>(), log().filter(::isChinese))
    }

    /** The phone's language is changed with a channel on: the screen is made again, in it, and the channel comes back. */
    @Test @Config(qualifiers = AppHarness.PHONE)
    fun aNewLanguageIsTakenWhileWatching() {
        running()
        val before = activity
        assertEquals("Channel", tab(R.string.tab_channel).text.toString())
        fake.clearCalls()
        RuntimeEnvironment.setQualifiers("+zh-rCN")
        controller.configurationChange(Configuration(app.resources.configuration))
        settle()
        advance(300)
        assertNotSame(before, activity)
        assertEquals("频道", tab(R.string.tab_channel).text.toString())
        assertEquals(State.RUNNING, link.state)
        assertTrue(fake.isOpen)
        assertEquals(listOf(f2), fake.calls("watch").map { it.args[0] })
    }

    @Test
    fun aFailureOfTheLinkIsLoggedInEnglish() {
        fake.openResult = "no firmware"
        plug(adapter(), broadcast = false)
        launch()
        assertEquals(State.WAITING, link.state)
        assertTrue(link.message, isChinese(link.message))
        assertEquals(str(R.string.link_no_start), detail)
        assertLogged("link: The radio didn't start. (no firmware) (failure 1)")
    }

    /** ... and why a clip ended, a text within a text. */
    @Test
    fun aClipsEndIsLoggedInEnglish() {
        savedSettings().autoRecord = true
        running()
        fake.locked = true
        advance(1500)
        val full = Trouble(app, R.string.dvr_storage_low)
        checkNotNull(fake.clipSays)(saying(R.string.dvr_cut_short, full.inWords(), "Movies/fpvDROID/a.mp4"))
        settle()
        assertEquals(str(R.string.dvr_cut_short, str(R.string.dvr_storage_low), "Movies/fpvDROID/a.mp4"),
            ShadowToast.getTextOfLatestToast())
        assertLogged("DVR: The phone's storage is almost full. Saved Movies/fpvDROID/a.mp4")
        assertEquals("the exception's own message, which logs take", "The phone's storage is almost full", full.message)
    }

    /** What an exception of Android's says is not the app's to translate. */
    @Test
    fun androidsOwnWordsStayAsTheyAre() {
        assertEquals("ENOSPC", java.io.IOException("ENOSPC").inWords().text(app))
        assertEquals("IOException", java.io.IOException().inWords().text(app))
    }

    @Test
    fun theUsbChecksReportIsInEnglish() {
        val adapter = running()
        showTab(R.string.tab_signal)
        click(pill(R.string.dev_options))
        layOut()
        click(control(R.string.usb_check))
        advance(300)
        fake.finishStreamTest(40.0)
        advance(300)
        unplug(adapter)
        fun shown() = (control(R.string.usb_check).parent as SettingRow).detailView.text.toString()
        waitUntil("the report saved, and the screen saying so") { advance(50); folder.files.keys.any { it in shown() } }
        val report = folder.files.values.single().bytes.decodeToString()
        val verdict = report.lines()[1]
        assertTrue(verdict, verdict.startsWith("40 MS/s: no drops in 60 s."))
        assertTrue(verdict, verdict.contains("The adapter dropped off and did not come back."))
        assertEquals(emptyList<String>(), report.lines().filter(::isChinese))
        assertTrue(shown(), shown().startsWith(str(R.string.usb_check_no_drops, 40, 60)))
        assertTrue(shown(), isChinese(shown()))
        assertEquals(emptyList<String>(), log().filter(::isChinese))
    }
}
