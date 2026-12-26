package com.fpvdroid.app

import org.junit.Assert.assertEquals
import org.junit.Test

class SoundClockTest {
    @Test fun slewLimitUsesTheConfiguredInputBlockDuration() {
        val clock = SoundClock(480)
        clock.heard(0, 1_000_000_000)
        assertEquals(1_000_000_000L, clock.aheadNs)
        // 100 us of drift, but a 480-sample block permits only 10 us of correction.
        clock.heard(10_000_000, 1_010_100_000)
        assertEquals(1_000_010_000L, clock.aheadNs)
    }
}
