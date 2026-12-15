package com.fpvdroid.app

import org.junit.Assert.*
import org.junit.Test

class OpticalRoiAlignmentTest {
    @Test fun findsTargetAndExcludesUnchangingInset() {
        val alignment = OpticalRoiAlignment()
        // 30 rows by 24 bins follow the dark/light grey target. The lower-right inset does not.
        repeat(8) {
            for (row in 80 until 110) {
                val bins = IntArray(32) { bin ->
                    when {
                        bin >= 20 && row >= 98 -> 120 // live-video inset: no contrast
                        else -> if (it % 2 == 0) 184 else 72
                    }
                }
                alignment.add(row, bins)
            }
        }
        val roi = alignment.detect()
        assertNotNull(roi)
        assertTrue(roi!!.rowBegin >= 80 && roi.rowEnd <= 110)
        assertTrue(roi.binBegin >= 0 && roi.binEnd <= 32)
        assertTrue(roi.rowCount >= OpticalRoiAlignment.MIN_ROWS)
        assertTrue(roi.binCount >= OpticalRoiAlignment.MIN_BINS)
        assertTrue(roi.binEnd <= 20 || roi.rowEnd <= 98)
    }

    @Test fun preservesRectangleStartWhenHistogramDescends() {
        val alignment = OpticalRoiAlignment()
        // The responsive region is 20 rows tall at its edges and 16 rows tall
        // across the six-bin interior. The shorter bars must inherit the left
        // start when the taller edge bar is popped from the histogram stack.
        repeat(8) { sample ->
            for (row in 0 until 20) {
                val bins = IntArray(32) { bin ->
                    val responsive = when (bin) {
                        4, 9 -> row < 20
                        in 5..8 -> row in 5 until 19
                        else -> false
                    }
                    if (responsive) if (sample % 2 == 0) 184 else 72 else 120
                }
                alignment.add(row, bins)
            }
        }
        val roi = alignment.detect()
        assertNotNull("descending histogram should retain its full rectangle width", roi)
        // detect() deliberately trims one outer bin and row on every edge.
        assertEquals(5, roi!!.binBegin)
        assertEquals(9, roi.binEnd)
        assertEquals(12, roi.rowCount)
        assertTrue(roi.binCount >= OpticalRoiAlignment.MIN_BINS)
        assertTrue(roi.rowCount >= OpticalRoiAlignment.MIN_ROWS)
    }

    @Test fun refusesInsufficientContrastOrArea() {
        val flat = OpticalRoiAlignment()
        repeat(10) { sample -> repeat(40) { row ->
            flat.add(row, IntArray(32) { if (sample % 2 == 0) 120 else 140 })
        } }
        assertNull(flat.detect())

        val small = OpticalRoiAlignment()
        repeat(8) { sample -> repeat(8) { row ->
            small.add(row, IntArray(32) { if (sample % 2 == 0) 184 else 72 })
        } }
        assertNull(small.detect())
    }

    @Test fun rejectsCellsThatOnlyContainAnExtremeOutlier() {
        val alignment = OpticalRoiAlignment()
        repeat(8) { sample ->
            for (row in 0 until 40) {
                val bins = IntArray(32) { if (sample == 0) 230 else 120 }
                alignment.add(row, bins)
            }
        }
        assertNull("one bright outlier must not qualify as a dark/light grey target response", alignment.detect())
    }

    @Test fun findsSmallTargetWhileSurroundingRoomRemainsVisible() {
        val alignment = OpticalRoiAlignment()
        // Static room detail fills the rest of the camera image. Only this small target region
        // follows the alternating grey states; it must not need to fill the camera view.
        repeat(8) { sample ->
            for (row in 40 until 50) {
                val bins = IntArray(32) { bin ->
                    if (row in 40 until 50 && bin in 10 until 15) {
                        if (sample % 2 == 0) 72 else 184
                    } else {
                        96 + ((row * 3 + bin * 5) % 28)
                    }
                }
                alignment.add(row, bins)
            }
        }
        val roi = alignment.detect()
        assertNotNull("small changing target should be found against a static room", roi)
        assertTrue(roi!!.rowBegin >= 40 && roi.rowEnd <= 50)
        assertTrue(roi.binBegin >= 10 && roi.binEnd <= 15)
        assertEquals(8, roi.rowCount)
        assertEquals(3, roi.binCount)
    }

    @Test fun rejectsWeakAverageContrastDespiteDarkAndLightSamples() {
        val alignment = OpticalRoiAlignment()
        repeat(8) { sample ->
            for (row in 0 until 40) {
                val value = if (sample < 4) 100 else 145
                alignment.add(row, IntArray(32) { value })
            }
        }
        assertNull("small average separation is not reliable target evidence", alignment.detect())
    }

    @Test fun ignoresMalformedRowsAndBins() {
        val alignment = OpticalRoiAlignment()
        alignment.add(-1, IntArray(32) { 0 })
        alignment.add(0, IntArray(31) { 0 })
        assertNull(alignment.detect())
    }
}
