package com.fpvdroid.app

import android.app.AlertDialog
import android.content.Intent
import android.widget.ImageButton
import android.widget.TextView
import org.junit.After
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
import java.io.IOException
import java.util.concurrent.CompletableFuture
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

/** The pop-up at the app's start that says a newer release is out ([UpdatePopup]), against stand-ins for GitHub's answer. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], qualifiers = AppHarness.PHONE, shadows = [RecordingUsbManager::class])
class UpdateScenariosTest : MenuScenarioSteps() {
    @After
    fun noStandIn() {
        LatestRelease.standIn = null
    }

    /** GitHub's answer to the app's next start: the page its link leads to, or what it throws. It comes with [give]. */
    private inner class Answer(page: () -> String) {
        private val asker = CompletableFuture<Thread>()
        private val given = CountDownLatch(1)

        init {
            ShadowAlertDialog.reset()
            LatestRelease.standIn = LatestRelease {
                asker.complete(Thread.currentThread())
                given.await()
                page()
            }
        }

        /** Back once it has been dealt with: the thread that asked is done, and the main looper with what came of it. */
        fun give() {
            given.countDown()
            asker.get(5, TimeUnit.SECONDS).join()
            settle()
        }
    }

    private fun pageOf(tag: String) = "https://github.com/Auburn/fpvDROID/releases/tag/$tag"

    /** The app starts afresh, and GitHub's link leads to [page]: the pop-up, if it is up. */
    private fun start(page: () -> String): AlertDialog? {
        val answer = Answer(page)
        launch()
        answer.give()
        return popup()
    }

    private fun startWith(tag: String) = start { pageOf(tag) }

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
        assertNull(start { throw IOException("no network") })
        leave()
        assertNull(start { "https://hotel.example/sign-in" })
    }

    /** The rolling main build's tag is no version, and a project without a release has its link lead to the list of them. */
    @Test
    fun aPageThatIsNoVersionsIsNoRelease() {
        assertNull(Release.at(pageOf("main-latest")))
        assertNull(Release.at("https://github.com/Auburn/fpvDROID/releases"))
        assertEquals(Release("1.12.3", 11203), Release.at(pageOf("v1.12.3")))
    }

    /** The tests' own build, for one: Android would refuse the update, so GitHub is not even asked. */
    @Test
    fun aBuildNotSignedWithTheReleaseKeyDoesNotAsk() {
        assertNull(LatestRelease.get())
        launch()
        assertNull(popup())
    }

    @Test
    fun itNeverComesUpOverThePicture() {
        val closed = Answer { pageOf("v$newer") }
        running()
        closeTheMenu()
        closed.give()
        assertNull(popup())
        leave()

        // a View slider held shows the picture full size with the menu open
        val held = Answer { pageOf("v$newer") }
        launch()
        viewTab()
        val lift = hold(sizeSlider(), 100f, 80f)
        assertTrue(menuShowing && menu.pictureFull)
        held.give()
        assertNull(popup())
        lift()
    }

    @Test
    fun itGoesWithTheMenu() {
        val up = checkNotNull(startWith("v$newer"))
        controller.newIntent(Intent().putExtra("menu", false))   // as adb closes it: a finger cannot reach it
        settle()
        assertFalse(menuShowing)
        assertFalse(up.isShowing)
    }

    @Test
    fun itGoesWithTheActivityAndALateAnswerIsDropped() {
        val up = checkNotNull(startWith("v$newer"))
        leave()
        assertFalse(up.isShowing)
        val late = Answer { pageOf("v$newer") }
        launch()
        leave()
        late.give()
        assertNull(popup())
    }

    @Test
    fun aPhoneWithoutABrowserSaysWhereItIs() {
        val up = checkNotNull(startWith("v$newer"))
        shadowOf(app).checkActivities(true)   // a start nothing on the phone answers now throws
        press(up, AlertDialog.BUTTON_POSITIVE)
        assertEquals(str(R.string.update_no_browser, LatestRelease.RELEASES), ShadowToast.getTextOfLatestToast())
    }
}
