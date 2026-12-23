package com.fpvdroid.app

import android.content.Context
import kotlin.math.roundToInt

/** Between the figures on a line of the status, the Signal tab or the DVR tab. */
internal const val SEP = " · "

/** What the adapter and the radio are doing, put into the app's words (strings.xml): the lines made of several. */
internal class StatusWords(private val ctx: Context) {
    private fun str(id: Int): String = ctx.getString(id)

    /** The adapter's state; [UsbLink.State.RUNNING] says nothing here: what the radio is doing does. */
    fun link(link: UsbLink): MenuState = when (link.state) {
        UsbLink.State.NO_ADAPTER -> said(Tone.IDLE, R.string.status_no_adapter, str(R.string.status_no_adapter_detail))
        UsbLink.State.PERMISSION -> said(Tone.BUSY, R.string.status_permission, str(R.string.status_permission_detail))
        UsbLink.State.DENIED ->
            said(Tone.WARN, R.string.status_denied, str(R.string.status_denied_detail), R.string.status_denied_action)
        UsbLink.State.SWITCHING -> said(Tone.BUSY, R.string.status_switching, str(R.string.status_switching_detail))
        UsbLink.State.OPENING ->
            said(Tone.BUSY, R.string.status_opening, link.message.ifEmpty { str(R.string.status_opening_detail) })
        UsbLink.State.REOPENING ->
            said(Tone.BUSY, R.string.status_reopening, link.message.ifEmpty { str(R.string.status_reopening_detail) })
        UsbLink.State.WAITING -> said(Tone.WARN, R.string.status_waiting, link.message, R.string.status_waiting_action)
        UsbLink.State.FAILED -> said(Tone.ERROR, R.string.status_failed, link.message, R.string.status_try_again)
        // (asked for USB 3 before and back without it: only plugging it in again makes the adapter try once more,
        // which is what has brought a good cable's link back; trying again from here would change nothing)
        UsbLink.State.USB2 -> if (link.switchSpent) said(Tone.WARN, R.string.status_usb2, str(R.string.status_usb2_replug))
            else said(Tone.WARN, R.string.status_usb2, str(R.string.status_usb2_detail), R.string.status_try_again)
        UsbLink.State.RUNNING -> MenuState()
    }

    private fun said(tone: Tone, headline: Int, detail: String, action: Int? = null) =
        MenuState(tone, str(headline), detail, action?.let { str(it) })

    /** What is watched: "HDZero R4 · 5769 MHz"; [name]: the channel's (null: on none, by its frequency alone). */
    fun channel(name: String?, mhz: Double, hdzero: Boolean): String =
        (if (hdzero) str(R.string.system_hdzero) + " " else "") +
            listOfNotNull(name, ctx.getString(R.string.mhz, mhz.roundToInt())).joinToString(SEP)   // finite: RadioStatus

    /** The picture on screen: "NTSC · black and white · 60 fps · 27 dB". [usb2]: on a USB 2 link, which is then why. */
    fun picture(v: RadioStatus.Video, snrDb: Double?, usb2: Boolean): String = listOfNotNull(
        v.std,
        if (v.colour) null else str(if (usb2) R.string.status_black_and_white_usb2 else R.string.status_black_and_white),
        ctx.getString(R.string.status_fps, v.fps),
        snrDb?.let { ctx.getString(R.string.status_db, it) },
    ).joinToString(SEP)

    /** The figures at the foot of the Signal tab: the radio's line, [delay]'s where there is a picture, the antennas'. */
    fun figures(st: RadioStatus, delay: PictureDelay?): String {
        val streaming = st.watchMsps > 0
        val usb = listOfNotNull(
            str(if (st.usb3) R.string.stats_usb3 else R.string.stats_usb2),
            if (streaming) ctx.getString(R.string.stats_rate, st.watchMsps) else null,
        ).joinToString(SEP)
        val radio = listOfNotNull(
            if (st.fallback) usb + " " + str(R.string.stats_fallback) else usb,
            if (streaming && st.gainAuto) ctx.getString(R.string.stats_gain, st.gainDb) else null,
            ctx.getString(R.string.stats_processing, st.load * 100),
            ctx.getString(R.string.stats_dropped, st.streamDropped + st.queueDropped + st.decodeDropped),   // anywhere on the way
            ctx.resources.getQuantityString(R.plurals.stats_restarts, st.restarts.toInt(), st.restarts),
        ).joinToString(SEP)
        return listOfNotNull(radio, delay?.let { pictureDelay(it) }, st.antennas?.let { antennas(it, st.hdzero) }).joinToString("\n")
    }

    /** Both antennas and what is made of the two. */
    private fun antennas(a: RadioStatus.Antennas, hdzero: Boolean): String {
        val use = when (a.diversity) {
            // (HDZero combines carrier by carrier, in its decoder: there is no figure for the two together)
            Diversity.COMBINE -> if (hdzero) str(R.string.stats_combined) else ctx.getString(R.string.stats_together, a.snrC)
            Diversity.BEST -> str(if (a.active == 1) R.string.stats_using_b else R.string.stats_using_a)
        }
        return ctx.getString(R.string.stats_antennas, a.snrA, a.snrB) + SEP + use
    }

    /** How old the picture is on screen, as far along as the display lets it be measured; null: nothing measured. */
    private fun pictureDelay(d: PictureDelay): String? {
        val (ends, words) = d.shown?.let { it to R.string.picture_delay }
            ?: d.expected?.let { it to if (d.front) R.string.picture_delay_front else R.string.picture_delay }
            ?: d.queued?.let { it to R.string.picture_delay_queued }
            ?: return null
        val hz = if (d.refreshHz > 0) SEP + ctx.getString(R.string.picture_delay_display, d.refreshHz) else ""
        return ctx.getString(words, ends.topMs, ends.bottomMs) + hz
    }
}
