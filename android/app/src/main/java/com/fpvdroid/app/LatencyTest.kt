package com.fpvdroid.app

import android.content.Context
import android.os.Handler
import android.os.SystemClock
import org.json.JSONObject
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

/** The latency test, as [LatencyTest.state] has it. */
sealed interface LatencyTestState {
    data object Idle : LatencyTestState
    /** [doneS] of [totalS] seconds in, [trips] round the loop measured so far. */
    data class Running(val doneS: Int, val totalS: Int, val trips: Int) : LatencyTestState
    data object Saving : LatencyTestState
    /** Over, and the report [name] in [DevFolder.PATH]: what it says, in [words]. */
    data class Saved(val words: String, val name: String) : LatencyTestState
    /** Over without a report: why, in words. */
    data class Failed(val why: String) : LatencyTestState
}

/**
 * The latency test of the Signal tab's Developer options: the delay from the FPV camera to the screen, glass to glass,
 * measured with the camera pointed at the phone. The whole screen goes black or white in place of the picture, and
 * each colour is timed from going up until the picture shows it (native/render/loop_test.h): one trip from the screen
 * through the camera, the VTX, the adapter, the decoder and the screen's drawing of it back to the screen. Then, after a
 * random wait of up to a field, so that the changes do not keep in step with the camera's scan, it turns the other colour. That includes every setting that changes when the picture gets to the screen (Vsync, the strips), and no
 * timer, high-speed camera or screenshot is needed.
 *
 * The screen is at full brightness while it runs ([MainActivity]'s applyBrightness): the screen is what the camera sees,
 * and its exposure follows how bright that is. On a Pixel 9a with a BetaFPV C03 camera the trips took 5.6 ms longer with
 * the phone's brightness at 60 % than at 100 % (medians 18.3 and 12.7 ms); the report says what the phone's own setting is.
 *
 * It needs a picture and the menu closed. It stops when the menu opens, the app leaves the screen or the adapter is
 * away for [GONE_MS]; the picture comes back whenever it ends. All on the UI thread: the activity gives it every status
 * ([poll]).
 */
