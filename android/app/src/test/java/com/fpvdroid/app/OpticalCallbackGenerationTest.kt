package com.fpvdroid.app

import org.junit.Assert.*
import org.junit.Test

class OpticalCallbackGenerationTest {
    @Test fun callbackFromPreviousRunIsRejectedAfterRetryStarts() {
        val generation = OpticalCallbackGeneration()
        val firstRun = generation.begin()
        assertTrue(generation.isCurrent(firstRun))

        generation.invalidate()
        val retry = generation.begin()

        assertNotEquals(firstRun, retry)
        assertFalse(generation.isCurrent(firstRun))
        assertTrue(generation.isCurrent(retry))
    }

    @Test fun callbackIsRejectedAfterRunIsStopped() {
        val generation = OpticalCallbackGeneration()
        val run = generation.begin()

        generation.invalidate()

        assertFalse(generation.isCurrent(run))
    }
}
