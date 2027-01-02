package com.fpvdroid.app

import android.graphics.Bitmap
import java.nio.ByteBuffer

/**
 * The stills of what a scan found, for the Channel tab's tiles: read from the radio once each, by the number its status has
 * for it ([RadioStatus.Pilot.still]), and held while the status does. (A copy of 170 KB: no work for another thread.)
 */
internal class ScanStills(private val engine: Engine) {
    private var held = emptyMap<Long, Bitmap>()

    /** The stills that the status just read has the numbers [ids] of. */
    fun of(ids: List<Long>): Map<Long, Bitmap> {
        held = buildMap { for (id in ids) (held[id] ?: read(id))?.let { put(id, it) } }
        return held
    }

    private fun read(id: Long): Bitmap? {
        val px = (if (id == 0L) null else engine.still(id)) ?: return null
        return Bitmap.createBitmap(WIDTH, px.size / (4 * WIDTH), Bitmap.Config.ARGB_8888).apply {
            copyPixelsFromBuffer(ByteBuffer.wrap(px))
        }
    }

    companion object {
        /** native/dsp/still.h, kStillWidth */
        const val WIDTH = 240
    }
}
