package com.fpvdroid.app

import android.text.TextUtils
import android.view.Gravity
import android.view.View
import android.widget.LinearLayout

/**
 * The fpvOS part of the Channel tab, under the channel tiles: live Air Unit status card, quick actions
 * (Find, Bind, Auto hop), and grouped glass section cards for Radio & Link, Air Unit & Video, and Camera settings.
 * It changes [Settings] and tells the [MenuView.Listener]. [listening]: the channel the adapter is on (MHz; 0: not
 * known). [changed]: the tiles are to follow.
 */
internal class FpvosPage(
    private val page: LinearLayout,
    private val s: Settings,
    private val on: MenuView.Listener,
    private val listening: () -> Int,
    private val changed: () -> Unit,
) {
    private val context = page.context

    // ---- Live Air Unit status card ----
    private var shownDotColor: Int = Skin.TEXT_3
    private val statusDot = View(context).apply { background = rounded(Skin.TEXT_3, page.dp(4f)) }
    private val statusTitle = label(context, str(R.string.fpvos_card_unknown_unit), 13.5f, Skin.TEXT, medium = true).apply {
        maxLines = 1
        ellipsize = TextUtils.TruncateAt.END
    }
    private val statusDetail = label(context, str(R.string.fpvos_card_waiting), 12f, Skin.TEXT_2).apply {
        maxLines = 2
        ellipsize = TextUtils.TruncateAt.END
    }
    private val statusCard = LinearLayout(context).apply {
        orientation = LinearLayout.VERTICAL
        background = rounded(Skin.FILL, page.dp(12f), Skin.STROKE, page.dpi(1f))
        val p = page.dpi(12f)
        setPadding(p, page.dpi(10f), p, page.dpi(10f))
        val top = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        top.addView(statusDot, LinearLayout.LayoutParams(page.dpi(8f), page.dpi(8f)).apply { marginEnd = page.dpi(8f) })
        top.addView(statusTitle, LinearLayout.LayoutParams(0, -2, 1f))
        addView(top, LinearLayout.LayoutParams(-1, -2))
        addView(statusDetail, LinearLayout.LayoutParams(-1, -2).apply { topMargin = page.dpi(4f) })
    }

    // ---- Quick action bar ----
    private val findButton = PillButton(context, str(R.string.fpvos_find)).apply {
        setOnClickListener {
            s.fpvosMhz = 0
            changed()
            on.onFpvos()
        }
    }
    private val bindButton = PillButton(context, str(R.string.fpvos_bind)).apply {
        setOnClickListener { on.onBind() }
    }
    private val hopButton = PillButton(context, str(R.string.fpvos_auto_hop)).apply {
        setOnClickListener { on.onFpvosAutoHop() }
    }
    private val findText = label(context, "", 12.5f, Skin.TEXT_2)

    private lateinit var autoPower: SettingRow
    private var shownPowerKey: String? = null
    private lateinit var powerRowView: SettingRow
    private var shownModes: String? = null
    private lateinit var modeRow: SettingRow   // made again when the air unit's list changes

    private val videoCard: LinearLayout
    private val stripsRow: SettingRow
    private val rotateRow: SettingRow
    private val sceneRow: SettingRow
    private val evRow: SettingRow
    private val wbRow: SettingRow
    private val wbKelvinRow: SettingRow
    private val satRow: SettingRow
    private val contrastRow: SettingRow
    private val sharpRow: SettingRow
    private val dnrRow: SettingRow
    private val focusRow: SettingRow
    private val maxExpRow: SettingRow
    private val flickerRow: SettingRow

    private val sections: List<View>

    init {
        val buttonRow = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        val height = page.dpi(ChannelPage.SCAN_ROW_DP)
        buttonRow.addView(findButton, LinearLayout.LayoutParams(-2, height))
        buttonRow.addView(bindButton, LinearLayout.LayoutParams(-2, height).apply { marginStart = page.dpi(8f) })
        buttonRow.addView(hopButton, LinearLayout.LayoutParams(-2, height).apply { marginStart = page.dpi(8f) })
        val buttonScroller = android.widget.HorizontalScrollView(context).apply {
            isHorizontalScrollBarEnabled = false
            overScrollMode = View.OVER_SCROLL_NEVER
            addView(buttonRow, android.widget.FrameLayout.LayoutParams(-2, -2))
        }
        val buttons = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            addView(buttonScroller, LinearLayout.LayoutParams(-1, -2))
            addView(findText, LinearLayout.LayoutParams(-1, -2).apply { topMargin = page.dpi(4f) })
        }

        autoPower = row(
            R.string.fpvos_auto_power, R.string.fpvos_auto_power_detail,
            listOf(str(R.string.fpvos_off), str(R.string.fpvos_on)),
            if (isPowerAuto(s.fpvosPower)) 1 else 0,
        ) { i ->
            val base = powerBase(s.fpvosPower)
            s.fpvosPower = if (i == 1 && base >= AUTO_FROM_MW) base + 1 else base
            on.onFpvos()
        }
        autoPower.setAvailable(powerBase(s.fpvosPower) >= AUTO_FROM_MW)

        stripsRow = row(
            R.string.fpvos_strips, R.string.fpvos_strips_detail,
            STRIPS.map { if (it == 1) str(R.string.fpvos_off) else "$it" },
            STRIPS.indexOf(s.fpvosStrips).coerceAtLeast(0),
        ) { i ->
            s.fpvosStrips = STRIPS[i]
            on.onFpvos()
        }

        val radioCard = sectionCard(
            R.string.fpvos_section_radio,
            listOf(
                row(R.string.fpvos_tap, R.string.fpvos_tap_detail,
                    listOf(str(R.string.fpvos_tap_listen), str(R.string.fpvos_tap_move)), if (s.fpvosMove) 1 else 0) { i ->
                    s.fpvosMove = i == 1
                },
                row(R.string.fpvos_width, R.string.fpvos_width_detail, WIDTHS.map {
                    context.getString(if (it >= 20) R.string.fpvos_width_up_to else R.string.fpvos_width_mhz, it)
                }, WIDTHS.indexOf(s.fpvosWidth).coerceAtLeast(0)) { i ->
                    if (s.fpvosWidth != WIDTHS[i]) {
                        s.fpvosWidth = WIDTHS[i]
                        changed()
                        on.onFpvosWidth()
                    }
                },
                row(R.string.fpvos_profile, R.string.fpvos_profile_detail,
                    listOf(str(R.string.fpvos_profile_balanced), str(R.string.fpvos_profile_low), str(R.string.fpvos_profile_quality)),
                    PROFILES.indexOf(s.fpvosProfile).coerceAtLeast(0)) { i ->
                    s.fpvosProfile = PROFILES[i]
                    on.onFpvos()
                },
                row(R.string.fpvos_max_mcs, R.string.fpvos_max_mcs_detail,
                    MAX_MCS.map { if (it < 0) str(R.string.fpvos_no_limit) else "MCS $it" },
                    MAX_MCS.indexOf(s.fpvosMaxMcs).coerceAtLeast(0)) { i ->
                    s.fpvosMaxMcs = MAX_MCS[i]
                    on.onFpvos()
                },
                stripsRow,
                row(R.string.fpvos_narrow, R.string.fpvos_narrow_detail,
                    NARROW.map { if (it == 0) str(R.string.fpvos_off) else context.getString(R.string.fpvos_width_mhz, it) },
                    NARROW.indexOf(s.fpvosNarrow).coerceAtLeast(0)) { i ->
                    s.fpvosNarrow = NARROW[i]
                    on.onFpvos()
                },
            ),
        )

        videoCard = LinearLayout(context).apply { orientation = LinearLayout.VERTICAL }
        syncPowers("", false, false)
        syncModes("")
        populateSectionCard(
            videoCard,
            R.string.fpvos_section_video,
            listOf(
                powerRowView,
                autoPower,
                row(R.string.fpvos_standby, R.string.fpvos_standby_detail,
                    listOf(str(R.string.fpvos_keep), str(R.string.fpvos_off), str(R.string.fpvos_on)), s.fpvosStandby + 1) { i ->
                    s.fpvosStandby = i - 1
                    on.onFpvos()
                },
                modeRow,
                row(R.string.fpvos_share, R.string.fpvos_share_detail,
                    listOf(str(R.string.fpvos_keep), str(R.string.fpvos_share_low_delay), str(R.string.fpvos_share_picture)),
                    SHARES.indexOf(s.fpvosShare).coerceAtLeast(0)) { i ->
                    s.fpvosShare = SHARES[i]
                    on.onFpvos()
                },
                choiceRow(
                    R.string.fpvos_max_bitrate, R.string.fpvos_max_bitrate_detail,
                    listOf(str(R.string.fpvos_keep) to Settings.FPVOS_KEEP, str(R.string.fpvos_no_limit) to 0) + BITRATE_CHOICES,
                    s.fpvosMaxBitrate,
                ) { s.fpvosMaxBitrate = it; on.onFpvos() },
            ),
        )

        rotateRow = choiceRow(
            R.string.fpvos_cam_rotate, R.string.fpvos_cam_rotate_detail,
            listOf(str(R.string.fpvos_keep) to Settings.FPVOS_KEEP, str(R.string.fpvos_off) to 0, str(R.string.fpvos_cam_rotate_180) to 1),
            s.fpvosRotate,
        ) { s.fpvosRotate = it; on.onFpvos() }

        sceneRow = choiceRow(
            R.string.fpvos_cam_scene, R.string.fpvos_cam_scene_detail,
            listOf(str(R.string.fpvos_keep) to Settings.FPVOS_KEEP, str(R.string.fpvos_cam_scene_race) to 0, str(R.string.fpvos_cam_scene_standard) to 2),
            s.fpvosScene,
        ) { s.fpvosScene = it; on.onFpvos() }

        evRow = choiceRow(
            R.string.fpvos_cam_ev, R.string.fpvos_cam_ev_detail,
            listOf(str(R.string.fpvos_keep) to Settings.FPVOS_KEEP) + EV_CHOICES,
            s.fpvosEv,
        ) { s.fpvosEv = it; on.onFpvos() }

        wbKelvinRow = choiceRow(
            R.string.fpvos_cam_wb_kelvin, R.string.fpvos_cam_wb_kelvin_detail,
            WB_KELVINS.map { "${it}K" to it },
            s.fpvosWbKelvin,
        ) { s.fpvosWbKelvin = it; on.onFpvos() }
        wbKelvinRow.setAvailable(s.fpvosWb == Settings.FPVOS_WB_KELVIN)

        wbRow = choiceRow(
            R.string.fpvos_cam_wb, R.string.fpvos_cam_wb_detail,
            listOf(
                str(R.string.fpvos_keep) to Settings.FPVOS_KEEP,
                str(R.string.fpvos_auto) to 0,
                str(R.string.fpvos_cam_wb_temp) to Settings.FPVOS_WB_KELVIN,
                str(R.string.fpvos_cam_wb_lock) to -1,
            ),
            s.fpvosWb,
        ) {
            s.fpvosWb = it
            wbKelvinRow.setAvailable(it == Settings.FPVOS_WB_KELVIN)
            on.onFpvos()
        }

        val levelChoices = listOf(str(R.string.fpvos_keep) to Settings.FPVOS_KEEP, str(R.string.fpvos_auto) to 0) +
            (1..10).map { "$it" to it }
        satRow = choiceRow(R.string.fpvos_cam_saturation, R.string.fpvos_cam_saturation_detail, levelChoices, s.fpvosSaturation) {
            s.fpvosSaturation = it; on.onFpvos()
        }
        contrastRow = choiceRow(R.string.fpvos_cam_contrast, R.string.fpvos_cam_contrast_detail, levelChoices, s.fpvosContrast) {
            s.fpvosContrast = it; on.onFpvos()
        }
        sharpRow = choiceRow(R.string.fpvos_cam_sharpness, R.string.fpvos_cam_sharpness_detail, levelChoices, s.fpvosSharpness) {
            s.fpvosSharpness = it; on.onFpvos()
        }
        dnrRow = choiceRow(
            R.string.fpvos_cam_dnr, R.string.fpvos_cam_dnr_detail,
            listOf(
                str(R.string.fpvos_keep) to Settings.FPVOS_KEEP,
                str(R.string.fpvos_off) to 0,
                str(R.string.fpvos_cam_dnr_low) to 2,
                str(R.string.fpvos_cam_dnr_med) to 3,
                str(R.string.fpvos_cam_dnr_high) to 4,
                str(R.string.fpvos_auto) to 5,
            ),
            s.fpvosDnr,
        ) { s.fpvosDnr = it; on.onFpvos() }

        focusRow = choiceRow(
            R.string.fpvos_cam_focus, R.string.fpvos_cam_focus_detail,
            listOf(
                str(R.string.fpvos_keep) to Settings.FPVOS_KEEP,
                str(R.string.fpvos_auto) to 0,
                str(R.string.fpvos_on) to 1,
                str(R.string.fpvos_off) to 2,
            ),
            s.fpvosFocus,
        ) { s.fpvosFocus = it; on.onFpvos() }

        maxExpRow = choiceRow(
            R.string.fpvos_cam_max_exp, R.string.fpvos_cam_max_exp_detail,
            listOf(str(R.string.fpvos_keep) to Settings.FPVOS_KEEP, str(R.string.fpvos_no_limit) to 0) + MAX_EXP_CHOICES,
            s.fpvosMaxExp,
        ) { s.fpvosMaxExp = it; on.onFpvos() }

        flickerRow = choiceRow(
            R.string.fpvos_cam_flicker, R.string.fpvos_cam_flicker_detail,
            listOf(str(R.string.fpvos_keep) to Settings.FPVOS_KEEP, str(R.string.fpvos_off) to 0, "50 Hz" to 50, "60 Hz" to 60),
            s.fpvosFlicker,
        ) { s.fpvosFlicker = it; on.onFpvos() }

        val resetCam = PillButton(context, str(R.string.fpvos_cam_reset)).apply {
            setOnClickListener { resetCameraSettings() }
        }
        val cameraCard = sectionCard(
            R.string.fpvos_section_camera,
            listOf(rotateRow, sceneRow, evRow, wbRow, wbKelvinRow, satRow, contrastRow, sharpRow, dnrRow, focusRow, maxExpRow, flickerRow),
            headerAction = resetCam,
        )

        sections = listOf(statusCard, buttons, radioCard, videoCard, cameraCard)
        page.addView(statusCard, LinearLayout.LayoutParams(-1, -2).apply { topMargin = page.dpi(ChannelPage.SCAN_TOP_DP) })
        page.addView(buttons, LinearLayout.LayoutParams(-1, -2).apply { topMargin = page.dpi(10f) })
        for (card in listOf(radioCard, videoCard, cameraCard)) {
            page.addView(card, LinearLayout.LayoutParams(-1, -2).apply { topMargin = page.dpi(14f) })
        }
    }

    private fun resetCameraSettings() {
        s.fpvosRotate = Settings.FPVOS_KEEP
        s.fpvosScene = Settings.FPVOS_KEEP
        s.fpvosEv = Settings.FPVOS_KEEP
        s.fpvosWb = Settings.FPVOS_KEEP
        s.fpvosSaturation = Settings.FPVOS_KEEP
        s.fpvosContrast = Settings.FPVOS_KEEP
        s.fpvosSharpness = Settings.FPVOS_KEEP
        s.fpvosDnr = Settings.FPVOS_KEEP
        s.fpvosFocus = Settings.FPVOS_KEEP
        s.fpvosMaxExp = Settings.FPVOS_KEEP
        s.fpvosFlicker = Settings.FPVOS_KEEP
        for (r in listOf(rotateRow, sceneRow, evRow, wbRow, satRow, contrastRow, sharpRow, dnrRow, focusRow, maxExpRow, flickerRow)) {
            (r.control as? Segmented)?.select(0)
        }
        wbKelvinRow.setAvailable(false)
        on.onFpvos()
    }

    private fun sectionCard(titleRes: Int, items: List<SettingRow>, headerAction: View? = null): LinearLayout {
        val card = LinearLayout(context).apply { orientation = LinearLayout.VERTICAL }
        populateSectionCard(card, titleRes, items, headerAction)
        return card
    }

    private fun populateSectionCard(card: LinearLayout, titleRes: Int, items: List<SettingRow>, headerAction: View? = null) {
        card.background = rounded(Skin.FILL, page.dp(12f), Skin.STROKE, page.dpi(1f))
        val padH = page.dpi(12f)
        card.setPadding(padH, page.dpi(10f), padH, page.dpi(4f))
        val head = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        val title = label(context, str(titleRes).uppercase(), 11.5f, Skin.ACCENT, medium = true).apply {
            letterSpacing = 0.08f
        }
        head.addView(title, LinearLayout.LayoutParams(0, -2, 1f))
        if (headerAction != null) {
            head.addView(headerAction, LinearLayout.LayoutParams(-2, page.dpi(34f)))
        }
        card.addView(head, LinearLayout.LayoutParams(-1, -2).apply { bottomMargin = page.dpi(4f) })
        items.forEachIndexed { idx, item ->
            if (idx > 0) card.addView(divider(context))
            card.addView(item)
        }
    }

    private fun str(id: Int): String = context.getString(id)

    /** A channel tile was tapped. */
    fun tap(ch: Channel) {
        if (s.fpvosWide) return   // 10 MHz is on CH11 alone
        val from = listening()
        val move = s.fpvosMove && from != 0 && from != NO_MOVE_MHZ && ch.mhz != NO_MOVE_MHZ && ch.mhz != from
        if (!move) s.fpvosMhz = ch.mhz   // (a move is kept only once the air unit is heard there)
        changed()
        if (move) on.onFpvosMove(ch.mhz) else on.onFpvos()
    }

    /** The tile of this frequency is the chosen one. */
    fun chosenMhz() = if (s.fpvosWide) FpvosChannels.WIDE_MHZ else listening()

    /** The sections are shown with fpvOS picked, and follow [Settings]. */
    fun sync(shown: Boolean) {
        for (v in sections) v.visibility = if (shown) View.VISIBLE else View.GONE
        findButton.isEnabled = !s.fpvosWide
        findText.sayOrGo(if (!s.fpvosWide && s.fpvosMhz == 0) str(R.string.fpvos_finding) else "")
    }

    fun render(st: MenuState) {
        // Live Air Unit status card
        val dotColor = when (st.fpvosSummaryTone) {
            Tone.LIVE -> Skin.ACCENT
            Tone.WARN -> Skin.WARN
            Tone.BUSY -> Skin.TEXT_2
            else -> Skin.TEXT_3
        }
        if (dotColor != shownDotColor) {
            shownDotColor = dotColor
            statusDot.background = rounded(dotColor, page.dp(4f))
        }
        statusTitle.say(st.airModel.ifEmpty { str(R.string.fpvos_card_unknown_unit) })
        statusDetail.say(st.fpvosSummary.ifEmpty { str(R.string.fpvos_card_waiting) })
        val detailColor = if (st.fpvosSummaryTone == Tone.WARN) Skin.WARN else Skin.TEXT_2
        if (statusDetail.currentTextColor != detailColor) statusDetail.setTextColor(detailColor)

        bindButton.say(str(if (st.bindLeft > 0) R.string.fpvos_bind_stop else R.string.fpvos_bind))
        syncModes(st.airModes)
        syncPowers(st.airModel, st.airFinePower, (st.airHas and FpvosAirSet.AIR_PWR400) != 0)
        bindButton.isEnabled = st.radioReady && st.canBind && !s.fpvosWide   // no pairing over 10 MHz
        hopButton.isEnabled = st.radioReady && !s.fpvosWide
        stripsRow.setAvailable(st.airStripsMost == 0 || st.airStripsMost >= 2)
        // Gate camera rows by the air unit's reported capability bitmask once known.
        val has = st.airHas
        if (has != 0 || st.airModel.isNotEmpty()) {
            rotateRow.setAvailable((has and FpvosAirSet.CAM_ROTATE) != 0)
            sceneRow.setAvailable((has and FpvosAirSet.CAM_SCENE) != 0)
            evRow.setAvailable((has and FpvosAirSet.CAM_EV) != 0)
            val hasWb = (has and FpvosAirSet.CAM_WB) != 0
            wbRow.setAvailable(hasWb)
            wbKelvinRow.setAvailable(hasWb && s.fpvosWb == Settings.FPVOS_WB_KELVIN)
            satRow.setAvailable((has and FpvosAirSet.CAM_SAT) != 0)
            contrastRow.setAvailable((has and FpvosAirSet.CAM_CONTRAST) != 0)
            sharpRow.setAvailable((has and FpvosAirSet.CAM_SHARPNESS) != 0)
            dnrRow.setAvailable((has and FpvosAirSet.CAM_3DNR) != 0)
            focusRow.setAvailable((has and FpvosAirSet.CAM_FOCUS) != 0)
            maxExpRow.setAvailable((has and FpvosAirSet.AIR_MAXEXP) != 0)
            flickerRow.setAvailable((has and FpvosAirSet.AIR_FLICKER) != 0)
        } else {
            for (r in listOf(rotateRow, sceneRow, evRow, wbRow, satRow, contrastRow, sharpRow, dnrRow, focusRow, maxExpRow, flickerRow)) {
                r.setAvailable(true)
            }
            wbKelvinRow.setAvailable(s.fpvosWb == Settings.FPVOS_WB_KELVIN)
        }
    }

    private fun powerBase(power: Int): Int = if (power > 0 && power % 2 == 1) power - 1 else power
    private fun isPowerAuto(power: Int): Boolean = power > 0 && power % 2 == 1

    /** Rebuilds the power row when the connected air unit's model or power capabilities change. */
    private fun syncPowers(model: String, fine: Boolean, pwr400: Boolean) {
        val key = "$model/$fine/$pwr400"
        if (key == shownPowerKey) return
        shownPowerKey = key
        val powers = FpvosAirSet.offerPowers(model, fine, pwr400)
        val base = powerBase(s.fpvosPower)
        val idx = powers.indexOfLast { it <= base }.coerceAtLeast(0)
        val old = if (::powerRowView.isInitialized) powerRowView else null
        powerRowView = row(
            R.string.fpvos_power, R.string.fpvos_power_detail,
            powers.map { if (it == 0) str(R.string.fpvos_keep) else "$it" }, idx,
        ) { i ->
            val mw = powers[i]
            val auto = isPowerAuto(s.fpvosPower)
            s.fpvosPower = if (auto && mw >= AUTO_FROM_MW) mw + 1 else mw
            autoPower.setAvailable(mw >= AUTO_FROM_MW)
            on.onFpvos()
        }
        replaceRow(videoCard, old, powerRowView)
    }

    /**
     * The resolution row, made again when the air unit's list changes. Not kept in Settings: a mode is asked for once,
     * and the air unit keeps it.
     */
    private fun syncModes(said: String) {
        if (said == shownModes) return
        shownModes = said
        val modes = said.ifEmpty { USUAL_MODES }.split(',').filter { it.isNotEmpty() }
        val hint = if (said.isEmpty()) R.string.fpvos_resolution_not_listed else R.string.fpvos_resolution_listed
        val old = if (::modeRow.isInitialized) modeRow else null
        modeRow = row(R.string.fpvos_resolution, hint, listOf(str(R.string.fpvos_keep)) + modes.map(::modeName), 0) { i ->
            if (i > 0) on.onFpvosMode(modes[i - 1])
        }
        replaceRow(videoCard, old, modeRow)
    }

    private fun replaceRow(container: LinearLayout, old: SettingRow?, fresh: SettingRow) {
        val at = if (old == null) -1 else container.indexOfChild(old)
        if (old == null || at < 0) return
        fresh.visibility = old.visibility
        container.removeViewAt(at)
        container.addView(fresh, at, old.layoutParams)
    }

    private fun modeName(mode: String): String {
        val w = mode.substringBefore('x').toIntOrNull() ?: 0
        val h = mode.substringAfter('x').substringBefore('@').toIntOrNull() ?: 0
        val fps = mode.substringAfter('@').toIntOrNull() ?: 0
        val is4x3 = w > 0 && h > 0 && w * 3 == h * 4
        val outFps = if (!is4x3 && (w == 1280 || w == 1920) && fps == 120) 100 else fps
        val heightLabel = if (h == 1044 || h == 1056) 1080 else h
        val prefix = if (is4x3) "4:3 " else ""
        return "${prefix}${heightLabel}p$outFps"
    }

    private fun choiceRow(title: Int, hint: Int, choices: List<Pair<String, Int>>, current: Int, onPick: (Int) -> Unit): SettingRow {
        val idx = choices.indexOfFirst { it.second == current }.coerceAtLeast(0)
        return row(title, hint, choices.map { it.first }, idx) { i -> onPick(choices[i].second) }
    }

    /**
     * One setting: compact 2–3 short-choice pickers sit beside the label; wider multi-choice pickers stack below
     * inside a horizontal scroller so titles never wrap awkwardly and segment labels never overlap.
     */
    private fun row(title: Int, hint: Int, options: List<String>, selected: Int, onPick: (Int) -> Unit): SettingRow {
        val stacked = options.size >= 4 || options.sumOf { it.length } > 18
        return SettingRow(
            context, str(title), str(hint),
            Segmented(context, options, selected, onPick).apply { fitLabels = true },
            stacked = stacked,
        )
    }

    private companion object {
        val WIDTHS = listOf(5, 10, 20, 40)           // the link's width, MHz (20/40: up to that width)
        val PROFILES = listOf(0, 1, 2)               // Balanced, Low latency, Quality
        val MAX_MCS = listOf(-1, 8, 6, 5, 3, 0)      // -1: No limit
        val STRIPS = listOf(1, 2, 3, 4)              // 1: Off
        const val AUTO_FROM_MW = 100                 // AUTO up to a level is said as that level and one
        val SHARES = listOf(-1, 0, 2)                // video strategy: Keep, Race (0), Wing (2)
        val NARROW = listOf(0, 10, 5)                // MHz; 0: as they are
        const val NO_MOVE_MHZ = 5878
        const val USUAL_MODES = "1920x1080@60,1280x720@60"   // until the air unit lists its own
        val EV_CHOICES = listOf("-1.0" to -10, "-0.7" to -7, "-0.3" to -3, "0" to 0, "+0.3" to 3, "+0.7" to 7, "+1.0" to 10)
        val WB_KELVINS = listOf(4000, 4500, 5000, 5500, 6000, 6500, 7000)
        val MAX_EXP_CHOICES = listOf("1ms" to 1000, "2ms" to 2000, "3ms" to 3000, "4ms" to 4000, "5ms" to 5000, "6ms" to 6000, "8ms" to 8000, "10ms" to 10000)
        val BITRATE_CHOICES = listOf("6M" to 6000, "8M" to 8000, "10M" to 10000, "12M" to 12000, "15M" to 15000, "18M" to 18000, "20M" to 20000, "25M" to 25000, "30M" to 30000, "40M" to 40000)
    }
}
