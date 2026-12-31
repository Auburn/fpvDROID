package com.fpvdroid.app

import org.json.JSONObject
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import kotlin.math.abs

/**
 * What a [StripTest] measured: each phase's figures ([Phase]), each strip size's averaged over its phases ([Size]),
 * what that comes to in a few words ([verdict]), and the text file saved of it ([text]).
 *
 * A strip's delay is its oldest line's: from the adapter taking that line to the strip being handed to the screen (with
 * front-buffer drawing, drawn on it). That is the line of the strip that waited longest, so smaller strips show what
 * they save there, and strips that come late show in the slowest twentieth.
 */
internal class StripReport(private val setup: Setup, val phases: List<Phase>) {
    /** The watch the test ran on. */
    class Setup(val std: String, val msps: Double, val diversity: String, val picture: String)

    /** Engine.latencyBench's figures for a phase (native/render/latency.cpp: bench_json): ms, unless said. */
    class Bench(
        val seconds: Double, val presents: Int, val replaced: Int, val pictures: Int, val topMs: Double, val topP95Ms: Double,
        val bottomMs: Double, val parts: Int, val partMs: Double, val partP95Ms: Double, val partP99Ms: Double,
        val partWorstMs: Double, val renderMs: Double, val renderP95Ms: Double, val swapMs: Double, val swapP95Ms: Double,
        val refreshHz: Double, val front: Boolean, val json: String,
    ) {
        companion object {
            fun parse(json: String): Bench {
                val o = try { JSONObject(json) } catch (e: org.json.JSONException) { JSONObject() }
                fun d(k: String) = o.optDouble(k, 0.0).takeIf { !it.isNaN() } ?: 0.0
                fun i(k: String) = o.optInt(k, 0)
                return Bench(d("seconds"), i("presents"), i("replaced"), i("pictures"), d("top_ms"), d("top_p95_ms"),
                    d("bottom_ms"), i("parts"), d("part_ms"), d("part_p95_ms"), d("part_p99_ms"), d("part_worst_ms"),
                    d("render_ms"), d("render_p95_ms"), d("swap_ms"), d("swap_p95_ms"), d("refresh_hz"),
                    o.optBoolean("front"), json)
            }
        }
    }

    /** One phase: strips of [rows] lines, [bench] its delays; the radio's [loadPct], the blocks it [drops], the seconds with no picture, and Android's thermal status at its worst (0: none). */
    class Phase(val rows: Int, val bench: Bench, val loadPct: Double, val drops: Long, val noPictureS: Double, val thermal: Int) {
        fun line(): String = String.format(Locale.US,
            "strips of %d: top line %.1f ms (95%% %.1f); each strip %.1f ms (95%% %.1f, 99%% %.1f, worst %.1f) of %d; " +
                "render %.1f ms (95%% %.1f), swap %.1f ms (95%% %.1f); %d presents, %d replaced, in %.1f s; " +
                "processing %.0f%%; %d blocks dropped; %.1f s without a picture; thermal %d",
            rows, bench.topMs, bench.topP95Ms, bench.partMs, bench.partP95Ms, bench.partP99Ms, bench.partWorstMs, bench.parts,
            bench.renderMs, bench.renderP95Ms, bench.swapMs, bench.swapP95Ms, bench.presents, bench.replaced, bench.seconds,
            loadPct, drops, noPictureS, thermal)
    }

    /** A strip size's figures, the mean of its phases' (the worst: the worst of them; drops and time without a picture: their sum). */
    class Size(
        val rows: Int, val topMs: Double, val partMs: Double, val partP95Ms: Double, val partP99Ms: Double,
        val partWorstMs: Double, val renderP95Ms: Double, val presentsPerS: Double, val replacedPerS: Double,
        val loadPct: Double, val drops: Long, val noPictureS: Double,
    )

    fun sizes(): List<Size> = phases.groupBy { it.rows }.toSortedMap().map { (rows, ps) ->
        fun mean(of: (Phase) -> Double) = ps.sumOf(of) / ps.size
        Size(rows, mean { it.bench.topMs }, mean { it.bench.partMs }, mean { it.bench.partP95Ms }, mean { it.bench.partP99Ms },
            ps.maxOf { it.bench.partWorstMs }, mean { it.bench.renderP95Ms },
            mean { if (it.bench.seconds > 0) it.bench.presents / it.bench.seconds else 0.0 },
            mean { if (it.bench.seconds > 0) it.bench.replaced / it.bench.seconds else 0.0 },
            mean { it.loadPct }, ps.sumOf { it.drops }, ps.sumOf { it.noPictureS })
    }

    /** The size whose slowest twentieth of strips came soonest; the default where none beats it by [CLOSE_MS]. */
    fun best(): Int? {
        val all = sizes().filter { it.partP95Ms > 0 }
        val base = all.firstOrNull { it.rows == StripTest.DEFAULT_ROWS } ?: return all.minByOrNull { it.partP95Ms }?.rows
        val fastest = all.minByOrNull { it.partP95Ms } ?: return null
        return if (base.partP95Ms - fastest.partP95Ms < CLOSE_MS) base.rows else fastest.rows
    }

