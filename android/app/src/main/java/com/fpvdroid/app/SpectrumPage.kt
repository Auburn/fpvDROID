package com.fpvdroid.app

import android.os.SystemClock
import android.view.Gravity
import android.view.View
import android.widget.HorizontalScrollView
import android.widget.LinearLayout

/**
 * The menu's Spectrum tab, in [page]: whose channels are marked along the top (an analog band, a DJI model or
 * HDZero's band), the graph ([SpectrumView]) under it, and at the foot Sweep and a chip for each thing on the air and each
 * Wi-Fi network. Like the rest of the menu it changes [Settings] itself and tells the [MenuView.Listener] what it did;
 * it knows nothing of the radio. [syncChannel]: the menu's own, for a change the Channel tab shows too (the band, the
 * channel).
 */
internal class SpectrumPage(
    private val page: LinearLayout,
    private val s: Settings,
    private val on: MenuView.Listener,
    private val syncChannel: () -> Unit,
) {
    private val ctx = page.context
    private val system: Segmented
    private val bands: BandPickers
    private val dji: Segmented
    private val frequencyMode: Segmented
    private val correctionText: android.widget.TextView
    private val correctionMinus: PillButton
    private val correctionPlus: PillButton
    private val graph = SpectrumView(ctx).apply { onPick = { pick(it, selectOnly = true) } }
    private val sweepButton = PillButton(ctx, "Sweep").apply { setOnClickListener { on.onSweep(true) } }
    private val sweepText = label(ctx, "", 12.5f, Skin.TEXT_2)
    private val retuneButton = PillButton(ctx, "Retune").apply {
        isEnabled = false
        setOnClickListener { if (selectedRetuneMhz > 0.0) on.onRetune(selectedRetuneMhz) }
    }
    private val retuneText = label(ctx, "", 11.5f, Skin.TEXT_2)
    private var selectedRetuneMhz = 0.0
    private var retuneBusy = false
    private var retuneStatus = ""
    private val chipRow = LinearLayout(ctx).apply { orientation = LinearLayout.HORIZONTAL; gravity = Gravity.CENTER_VERTICAL }
    private var chipsShown: List<Pair<String, Int>>? = null   // name, bars
    private var wifiShown: List<Signal>? = null
    private var analogOnlyAt = -ANALOG_ONLY_MS                // when a digital channel was last picked (uptimeMillis)
    private var state = MenuState()

    init {
        val head = LinearLayout(ctx).apply { orientation = LinearLayout.HORIZONTAL; gravity = Gravity.CENTER_VERTICAL }
        system = Segmented(ctx, ChannelSystem.entries.map { it.label }, s.spectrumSystem.ordinal) { i ->
            replan { s.spectrumSystem = ChannelSystem.entries[i] }
            sync()
        }.apply { label = "Channels" }
        head.addView(system, BandPickers.systemParams(head, ChannelSystem.entries.size))
        head.addView(View(ctx), LinearLayout.LayoutParams(0, 1, 1f))
        // the same band as the Channel tab's: which channels are marked, and (the low band or not) which span is swept
        bands = BandPickers(head, s) { band ->
            replan { s.band = band }
            syncChannel()
        }
        dji = Segmented(ctx, Plans.djiModels, s.djiModel) { i ->
            replan { s.djiModel = i }
            sync()
        }.apply { label = "DJI" }
        head.addView(dji, LinearLayout.LayoutParams(dpi(186f), dpi(BandPickers.ROW_DP)))
        page.addView(head)
        val frequencyRow = LinearLayout(ctx).apply { orientation = LinearLayout.HORIZONTAL; gravity = Gravity.CENTER_VERTICAL }
        frequencyMode = Segmented(ctx, listOf("Channel", "Exact frequency"), if (s.exactFrequencyMode) 1 else 0) { i ->
            s.exactFrequencyMode = i == 1
            if (!s.exactFrequencyMode) {
                s.clearExactFrequency()
                syncChannel()
                on.onTune()
            }
            sync()
        }.apply { label = "Tune" }
        frequencyRow.addView(frequencyMode, LinearLayout.LayoutParams(dpi(190f), dpi(BandPickers.ROW_DP)))
        correctionMinus = PillButton(ctx, "−0.1").apply {
            setOnClickListener { adjustCorrection(-0.1f) }
        }
        frequencyRow.addView(correctionMinus, LinearLayout.LayoutParams(-2, dpi(36f)).apply { marginStart = dpi(8f) })
        correctionText = label(ctx, "Correction +0.0 MHz", 11.5f, Skin.TEXT_2)
        frequencyRow.addView(correctionText, LinearLayout.LayoutParams(0, -2, 1f).apply { marginStart = dpi(8f) })
        correctionPlus = PillButton(ctx, "+0.1").apply {
            setOnClickListener { adjustCorrection(0.1f) }
        }
        frequencyRow.addView(correctionPlus, LinearLayout.LayoutParams(-2, dpi(36f)))
        page.addView(frequencyRow, LinearLayout.LayoutParams(-1, -2).apply { topMargin = dpi(8f) })
        // the graph takes whatever height the card has left (the page fills the card: MenuView.scrolling)
        page.addView(graph, LinearLayout.LayoutParams(-1, 0, 1f).apply { topMargin = dpi(10f) })
        val foot = LinearLayout(ctx).apply { orientation = LinearLayout.HORIZONTAL; gravity = Gravity.CENTER_VERTICAL }
        foot.addView(sweepButton, LinearLayout.LayoutParams(-2, dpi(40f)))
        foot.addView(retuneButton, LinearLayout.LayoutParams(-2, dpi(40f)).apply { marginStart = dpi(8f) })
        foot.addView(sweepText, LinearLayout.LayoutParams(-2, -2).apply { marginStart = dpi(10f) })
        foot.addView(retuneText, LinearLayout.LayoutParams(-2, -2).apply { marginStart = dpi(8f) })
        val chips = HorizontalScrollView(ctx).apply {
            isHorizontalScrollBarEnabled = false
            overScrollMode = View.OVER_SCROLL_NEVER
            addView(chipRow)
        }
        foot.addView(chips, LinearLayout.LayoutParams(0, -2, 1f).apply { marginStart = dpi(12f) })
        page.addView(foot, LinearLayout.LayoutParams(-1, -2).apply { topMargin = dpi(12f) })
    }

    private fun dpi(v: Float) = page.dpi(v)

    /** The tab follows [Settings]: whose channels it marks, the band, the channel being watched. */
    fun sync() {
        val plan = Plans.of(s)
        system.select(s.spectrumSystem.ordinal)
        bands.sync(s.spectrumSystem)
        dji.select(s.djiModel)
        dji.visibility = if (s.spectrumSystem == ChannelSystem.DJI) View.VISIBLE else View.GONE
        graph.plan = plan
        graph.band = s.band
        graph.chosenMhz = if (plan.analog) {
            if (s.exactFrequencyMode && s.exactFrequencyMhz > 0) s.exactFrequencyMhz else s.channelMhz.toDouble()
        } else 0.0
        frequencyMode.select(if (s.exactFrequencyMode) 1 else 0)
        correctionText.text = "Correction %+.1f MHz".format(s.frequencyCorrectionMhz)
        correctionText.visibility = if (s.exactFrequencyMode) View.VISIBLE else View.GONE
        correctionMinus.visibility = if (s.exactFrequencyMode) View.VISIBLE else View.GONE
        correctionPlus.visibility = if (s.exactFrequencyMode) View.VISIBLE else View.GONE
        showChips()
    }

    /** Whose channels are marked changes ([change] keeps it in [Settings]); the listener hears if the span moved. */
    private fun adjustCorrection(delta: Float) {
        val target = s.exactFrequencyMhz
        val low = if (target > 0) maxOf(-Settings.MAX_FREQUENCY_CORRECTION_MHZ, (Settings.MIN_TUNE_MHZ - target).toFloat()) else -Settings.MAX_FREQUENCY_CORRECTION_MHZ
        val high = if (target > 0) minOf(Settings.MAX_FREQUENCY_CORRECTION_MHZ, (Settings.MAX_TUNE_MHZ - target).toFloat()) else Settings.MAX_FREQUENCY_CORRECTION_MHZ
        s.frequencyCorrectionMhz = (s.frequencyCorrectionMhz + delta).coerceIn(low, high)
        correctionText.text = "Correction %+.1f MHz".format(s.frequencyCorrectionMhz)
        if (s.exactFrequencyMode && s.exactFrequencyMhz > 0) on.onTune()
    }

    private fun replan(change: () -> Unit) {
        val was = Plans.of(s).span
        change()
        if (Plans.of(s).span != was) on.onSpectrumSpan()
    }

    /**
     * A found analog chip or graph tap selects a candidate for Retune without tuning. Digital/HDZero picks keep
     * their established manual-tuning/information behaviour.
     */
    private fun pick(spot: Spot, selectOnly: Boolean = false) {
        if (selectOnly && retuneBusy) return
        val hdz = spot.kind == SignalKind.HDZERO || spot.kind == SignalKind.HDZERO_NARROW ||
            (spot.kind == null && spot.digital && s.spectrumSystem == ChannelSystem.HDZERO)
        // Found analog chips and graph taps select a candidate without interrupting the spectrum sweep.
        // A genuine digital-plan hit is not an analog retune candidate. An unclassified carrier
        // well away from that plan's marker can still be analog (the marker is only its nearest label).
        val digitalPlanHit = spot.digital && spot.marker != null &&
            kotlin.math.abs(spot.mhz - spot.marker.mhz) < Channels.SAME_CHANNEL_MHZ / 2.0
        if (selectOnly && spot.kind == null && !hdz && !digitalPlanHit) {
            selectedRetuneMhz = spot.mhz
            // Digital channel plans can place an unclassified analog carrier on a digital marker
            // (which has no analog Channel attached). Snap the marker independently to the nearest
            // analog channel, but retain the exact carrier as the bounded sweep centre.
            val analogChannel = spot.channel ?: Channels.nearest(spot.mhz, s.band, Channels.SAME_CHANNEL_MHZ)
            graph.chosenMhz = analogChannel?.mhz?.toDouble() ?: spot.mhz
            retuneStatus = "Selected %.2f MHz".format(spot.mhz)
            retuneBusy = false
            updateRetuneControls()
            return
        }
        // Digital-chip actions remain manual tune / information actions, not pending analog retune targets.
        if (!selectOnly || spot.digital) clearRetuneSelection()
        // HDZero's channel the signal is on: its block's middle as a sweep measures it, within HDZ_SNAP_MHZ
        val ch = if (hdz) HdzBand.channelAt(spot.mhz, HDZ_SNAP_MHZ) else null
        when {
            ch != null -> s.choose(ch, ch.mhz.toDouble(), hdz = true)
            spot.digital -> {
                analogOnlyAt = SystemClock.uptimeMillis()
                render(state)
                return
            }
            else -> if (s.exactFrequencyMode) s.chooseExactFrequency(spot.mhz, spot.channel)
                else s.choose(spot.channel, spot.mhz, hdz = false)
        }
        syncChannel()
        on.onTune()
    }

    fun clearRetuneSelection() {
        selectedRetuneMhz = 0.0
        retuneStatus = ""
        retuneBusy = false
        graph.sweepPositionMhz = null
        updateRetuneControls()
    }

    /** Called by the activity as the one-shot retune progresses or finishes. */
    fun setRetuneStatus(
        message: String,
        busy: Boolean,
        selectedFrequencyMhz: Double? = null,
        sweepPositionMhz: Double? = null,
    ) {
        retuneStatus = message
        retuneBusy = busy
        selectedFrequencyMhz?.takeIf { it.isFinite() && it > 0.0 }?.let {
            selectedRetuneMhz = it
            graph.chosenMhz = it
        }
        // Called from MainActivity's UI-thread status processing. A null value clears the transient marker
        // on completion, cancellation, manual interruption, or a failed lifecycle transition.
        graph.sweepPositionMhz = sweepPositionMhz
        updateRetuneControls()
    }

    private fun updateRetuneControls() {
        retuneButton.isEnabled = selectedRetuneMhz > 0.0 && state.radioReady && !state.scanning && !retuneBusy
        retuneButton.text = if (retuneBusy) "Retuning…" else "Retune"
        if (retuneText.text.toString() != retuneStatus) retuneText.text = retuneStatus
        retuneText.visibility = if (retuneStatus.isEmpty()) View.GONE else View.VISIBLE
    }

    /**
     * The chips under the graph: what is on the air, left to right as in the graph, each named where it puts it (after
     * the digital system the radio judged it to be, if any: [Spot.name]); then the Wi-Fi networks, each saying whether
     * it is in use. A busy network is on the air too, as a carrier the radio tags as the network's: it has no chip of
     * its own beside the network's, which already says that it is in use.
     */
    private fun showChips() {
        val chips = graph.onAir.filter { it.carrier.kind != SignalKind.WIFI }
            .map { it.spot.name to barsFor(it.carrier.snrDb).coerceAtLeast(1) }
        val wifi = graph.wifi
        if (chips == chipsShown && wifi == wifiShown) return
        chipsShown = chips
        wifiShown = wifi
        chipRow.removeAllViews()
        for ((name, bars) in chips) {
            val chip = FoundChip(ctx, name, bars)
            // what is on the air under that name when the chip is tapped (the chips stay while only the numbers move)
            chip.setOnClickListener { graph.onAir.firstOrNull { it.spot.name == name }?.let { pick(it.spot, selectOnly = true) } }
            chipRow.addView(chip, LinearLayout.LayoutParams(-2, -2).apply { marginEnd = dpi(8f) })
        }
        for (n in wifi) {
            val chip = FoundChip(ctx, n.label, note = if (n.active) "in use" else "idle",
                edge = Skin.alpha(Skin.WIFI, if (n.active) 150 else 80))
            // there is no picture to be had from a network either
            chip.setOnClickListener {
                analogOnlyAt = SystemClock.uptimeMillis()
                render(state)
            }
            chipRow.addView(chip, LinearLayout.LayoutParams(-2, -2).apply { marginEnd = dpi(8f) })
        }
    }

    fun render(st: MenuState) {
        state = st
        val sp = st.spectrum
        graph.spectrum = sp
        graph.emptyText = when {
            !st.radioReady -> "The spectrum shows once the radio is running"
            st.sweeping || st.scanning -> "Sweeping…"
            else -> "Press Sweep to look at the band"
        }
        sweepButton.isEnabled = st.radioReady && !st.sweeping && !st.scanning && !retuneBusy
        sweepButton.text = if (st.sweeping) "Sweeping" else "Sweep"
        updateRetuneControls()
        val (lo, hi) = graph.plan.span
        val words = when {
            SystemClock.uptimeMillis() - analogOnlyAt < ANALOG_ONLY_MS -> "Only analog and HDZero video can be shown"
            !st.radioReady -> ""
            !sp?.carriers.isNullOrEmpty() || graph.wifi.any { it.active } -> "In use"
            graph.wifi.isNotEmpty() -> "Only idle Wi-Fi"
            st.scanning -> "Waiting for the scan"
            st.sweeping && (sp == null || sp.sweeps == 0) -> "$lo–$hi MHz"
            sp != null && !sp.empty -> "No signals"
            else -> ""
        }
        if (sweepText.text.toString() != words) sweepText.text = words
        sweepText.visibility = if (words.isEmpty()) View.GONE else View.VISIBLE
        showChips()
    }

    companion object {
        /** How long the tab says that a digital channel cannot be watched. */
        const val ANALOG_ONLY_MS = 3000L
        /** An HDZero block's middle, as a sweep measures it, this close to one of its channels is on that channel. */
        const val HDZ_SNAP_MHZ = 6.0
    }
}
