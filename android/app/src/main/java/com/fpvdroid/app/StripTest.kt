package com.fpvdroid.app

import android.content.Context
import android.os.Handler
import android.os.SystemClock
import com.fpvdroid.app.RadioStatus.Mode
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

/** The strip test, as [StripTest.state] has it. */
sealed interface StripTestState {
    data object Idle : StripTestState
    /** Phase [nth] of [of], strips of [rows] lines; [doneS] of [totalS] seconds in. */
    data class Running(val nth: Int, val of: Int, val rows: Int, val doneS: Int, val totalS: Int) : StripTestState
    data object Saving : StripTestState
    /** Over, and the report [name] in [DevFolder.PATH]: what it says, in [words]. */
    data class Saved(val words: String, val name: String) : StripTestState
    /** Over without a report: why, in words. */
    data class Failed(val why: String) : StripTestState
}

/**
 * The strip test of the Signal tab's Developer options: with Vsync off the analog picture goes to the screen in strips
 * of 32 field lines (~2 ms of picture each, native/dsp/video.h), or as many as Strip size sets ([Settings.stripRows]). Smaller strips put each
 * line up sooner; more of them may leave the phone's drawing thread behind, so that some come late. Which wins depends
 * on the phone. This watches the picture with strips of each size in turn ([ORDER]: each size early and late, so that a
 * phone warming up as it goes does not favour one), measures every strip's delay (Engine.latencyBench), and saves
 * the figures side by side ([StripReport]) to [DevFolder.PATH].
 *
 * It needs an analog picture, Vsync off, and the menu closed: the menu over the picture changes how it is drawn. It
 * stops when the menu opens, the app leaves the screen or the adapter is away for [GONE_MS]; the strips go back to the
 * size set whenever it ends. All on the UI thread: the activity gives it every status ([poll]).
 */
