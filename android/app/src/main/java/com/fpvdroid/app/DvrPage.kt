package com.fpvdroid.app

import android.app.AlertDialog
import android.text.InputType
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.Toast

/**
 * The menu's DVR tab, on [page]: Auto-record, HDZero's OSD in the clips, the bitrate, the space kept for the clips and
 * their folder, with the space free on the phone (README's DVR settings). It changes [Settings] itself (a clip takes
 * them as they stand when it starts); the clips are [DvrControl]'s, and [keepChanged] has it delete the oldest beyond
 * a new limit. [standard]: the analog standard or HDZero mode the menu's status last said a clip would be, or is,
 * recorded in (null: none), for the bitrates the encoder can do for it.
 */
internal class DvrPage(page: LinearLayout, private val s: Settings, private val keepChanged: () -> Unit,
                       private val standard: () -> VideoStd?) {
    private val ctx = page.context
    private val bitrateButton = PillButton(ctx, ctx.getString(s.dvrQuality.title)).apply { setOnClickListener { chooseQuality() } }
    /** The hardware encoders by picture format, once the app has asked the phone (null: not yet). */
    var formats: Map<DvrFormat, List<DvrEncoder>>? = null
        set(value) {
            field = value
            sync()
        }
    private val folderRow = SettingRow(ctx, ctx.getString(R.string.dvr_recordings), DvrFolder.PATH,
        PillButton(ctx, ctx.getString(R.string.dvr_open)).apply { setOnClickListener { openFolder() } })
    private val keepButton = PillButton(ctx, keepLabel()).apply { setOnClickListener { chooseKeep() } }
    /** The clips in the folder, as the app last counted them, and the space free on the phone (null: not yet). */
    var clips: DvrClips? = null
        set(value) {
            field = value
            val where = value?.let { ctx.getString(R.string.dvr_clips_in, it.summary(ctx.resources), DvrFolder.PATH) }
                ?: DvrFolder.PATH
            folderRow.detailView.text = if (value == null || value.free < 0) where
                else where + "\n" + ctx.getString(R.string.dvr_free, sizeWords(ctx.resources, value.free))
        }

    init {
        page.addView(SettingRow(ctx, ctx.getString(R.string.dvr_auto_record), ctx.getString(R.string.dvr_auto_record_detail),
            Toggle(ctx, s.autoRecord) { s.autoRecord = it }))
        page.addView(divider(ctx))
        page.addView(SettingRow(ctx, ctx.getString(R.string.dvr_record_osd), ctx.getString(R.string.dvr_record_osd_detail),
            Toggle(ctx, s.dvrOsd) { s.dvrOsd = it }))
        page.addView(divider(ctx))
        page.addView(SettingRow(ctx, ctx.getString(R.string.dvr_quality), ctx.getString(R.string.dvr_quality_detail), bitrateButton))
        page.addView(divider(ctx))
        page.addView(SettingRow(ctx, ctx.getString(R.string.dvr_keep), ctx.getString(R.string.dvr_keep_detail), keepButton))
        page.addView(divider(ctx))
        page.addView(folderRow)
    }

    private fun keepLabel(gb: Int = s.dvrKeepGb) =
        if (gb == 0) ctx.getString(R.string.dvr_keep_all) else ctx.getString(R.string.dvr_keep_gb, gb)

    private fun chooseKeep() {
        val choices = KEEP_CHOICES + CUSTOM
        val labels = choices.map { if (it == CUSTOM) ctx.getString(R.string.dvr_keep_custom_choice) else keepLabel(it) }
        val now = choices.indexOf(s.dvrKeepGb).let { if (it < 0) choices.lastIndex else it }
        AlertDialog.Builder(ctx).setTitle(R.string.dvr_keep_title)
            .setSingleChoiceItems(labels.toTypedArray(), now) { dialog, index ->
                dialog.dismiss()
                if (choices[index] == CUSTOM) editKeep() else keep(choices[index])
            }.setNegativeButton(R.string.cancel, null).show()
    }

    private fun editKeep() {
        val input = EditText(ctx).apply {
            inputType = InputType.TYPE_CLASS_NUMBER
            setSingleLine()
            if (s.dvrKeepGb > 0) setText(s.dvrKeepGb.toString())
            selectAll()
            contentDescription = ctx.getString(R.string.dvr_keep_field)
        }
        val dialog = AlertDialog.Builder(ctx).setTitle(R.string.dvr_keep_custom_title).setView(input)
            .setNegativeButton(R.string.cancel, null).setPositiveButton(R.string.save, null).show()
        // as the bitrate's: a wrong entry keeps the editor open
        dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener {
            val gb = input.text.toString().trim().toIntOrNull()?.takeIf { it in 1..MAX_KEEP_GB }
            if (gb == null) input.error = ctx.getString(R.string.dvr_keep_not_a_number, MAX_KEEP_GB)
            else {
                dialog.dismiss()
                keep(gb)
            }
        }
    }

    /** Keep [gb] (0: all). A limit under what the clips come to deletes the oldest at once: asked first. */
    private fun keep(gb: Int) {
        val clips = clips
        val limit = gb * 1_000_000_000L
        if (gb == 0 || clips != null && clips.bytes <= limit) return saveKeep(gb)
        val message = if (clips == null) ctx.getString(R.string.dvr_keep_confirm_unknown, keepLabel(gb))
            else ctx.getString(R.string.dvr_keep_confirm, sizeWords(ctx.resources, clips.bytes), keepLabel(gb))
        AlertDialog.Builder(ctx).setTitle(R.string.dvr_keep_confirm_title).setMessage(message)
            .setNegativeButton(R.string.cancel, null)
            .setPositiveButton(R.string.dvr_keep_delete) { _, _ -> saveKeep(gb) }.show()
    }

    private fun saveKeep(gb: Int) {
        s.dvrKeepGb = gb
        keepButton.text = keepLabel()
        keepChanged()
    }

    private fun openFolder() {
        if (!DvrFolder.shared.open(ctx, made = (clips?.count ?: 0) > 0)) {
            val where = ctx.getString(R.string.dvr_no_folder_app, DvrFolder.PATH)
            Toast.makeText(ctx, where, Toast.LENGTH_LONG).show()
        }
    }

    /** The bitrate button's words, for the standard now. */
    fun sync() {
        bitrateButton.text = bitrateLabel(s.recordingBitrate)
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
        }.toTypedArray()
        AlertDialog.Builder(ctx).setTitle(R.string.dvr_bitrate_title)
            .setSingleChoiceItems(labels, choices.indexOf(s.dvrQuality)) { dialog, index ->
                dialog.dismiss()
                val quality = choices[index]
                if (quality == DvrQuality.CUSTOM) editBitrate() else saveQuality(quality)
            }.setNegativeButton(R.string.cancel, null).show()
    }

    private fun editBitrate() {
        val input = EditText(ctx).apply {
            inputType = InputType.TYPE_CLASS_NUMBER or InputType.TYPE_NUMBER_FLAG_DECIMAL
            setSingleLine()
            setText(bitrateMbps(s.dvrBitrate))
            selectAll()
            contentDescription = ctx.getString(R.string.dvr_bitrate_field)
        }
        val dialog = AlertDialog.Builder(ctx).setTitle(R.string.dvr_bitrate_custom_title).setView(input)
            .setNegativeButton(R.string.cancel, null)
            .setNeutralButton(R.string.dvr_use_balanced) { _, _ -> saveQuality(DvrQuality.BALANCED) }
            .setPositiveButton(R.string.save, null).show()
        // The platform's default Save handler dismisses even on an invalid entry. Keep the editor open
        // so the user can correct the number without losing it or changing the previous preference.
        dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener {
            val rate = parseBitrateMbps(input.text.toString())
            val formats = formats
            when {
                rate == null -> input.error = ctx.getString(R.string.dvr_bitrate_not_a_number)
                formats == null -> input.error = ctx.getString(R.string.dvr_bitrate_checking)
                !supports(formats, DvrBitrate(DvrQuality.CUSTOM, rate)) ->
                    input.error = ctx.getString(R.string.dvr_bitrate_unsupported)
                else -> {
                    saveQuality(DvrQuality.CUSTOM, rate)
                    dialog.dismiss()
                }
            }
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
        /** The limits offered, in GB (0: keep all); [CUSTOM] asks for a figure. */
        val KEEP_CHOICES = listOf(0, 1, 5, 20)
        const val CUSTOM = -1
        const val MAX_KEEP_GB = 10_000
    }
}
