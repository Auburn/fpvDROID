package com.fpvdroid.app

/**
 * Finds the largest contiguous decoded-raster region that follows the alternating dark/light
 * grey calibration target. A cell is usable only after observing both target states with at
 * least [MIN_CONTRAST] luma levels of separation.
 *
 * Coordinates are decoder field-local rows and the 32 luma bins emitted by native capture.
 * No assumed PAL/NTSC row origin or hard-coded inset position is used.
 */
internal class OpticalRoiAlignment {
    data class Bounds(val rowBegin: Int, val rowEnd: Int, val binBegin: Int, val binEnd: Int) {
        val rowCount: Int get() = rowEnd - rowBegin
        val binCount: Int get() = binEnd - binBegin
    }

    private val samples = Array(MAX_ROWS) { IntArray(BINS) }
    private val blackSamples = Array(MAX_ROWS) { IntArray(BINS) }
    private val whiteSamples = Array(MAX_ROWS) { IntArray(BINS) }
    private val darkLumaSum = Array(MAX_ROWS) { LongArray(BINS) }
    private val lightLumaSum = Array(MAX_ROWS) { LongArray(BINS) }

    @Synchronized fun add(row: Int, luma: IntArray) {
        if (row !in 0 until MAX_ROWS || luma.size != BINS) return
        for (bin in 0 until BINS) {
            val value = luma[bin].coerceIn(0, 255)
            samples[row][bin]++
            if (value <= DARK_MAX) {
                blackSamples[row][bin]++
                darkLumaSum[row][bin] += value
            }
            if (value >= LIGHT_MIN) {
                whiteSamples[row][bin]++
                lightLumaSum[row][bin] += value
            }
        }
    }

    /** Returns null unless a sufficiently large, contiguous target-responsive rectangle exists. */
    @Synchronized fun detect(): Bounds? {
        val heights = IntArray(BINS)
        var bestArea = 0
        var best: Bounds? = null
        for (row in 0 until MAX_ROWS) {
            for (bin in 0 until BINS) {
                val darkCount = blackSamples[row][bin]
                val lightCount = whiteSamples[row][bin]
                val meanContrast = if (darkCount > 0 && lightCount > 0)
                    (lightLumaSum[row][bin].toDouble() / lightCount - darkLumaSum[row][bin].toDouble() / darkCount)
                    else 0.0
                heights[bin] = if (samples[row][bin] >= MIN_SAMPLES &&
                    darkCount >= MIN_STATE_SAMPLES &&
                    lightCount >= MIN_STATE_SAMPLES && meanContrast >= MIN_MEAN_CONTRAST)
                    heights[bin] + 1 else 0
            }
            // Monotonic stack of (earliest start, height). When a taller bar is
            // popped, its start is carried into the shorter bar; otherwise rectangles
            // spanning a descending histogram are underestimated.
            val stackStarts = IntArray(BINS + 1)
            val stackHeights = IntArray(BINS + 1)
            var top = -1
            for (bin in 0..BINS) {
                val height = if (bin == BINS) 0 else heights[bin]
                var start = bin
                while (top >= 0 && stackHeights[top] > height) {
                    val h = stackHeights[top]
                    start = stackStarts[top]
                    top--
                    val width = bin - start
                    val area = h * width
                    if (h >= MIN_ROWS && width >= MIN_BINS && area > bestArea) {
                        bestArea = area
                        best = Bounds(row - h + 1, row + 1, start, bin)
                    }
                }
                if (height > 0 && (top < 0 || stackHeights[top] < height)) {
                    stackStarts[++top] = start
                    stackHeights[top] = height
                }
            }
        }
        val found = best ?: return null
        // Discard the outermost sampled edge: it is most likely to contain camera/display
        // border blending. Keep enough area for stable per-field row coverage.
        val trimmed = Bounds(found.rowBegin + 1, found.rowEnd - 1,
            found.binBegin + 1, found.binEnd - 1)
        return trimmed.takeIf { it.rowCount >= MIN_ROWS && it.binCount >= MIN_BINS }
    }

    companion object {
        const val MAX_ROWS = 1024
        const val BINS = 32
        const val MIN_SAMPLES = 8
        const val MIN_STATE_SAMPLES = 3
        // Match the optical target's 72/184 grey levels; avoid requiring true black or white.
        const val DARK_MAX = 112
        const val LIGHT_MIN = 144
        const val MIN_MEAN_CONTRAST = 48.0
        const val MIN_ROWS = 8
        const val MIN_BINS = 3
    }
}
