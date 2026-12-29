package com.fpvdroid.app

import org.junit.Assert.assertEquals
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35])
class RadioStatusTest {
    @Test
    fun scanPilotParsesSnapshotId() {
        val status = RadioStatus.parse(
            """{"pilots":[{"mhz":5769,"kind":"analog","name":"R4","std":"PAL","snr":24,"age_s":0,"pic":17}]}"""
        )

        assertEquals(17L, status.pilots.single().picId)
    }

    @Test
    fun scanPilotWithoutSnapshotIdDefaultsToZero() {
        val status = RadioStatus.parse(
            """{"pilots":[{"mhz":5769,"kind":"analog","name":"R4","std":"PAL","snr":24,"age_s":0}]}"""
        )

        assertEquals(0L, status.pilots.single().picId)
    }
}
