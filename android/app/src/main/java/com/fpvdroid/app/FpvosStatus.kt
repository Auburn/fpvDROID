package com.fpvdroid.app

import android.content.Context

/** What the menu shows of an fpvOS air unit ([RadioStatus.Fpvos]). */
internal class FpvosStatus(private val context: Context, private val s: Settings) {
    /** The adapter's clock was asked narrow (debug: FPVOS_NB=1), for the status line. */
    var adapterNarrow = false
    /** The channel the air unit was told to go to (MHz; 0: none); kept once it is heard there. */
    var movingTo = 0

    fun state(f: RadioStatus.Fpvos?): MenuState {
        if (f == null) return MenuState(Tone.BUSY, str(R.string.fpvos_starting), str(R.string.fpvos_starting_detail))
        val channel = if (f.mhz > 0) context.getString(R.string.fpvos_channel, FpvosChannels.name(f.mhz))
            else str(R.string.system_fpvos)
        val link = f.read?.let {
            listOfNotNull(context.getString(R.string.fpvos_link, it * 100),
                if (f.rate >= 0) context.getString(R.string.fpvos_mcs, f.rate) else null).joinToString(" ")
        }
        val air = airUnit(f)
        val rates = (listOfNotNull(link, context.getString(R.string.fpvos_rates, f.mbits, f.fps)) + air).joinToString(" · ")
        val stats = context.getString(R.string.fpvos_stats, rates)
        if (movingTo != 0 && f.live && f.mhz == movingTo) {
            s.fpvosMhz = movingTo
            movingTo = 0
        }
        val hot = (f.temp ?: 0) >= HOT_C
        val summary = when {
            f.bindState == "running" || f.bindLeft > 0 -> context.getString(R.string.fpvos_card_binding, f.bindLeft)
            f.bindState == "ok" -> str(R.string.fpvos_bind_ok_detail)
            f.bindState == "failed" -> str(R.string.fpvos_bind_failed_detail)
            f.foreign && !f.live -> str(R.string.fpvos_foreign)
            f.live || f.state == "linked" -> rates
            else -> str(R.string.fpvos_card_waiting)
        }
        val summaryTone = when {
            f.bindState == "failed" || (f.foreign && !f.live) || hot -> Tone.WARN
            f.bindState == "ok" || f.live -> Tone.LIVE
            else -> Tone.BUSY
        }
        val base = MenuState(
            radioReady = true, listenMhz = f.mhz, stats = stats, locked = f.live,
            bindLeft = f.bindLeft, canBind = f.canBind, airModes = f.modes,
            airModel = f.model, airHas = f.has, airFinePower = f.finePower, airStripsMost = f.stripsMost,
            fpvosSummary = summary, fpvosSummaryTone = summaryTone,
        )
        return when {
            f.bindState == "running" || f.bindLeft > 0 -> base.copy(
                tone = Tone.BUSY, headline = str(R.string.fpvos_binding),
                detail = context.getString(R.string.fpvos_binding_detail, f.bindLeft),
            )
            f.bindState == "ok" -> base.copy(
                tone = Tone.LIVE, headline = str(R.string.fpvos_bind_ok),
                detail = str(R.string.fpvos_bind_ok_detail),
            )
            f.bindState == "failed" -> base.copy(
                tone = Tone.WARN, headline = str(R.string.fpvos_bind_failed),
                detail = str(R.string.fpvos_bind_failed_detail),
            )
            f.state == "error" -> base.copy(
                tone = Tone.WARN, headline = str(R.string.system_fpvos),
                detail = if (f.error.endsWith("is missing")) str(R.string.fpvos_files_missing) else f.error,
                stats = "${f.error}\n$stats",
            )
            f.error.isNotEmpty() -> base.copy(tone = Tone.WARN, headline = channel, detail = f.error)
            f.live -> base.copy(tone = if (hot) Tone.WARN else Tone.LIVE, headline = channel, foot = rates, detail = rates)
            f.foreign -> base.copy(tone = Tone.WARN, headline = channel, detail = str(R.string.fpvos_foreign))
            f.state == "linked" -> base.copy(
                tone = Tone.BUSY, headline = channel,
                detail = (listOf(str(R.string.fpvos_heard)) + air).joinToString(" · "),
            )
            f.state == "listening" -> base.copy(tone = Tone.BUSY, headline = channel, detail = str(R.string.fpvos_looking))
            else -> base.copy(tone = Tone.BUSY, headline = str(R.string.fpvos_starting), detail = str(R.string.fpvos_starting_detail))
        }
    }

    /** What is said of the replies and the air unit. */
    private fun airUnit(f: RadioStatus.Fpvos) = buildList {
        if (f.model.isNotEmpty()) add(f.model)
        add(if (f.narrow > 0) context.getString(R.string.fpvos_replies_narrow_mhz, f.narrow)
            else str(if (adapterNarrow) R.string.fpvos_replies_narrow else R.string.fpvos_replies_wide))
        if (f.lost > 0) add(context.getString(R.string.fpvos_lost, f.lost))
        f.temp?.let {
            val temp = context.getString(R.string.fpvos_temp, it)
            add(if (it >= HOT_C) "$temp ${str(R.string.fpvos_hot)}" else temp)
        }
        val set = when {
            f.power <= 0 -> null
            f.power % 2 == 1 -> context.getString(R.string.fpvos_set_auto, f.power - 1)
            else -> context.getString(R.string.fpvos_set, f.power)
        }
        val dbm = if (f.dbm > 0) context.getString(R.string.fpvos_dbm, f.dbm) else null
        listOfNotNull(dbm, set).takeIf { it.isNotEmpty() }?.let { add(it.joinToString(" ")) }
        if (f.lowPower) add(str(R.string.fpvos_low_power))
    }

    private fun str(id: Int): String = context.getString(id)

    private companion object {
        /** Aligned with tinkerglass-mod-fpvos FPVOS_AIR_WARM_C (88 °C). */
        const val HOT_C = 88
    }
}
