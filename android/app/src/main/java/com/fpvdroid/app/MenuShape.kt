package com.fpvdroid.app

import android.content.res.Configuration
import kotlin.math.max
import kotlin.math.min

/**
 * How the menu fills a screen: a compact group in the middle of a phone's, or the whole of a tablet's. Sizes in dp.
 * [railShare]: the rail's part of the width, where that is more than [MenuView.RAIL_DP]; [tileMax]: the channel tiles
 * are no higher than this; [rowWeight]: each setting's part of the height its page has to spare.
 */
enum class MenuShape(val maxWidth: Float, val maxHeight: Float, val railShare: Float, val tileMax: Float,
                     val rowWeight: Float) {
    PHONE(1010f, 470f, 0f, 84f, 0f),
    TABLET(1460f, Float.POSITIVE_INFINITY, 0.36f, 140f, 1f);

    companion object {
        /** A screen whose shorter side is this long (dp) is a tablet's. */
        const val TABLET_FROM_DP = 600
        /** A phone's menu has room for all its words down to this wide (dp). */
        const val LEAST_WIDTH_DP = 760f

        fun of(screen: Configuration) = if (screen.smallestScreenWidthDp >= TABLET_FROM_DP) TABLET else PHONE
    }
}

/** How much larger than on a phone everything is drawn on [screen] ([drawLargerOnATablet]): up to 1.2 on a tablet. */
fun uiScale(screen: Configuration): Float =
    (screen.smallestScreenWidthDp.toFloat() / MenuShape.TABLET_FROM_DP).coerceIn(1f, 1.2f)

/**
 * How much larger than on a phone the rail's tabs may be on [screen], where the preview leaves them the room: as much
 * as has the phone's menu fill the screen, with some room above and below, up to twice.
 */
fun tabScale(screen: Configuration): Float = min(
    (screen.smallestScreenWidthDp - 32f) / MenuShape.PHONE.maxHeight,
    max(screen.screenWidthDp, screen.screenHeightDp) / MenuShape.LEAST_WIDTH_DP,
).coerceIn(1f, 2f)
