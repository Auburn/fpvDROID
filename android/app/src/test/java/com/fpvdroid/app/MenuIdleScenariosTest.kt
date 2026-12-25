package com.fpvdroid.app

import android.graphics.Bitmap
import android.graphics.Canvas
import android.view.ViewTreeObserver
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/**
 * What the menu costs while nothing changes. The status is read four times a second, the menu open or closed, and what
 * it says again must not be laid out or drawn again. Against the fake native side, whose figures stand still: in flight
 * they move, and each one that does has the info section laid out again.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], qualifiers = AppHarness.PHONE, shadows = [RecordingUsbManager::class])
class MenuIdleScenariosTest : MenuScenarioSteps() {
    private val screen by lazy { Canvas(Bitmap.createBitmap(decor.width, decor.height, Bitmap.Config.ARGB_8888)) }

    /** Lets [ms] pass, drawing as it goes (Robolectric does not, and a view not drawn since it last changed asks for no
     * other frame). */
    private fun drawFor(ms: Long) = repeat((ms / 50).toInt()) {
        advance(50)
        decor.draw(screen)
    }

    /** The layouts and the frames there are while [run] does. */
    private fun counted(run: () -> Unit): Pair<Int, Int> {
        var layouts = 0
        var frames = 0
        val laidOut = ViewTreeObserver.OnGlobalLayoutListener { layouts++ }
        val drawn = ViewTreeObserver.OnPreDrawListener { frames++; true }
        decor.viewTreeObserver.addOnGlobalLayoutListener(laidOut)
        decor.viewTreeObserver.addOnPreDrawListener(drawn)
        run()
        decor.viewTreeObserver.removeOnGlobalLayoutListener(laidOut)
        decor.viewTreeObserver.removeOnPreDrawListener(drawn)
        return layouts to frames
    }

    /** A second in which nothing changes, once every fade is over. */
    private fun assertAtRest(what: String) {
        drawFor(1000)
        assertEquals("$what: layouts and frames in a second", 0 to 0, counted { drawFor(1000) })
    }

    private fun assertEachTabAtRest(what: String, tabs: List<Tab> = Tab.entries) {
        for (t in tabs) {
            showTab(t.title)
            assertAtRest("$what, $t")
        }
    }

    @Test
    fun withoutAnAdapterTheMenuRests() {
        launch()
        assertEachTabAtRest("no adapter")
        closeTheMenu()
        assertAtRest("no adapter, closed")
    }

    /** (The Spectrum tab has the radio sweep: its graph is another at every poll.) */
    @Test
    fun withNoPictureTheMenuRests() {
        running()
        assertEachTabAtRest("no picture", Tab.entries - Tab.SPECTRUM)
        closeTheMenu()
        assertAtRest("no picture, closed")
    }

    @Test
    fun overAPictureThatIsFineTheMenuRests() {
        running()
        fake.locked = true
        assertEachTabAtRest("a picture", Tab.entries - Tab.SPECTRUM)
        closeTheMenu()
        assertAtRest("a picture, closed")
    }

    /** The phone has its hands full then: how far it is changes at every poll, and is drawn, but moves nothing. */
    @Test
    fun aCaptureUnderWayLaysNothingOutAgain() {
        running()
        showTab(R.string.tab_signal)
        click(pill(R.string.dev_options))
        click(pill(R.string.dev_capture_button))
        waitUntil("a recording asked for") { fake.recordingAsked != null }
        fake.recordingRuns(doneS = 1.0)
        fake.recordingWritesOut(0.1)
        drawFor(1000)
        val (layouts, frames) = counted { for (i in 2..5) { fake.recordingWritesOut(i * 0.1); drawFor(250) } }
        assertEquals("layouts", 0, layouts)
        assertTrue("its words are drawn as they change: $frames frames", frames >= 4)
    }
}
