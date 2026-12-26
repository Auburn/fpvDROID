package com.fpvdroid.app

import android.app.AlertDialog
import android.text.InputType
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.Toast
import kotlin.math.roundToInt

/**
 * The menu's DVR tab, on [page]: Auto-record, HDZero's OSD and the audio source in the clips, the bitrate, the
 * space kept for the clips and their folder, with the space free on the phone (docs/guide.md's DVR tab). It changes
 * [Settings] itself (a clip takes them as they stand when it starts), when Device is selected, [micOn] has the app ask Android for microphone permission, and [sync] shows the selected source. The clips are [DvrControl]'s, and [countAgain] has it keep
 * them within a new limit and count them. [standard]: the analog standard or HDZero mode the menu's status last said a
 * clip would be, or is, recorded in (null: none), for the bitrates the encoder can do for it.
 */
internal class DvrPage(page: LinearLayout, private val s: Settings, private val countAgain: () -> Unit,
                       private val micOn: () -> Unit, private val standard: () -> VideoStd?) {
    private val ctx = page.context
    private val bitrateButton = PillButton(ctx, ctx.getString(s.dvrQuality.title)).apply { setOnClickListener { chooseQuality() } }
    // Put VTX before Device so keyboard and screen-reader users can reach it without microphone permission.
    private val audioChoices = listOf(DvrAudioSource.OFF, DvrAudioSource.VTX, DvrAudioSource.DEVICE, DvrAudioSource.BOTH)
    private val audioPicker = Segmented(ctx, audioChoices.map(::audioLabel),
        audioChoices.indexOf(s.dvrAudioSource)) { index -> chooseAudio(index) }
        .apply { layoutParams = LinearLayout.LayoutParams(page.dpi(240f), page.dpi(38f)) }
    private val deviceGainRow: SettingRow = SettingRow(ctx, ctx.getString(R.string.dvr_device_gain),
        gainDetail(s.dvrDeviceGain), Slider(ctx, 0f, 2f, s.dvrDeviceGain, 1f) { value, _ ->
            s.dvrDeviceGain = value.coerceIn(0f, 2f)
            deviceGainRow.detailView.text = gainDetail(s.dvrDeviceGain)
        })
    private val deviceGainDivider = divider(ctx)
    private val vtxGainRow: SettingRow = SettingRow(ctx, ctx.getString(R.string.dvr_vtx_gain),
        gainDetail(s.dvrVtxGain), Slider(ctx, 0f, 2f, s.dvrVtxGain, 1f) { value, _ ->
            s.dvrVtxGain = value.coerceIn(0f, 2f)
            vtxGainRow.detailView.text = gainDetail(s.dvrVtxGain)
        })
    private val vtxGainDivider = divider(ctx)
    /** The hardware encoders by picture format, once the app has asked the phone (null: not yet). */
    var formats: Map<DvrFormat, List<DvrEncoder>>? = null
        set(value) {
            field = value
            sync()
        }
    private val folderRow = SettingRow(ctx, ctx.getString(R.string.dvr_recordings), DvrFolder.PATH,
        PillButton(ctx, ctx.getString(R.string.dvr_open)).apply { setOnClickListener { openFolder() } })
    private val keepButton = PillButton(ctx, keepLabel(s.dvrKeepGb)).apply { setOnClickListener { chooseKeep() } }
    /** The clips in the folder, as the app last counted them (null: not yet). */
    private var clips: DvrClips? = null

    init {
        page.addView(SettingRow(ctx, ctx.getString(R.string.dvr_auto_record), ctx.getString(R.string.dvr_auto_record_detail),
            Toggle(ctx, s.autoRecord) { s.autoRecord = it }))
        page.addView(divider(ctx))
        page.addView(SettingRow(ctx, ctx.getString(R.string.dvr_record_osd), ctx.getString(R.string.dvr_record_osd_detail),
            Toggle(ctx, s.dvrOsd) { s.dvrOsd = it }))
        page.addView(divider(ctx))
        page.addView(SettingRow(ctx, ctx.getString(R.string.dvr_audio), ctx.getString(R.string.dvr_audio_detail), audioPicker))
        (deviceGainRow.control as Slider).spoken = ::gainWords
        (vtxGainRow.control as Slider).spoken = ::gainWords
        page.addView(deviceGainDivider)
        page.addView(deviceGainRow)
        page.addView(vtxGainDivider)
        page.addView(vtxGainRow)
        page.addView(divider(ctx))
        page.addView(SettingRow(ctx, ctx.getString(R.string.dvr_quality), ctx.getString(R.string.dvr_quality_detail), bitrateButton))
        page.addView(divider(ctx))
        page.addView(SettingRow(ctx, ctx.getString(R.string.dvr_keep), ctx.getString(R.string.dvr_keep_detail), keepButton))
        page.addView(divider(ctx))
        page.addView(folderRow)
        sync()
    }

    /** The clips in the folder as the app has counted them, and the bytes [free] on the phone (null: not known). */
    fun counted(clips: DvrClips, free: Long?) {
        this.clips = clips
        val where = ctx.getString(R.string.dvr_clips_in, clips.summary(ctx.resources), DvrFolder.PATH)
        folderRow.detailView.text =
            if (free == null) where else where + "\n" + ctx.getString(R.string.dvr_free, sizeWords(ctx.resources, free))
    }

    private fun keepLabel(gb: Int) =
        if (gb == 0) ctx.getString(R.string.dvr_keep_all) else ctx.getString(R.string.dvr_keep_gb, gb)

    private fun chooseKeep() {
        val labels = KEEP_CHOICES.map { keepLabel(it) } + ctx.getString(R.string.dvr_keep_custom_choice)
        val now = KEEP_CHOICES.indexOf(s.dvrKeepGb).let { if (it < 0) KEEP_CHOICES.size else it }
        choose(R.string.dvr_keep_title, labels, now) { index ->
            if (index < KEEP_CHOICES.size) keep(KEEP_CHOICES[index]) else editKeep()
        }
    }

    private fun editKeep() {
        val now = if (s.dvrKeepGb > 0) s.dvrKeepGb.toString() else ""
        editNumber(R.string.dvr_keep_custom_title, R.string.dvr_keep_field, now) { text ->
            val gb = text.trim().toIntOrNull()?.takeIf { it in 1..MAX_KEEP_GB }
            if (gb == null) ctx.getString(R.string.dvr_keep_not_a_number, MAX_KEEP_GB) else {
                keep(gb)
                null
            }
        }
    }

    /** Keep [gb] (0: all). A limit under what the clips come to deletes the oldest at once: asked first. */
    private fun keep(gb: Int) {
        val clips = clips
        if (gb == 0 || clips != null && clips.bytes <= keepBytes(gb)) return saveKeep(gb)
        val message = if (clips == null) ctx.getString(R.string.dvr_keep_confirm_unknown, keepLabel(gb))
            else ctx.getString(R.string.dvr_keep_confirm, sizeWords(ctx.resources, clips.bytes), keepLabel(gb))
        AlertDialog.Builder(ctx).setTitle(R.string.dvr_keep_confirm_title).setMessage(message)
            .setNegativeButton(R.string.cancel, null)
            .setPositiveButton(R.string.dvr_keep_delete) { _, _ -> saveKeep(gb) }.show()
    }

    private fun saveKeep(gb: Int) {
        s.dvrKeepGb = gb
        keepButton.text = keepLabel(gb)
        countAgain()
    }

    private fun openFolder() {
        if (!DvrFolder.shared.open(ctx, made = (clips?.count ?: 0) > 0)) {
            val where = ctx.getString(R.string.dvr_no_folder_app, DvrFolder.PATH)
            Toast.makeText(ctx, where, Toast.LENGTH_LONG).show()
        }
    }

    /** The selected audio source and bitrate, for the standard now. */
    fun sync() {
        audioPicker.select(audioChoices.indexOf(s.dvrAudioSource), animate = false)
        (deviceGainRow.control as Slider).set(s.dvrDeviceGain)
        deviceGainRow.detailView.text = gainWords(s.dvrDeviceGain)
        (vtxGainRow.control as Slider).set(s.dvrVtxGain)
        vtxGainRow.detailView.text = gainWords(s.dvrVtxGain)
        val effectiveSource = effectiveDvrAudioSource(s.dvrAudioSource, standard()?.hdzero ?: s.hdzero)
        val usesDevice = effectiveSource.usesDevice
        val usesVtx = effectiveSource.usesVtx
        deviceGainDivider.visibility = if (usesDevice) android.view.View.VISIBLE else android.view.View.GONE
        deviceGainRow.visibility = if (usesDevice) android.view.View.VISIBLE else android.view.View.GONE
        vtxGainDivider.visibility = if (usesVtx) android.view.View.VISIBLE else android.view.View.GONE
        vtxGainRow.visibility = if (usesVtx) android.view.View.VISIBLE else android.view.View.GONE
        bitrateButton.text = bitrateLabel(s.recordingBitrate)
    }

    private fun gainWords(gain: Float) = ctx.getString(R.string.percent, (gain * 100f).roundToInt())
    private fun gainDetail(gain: Float) = ctx.getString(R.string.dvr_gain_detail, gainWords(gain))

    private fun audioLabel(source: DvrAudioSource): String = ctx.getString(when (source) {
        DvrAudioSource.OFF -> R.string.dvr_audio_off
        DvrAudioSource.DEVICE -> R.string.dvr_audio_device
        DvrAudioSource.VTX -> R.string.dvr_audio_vtx
        DvrAudioSource.BOTH -> R.string.dvr_audio_both
    })

    private fun chooseAudio(index: Int) {
        val selected = audioChoices[index]
        s.dvrAudioSource = selected
        if (selected.usesDevice && !s.dvrMic) micOn()
        sync()
    }

    private fun saveQuality(quality: DvrQuality, custom: Int = s.dvrBitrate) {
        if (quality == DvrQuality.CUSTOM) s.dvrBitrate = custom
        s.dvrQuality = quality
        sync()
    }

    /** What a clip would be in: the standard locked to; before a lock, any of the channel's (analog's or HDZero's). */
    private fun standards() = standard()?.let { listOf(it) } ?: VideoStd.of(s.hdzero)

    /** A clip can be made in each of them, at the shape it is shown at. */
    private fun supports(formats: Map<DvrFormat, List<DvrEncoder>>, policy: DvrBitrate) =
        standards().all { DvrEncoders.supports(formats, it, s.wideFor(it), policy) }

    private fun chooseQuality() {
        val formats = formats
        val choices = DvrQuality.entries.filter { quality ->
            quality == DvrQuality.CUSTOM || formats == null || supports(formats, DvrBitrate(quality, s.dvrBitrate))
        }
        val labels = choices.map { quality ->
            if (quality == DvrQuality.CUSTOM) ctx.getString(R.string.dvr_quality_custom_choice) else
                bitrateLabel(DvrBitrate(quality, s.dvrBitrate))
        }
        choose(R.string.dvr_bitrate_title, labels, choices.indexOf(s.dvrQuality)) { index ->
            val quality = choices[index]
            if (quality == DvrQuality.CUSTOM) editBitrate() else saveQuality(quality)
        }
    }

    private fun editBitrate() {
        editNumber(R.string.dvr_bitrate_custom_title, R.string.dvr_bitrate_field, bitrateMbps(s.dvrBitrate),
            decimal = true, neutral = R.string.dvr_use_balanced to { saveQuality(DvrQuality.BALANCED) }) { text ->
            val rate = parseBitrateMbps(text)
            val formats = formats
            when {
                rate == null -> ctx.getString(R.string.dvr_bitrate_not_a_number)
                formats == null -> ctx.getString(R.string.dvr_bitrate_checking)
                !supports(formats, DvrBitrate(DvrQuality.CUSTOM, rate)) -> ctx.getString(R.string.dvr_bitrate_unsupported)
                else -> {
                    saveQuality(DvrQuality.CUSTOM, rate)
                    null
                }
            }
        }
    }

    /** A list of [labels] under [title], the one at [checked] ticked; [picked] is given the one tapped. */
    private fun choose(title: Int, labels: List<String>, checked: Int, picked: (Int) -> Unit) {
        AlertDialog.Builder(ctx).setTitle(title)
            .setSingleChoiceItems(labels.toTypedArray(), checked) { dialog, index ->
                dialog.dismiss()
                picked(index)
            }.setNegativeButton(R.string.cancel, null).show()
    }

    /**
     * A number to enter under [title] ([field]: the field's name, read aloud), starting from [text] (with a decimal
     * point if [decimal]); [neutral]: a third button's words and what it does. Save gives the words to [save], which
     * answers what is wrong with them, or null when it has taken them. A wrong entry keeps the editor open (the
     * platform's own Save would close it), so it can be put right without losing it or changing the setting.
     */
    private fun editNumber(title: Int, field: Int, text: String, decimal: Boolean = false,
                           neutral: Pair<Int, () -> Unit>? = null, save: (String) -> String?) {
        val input = EditText(ctx).apply {
            inputType = InputType.TYPE_CLASS_NUMBER or (if (decimal) InputType.TYPE_NUMBER_FLAG_DECIMAL else 0)
            setSingleLine()
            setText(text)
            selectAll()
            contentDescription = ctx.getString(field)
        }
        val builder = AlertDialog.Builder(ctx).setTitle(title).setView(input).setNegativeButton(R.string.cancel, null)
        neutral?.let { (words, then) -> builder.setNeutralButton(words) { _, _ -> then() } }
        val dialog = builder.setPositiveButton(R.string.save, null).show()
        dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener {
            val wrong = save(input.text.toString())
            if (wrong == null) dialog.dismiss() else input.error = wrong
        }
    }

    // The first encoder's target and the standard it is for: the feed's once one locks; before that, on an analog
    // channel NTSC's and PAL's (at the aspect set), one figure for both where they agree, and on an HDZero channel the
    // span of its modes' (at the shape its VTX last said). A custom target is the same for any.
    private fun bitrateLabel(policy: DvrBitrate): String {
        val title = ctx.getString(policy.quality.title)
        if (policy.quality == DvrQuality.CUSTOM) return ctx.getString(R.string.dvr_quality_rates, title, bitrateMbps(policy.custom))
        val formats = formats ?: return title
        val rates = standards().mapNotNull { std ->
            DvrEncoders.candidates(formats, std, s.wideFor(std), policy).firstOrNull()?.let { std to it.bitrate }
        }
        val figures = when {
            rates.isEmpty() -> return title
            rates.size == 1 -> "${rates[0].first.title} ${bitrateMbps(rates[0].second)}"
            rates.all { it.first.hdzero } -> {
                val (least, most) = rates.minOf { it.second } to rates.maxOf { it.second }
                "HDZero " + if (least == most) bitrateMbps(least) else "${bitrateMbps(least)}–${bitrateMbps(most)}"
            }
            rates.size == 2 && rates[0].second == rates[1].second -> "NTSC/PAL ${bitrateMbps(rates[0].second)}"
            else -> rates.joinToString(", ") { (std, rate) -> "${std.title} ${bitrateMbps(rate)}" }
        }
        return ctx.getString(R.string.dvr_quality_rates, title, figures)
    }

    private companion object {
        /** The limits offered, in GB (0: keep all), before Custom. */
        val KEEP_CHOICES = listOf(0, 1, 5, 20)
        const val MAX_KEEP_GB = 10_000
    }
}
