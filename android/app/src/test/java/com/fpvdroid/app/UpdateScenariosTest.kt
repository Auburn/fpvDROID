package com.fpvdroid.app

import android.app.AlertDialog
import android.content.Intent
import android.widget.ImageButton
import android.widget.TextView
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import org.robolectric.shadows.ShadowAlertDialog
import org.robolectric.shadows.ShadowToast
import java.util.concurrent.CountDownLatch

/** The pop-up at the app's start that says a newer release is out ([UpdatePopup]), against stand-ins for GitHub's answer. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], qualifiers = AppHarness.PHONE, shadows = [RecordingUsbManager::class])
class UpdateScenariosTest : MenuScenarioSteps() {
    private fun logged() = fake.calls("log").map { it.args[0] as String }.filter { it.startsWith("update: ") }

    /** The app starts afresh while GitHub's answer is [json]; back once it has been dealt with. The pop-up, if it is up. */
    private fun start(json: () -> String): AlertDialog? {
        LatestRelease.standIn = LatestRelease(json)
        ShadowAlertDialog.reset()
        fake.clearCalls()
        launch()
        waitUntil("GitHub's answer dealt with") { logged().isNotEmpty() }
        settle()
        return popup()
    }

    private fun startWith(tag: String) = start { """{"tag_name": "$tag", "draft": false, "prerelease": false, "body": "Notes"}""" }

    private fun popup(): AlertDialog? = ShadowAlertDialog.getLatestAlertDialog()?.takeIf { it.isShowing }

    private fun leave() {
        controller.pause().stop().destroy()
        settle()
    }

    private fun press(dialog: AlertDialog, button: Int) {
        dialog.getButton(button).performClick()
        settle()
        assertFalse(dialog.isShowing)
    }

    private fun words(dialog: AlertDialog) =
        viewsIn(dialog.window!!.decorView).filterIsInstance<TextView>().filter { it.isShown }.map { it.text.toString() }

    /** Two versions after the build's own. */
    private val now = BuildConfig.VERSION_NAME.split('.').map { it.toInt() }
    private val newer = "${now[0]}.${now[1] + 1}.0"
    private val newest = "${now[0] + 1}.0.0"

    @Test
    fun aNewerReleaseIsToldOfAndUpdateOpensItsDownload() {
        val up = checkNotNull(startWith("v$newer"))
        assertEquals(listOf(str(R.string.update_title, newer), str(R.string.update_detail, BuildConfig.VERSION_NAME),
            str(R.string.update_skip), str(R.string.update)).sorted(), words(up).sorted())
        press(up, AlertDialog.BUTTON_POSITIVE)
        val opened = checkNotNull(shadowOf(activity).nextStartedActivity)
        assertEquals(Intent.ACTION_VIEW, opened.action)
        assertEquals("https://github.com/Auburn/fpvDROID/releases/latest/download/fpvdroid.apk", opened.dataString)
        // not installed after all: told of again
        leave()
        assertTrue(startWith("v$newer") != null)
    }

    @Test
    fun aSkippedVersionIsNotToldOfAgainButTheNextOneIs() {
        press(checkNotNull(startWith("v$newer")), AlertDialog.BUTTON_NEGATIVE)
        assertNull(shadowOf(activity).nextStartedActivity)
        leave()
        assertNull(startWith("v$newer"))
        leave()
        assertTrue(words(checkNotNull(startWith("v$newest"))).contains(str(R.string.update_title, newest)))
    }

    @Test
    fun theCrossClosesItUntilTheNextStart() {
        val up = checkNotNull(startWith("v$newer"))
        val cross = viewsIn(up.window!!.decorView).filterIsInstance<ImageButton>().single { it.isShown }
        assertEquals(str(R.string.close), cross.contentDescription)
        cross.performClick()
        settle()
        assertFalse(up.isShowing)
        assertNull(shadowOf(activity).nextStartedActivity)
        leave()
        assertTrue(startWith("v$newer") != null)
    }

    @Test
    fun nothingIsSaidWithoutANewerRelease() {
        assertNull(startWith("v${BuildConfig.VERSION_NAME}"))
        leave()
        assertNull(startWith("v0.1.2"))
    }

    @Test
    fun nothingIsSaidWithoutAnAnswerThatCanBeRead() {
        assertNull(start { throw java.io.IOException("no network") })
        leave()
        assertNull(start { "<html>Sign in to this Wi-Fi</html>" })
    }

    /** As the rolling main build's: no version of the app, so none to compare. */
    @Test
    fun aTagThatIsNoVersionIsNoRelease() {
        assertNull(Release.parse("""{"tag_name": "main-latest"}"""))
        assertNull(Release.parse("{}"))
        assertEquals(Release("1.12.3", 11203), Release.parse("""{"tag_name": "v1.12.3"}"""))
    }

    @Test
    fun itNeverComesUpOverThePicture() {
        val answer = CountDownLatch(1)
        LatestRelease.standIn = LatestRelease { answer.await(); """{"tag_name": "v$newer"}""" }
        ShadowAlertDialog.reset()
        running()
        closeTheMenu()
        answer.countDown()
        waitUntil("GitHub's answer dealt with") { logged().isNotEmpty() }
        assertNull(popup())
    }

    @Test
    fun itGoesWithTheActivityAndALateAnswerIsDropped() {
        val up = checkNotNull(startWith("v$newer"))
        leave()
        assertFalse(up.isShowing)
        val answer = CountDownLatch(1)
        LatestRelease.standIn = LatestRelease { answer.await(); """{"tag_name": "v$newer"}""" }
        ShadowAlertDialog.reset()
        launch()
        leave()
        answer.countDown()
        Thread.sleep(50)
        settle()
        assertNull(popup())
    }

    @Test
    fun aPhoneWithoutABrowserSaysWhereItIs() {
        val up = checkNotNull(startWith("v$newer"))
        shadowOf(app).checkActivities(true)   // a start nothing on the phone answers now throws
        press(up, AlertDialog.BUTTON_POSITIVE)
        assertEquals(str(R.string.update_no_browser, UpdatePopup.PAGE), ShadowToast.getTextOfLatestToast())
    }
}
