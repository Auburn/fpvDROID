package com.fpvdroid.app

import org.junit.Assert.assertEquals
import org.junit.Test

/** Which clips "Keep recordings" deletes ([oldestBeyond]): the oldest first, until the rest fit; never the newest. */
class DvrKeepTest {
    private val gb = 1_000_000_000L
    private fun clip(id: Long, gbs: Double, added: Long, name: String = "fpvDROID-$id.mp4") =
        SavedClip(id, (gbs * gb).toLong(), millis = 0, added = added, name = name)
    private fun ids(clips: List<SavedClip>) = clips.map { it.id }

    @Test
    fun theOldestGoUntilTheRestFit() {
        // given out of order: the age is the time added, not the order MediaStore lists them in
        val clips = listOf(clip(3, 4.0, 300), clip(1, 3.0, 100), clip(4, 2.0, 400), clip(2, 5.0, 200))
        assertEquals(emptyList<Long>(), ids(oldestBeyond(clips, 14 * gb)))
        assertEquals(listOf(1L), ids(oldestBeyond(clips, 11 * gb)))
        assertEquals(listOf(1L, 2L), ids(oldestBeyond(clips, 6 * gb)))
        assertEquals(listOf(1L, 2L, 3L), ids(oldestBeyond(clips, 5 * gb)))
    }

    @Test
    fun theNewestIsKeptEvenWhenItAloneIsMore() {
        val clips = listOf(clip(1, 3.0, 100), clip(2, 8.0, 200))
        assertEquals(listOf(1L), ids(oldestBeyond(clips, 5 * gb)))
        assertEquals(emptyList<Long>(), ids(oldestBeyond(listOf(clip(1, 8.0, 100)), 5 * gb)))
        assertEquals(emptyList<Long>(), ids(oldestBeyond(emptyList(), 5 * gb)))
    }

    @Test
    fun allIsNoLimit() {
        assertEquals(emptyList<Long>(), ids(oldestBeyond(listOf(clip(1, 900.0, 100), clip(2, 900.0, 200)), keepBytes(0))))
        assertEquals(20 * gb, keepBytes(20))
    }

    @Test
    fun clipsAddedInTheSameSecondGoByTheirNames() {
        val clips = listOf(clip(7, 2.0, 100, "fpvDROID-20261220-101500-900.mp4"),
            clip(8, 2.0, 100, "fpvDROID-20261220-101500-100.mp4"), clip(9, 2.0, 200))
        assertEquals(listOf(8L), ids(oldestBeyond(clips, 4 * gb)))
    }
}
