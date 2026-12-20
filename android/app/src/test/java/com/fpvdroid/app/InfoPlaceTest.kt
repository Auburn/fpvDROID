package com.fpvdroid.app

import org.junit.Assert.assertEquals
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/**
 * Where the picture lies on the screen, and where that leaves room for the info section: the arithmetic alone
 * (InfoLineScenariosTest has the section there in the app). Robolectric only so that [Settings] loads.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35])
class InfoPlaceTest {
    private val fit = Settings.FIT
    private val fourThirds = 4f / 3
    private val wide = 16f / 9

    /** To the pixel but for the rounding of a shape like 4:3, which is no exact number. */
    private fun assertBox(expected: Box, actual: Box) {
        for ((e, a) in listOf(expected.left to actual.left, expected.top to actual.top, expected.right to actual.right,
            expected.bottom to actual.bottom)) assertEquals("$actual", e, a, 0.01f)
    }

    private fun assertPlace(expected: InfoPlace, actual: InfoPlace) {
        val size = { p: InfoPlace -> if (p is InfoPlace.Side) p.width else (p as? InfoPlace.Foot)?.height ?: 0 }
        val kind = { p: InfoPlace ->
            when (p) {
                is InfoPlace.Split -> "split"
                is InfoPlace.Side -> "side, right ${p.right}"
                is InfoPlace.Foot -> "foot"
            }
        }
        assertEquals("$actual", kind(expected), kind(actual))
        if (expected is InfoPlace.Split && actual is InfoPlace.Split) {
            assertEquals("$actual", expected.left.toFloat(), actual.left.toFloat(), 1f)
            assertEquals("$actual", expected.right.toFloat(), actual.right.toFloat(), 1f)
        } else assertEquals("$actual", size(expected).toFloat(), size(actual).toFloat(), 1f)
    }

    // ------------------------------------------------------------------------------------------ the picture
    /** As layout() in native/render/video_renderer.cpp has it. */
    @Test
    fun thePictureLiesWhereTheNativeScreenDrawsIt() {
        // Fit: the screen's short side limits it; black bars where the shapes differ
        assertBox(Box(480f, 0f, 1920f, 1080f), pictureBox(2400f, 1080f, ViewOpts(fourThirds, fit, 1f)))
        assertBox(Box(0f, 300f, 1600f, 1500f), pictureBox(1600f, 1800f, ViewOpts(fourThirds, fit, 1f)))
        // Stretch: the screen's shape; Crop: the screen filled, the picture's overflow past it
        assertBox(Box(0f, 0f, 2400f, 1080f), pictureBox(2400f, 1080f, ViewOpts(fourThirds, Settings.STRETCH, 1f)))
        assertBox(Box(0f, -360f, 2400f, 1440f), pictureBox(2400f, 1080f, ViewOpts(fourThirds, Settings.CROP, 1f)))
        // its size is about the screen's middle
        assertBox(Box(840f, 270f, 1560f, 810f), pictureBox(2400f, 1080f, ViewOpts(fourThirds, fit, 0.5f)))
        assertBox(Box(300f, -135f, 2100f, 1215f), pictureBox(2400f, 1080f, ViewOpts(fourThirds, fit, 1.25f)))
    }

    // ------------------------------------------------------------------------------------------ the section
    /** On a screen of [w] x [h] px at 2 px a dp. */
    private fun place(w: Int, h: Int, aspect: Float, fit: Int = this.fit, scale: Float = 1f, cutLeft: Int = 0, cutRight: Int = 0) =
        InfoPlace.of(w, h, pictureBox(w.toFloat(), h.toFloat(), ViewOpts(aspect, fit, scale)), cutLeft, cutRight, 0, 2f)

    @Test
    fun onAPhoneItIsSplitBetweenTheBarsEitherSideOfThePicture() {
        // 800 x 360 dp: a 4:3 picture leaves 160 dp either side, a 16:9 one 80 dp
        assertPlace(InfoPlace.Split(320, 320), place(1600, 720, fourThirds))
        assertPlace(InfoPlace.Split(160, 160), place(1600, 720, wide))
    }

    @Test
    fun aCutoutThatLeavesOneBarTooNarrowPutsBothColumnsInTheOther() {
        // a cutout takes 15 dp of the left bar's 80: that column has the 65 left
        assertPlace(InfoPlace.Split(130, 160), place(1600, 720, wide, cutLeft = 30))
        // 30 dp of it: too narrow, both columns in the right bar then
        assertPlace(InfoPlace.Side(160, right = true), place(1600, 720, wide, cutLeft = 60))
        // the phone the other way up, the cutout on the right: both in the left bar
        assertPlace(InfoPlace.Side(160, right = false), place(1600, 720, wide, cutRight = 60))
    }

    @Test
    fun whereTheBarIsUnderThePictureItIsALineInIt() {
        // an unfolded foldable, 883 x 851 dp: a 16:9 picture leaves 177 dp under it, of which the line takes its 56
        assertPlace(InfoPlace.Foot(112), place(1766, 1702, wide))
        // a 16:10 tablet drawn 1.63 times larger (784 x 490 dp): 24.5 dp under a 16:9 picture, the line in all of it
        assertPlace(InfoPlace.Foot(49), place(1568, 980, wide))
        // ... and beside a 4:3 one 65 dp either side: the columns
        assertPlace(InfoPlace.Split(130, 130), place(1568, 980, fourThirds))
        // a phone's picture at 80 %: black all round, the bars beside it the wider
        assertPlace(InfoPlace.Split(416, 416), place(1600, 720, fourThirds, scale = 0.8f))
    }

    @Test
    fun aPictureThatFillsTheScreenHasTheLineOverItsFoot() {
        val over = InfoPlace.Foot(112)
        assertPlace(over, place(1600, 720, fourThirds, Settings.STRETCH))
        assertPlace(over, place(1600, 720, fourThirds, Settings.CROP))
        assertPlace(over, place(1600, 720, fourThirds, scale = 1.5f))
        // bars too small for a column or a line: 16:9 at 110 % leaves 48 dp beside it
        assertPlace(over, place(1600, 720, wide, scale = 1.1f))
        // a screen of the picture's own shape
        assertPlace(over, place(1280, 720, wide))
    }
}
