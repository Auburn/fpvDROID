package com.fpvdroid.app

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class FittingPageScaleTest {
    @Test fun keepsFullSizeWhenPageAlreadyFits() {
        assertEquals(1f, fittingPageScale(900) { 700 }, 0.0001f)
    }

    @Test fun findsLargestScaleThatRemovesScrolling() {
        val scale = fittingPageScale(800) { 1000 }
        assertEquals(0.8f, scale, 0.002f)
        assertTrue(1000 * scale <= 800)
    }

    @Test fun stopsAtMinimumScaleWhenContentStillOverflows() {
        val scale = fittingPageScale(600) { 1000 }
        assertEquals(MIN_MENU_PAGE_SCALE, scale, 0.0001f)
    }

    @Test fun remeasuresForWidthChangesBeforeChoosingScale() {
        val scale = fittingPageScale(800) { factor -> (900 - (1f - factor) * 500).toInt() }
        assertTrue((900 - (1f - scale) * 500).toInt() * scale <= 800)
        assertTrue(scale > MIN_MENU_PAGE_SCALE)
    }
}