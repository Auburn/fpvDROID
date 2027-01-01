package com.fpvdroid.app

/**
 * IDs matching native fpvos::AirSetId (native/fpvos/air_settings.h) and capability bits matching
 * ar8030::kCam* / kAir* (native/ar8030/osd.h).
 */
internal object FpvosAirSet {
    const val ROTATE = 0
    const val SCENE = 1
    const val EV = 2
    const val WB = 3
    const val SATURATION = 4
    const val CONTRAST = 5
    const val SHARPNESS = 6
    const val DNR = 7
    const val FOCUS = 8
    const val EXPOSURE = 9
    const val FLICKER = 10
    const val KBPS = 11
    const val STRATEGY = 12

    // Capability bits (ar8030::kCam* / kAir*)
    const val CAM_ROTATE = 0x001
    const val CAM_SCENE = 0x002
    const val CAM_EV = 0x004
    const val CAM_WB = 0x008
    const val CAM_WB_LOCK = 0x010
    const val CAM_SAT = 0x020
    const val CAM_CONTRAST = 0x040
    const val CAM_SHARPNESS = 0x080
    const val CAM_3DNR = 0x100
    const val CAM_FOCUS = 0x200
    const val AIR_MAXEXP = 0x400
    const val AIR_FLICKER = 0x800
    const val AIR_PWR400 = 0x1000

    private val ALL_POWERS = listOf(25, 100, 150, 200, 316, 400, 500, 1000, 2000, 4000)

    /** Power levels in mW offered for [model] and its reported capabilities (matching fpvos::air_power_offer). */
    fun offerPowers(model: String, fine: Boolean, pwr400: Boolean): List<Int> {
        if (model.isEmpty()) return listOf(0, 25, 100, 150, 200)
        val gt = model.contains("GT Pro")
        val can = when {
            gt -> 34
            model.contains("P1 Air") -> 23
            model.contains("Draco") -> 28
            model.contains("Ascent Lite+") -> 26
            model.contains("Ascent Lite") -> 19
            else -> 0
        }
        val known = can > 0 || model.contains("Nexus X5")
        val most = when {
            can == 19 -> 100
            can == 23 || !known -> 200
            gt -> 4000
            else -> 500
        }
        return buildList {
            add(0)  // Keep
            for (mw in ALL_POWERS) {
                if (mw > most) break
                val isFine = mw == 150 || mw == 316
                val isPwr400 = mw == 400
                val isGt = mw >= 1000
                if ((isFine || (mw == 200 && known)) && !fine) continue
                if (isPwr400 && (!fine || !pwr400)) continue
                if (isGt && !fine) continue
                add(mw)
            }
        }
    }
}
