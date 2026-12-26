package com.fpvdroid.app

import android.content.res.Resources
import kotlin.math.roundToInt

/**
 * What a USB check says in plain words: how each of the [rates] did (those begun, of [UsbCheck.RATES]), then what to do.
 * [hot]: Android called the phone hot meanwhile; [combine]: both antennas were combined; [link]: what is wrong with the
 * link as it ends, in words (null: nothing).
 */
internal class UsbVerdict(private val res: Resources, private val rates: List<RateCheck>, private val hot: Boolean = false,
                          private val combine: Boolean = false, private val link: String? = null) {
    private val breaks = rates.sumOf { r -> r.breaks + r.parts.sumOf { it.portResets }.toInt() }

    fun words(): String = (rates.map(::rate) + listOfNotNull(
        if (breaks > 0) res.getQuantityString(R.plurals.usb_check_breaks, breaks, breaks) else null,
        rateAdvice(), phoneAdvice(), link,
        if (hot && rates.any { it.fails }) res.getString(R.string.usb_check_hot) else null)).joinToString(" ")

    private fun rate(r: RateCheck): String = when {
        r.saidSeconds == 0 -> res.getString(if (r.tried) R.string.usb_check_no_data else R.string.usb_check_not_tried, r.msps)
        r.badSeconds > 0 -> res.getString(R.string.usb_check_drops, r.msps, r.badSeconds, r.saidSeconds)
        r.late -> res.getString(R.string.usb_check_late, r.msps, (100.0 * r.stale / r.expected).roundToInt())
        else -> res.getString(R.string.usb_check_no_drops, r.msps, r.saidSeconds)
    }

    /**
     * Which rate to use, or that this takes a picture to say. Nothing, where the check did not get to both, or could not tell of
     * one that matters.
     */
    private fun rateAdvice(): String? {
        if (rates.size < UsbCheck.RATES.size || rates.any { !it.tried }) return null
        if (rates.any { it.unsure }) return res.getString(R.string.usb_check_no_picture)
        val (at40, at20) = rates
        fun less(a: RateCheck, b: RateCheck) = a.seconds > 0 && (b.seconds <= 0 || b.badSeconds > 0 && a.badSeconds * 2 <= b.badSeconds)
        return when {
            at40.carries -> if (breaks == 0) res.getString(R.string.usb_check_use_40) else null
            !at40.fails -> null
            // (what Auto leaves 40 for may still be less than 20 loses)
            at20.carries && at40.autoLeavesS != null && at40.share < at20.share && less(at40, at20) ->
                res.getString(R.string.usb_check_better_at_40)
            at20.carries -> res.getString(R.string.usb_check_use_20)
            !at20.fails -> null
            less(at20, at40) -> res.getString(R.string.usb_check_less, at20.msps)
            less(at40, at20) -> res.getString(R.string.usb_check_less, at40.msps)
            else -> res.getString(R.string.usb_check_neither)
        }
    }

    /** What a phone too slow for a rate can do. */
    private fun phoneAdvice(): String? {
        val slow = rates.lastOrNull { it.phoneSlow } ?: return null
        val slower = UsbCheck.RATES.any { (_, msps) -> msps < slow.msps }
        return res.getString(R.string.usb_check_phone_slow, slow.msps) + when {
            slower -> if (slow.fails) "" else " " + res.getString(R.string.usb_check_phone_slow_rate)
            combine -> " " + res.getString(R.string.usb_check_phone_slow_best)
            else -> ""
        }
    }
}
