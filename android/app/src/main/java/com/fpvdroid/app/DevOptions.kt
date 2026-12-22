package com.fpvdroid.app

import android.view.Gravity
import android.view.View
import android.widget.LinearLayout
import kotlin.math.roundToInt

/**
 * The foot of the Signal tab, on [page]: a Developer options button with the build's version beside it. The button
 * shows or hides the rows under it: an IQ capture (how long, whether again and again until stopped, then Capture), Save
 * logs, and the folder both are saved to (Open). What they do is the listener's ([MenuView.Listener]: the activity's
 * [DevTools]); what has become of it comes back in [render].
 * [showRows] is the menu's: rows shown or hidden, each after the line above it, the last brought into view.
 */
internal class DevOptions(
    page: LinearLayout,
    private val s: Settings,
    private val on: MenuView.Listener,
    private val showRows: (Boolean, List<View>) -> Unit,
) {
    private val ctx = page.context
    private val res = ctx.resources
    private var open = false
    private var seconds = LENGTHS_S[1]
    private var again = false   // captures one after another, until stopped

    private val toggle = PillButton(ctx, res.getString(R.string.dev_options)).apply { setOnClickListener { flip() } }
    private val lengthRow = SettingRow(ctx, res.getString(R.string.dev_capture_length), lengthWords(),
        Segmented(ctx, LENGTHS_S.map { res.getString(R.string.length_s, it.roundToInt()) }, LENGTHS_S.indexOf(seconds)) { i ->
            seconds = LENGTHS_S[i]
            showLength()
        }.apply { layoutParams = LinearLayout.LayoutParams(toggle.dpi(184f), toggle.dpi(38f)) })
    private val againRow = SettingRow(ctx, res.getString(R.string.dev_capture_again),
        res.getString(R.string.dev_capture_again_detail, DevTools.PAUSE_S), Toggle(ctx, again) { again = it })
    private val captureButton = PillButton(ctx, res.getString(R.string.dev_capture_button)).apply {
        setOnClickListener {
            if (shown.more || shown.capture is CaptureState.Waiting) on.onStopCapture() else on.onCapture(seconds, again)
        }
    }
    private val captureRow = SettingRow(ctx, res.getString(R.string.dev_capture), res.getString(R.string.dev_capture_detail),
        captureButton)
    private val logsButton = PillButton(ctx, res.getString(R.string.save)).apply { setOnClickListener { on.onSaveLogs() } }
    private val logsRow = SettingRow(ctx, res.getString(R.string.dev_logs), res.getString(R.string.dev_logs_detail), logsButton)
    private val folderRow = SettingRow(ctx, res.getString(R.string.dev_files), DevFolder.PATH,
        PillButton(ctx, res.getString(R.string.dev_open)).apply { setOnClickListener { on.onOpenDevFolder() } })
    // under the button: a gap, then the rows, each after a line
    private val rows: List<View> = listOf(View(ctx).apply { layoutParams = LinearLayout.LayoutParams(-1, toggle.dpi(8f)) },
        divider(ctx), lengthRow, divider(ctx), againRow, divider(ctx), captureRow, divider(ctx), logsRow, divider(ctx),
        folderRow)
    private var shown = DevState()

    init {
        // the button, and at the row's other end which build this is, as the logs name it
        val version = label(ctx, res.getString(R.string.app_version, BuildConfig.VERSION_NAME, BuildConfig.GIT_COMMIT), 12f, Skin.TEXT_3)
        version.gravity = Gravity.END
        page.addView(LinearLayout(ctx).apply {
            gravity = Gravity.CENTER_VERTICAL
            addView(toggle, LinearLayout.LayoutParams(-2, -2))
            addView(version, LinearLayout.LayoutParams(0, -2, 1f).apply { marginStart = toggle.dpi(12f) })
        }, LinearLayout.LayoutParams(-1, -2).apply { topMargin = toggle.dpi(16f) })
        for (r in rows) page.addView(r)
        showRows(false, rows)
    }

    private fun flip() {
        open = !open
        toggle.text = res.getString(if (open) R.string.dev_options_hide else R.string.dev_options)
        if (open) showLength()
        showRows(open, rows)
    }

    /** The capture's size, for the length and the sample rate set ([DevTools.captureBytes]). */
    private fun lengthWords(): String = res.getString(R.string.dev_capture_length_detail,
        sizeWords(res, DevTools.captureBytes(seconds, s)), DevTools.captureMsps(s))

    private fun showLength() {
        val words = lengthWords()
        if (lengthRow.detailView.text.toString() != words) lengthRow.detailView.text = words
    }

    fun render(st: DevState) {
        if (!open || st == shown) return
        shown = st
        showLength()   // the sample rate may have been changed above
        // what a series goes by was settled as it began
        lengthRow.setAvailable(!st.more)
        againRow.setAvailable(!st.more)
        val c = st.capture
        val words = when (c) {
            CaptureState.Idle -> res.getString(R.string.dev_capture_detail)
            is CaptureState.Waiting -> res.getString(R.string.dev_capture_waiting)
            is CaptureState.Capturing -> res.getString(R.string.dev_capture_progress, c.doneS, c.totalS)
            is CaptureState.WritingOut -> res.getString(R.string.dev_capture_writing, (c.share * 100).roundToInt())
            is CaptureState.Saving -> res.getString(R.string.dev_capture_saving, DevFolder.PATH, (c.share * 100).roundToInt())
            is CaptureState.Saved -> res.getString(if (c.whole) R.string.dev_capture_saved else R.string.dev_capture_saved_cut,
                c.name, sizeWords(res, c.bytes)) +
                if (c.leftOutPercent > 0) ". " + res.getString(R.string.dev_capture_left_out, c.leftOutPercent) else ""
            is CaptureState.Failed -> c.why
        } + if (st.more && c is CaptureState.Saved) ". " + res.getString(R.string.dev_capture_next, DevTools.PAUSE_S) else ""
        captureRow.detailView.text =
            if (st.nth > 0 && c != CaptureState.Idle) res.getString(R.string.dev_capture_nth, st.nth, words) else words
        captureButton.text = res.getString(when {
            c is CaptureState.Waiting -> R.string.cancel
            st.more -> R.string.dev_capture_stop
            c is CaptureState.Capturing || c is CaptureState.WritingOut -> R.string.dev_capture_running
            c is CaptureState.Saving -> R.string.dev_saving
            else -> R.string.dev_capture_button
        })
        captureButton.isEnabled =
            st.more || c !is CaptureState.Capturing && c !is CaptureState.WritingOut && c !is CaptureState.Saving
        val l = st.logs
        logsRow.detailView.text = when (l) {
            LogsState.Idle -> res.getString(R.string.dev_logs_detail)
            LogsState.Saving -> res.getString(R.string.dev_saving)
            is LogsState.Saved -> res.getString(R.string.dev_logs_saved, l.name, DevFolder.PATH)
            is LogsState.Failed -> res.getString(R.string.dev_logs_failed, l.why)
        }
        logsButton.isEnabled = l != LogsState.Saving
    }

    companion object {
        /** The lengths a capture can be (s): 2 s at 40 MS/s is 640 MB, 10 s 3.2 GB. */
        val LENGTHS_S = listOf(2.0, 5.0, 10.0)
    }
}
