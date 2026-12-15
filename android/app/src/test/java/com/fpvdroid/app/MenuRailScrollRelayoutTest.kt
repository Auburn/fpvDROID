package com.fpvdroid.app

import android.app.Activity
import android.content.Context
import android.os.Looper
import android.view.View
import android.view.ViewGroup
import android.widget.ScrollView
import android.widget.TextView
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config

/** Exercises the rail's real tab viewport as the available screen height changes. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], qualifiers = "sw600dp-w800dp-h360dp-land-xhdpi")
class MenuRailScrollRelayoutTest {
    private class Quiet : MenuView.Listener {
        override fun onTune() {}
        override fun onScan() {}
        override fun onView() {}
        override fun onPicture() {}
        override fun onSignal() {}
        override fun onPeek(on: Boolean) {}
        override fun onStatusAction() {}
        override fun onClose() {}
        override fun onSweep(on: Boolean) {}
        override fun onPreview(left: Int, top: Int, right: Int, bottom: Int, radius: Float) {}
    }

    private fun descendants(view: View): List<View> {
        val result = mutableListOf(view)
        if (view is ViewGroup) for (i in 0 until view.childCount) result += descendants(view.getChildAt(i))
        return result
    }

    private fun layout(menu: MenuView, width: Int, height: Int) {
        repeat(2) {
            menu.measure(
                View.MeasureSpec.makeMeasureSpec(width, View.MeasureSpec.EXACTLY),
                View.MeasureSpec.makeMeasureSpec(height, View.MeasureSpec.EXACTLY),
            )
            menu.layout(0, 0, width, height)
            shadowOf(Looper.getMainLooper()).idle()
        }
    }

    private fun tabScroller(menu: MenuView): ScrollView {
        val names = setOf("Channel", "Spectrum", "View", "Picture", "Signal")
        return descendants(menu).filterIsInstance<ScrollView>().first { scroll ->
            val child = scroll.getChildAt(0) ?: return@first false
            val tabs = descendants(child).filterIsInstance<TextView>().filter { it.isClickable }
                .map { it.text.toString() }.toSet()
            tabs.containsAll(names)
        }
    }

    private fun assertPreviewAspect(menu: MenuView, expected: Float) {
        val preview = descendants(menu).filterIsInstance<PreviewTile>().single()
        assertTrue("preview has a non-zero layout", preview.width > 0 && preview.height > 0)
        assertEquals("preview retains its configured camera aspect", expected,
            preview.width.toFloat() / preview.height, 0.02f)
    }

    @Test
    fun shortRailScrollsAndRecomputesAfterHeightAndAspectChanges() {
        val activity = Robolectric.buildActivity(Activity::class.java).setup().get()
        val settings = Settings(activity.getSharedPreferences("rail-scroll-relayout", Context.MODE_PRIVATE))
        val menu = MenuView(activity, settings, Quiet())
        val scroller = tabScroller(menu)

        settings.wide = false
        layout(menu, 1600, 640)
        val shortChild = scroller.getChildAt(0)
        assertTrue("short-screen tab content exceeds its viewport", shortChild.height > scroller.height)
        assertTrue("the tab viewport exposes additional tabs by scrolling", scroller.canScrollVertically(1))
        assertPreviewAspect(menu, settings.aspect)

        scroller.fullScroll(View.FOCUS_DOWN)
        shadowOf(Looper.getMainLooper()).idle()
        assertTrue("scrolling reaches the lower navigation tabs", scroller.scrollY > 0)

        // Simulate a taller orientation/window after the first layout: all five tabs should fit again.
        layout(menu, 1600, 1400)
        assertTrue("taller layout measures the tab content", scroller.getChildAt(0).height > 0)
        assertTrue("taller viewport no longer needs to scroll",
            scroller.getChildAt(0).height <= scroller.height + 1)
        assertPreviewAspect(menu, settings.aspect)

        // Change the camera shape while laid out, then return to the short height.
        settings.wide = true
        menu.requestLayout()
        layout(menu, 1600, 1000)
        assertPreviewAspect(menu, settings.aspect)
        scroller.scrollTo(0, 0)
        scroller.requestLayout()
        menu.requestLayout()
        layout(menu, 1600, 640)
        assertTrue("short viewport content exceeds viewport after relayout (content=${scroller.getChildAt(0).height}, viewport=${scroller.height})",
            scroller.getChildAt(0).height > scroller.height)
        assertPreviewAspect(menu, settings.aspect)
    }
}
