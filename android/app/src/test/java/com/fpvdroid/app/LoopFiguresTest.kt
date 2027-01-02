package com.fpvdroid.app

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/** What a latency test's trips round the loop come to ([LoopFigures]). */
class LoopFiguresTest {
    @Test
    fun tripsComeToTheirMedianAndSpread() {
        val f = LoopFigures.of((1..100).map { 30.0 + it / 10.0 }.shuffled(), forced = 2, seconds = 20.0)
        assertEquals(100, f.trips)
        assertEquals(35.1, f.medianMs, 1e-9)
        assertEquals(30.6, f.p5Ms, 1e-9)
        assertEquals(39.6, f.p95Ms, 1e-9)
        assertEquals(30.1, f.minMs, 1e-9)
        assertEquals(40.0, f.maxMs, 1e-9)
        assertEquals(35.05, f.meanMs, 1e-9)
        assertTrue(f.line().startsWith("100 trips in 20 s: median 35.1, mean "))
        assertTrue(f.line().endsWith(", 5% 30.6, 95% 39.6, fastest 30.1, slowest 40.0; 2 turns forced"))
    }

    @Test
    fun noTripsAreZeros() {
        val f = LoopFigures.of(emptyList(), forced = 40, seconds = 20.0)
        assertEquals(0, f.trips)
        assertEquals(0.0, f.medianMs, 0.0)
        assertEquals(0.0, f.maxMs, 0.0)
    }
}
