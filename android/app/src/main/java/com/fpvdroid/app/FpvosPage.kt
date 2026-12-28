package com.fpvdroid.app

import android.widget.LinearLayout

/**
 * The fpvOS part of the Channel tab, under the channel tiles: the search and the binding, then the link's and the air
 * unit's settings. It changes [Settings] and tells the [MenuView.Listener]. [listening]: the channel the adapter is
 * on (MHz; 0: not known). [changed]: the tiles are to follow.
 */
internal class FpvosPage(
    private val page: LinearLayout,
    private val s: Settings,
    private val on: MenuView.Listener,
    private val listening: () -> Int,
    private val changed: () -> Unit,
) {
    private val context = page.context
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
    private val findText = label(context, "", 12.5f, Skin.TEXT_2)
    private lateinit var autoPower: SettingRow
    private var shownModes: String? = null
    private lateinit var modeRow: SettingRow   // made again when the air unit's list changes
    private val rows: MutableList<android.view.View>

    init {
        val buttons = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = android.view.Gravity.CENTER_VERTICAL
        }
        val height = page.dpi(ChannelPage.SCAN_ROW_DP)
        buttons.addView(findButton, LinearLayout.LayoutParams(-2, height))
        buttons.addView(bindButton, LinearLayout.LayoutParams(-2, height).apply { marginStart = page.dpi(10f) })
        buttons.addView(findText, LinearLayout.LayoutParams(0, -2, 1f).apply { marginStart = page.dpi(14f) })
        page.addView(buttons, LinearLayout.LayoutParams(-1, -2).apply { topMargin = page.dpi(ChannelPage.SCAN_TOP_DP) })
        syncModes("")
        val power = powerRow()
        rows = mutableListOf(
            buttons,
            row(R.string.fpvos_tap, R.string.fpvos_tap_detail,
                listOf(str(R.string.fpvos_tap_listen), str(R.string.fpvos_tap_move)), if (s.fpvosMove) 1 else 0) { i ->
                s.fpvosMove = i == 1
            },
            divider(context),
            row(R.string.fpvos_width, R.string.fpvos_width_detail, WIDTHS.map {
                context.getString(if (it == 20) R.string.fpvos_width_up_to else R.string.fpvos_width_mhz, it)
            }, WIDTHS.indexOf(s.fpvosWidth).coerceAtLeast(0)) { i ->
                if (s.fpvosWidth != WIDTHS[i]) {
                    s.fpvosWidth = WIDTHS[i]
                    changed()
                    on.onFpvosWidth()
                }
            },
            divider(context),
            power,
            divider(context),
            autoPower,
            divider(context),
            modeRow,
            divider(context),
            row(R.string.fpvos_standby, R.string.fpvos_standby_detail,
                listOf(str(R.string.fpvos_keep), str(R.string.fpvos_off), str(R.string.fpvos_on)), s.fpvosStandby + 1) { i ->
                s.fpvosStandby = i - 1
                on.onFpvos()
            },
            divider(context),
            row(R.string.fpvos_share, R.string.fpvos_share_detail,
                listOf(str(R.string.fpvos_keep), str(R.string.fpvos_share_low_delay), str(R.string.fpvos_share_picture)),
                SHARES.indexOf(s.fpvosShare).coerceAtLeast(0)) { i ->
                s.fpvosShare = SHARES[i]
                on.onFpvos()
            },
            divider(context),
            row(R.string.fpvos_narrow, R.string.fpvos_narrow_detail,
                NARROW.map { if (it == 0) str(R.string.fpvos_off) else context.getString(R.string.fpvos_width_mhz, it) },
                NARROW.indexOf(s.fpvosNarrow).coerceAtLeast(0)) { i ->
                s.fpvosNarrow = NARROW[i]
                on.onFpvos()
            })
        for (v in rows.drop(1)) page.addView(v)
    }

    private fun str(id: Int): String = context.getString(id)

    /** A channel tile was tapped. */
    fun tap(ch: Channel) {
        if (s.fpvosWide) return   // 10 MHz is on CH11 alone
        // (CH12 cannot be moved to or from: there are no commands for its frequency offset)
        val from = listening()
        val move = s.fpvosMove && from != 0 && from != NO_MOVE_MHZ && ch.mhz != NO_MOVE_MHZ && ch.mhz != from
        if (!move) s.fpvosMhz = ch.mhz   // (a move is kept only once the air unit is heard there)
        changed()
        if (move) on.onFpvosMove(ch.mhz) else on.onFpvos()
    }

    /** The tile of this frequency is the chosen one. */
    fun chosenMhz() = if (s.fpvosWide) FpvosChannels.WIDE_MHZ else listening()

    /** The rows are there with fpvOS picked, and follow [Settings]. */
    fun sync(shown: Boolean) {
        for (v in rows) v.visibility = if (shown) android.view.View.VISIBLE else android.view.View.GONE
        findButton.isEnabled = !s.fpvosWide
        findText.text = if (!s.fpvosWide && s.fpvosMhz == 0) str(R.string.fpvos_finding) else ""
    }

    fun render(st: MenuState) {
        bindButton.say(str(if (st.bindLeft > 0) R.string.fpvos_bind_stop else R.string.fpvos_bind))
        syncModes(st.airModes)
        bindButton.isEnabled = st.radioReady && st.canBind && !s.fpvosWide   // no pairing over 10 MHz
    }

    /** The air unit's power. AUTO has a row of its own ([autoPower]): as options here, the two left no room for the words. */
    private fun powerRow(): SettingRow {
        val level = if (s.fpvosPower % 25 != 0) s.fpvosPower - 1 else s.fpvosPower
        var auto = s.fpvosPower != level
        var mw = POWERS.firstOrNull { it == level } ?: 0
        fun say() {
            s.fpvosPower = if (auto && mw >= AUTO_FROM_MW) mw + 1 else mw
            autoPower.setAvailable(mw >= AUTO_FROM_MW)
            on.onFpvos()
        }
        autoPower = row(R.string.fpvos_auto_power, R.string.fpvos_auto_power_detail,
            listOf(str(R.string.fpvos_off), str(R.string.fpvos_on)), if (auto) 1 else 0) { i ->
            auto = i == 1
            say()
        }
        autoPower.setAvailable(mw >= AUTO_FROM_MW)
        return row(R.string.fpvos_power, R.string.fpvos_power_detail,
            POWERS.map { if (it == 0) str(R.string.fpvos_keep) else "$it" }, POWERS.indexOf(mw)) { i ->
            mw = POWERS[i]
            say()
        }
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
        val at = if (old == null) -1 else page.indexOfChild(old)
        if (old == null || at < 0) return
        // (in its place, with what the page's layout gave it)
        modeRow.visibility = old.visibility
        rows[rows.indexOf(old)] = modeRow
        page.removeViewAt(at)
        page.addView(modeRow, at, old.layoutParams)
    }

    private fun modeName(mode: String) = mode.substringAfter('x').substringBefore('@') + "p" + mode.substringAfter('@')

    /** One setting: a title and a hint, with the options to pick from ([onPick] gets the index). */
    private fun row(title: Int, hint: Int, options: List<String>, selected: Int, onPick: (Int) -> Unit) =
        SettingRow(context, str(title), str(hint),
            Segmented(context, options, selected, onPick).apply { fitLabels = true })

    private companion object {
        val WIDTHS = listOf(5, 10, 20)               // the link's width, MHz
        val POWERS = listOf(0, 25, 100, 150, 200)    // mW; 0: as it is
        const val AUTO_FROM_MW = 100                 // AUTO up to a level is said as that level and one
        val SHARES = listOf(-1, 0, 2)                // video share: as it is, low delay, more picture
        val NARROW = listOf(0, 10, 5)                // MHz; 0: as they are
        const val NO_MOVE_MHZ = 5878
        const val USUAL_MODES = "1920x1080@60,1280x720@60"   // until the air unit lists its own
    }
}
