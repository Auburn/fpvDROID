package com.fpvdroid.app

import android.media.MediaCodecInfo
import android.media.MediaCodecList
import android.media.MediaFormat
import java.math.BigDecimal

internal const val DEFAULT_DVR_BITRATE = 6_000_000

/** [title]: its name (a string resource). */
enum class DvrQuality(val title: Int) {
    SPACE_SAVING(R.string.dvr_quality_low), BALANCED(R.string.dvr_quality_balanced), BEST(R.string.dvr_quality_best),
    CUSTOM(R.string.dvr_quality_custom)
}

/** The clip snapshots the user's choice. Resolve a preset only after the raster and codec
 * are known: an AVC retry can need a different target from the rejected HEVC candidate. */
data class DvrBitrate(val quality: DvrQuality, val custom: Int) {
    internal fun target(output: DvrFormat, encoder: DvrEncoder): Int? {
        if (quality == DvrQuality.CUSTOM) return custom.takeIf { it in encoder.bitrates }
        val row = recordingRates[output] ?: return null
        val rates = when (encoder.mime) {
            MediaFormat.MIMETYPE_VIDEO_HEVC -> row.hevc
            MediaFormat.MIMETYPE_VIDEO_AVC -> row.avc
            else -> return null
        }
        val mbps = when (quality) {
            DvrQuality.SPACE_SAVING -> rates.low
            DvrQuality.BALANCED -> rates.balanced
            DvrQuality.BEST -> rates.best
            DvrQuality.CUSTOM -> error("Custom bitrate handled above")
        }
        return (mbps * 1_000_000).coerceIn(encoder.bitrates)
    }
}

private data class Rates(val low: Int, val balanced: Int, val best: Int)
private data class CodecRates(val hevc: Rates, val avc: Rates)

// Whole Mb/s. Reproduce with scripts/dvr-bitrates.mjs against the pinned AndroidX data
// in docs/development.md.
private val recordingRates = mapOf(
    DvrFormat(768, 576, 50) to CodecRates(Rates(4, 8, 14), Rates(5, 9, 15)),
    DvrFormat(1024, 576, 50) to CodecRates(Rates(4, 9, 17), Rates(5, 10, 19)),
    DvrFormat(646, 484, 60) to CodecRates(Rates(4, 7, 13), Rates(4, 8, 14)),
    DvrFormat(640, 480, 60) to CodecRates(Rates(4, 7, 13), Rates(4, 8, 14)),
    DvrFormat(860, 484, 60) to CodecRates(Rates(4, 8, 16), Rates(5, 9, 17)),
    DvrFormat(864, 480, 60) to CodecRates(Rates(4, 8, 15), Rates(5, 9, 17)),
    DvrFormat(960, 720, 60) to CodecRates(Rates(5, 10, 19), Rates(6, 12, 22)),
    DvrFormat(1280, 720, 60) to CodecRates(Rates(6, 11, 22), Rates(7, 14, 26)),
    DvrFormat(720, 536, 90) to CodecRates(Rates(5, 9, 18), Rates(6, 11, 20)),
    DvrFormat(720, 528, 90) to CodecRates(Rates(5, 9, 18), Rates(6, 11, 20)),
    DvrFormat(720, 536, 60) to CodecRates(Rates(4, 8, 15), Rates(5, 9, 16)),
    DvrFormat(720, 528, 60) to CodecRates(Rates(4, 8, 15), Rates(5, 9, 16)),
    DvrFormat(1920, 1080, 30) to CodecRates(Rates(6, 12, 23), Rates(8, 15, 29)),
)

internal fun bitrateMbps(bits: Int): String = BigDecimal.valueOf(bits.toLong(), 6).stripTrailingZeros().toPlainString()

/** Store bits/s exactly as required by MediaFormat. Decimal Mb/s is only the user-facing unit. */
internal fun parseBitrateMbps(text: String): Int? {
    val decimal = text.trim().replace(',', '.')
    if (decimal.any { it !in '0'..'9' && it != '.' }) return null
    return try {
        decimal.toBigDecimalOrNull()?.movePointRight(6)?.intValueExact()?.takeIf { it > 0 }
    } catch (_: ArithmeticException) { null }
}

/**
 * What a clip is of: the picture the decoder draws, [width] x [height] at [fps] pictures a second, for the status's
 * "std" names in [names] (RadioStatus.Video.std: an analog standard, or the HDZero modes of that raster and rate,
 * native/dsp/hdz/mode.h). [title] is how the menu says it.
 */
enum class DvrFeed(val title: String, val width: Int, val height: Int, val fps: Int, private vararg val names: String) {
    NTSC("NTSC", 720, 484, 60, "NTSC"),
    PAL("PAL", 720, 576, 50, "PAL"),
    HDZERO_720P60("HDZero 720p60", 960, 720, 60, "HDZero 720p60", "HDZero 960x720p60"),
    HDZERO_540P90("HDZero 540p90", 720, 536, 90, "HDZero 540p90", "HDZero 540p90 crop"),
    HDZERO_540P60("HDZero 540p60", 720, 536, 60, "HDZero 540p60"),
    HDZERO_1080P30("HDZero 1080p30", 1440, 1080, 30, "HDZero 1080p30");