    /** What came of it, in a few sentences: what each size saved or cost against 32, the best, and what may spoil it. */
    fun verdict(): String {
        val all = sizes()
        val base = all.firstOrNull { it.rows == StripTest.DEFAULT_ROWS }
        if (all.isEmpty() || all.all { it.partP95Ms <= 0 }) return "Nothing was measured: no strips reached the screen."
        val words = ArrayList<String>()
        words += "1 strip in 20 took over: " + all.joinToString(", ") { f("%d lines %.1f ms", it.rows, it.partP95Ms) } + "."
        if (base != null) {
            val others = all.filter { it.rows != base.rows }
            if (others.isNotEmpty()) words += "Top line against 32 lines: " + others.joinToString(", ") {
                val d = it.topMs - base.topMs
                f("%d lines %.1f ms %s", it.rows, abs(d), if (d < 0) "sooner" else "later")
            } + "."
        }
        val best = best()
        words += when {
            best == null -> "No size stood out."
            best == StripTest.DEFAULT_ROWS -> f("No size beat %d lines by %.1f ms: keep the default.", best, CLOSE_MS)
            else -> f("Best here: %d lines.", best)
        }
        words += caveats()
        return words.joinToString(" ")
    }

    /** What may have spoiled the figures. */
    private fun caveats(): List<String> {
        val words = ArrayList<String>()
        val hz = phases.map { it.bench.refreshHz }.filter { it > 0 }.minOrNull()
        if (hz != null && hz < 90) words += f("The screen ran at %.0f Hz: turn Smooth Display on and Battery Saver off, and run it again.", hz)
        if (phases.isNotEmpty() && phases.none { it.bench.front }) words += "The picture went through the compositor, not straight to the screen."
        if (phases.any { it.thermal > 0 }) words += "The phone got hot: let it cool and run it again."
        val noPicture = phases.sumOf { it.noPictureS }
        if (noPicture >= 1) words += f("The picture was lost for %.0f s: move the VTX closer and run it again.", noPicture)
        val drops = phases.sumOf { it.drops }
        if (drops > 0) words += "$drops blocks were dropped on the way."
        return words
    }

    /** The text file: the verdict, the phone and the watch, the sizes side by side, then each phase as it went. */
    fun text(phone: String, hardware: String, build: String, phoneBefore: String, phoneAfter: String): String {
        val lines = ArrayList<String>()
        lines += "fpvDROID strip test, ${SimpleDateFormat("yyyy-MM-dd HH:mm:ss Z", Locale.US).format(Date())}"
        lines += verdict()
        lines += ""
        lines += phone
        lines += hardware
        lines += "fpvDROID $build"
        lines += f("Watching: %s at %.0f MS/s, diversity %s; picture filters: %s", setup.std, setup.msps, setup.diversity, setup.picture)
        val hz = phases.map { it.bench.refreshHz }.filter { it > 0 }
        lines += "Display: " + (if (hz.isEmpty()) "refresh not known" else f("%.0f to %.0f Hz", hz.min(), hz.max())) +
            if (phases.any { it.bench.front }) ", drawn straight to the screen (front buffer)" else ", through the compositor"
        lines += ""
        lines += table()
        lines += ""
        lines += "A strip's delay is that of its oldest line: from the adapter taking it to the strip being handed to the screen" +
            " (front buffer: drawn on it). The screen then shows it within a refresh. Sizes are the mean of their phases."
        lines += ""
        lines += "Each phase, in the order run (${StripTest.SETTLE_MS / 1000} s to settle, then ${StripTest.MEASURE_MS / 1000} s measured):"
        for (p in phases) lines += p.line()
        lines += ""
        lines += "Phone before: $phoneBefore"
        lines += "Phone after: $phoneAfter"
        lines += ""
        lines += "As measured (bench_json), a line a phase:"
        for (p in phases) lines += "${p.rows} ${p.bench.json}"
        return lines.joinToString("\n", postfix = "\n")
    }

    /** The sizes side by side, a column each. */
    fun table(): List<String> {
        val s = sizes()
        fun row(what: String, of: (Size) -> String) = what.padEnd(LABEL) + s.joinToString("") { of(it).padStart(COLUMN) }
        fun ms(v: Double) = f("%.1f ms", v)
        return listOf(
            row("Strips of") { "${it.rows} lines" },
            row("Top line, median") { ms(it.topMs) },
            row("Each strip, median") { ms(it.partMs) },
            row("... 1 in 20 over") { ms(it.partP95Ms) },
            row("... 1 in 100 over") { ms(it.partP99Ms) },
            row("... worst") { ms(it.partWorstMs) },
            row("Drawing, 1 in 20 over") { ms(it.renderP95Ms) },
            row("Presents a second") { f("%.0f", it.presentsPerS) },
            row("Replaced before shown, a second") { f("%.1f", it.replacedPerS) },
            row("Processing") { f("%.0f%%", it.loadPct) },
            row("Blocks dropped") { it.drops.toString() },
            row("Without a picture") { f("%.1f s", it.noPictureS) },
        )
    }

    companion object {
        private const val LABEL = 32
        private const val COLUMN = 12
        /** A size must beat the default's slowest twentieth by this much to be called better: less is noise. */
        const val CLOSE_MS = 0.3

        private fun f(format: String, vararg args: Any) = String.format(Locale.US, format, *args)
    }
}
