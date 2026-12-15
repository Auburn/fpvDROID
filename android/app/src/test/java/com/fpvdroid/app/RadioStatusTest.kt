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
    fun missingStaticNoiseIsConservativelyTreatedAsUnusable() {
        val status = RadioStatus.parse("""{"mode":"watch","video":{"locked":true,"std":"PAL"}}""")
        assertEquals(1.0f, status.video!!.staticNoise, 0.0f)
    }


    @Test
    fun nonFiniteStaticNoiseIsConservativelyTreatedAsUnusable() {
        val nan = RadioStatus.parse("""{"video":{"static_noise":"NaN"}}""")
        val positiveInfinity = RadioStatus.parse("""{"video":{"static_noise":"Infinity"}}""")
        assertEquals(1.0f, nan.video!!.staticNoise, 0.0f)
        assertEquals(1.0f, positiveInfinity.video!!.staticNoise, 0.0f)
    }

    @Test
    fun measuredStaticNoiseAndDecoderEvidenceAreParsed() {
        val low = RadioStatus.parse("""{"video":{"static_noise":0.23,"static_noise_lines":96,"lock":0.82,"fps":59.94,"burst_error_rad":0.22,"sync_snr_db":13.5,"decoded_frames":34}}""")
        val high = RadioStatus.parse("""{"video":{"static_noise":1.7,"static_noise_lines":12,"lock":1.2,"burst_error_rad":-0.4}}""")
        assertEquals(0.23f, low.video!!.staticNoise, 0.0001f)
        assertEquals(96L, low.video!!.staticNoiseLines)
        assertEquals(0.82f, low.video!!.lockFraction, 0.0001f)
        assertEquals(0.22f, low.video!!.burstErrorRad, 0.0001f)
        assertEquals(13.5f, low.video!!.syncSnrDb, 0.0001f)
        assertEquals(34L, low.video!!.decodedFrames)
        assertEquals(-0.4f, high.video!!.burstErrorRad, 0.0001f)
        assertEquals(1.0f, high.video!!.staticNoise, 0.0f)
        assertEquals(12L, high.video!!.staticNoiseLines)
        assertEquals(1.0f, high.video!!.lockFraction, 0.0f)
    }

    @Test
    fun fusionDiagnosticsAreParsedAndSanitized() {
        val status = RadioStatus.parse("""{"fusion":{
            "active":true,"clock_state":"locked","queue_a":3,"queue_b":2,"queue_high_water_a":8,"queue_high_water_b":6,"last_overflow_time_a_ns":123456789,"last_overflow_time_b_ns":0,"counter_scope":"since_fusion_runtime_start","registration_confidence_scope":"last_registration_observation","overflow_a":4,"overflow_b":0,
            "fused_rows":1200,"fallback_a_rows":18,"fallback_b_rows":9,
            "pair_rejections":3,"skew_rejections":2,"mismatch_rejections":1,"invalid_clock_rejections":4,"holdover_rejections":6,
            "fallback_wait_expiries":8,"fallback_without_eligible_source":9,"registration_fallbacks":5,
            "pair_age_a_ms":1.2,"pair_age_b_ms":1.4,"clock_offset_us":3000,"registration_rejections":5,"stale_fallback_rejections":7,
            "pair_skew_us":42.5,"maximum_pair_skew_us":110.0,"clock_drift_ppm":145,
            "clock_uncertainty_valid":true,"clock_uncertainty_us":8.5,"clock_observations":90,
            "registration_valid":true,"registration_confidence":0.82
        }}""")
        val fusion = status.fusion!!
        assertEquals(true, fusion.active)
        assertEquals("locked", fusion.clockState)
        assertEquals(3, fusion.queueA)
        assertEquals(8, fusion.queueHighWaterA)
        assertEquals(6, fusion.queueHighWaterB)
        assertEquals(123456789L, fusion.lastOverflowTimeANs)
        assertEquals("since_fusion_runtime_start", fusion.counterScope)
        assertEquals("last_registration_observation", fusion.registrationConfidenceScope)
        assertEquals(4L, fusion.overflowA)
        assertEquals(1200L, fusion.fusedRows)
        assertEquals(18L, fusion.fallbackARows)
        assertEquals(42.5, fusion.pairSkewUs, 0.001)
        assertEquals(2L, fusion.skewRejections)
        assertEquals(8L, fusion.fallbackWaitExpiries)
        assertEquals(3000.0, fusion.clockOffsetUs, 0.001)
        assertEquals(145.0, fusion.clockDriftPpm, 0.001)
        assertEquals(true, fusion.clockUncertaintyValid)
        assertEquals(0.82f, fusion.registrationConfidence, 0.001f)
    }

    @Test
    fun assemblerAndFrameGateDiagnosticsAreParsedAndSanitized() {
        val fusion = RadioStatus.parse("""{"fusion":{
            "assembler_accepted_rows":242,"assembler_rejected_rows":5,"assembler_invalid_rows":1,
            "assembler_field_start_rejections":3,"assembler_row_order_rejections":1,
            "assembler_published_batches":8,"assembler_completed_fields":1,"assembler_aborted_fields":2,
            "assembler_active_rows":17,"assembler_waiting_for_row_zero":true,"assembler_last_reject":3,
            "frame_gate_forwarded":12,"frame_gate_hidden":2
        }}""").fusion!!
        assertEquals(242L, fusion.assemblerAcceptedRows)
        assertEquals(5L, fusion.assemblerRejectedRows)
        assertEquals(1L, fusion.assemblerInvalidRows)
        assertEquals(3L, fusion.assemblerFieldStartRejects)
        assertEquals(1L, fusion.assemblerRowOrderRejects)
        assertEquals(8L, fusion.assemblerPublishedBatches)
        assertEquals(1L, fusion.assemblerCompletedFields)
        assertEquals(2L, fusion.assemblerAbortedFields)
        assertEquals(17, fusion.assemblerActiveRows)
        assertEquals(true, fusion.assemblerWaitingForRowZero)
        assertEquals(3, fusion.assemblerLastReject)
        assertEquals(12L, fusion.frameGateForwarded)
        assertEquals(2L, fusion.frameGateHidden)

        val sanitized = RadioStatus.parse("""{"fusion":{
            "assembler_accepted_rows":-1,"assembler_active_rows":-2,"assembler_last_reject":99,
            "frame_gate_forwarded":-3
        }}""").fusion!!
        assertEquals(0L, sanitized.assemblerAcceptedRows)
        assertEquals(0, sanitized.assemblerActiveRows)
        assertEquals(3, sanitized.assemblerLastReject)
        assertEquals(0L, sanitized.frameGateForwarded)
    }

    @Test
    fun androidRenderDiagnosticsAreParsedAndRemainOptional() {
        val status = RadioStatus.parse("""{"render":{
            "frames_posted":120,"render_submissions":80,"swap_successes":78,
            "swap_failures":2,"surface_ready":true,"last_swap_error":12299
        }}""")
        val render = status.render!!
        assertEquals(120L, render.framesPosted)
        assertEquals(80L, render.renderSubmissions)
        assertEquals(78L, render.swapSuccesses)
        assertEquals(2L, render.swapFailures)
        assertEquals(true, render.surfaceReady)
        assertEquals(12299, render.lastSwapError)
        assertEquals(null, RadioStatus.parse("""{"mode":"watch"}""").render)
    }

    @Test
    fun unavailableAntennaRssiIsNotPresentedAsARealMeasurement() {
        val antennas = RadioStatus.parse("""{"antennas":{"diversity":"fusion","snr_a":-99,"snr_b":24.6,"snr_c":"NaN"}}""").antennas!!
        assertEquals(null, antennas.snrA)
        assertEquals(24.6, antennas.snrB!!, 0.001)
        assertEquals(null, antennas.snrC)
    }

    @Test
    fun missingAntennaRssiAndContributionRemainUnavailable() {
        val status = RadioStatus.parse("""{"antennas":{"diversity":"fusion"},"fusion":{"active":true}}""")
        assertEquals(null, status.antennas!!.snrA)
        assertEquals(null, status.antennas!!.snrB)
        assertEquals(null, status.fusion!!.contributionAPercent)
        assertEquals(null, status.fusion!!.contributionBPercent)
    }

    @Test
    fun fusionContributionPercentagesUseMeasuredOutputPixels() {
        val fusion = RadioStatus.parse("""{"fusion":{"active":true,"fused_a_pixels":650,"fused_b_pixels":350,"fallback_a_pixels":100,"fallback_b_pixels":100,"window_a_pixels":750,"window_b_pixels":450,"contribution_window_ms":1000}}""").fusion!!
        assertEquals(750.0, fusion.contributionAPixels, 0.001)
        assertEquals(450.0, fusion.contributionBPixels, 0.001)
        assertEquals(62.5, fusion.contributionAPercent!!, 0.001)
        assertEquals(1000L, fusion.contributionWindowMs)
        assertEquals(37.5, fusion.contributionBPercent!!, 0.001)
    }

    @Test
    fun antennaRssiUsesTheNativeUnavailableFloorExactly() {
        val antennas = RadioStatus.parse("""{"antennas":{"snr_a":-90.0,"snr_b":-89.9,"snr_c":-99.0}}""").antennas!!
        assertEquals(null, antennas.snrA)
        assertEquals(-89.9, antennas.snrB!!, 0.001)
        assertEquals(null, antennas.snrC)
    }

    @Test
    fun absentFusionDiagnosticsRemainOptional() {
        assertEquals(null, RadioStatus.parse("""{"mode":"watch"}""").fusion)
    }

    @Test
    fun unknownFusionClockStateFailsClosedToUnlocked() {
        val fusion = RadioStatus.parse("""{"fusion":{"active":true,"clock_state":"broken"}}""").fusion!!
        assertEquals("unlocked", fusion.clockState)
    }
}