    val hdzero: Boolean get() = this != NTSC && this != PAL

    /**
     * The clip's rasters, in the order they are tried, for a picture shown at 16:9 ([wide]) or 4:3. Square pixels, so
     * that no player or editor has to read an aspect from the file: the decoder's lines as they are, and across the
     * width that gives the picture's shape (dvr_resample.h). Analog's 720 samples a line are resampled to it. Some
     * encoders take only a raster of 16s: NTSC's 480 lines leave out the outermost two at each edge, the picture then
     * 0.8 % narrow (4:3) or 0.4 % wide (16:9); HDZero 540's 528 the outermost four. An HDZero picture's pixels are
     * already square where it is shown at its own shape (720p60 at 4:3, the 540 modes, always 4:3); the rest are
     * widened as the goggles show them (720p60 at 16:9, 1080p30, always 16:9).
     */
    fun sizes(wide: Boolean): List<DvrFormat> = when (this) {
        PAL -> listOf(DvrFormat(if (wide) 1024 else 768, height, fps))
        NTSC -> listOf(DvrFormat(if (wide) 860 else 646, height, fps), DvrFormat(if (wide) 864 else 640, 480, fps))
        HDZERO_720P60 -> listOf(DvrFormat(if (wide) 1280 else width, height, fps))
        HDZERO_540P90, HDZERO_540P60 -> listOf(DvrFormat(width, height, fps), DvrFormat(width, 528, fps))
        HDZERO_1080P30 -> listOf(DvrFormat(1920, height, fps))
    }

    companion object {
        /** The feed the status's "std" names; null: none a clip is made of (or nothing locked). */
        fun named(std: String) = entries.firstOrNull { std in it.names }
        /** The feeds of a channel: HDZero's modes, or analog's standards. */
        fun of(hdzero: Boolean) = entries.filter { it.hdzero == hdzero }
    }
}

/** A clip's raster, its pixels square, and its pictures a second. */
data class DvrFormat(val width: Int, val height: Int, val fps: Int) {
    internal fun mediaFormat(mime: String, bitrate: Int? = null) = MediaFormat.createVideoFormat(mime, width, height).apply {
        setInteger(MediaFormat.KEY_COLOR_FORMAT, MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface)
        if (bitrate != null) setInteger(MediaFormat.KEY_BIT_RATE, bitrate)
        setInteger(MediaFormat.KEY_FRAME_RATE, fps)
        setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 1)
        setInteger(MediaFormat.KEY_MAX_B_FRAMES, 0)
    }

    companion object {
        /** Every raster a clip may have. */
        val all = DvrFeed.entries.flatMap { feed -> listOf(false, true).flatMap { wide -> feed.sizes(wide) } }.distinct()
    }
}

data class DvrEncoder(val name: String, val bitrates: IntRange, val mime: String)
internal data class DvrCandidate(val output: DvrFormat, val encoder: DvrEncoder, val bitrate: Int)

internal object DvrEncoders {
    private val types = listOf(MediaFormat.MIMETYPE_VIDEO_HEVC, MediaFormat.MIMETYPE_VIDEO_AVC)

    /** Try the exact raster then the crop of 16s within each codec family. Codec startup also walks
     * this list, since a vendor can advertise a format and still reject configure() or start(). */
    fun candidates(formats: Map<DvrFormat, List<DvrEncoder>>, feed: DvrFeed, wide: Boolean,
                   policy: DvrBitrate): List<DvrCandidate> =
        types.flatMap { mime -> feed.sizes(wide).flatMap { size ->
            formats[size].orEmpty().filter { it.mime == mime }.mapNotNull { encoder ->
                policy.target(size, encoder)?.let { DvrCandidate(size, encoder, it) }
            }
        } }

    /** A clip can be made of each of [feeds]. */
    fun supports(formats: Map<DvrFormat, List<DvrEncoder>>, feeds: List<DvrFeed>, wide: Boolean, policy: DvrBitrate) =
        feeds.all { candidates(formats, it, wide, policy).isNotEmpty() }

    val byFormat: Map<DvrFormat, List<DvrEncoder>> by lazy {
        val codecs = MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos.filter {
            it.isEncoder && it.isHardwareAccelerated && !it.isAlias
        }
        buildMap {
            for (output in DvrFormat.all) {
                val matching = types.flatMap { mime -> codecs.mapNotNull { codec ->
                    if (mime !in codec.supportedTypes) return@mapNotNull null
                    val caps = codec.getCapabilitiesForType(mime)
                    val video = caps.videoCapabilities ?: return@mapNotNull null
                    if (MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface in caps.colorFormats &&
                        video.areSizeAndRateSupported(output.width, output.height, output.fps.toDouble()) &&
                        caps.isFormatSupported(output.mediaFormat(mime))) {
                        DvrEncoder(codec.name, video.bitrateRange.lower..video.bitrateRange.upper, mime)
                    } else null
                } }
                if (matching.isNotEmpty()) put(output, matching)
            }
        }
    }
}