internal class StripTest(private val context: Context, private val engine: Engine, private val settings: Settings,
                         private val phone: PhoneState, ui: Handler,
                         /** Over: the menu may come back. */
                         private val over: () -> Unit) {
    private val offUi = OffUi(ui)
    private var run: Run? = null

    var state: StripTestState = StripTestState.Idle
        private set
    val running get() = run != null

    /**
     * Begin, watching the picture [st] describes (null: the radio is not up). False, with [state] saying why, where
     * there is nothing to measure: no analog picture, or Vsync on.
     */
    fun start(st: RadioStatus?): Boolean {
        if (running || state == StripTestState.Saving) return false
        val why = when {
            settings.vsync -> R.string.strip_test_vsync
            st != null && st.hdzero -> R.string.strip_test_analog
            st == null || st.mode != Mode.WATCH || st.video?.locked != true -> R.string.strip_test_no_picture
            else -> null
        }
        if (why != null) {
            state = StripTestState.Failed(context.getString(why))
            return false
        }
        engine.log("striptest: ${ORDER.joinToString(", ")} lines, ${SETTLE_MS / 1000} s + ${MEASURE_MS / 1000} s each")
        Run(st!!).also { run = it }.begin()
        return true
    }

    /** Taken back: nothing is saved. */
    fun stop() = end(StripTestState.Idle, "stopped")

    /** The menu came up over the picture: what is drawn is no longer what is flown with. */
    fun menuOpened() = end(StripTestState.Failed(context.getString(R.string.strip_test_menu)), "the menu opened")

    /** The app is no longer on the screen. */
    fun left() = end(StripTestState.Failed(context.getString(R.string.strip_test_left)), "the app left the screen")

    private fun end(how: StripTestState, why: String) {
        if (!running) return
        engine.log("striptest: $why")
        run = null
        engine.setStripRows(settings.stripRows)
        state = how
        over()
    }

    /** At each status refresh: [st] the radio's, null while it is not up. */
    fun poll(st: RadioStatus?) { run?.poll(st) }

    /** The activity has gone. */
    fun close() {
        if (run != null) engine.setStripRows(settings.stripRows)
        run = null
        offUi.close()
    }

    private fun now() = SystemClock.elapsedRealtime()

    private inner class Run(first: RadioStatus) {
        private val startedAt = now()
        private val phases = ArrayList<StripReport.Phase>()
        private val setup = StripReport.Setup(
            std = first.video?.std ?: "",
            msps = first.watchMsps,
            diversity = settings.diversity.name.lowercase(Locale.US),
            picture = settings.picture.let { p ->
                listOfNotNull("comb".takeIf { p.comb }, "smooth lines".takeIf { p.smoothLines },
                    "noise filter".takeIf { p.noiseFilter }, "weak signal recovery".takeIf { p.weakSignal },
                    "hold torn lines ${p.holdFrames}".takeIf { p.holdFrames > 0 }).ifEmpty { listOf("none") }
            }.joinToString(", "),
        )
        private var phaseAt = 0L          // when this phase's strips were set
        private var measureAt: Long? = null   // ... and when its measuring began, after SETTLE_MS
        private var goneAt: Long? = null  // the radio is not up since
        private var drops0 = 0L
        private var loadSum = 0.0
        private var polls = 0
        private var unlocked = 0
        private var thermal = 0
        private var phoneBefore = ""

        private val rows get() = ORDER[phases.size]

        fun begin() {
            offUi.run("strip test phone", { phone.text() }, { "$it" }) { phoneBefore = it }
            beginPhase(now())
            state = running(now())
        }

        private fun beginPhase(t: Long) {
            engine.setStripRows(rows)
            engine.log("striptest: phase ${phases.size + 1} of ${ORDER.size}, strips of $rows lines")
            phaseAt = t
            measureAt = null
        }

        fun poll(st: RadioStatus?) {
            val t = now()
            if (st == null) {
                val gone = goneAt ?: t.also { goneAt = it }
                if (t - gone >= GONE_MS) end(StripTestState.Failed(context.getString(R.string.strip_test_gone)), "the adapter is away")
                return
            }
            goneAt = null
            val at = measureAt
            if (at == null) {
                if (t - phaseAt < SETTLE_MS) return
                engine.latencyBench()   // what came while the new size settled in: not this phase's
                measureAt = t
                drops0 = drops(st)
                loadSum = 0.0
                polls = 0
                unlocked = 0
                thermal = 0
            } else {
                loadSum += st.load
                polls++
                if (st.video?.locked != true) unlocked++
                thermal = maxOf(thermal, phone.reading(t)?.thermal ?: 0)
                if (t - at >= MEASURE_MS) {
                    val bench = StripReport.Bench.parse(engine.latencyBench())
                    val phase = StripReport.Phase(rows, bench, if (polls > 0) 100 * loadSum / polls else 0.0,
                        drops(st) - drops0, unlocked * (t - at) / 1000.0 / polls.coerceAtLeast(1), thermal)
                    engine.log("striptest: ${phase.line()}")
                    phases += phase
                    if (phases.size == ORDER.size) return finish()
                    beginPhase(t)
                }
            }
            if (run === this) state = running(t)
        }

        private fun running(t: Long) = StripTestState.Running(phases.size + 1, ORDER.size, rows,
            ((t - startedAt) / 1000).toInt(), (ORDER.size * (SETTLE_MS + MEASURE_MS) / 1000).toInt())

        private fun drops(st: RadioStatus) = st.streamDropped + st.queueDropped + st.decodeDropped

        private fun finish() {
            run = null
            engine.setStripRows(settings.stripRows)
            val report = StripReport(setup, phases)
            val words = report.verdict()
            engine.log("striptest: all done: $words")
            state = StripTestState.Saving
            val name = "fpvdroid-strip-test-${SimpleDateFormat("yyyyMMdd-HHmmss", Locale.US).format(Date())}.txt"
            val before = phoneBefore
            offUi.run<StripTestState>("strip test save", {
                val text = report.text(AppLogs.phone(), AppLogs.hardware(), BuildConfig.VERSION_NAME + " " + BuildConfig.GIT_COMMIT,
                    before, phone.text())
                DevFolder.get(context).put(name, "text/plain") { it.write(text.toByteArray()) }
                engine.log("striptest: saved as $name")
                StripTestState.Saved(words, name)
            }, { e ->
                engine.log("striptest: not saved ($e)")
                StripTestState.Failed(words + " " + context.getString(R.string.dev_capture_not_saved, e.message ?: e.toString()))
            }) { state = it }
            over()
        }
    }

    companion object {
        /** What the strips hold unless Developer options' Strip size sets another ([Settings.stripRows]). */
        const val DEFAULT_ROWS = 32
        /** The sizes Strip size offers, and the test tries. */
        val SIZES = listOf(8, 16, 32, 64)
        /** The sizes in turn: each early and late, mirrored, so that a phone that warms up as it goes favours none. */
        val ORDER = listOf(32, 16, 8, 64, 64, 8, 16, 32)
        /** After a size is set: its first strips, and the drawing settling to it, are left out. */
        const val SETTLE_MS = 3_000L
        /** ... then each size is measured for so long. */
        const val MEASURE_MS = 15_000L
        /** The adapter has been away so long: the test gives up. */
        const val GONE_MS = 10_000L
    }
}
