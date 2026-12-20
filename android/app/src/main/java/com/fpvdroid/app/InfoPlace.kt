package com.fpvdroid.app

import kotlin.math.floor
import kotlin.math.min
import kotlin.math.roundToInt

/** A rectangle on the screen, px from its top left. */
internal data class Box(val left: Float, val top: Float, val right: Float, val bottom: Float)

/**
 * Where the picture lies on a screen of [w] x [h] px, laid out by [view] and shown once: as the native screen lays it
 * out (layout() in native/render/video_renderer.cpp). It may reach past the screen (Crop, a size over 100 %). (With
 * goggles the screen shows two pictures, which this does not place: the info section is away then.)
 */
internal fun pictureBox(w: Float, h: Float, view: ViewOpts): Box {
    var pw = w
    var ph = h
    if (view.fit != Settings.STRETCH && w > 0 && h > 0 && view.aspect > 0) {
        val screenWider = w / h > view.aspect
        // Fit: the screen's short side limits the picture; Crop: its long side does
        if ((view.fit == Settings.FIT) == screenWider) pw = h * view.aspect else ph = w / view.aspect
    }
    pw *= view.scale
    ph *= view.scale
    return Box((w - pw) / 2, (h - ph) / 2, (w + pw) / 2, (h + ph) / 2)
}

/**
 * Where the info section lies ([InfoLine]): on the screen's black beside the picture, wherever the bars it leaves are
 * large enough; over the picture's foot only where there are none.
 */
internal sealed interface InfoPlace {
    /** Both bars beside the picture, [left] and [right] px wide: the channel's column in the one, the link's in the other. */
    data class Split(val left: Int, val right: Int) : InfoPlace

    /** One bar beside the picture, [width] px wide (the left one, or with [right] the right one): both columns in it. */
    data class Side(val width: Int, val right: Boolean) : InfoPlace

    /**
     * A line along the foot of the screen, [height] px high: in the bar under the picture (as much of it as a line
     * takes), or over the picture's foot where no bar holds it.
     */
    data class Foot(val height: Int) : InfoPlace

    companion object {
        /** A line takes a bar this high (dp): its words. A column takes one this wide. */
        const val FOOT_MIN_DP = 24f
        const val SIDE_MIN_DP = 60f

        /**
         * The place on a screen of [w] x [h] px ([density]: px a dp) whose picture is at [picture], clear of a camera
         * cutout's share of the screen's ends and foot ([cutLeft], [cutRight], [cutBottom], px).
         *
         * Both bars beside the picture where both are wide enough; else a line under it where that bar is high
         * enough; else both columns in the one bar beside it that is wide enough (a cutout takes the other); else the
         * line over the picture.
         */
        fun of(w: Int, h: Int, picture: Box, cutLeft: Int, cutRight: Int, cutBottom: Int, density: Float): InfoPlace {
            // (rounded down: not a pixel of the section on the picture)
            val foot = floor(h - picture.bottom).toInt() - cutBottom
            val left = floor(picture.left).toInt() - cutLeft
            val right = floor(w - picture.right).toInt() - cutRight
            val line = (InfoLine.ROW_DP * density).roundToInt()
            val side = SIDE_MIN_DP * density
            return when {
                left >= side && right >= side -> Split(left, right)
                foot >= FOOT_MIN_DP * density -> Foot(min(foot, line))
                left >= side -> Side(left, right = false)
                right >= side -> Side(right, right = true)
                else -> Foot(line)
            }
        }
    }
}

/**
 * What the info section keeps clear of, px: a camera cutout's share of the screen's ends ([cutLeft], [cutRight]) and of
 * its foot ([cutBottom]), and the status line's row along the top ([top]: a column without the Record button stops
 * under it; the button is level with the row's top, [statusTop], and the status line ends short of it).
 */
internal data class InfoFrame(val cutLeft: Int = 0, val cutRight: Int = 0, val cutBottom: Int = 0, val top: Int = 0,
                              val statusTop: Int = 0)