internal class LatencyTest(private val context: Context, private val engine: Engine, private val settings: Settings,
                           ui: Handler,
                           /** Over: the menu may come back. */
                           private val over: () -> Unit) {
    private val offUi = OffUi(ui)
    private var run: Run? = null

    var state: LatencyTestState = LatencyTestState.Idle
        private set
    val running get() = run != null

    /** Begin, with the picture [st] describes (null: the radio is not up). False, with [state] saying why, where there is no picture. */
    fun start(st: RadioStatus?): Boolean {
        if (running || state == LatencyTestState.Saving) return false
        if (st == null || st.mode != RadioStatus.Mode.WATCH || st.video?.locked != true) {
            state = LatencyTestState.Failed(context.getString(R.string.latency_test_no_picture))
            return false
        }
        engine.log("latencytest: ${SETTLE_MS / 1000} s + ${MEASURE_MS / 1000} s, ${setupWords(st)}; full brightness, ${phoneBrightness()}")
        Run(st).also { run = it }.begin()
        return true
    }

    /** Taken back: nothing is saved. */
    fun stop() = end(LatencyTestState.Idle, "stopped")

    fun menuOpened() = end(LatencyTestState.Failed(context.getString(R.string.latency_test_menu)), "the menu opened")

    fun left() = end(LatencyTestState.Failed(context.getString(R.string.latency_test_left)), "the app left the screen")

    private fun end(how: LatencyTestState, why: String) {
        if (!running) return
        engine.log("latencytest: $why")
        run = null
        engine.setLoopTest(false)
        state = how
        over()
    }

    /** At each status refresh: [st] the radio's, null while it is not up. */
    fun poll(st: RadioStatus?) { run?.poll(st) }

    /** The activity has gone. */
    fun close() {
        if (run != null) engine.setLoopTest(false)
        run = null
        offUi.close()
    }

    private fun now() = SystemClock.elapsedRealtime()

    /** The phone's own brightness setting, which the test's full brightness stands in for while it runs. */
    private fun phoneBrightness(): String = try {
        val cr = context.contentResolver
        val level = android.provider.Settings.System.getInt(cr, android.provider.Settings.System.SCREEN_BRIGHTNESS)
        val adaptive = android.provider.Settings.System.getInt(cr, android.provider.Settings.System.SCREEN_BRIGHTNESS_MODE) ==
            android.provider.Settings.System.SCREEN_BRIGHTNESS_MODE_AUTOMATIC
        "the phone's own setting $level of 255, adaptive ${if (adaptive) "on" else "off"}"
    } catch (e: android.provider.Settings.SettingNotFoundException) {
        "the phone's own setting not known"
    }

    /** What the picture goes to the screen by, for the report and the log. */
    private fun setupWords(st: RadioStatus): String = listOf(
        if (st.hdzero) "HDZero" else "analog ${st.video?.std ?: ""}".trim(),
        if (settings.vsync) "Vsync on" else "Vsync off",
    ).joinToString(", ")

    private inner class Run(first: RadioStatus) {
        private val startedAt = now()
        private val setup = setupWords(first)
        private val brightness = phoneBrightness()
        private var measureAt: Long? = null
        private var goneAt: Long? = null
        private val ms = ArrayList<Double>()
        private var forced = 0
        private var range = 0.0

        fun begin() {
            engine.setLoopTest(true)
            state = running(now())
        }

        fun poll(st: RadioStatus?) {
            val t = now()
            if (st == null) {
                val gone = goneAt ?: t.also { goneAt = it }
                if (t - gone >= GONE_MS) end(LatencyTestState.Failed(context.getString(R.string.latency_test_gone)), "the adapter is away")
                return
            }
            goneAt = null
            val at = measureAt
            if (at == null) {
                if (t - startedAt < SETTLE_MS) return
                engine.loopTest()   // the camera finding the screen's colours: not measured
                measureAt = t
            } else {
                take()
                if (t - at >= MEASURE_MS) return finish()
            }
            if (run === this) state = running(t)
        }

        private fun take() {
            val o = try { JSONObject(engine.loopTest()) } catch (e: org.json.JSONException) { return }
            forced += o.optInt("forced")
            range = o.optDouble("range", range)
            o.optJSONArray("ms")?.let { a -> for (i in 0 until a.length()) ms += a.optDouble(i) }
        }

        private fun running(t: Long) = LatencyTestState.Running(((t - startedAt) / 1000).toInt(),
            ((SETTLE_MS + MEASURE_MS) / 1000).toInt(), ms.size)

        private fun finish() {
            run = null
            engine.setLoopTest(false)
            val f = LoopFigures.of(ms, forced, MEASURE_MS / 1000.0)
            engine.log("latencytest: ${f.line()}; brightness range ${"%.0f".format(Locale.US, range)}")
            if (f.trips < MIN_TRIPS) {
                state = LatencyTestState.Failed(context.getString(R.string.latency_test_not_seen, f.trips))
                return over()
            }
            val words = context.getString(R.string.latency_test_result, f.medianMs, f.p95Ms, f.minMs, f.trips)
            state = LatencyTestState.Saving
            val name = "fpvdroid-latency-test-${SimpleDateFormat("yyyyMMdd-HHmmss", Locale.US).format(Date())}.txt"
            val samples = ms.toList()
            offUi.run<LatencyTestState>("latency test save", {
                val text = buildString {
                    appendLine("fpvDROID latency test (camera loop): ${BuildConfig.VERSION_NAME} ${BuildConfig.GIT_COMMIT}")
                    appendLine("Phone: ${AppLogs.phone()}")
                    appendLine("Picture: $setup")
                    appendLine("Screen: full brightness during the test ($brightness)")
                    appendLine("Brightness range seen: ${"%.0f".format(Locale.US, range)} of 255")
                    appendLine()
                    appendLine("Camera to screen, glass to glass (ms): ${f.line()}")
                    appendLine()
                    appendLine("Every trip (ms):")
                    samples.chunked(10).forEach { row -> appendLine(row.joinToString(" ") { "%.2f".format(Locale.US, it) }) }
                }
                DevFolder.get(context).put(name, "text/plain") { it.write(text.toByteArray()) }
                engine.log("latencytest: saved as $name")
                LatencyTestState.Saved(words, name)
            }, { e ->
                engine.log("latencytest: not saved ($e)")
                LatencyTestState.Failed(words + " " + context.getString(R.string.dev_capture_not_saved, e.message ?: e.toString()))
            }) { state = it }
            over()
        }
    }

    companion object {
        /**
         * The camera finding the screen, its exposure settling, and every part of the picture that shows the phone seeing
         * both colours (native/render/loop_test.h judges each by its own darkest and lightest): left out. 3 s was too
         * short: on a Pixel 9a the first phase of a run had an eighth of its trips under 4 ms, and one of 165 ms.
         */
        const val SETTLE_MS = 8_000L
        /** ... then the loop is measured for so long. */
        const val MEASURE_MS = 20_000L
        /** Fewer trips than this: the camera did not see the screen. */
        const val MIN_TRIPS = 20
        /** The adapter has been away so long: the test gives up. */
        const val GONE_MS = 10_000L
    }
}

/** The trips round the loop of a [LatencyTest] (ms), [forced] the turns the camera was not seen to ask for, over [seconds]. */
internal class LoopFigures(val trips: Int, val medianMs: Double, val meanMs: Double, val p5Ms: Double, val p95Ms: Double,
                           val minMs: Double, val maxMs: Double, val forced: Int, val seconds: Double) {
    fun line(): String = String.format(Locale.US,
        "%d trips in %.0f s: median %.1f, mean %.1f, 5%% %.1f, 95%% %.1f, fastest %.1f, slowest %.1f; %d turns forced",
        trips, seconds, medianMs, meanMs, p5Ms, p95Ms, minMs, maxMs, forced)

    companion object {
        fun of(ms: List<Double>, forced: Int, seconds: Double): LoopFigures {
            val s = ms.sorted()
            fun q(f: Double) = if (s.isEmpty()) 0.0 else s[minOf(s.size - 1, (f * s.size).toInt())]
            return LoopFigures(s.size, q(0.5), if (s.isEmpty()) 0.0 else s.average(), q(0.05), q(0.95),
                s.firstOrNull() ?: 0.0, s.lastOrNull() ?: 0.0, forced, seconds)
        }
    }
}
