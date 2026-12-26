package com.fpvdroid.app

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class VtxAudioPlayerTest {
    @Test fun positiveBacklogSlowsAudioProduction() {
        assertTrue(audioRateCorrectionPpm(3_360, 2_880, 0.0) < 0f)
    }

    @Test fun negativeBacklogSpeedsAudioProduction() {
        assertTrue(audioRateCorrectionPpm(2_400, 2_880, 0.0) > 0f)
    }

    @Test fun integralCorrectionHasTheSameFeedbackDirection() {
        assertTrue(audioRateCorrectionPpm(3_360, 2_880, 5.0) < 0f)
        assertTrue(audioRateCorrectionPpm(2_400, 2_880, -5.0) > 0f)
    }

    @Test fun proportionalTermRespondsMoreStronglyToBacklog() {
        val correction = audioRateCorrectionPpm(3_360, 2_880, 0.0)
        assertTrue("the 0.1 gain should command a 48 ppm correction", correction <= -47.9f && correction >= -48.1f)
    }

    @Test fun staleQueueRecoveryResetsPiWindup() {
        assertEquals(0.0, audioRateIntegralAfterDrop(-175.0, 1L), 0.0)
    }

    @Test fun noDropPreservesPiIntegral() {
        assertEquals(-175.0, audioRateIntegralAfterDrop(-175.0, 0L), 0.0)
    }

    @Test fun correctionIsBounded() {
        assertTrue(audioRateCorrectionPpm(Int.MAX_VALUE, 2_880, -500.0) >= -500f)
        assertTrue(audioRateCorrectionPpm(Int.MIN_VALUE, 2_880, 500.0) <= 500f)
    }

    @Test fun pendingFramesUsePlaybackHeadDeltaFromFlushEpoch() {
        assertEquals(480L, audioTrackPendingFrames(1_440L, 1_060, 100L))
    }

    @Test fun pendingFramesHandlePlaybackHeadWraparound() {
        assertEquals(480L, audioTrackPendingFrames(944L, 0x120, 0xffff_ff50L))
    }

    @Test fun pendingFramesNeverBecomeNegativeWhenHeadAdvancesPastWrites() {
        assertEquals(0L, audioTrackPendingFrames(100L, 250, 100L))
    }

    @Test fun underrunBufferGrowthAddsFiveMillisecondsWithinCapacity() {
        assertEquals(1_200, nextAudioTrackBufferSize(960, 1_920))
    }

    @Test fun underrunBufferGrowthAccountsForEveryMissedUnderrun() {
        assertEquals(1_680, nextAudioTrackBufferSize(960, 1_920, 3))
    }

    @Test fun underrunBufferGrowthCannotOverflowForLargeUnderrunDelta() {
        assertEquals(1_920, nextAudioTrackBufferSize(960, 1_920, Int.MAX_VALUE))
    }

    @Test fun underrunBufferGrowthIgnoresNonPositiveUnderrunDelta() {
        assertEquals(960, nextAudioTrackBufferSize(960, 1_920, 0))
        assertEquals(960, nextAudioTrackBufferSize(960, 1_920, -2))
    }

    @Test fun underrunBufferGrowthStopsAtAllocatedCapacity() {
        assertEquals(1_920, nextAudioTrackBufferSize(1_800, 1_920))
        assertEquals(1_920, nextAudioTrackBufferSize(1_920, 1_920))
    }
}
