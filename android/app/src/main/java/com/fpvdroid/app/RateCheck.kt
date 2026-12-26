package com.fpvdroid.app

import kotlin.math.ceil
import kotlin.math.roundToInt

/**
 * One sample rate of the USB check being measured, since [begunAt]: the radio's stream test ([Engine.streamTest]) of
 * [SECONDS], in as many parts as the adapter is opened for it. The time runs from the first block on, whatever happens to
 * the adapter: what does not come meanwhile is lost. What came of it is its [result]. Times are the caller's, all of one
 * clock (elapsedRealtime).
 */
internal class RateRun(private val sel: Int, val msps: Int, private val begunAt: Long) {
    /** The radio on the rate's test since [at], and what it last [said] of it. */
    private class Part(val at: Long) {
        var said: RadioStatus.Test? = null
        var noAnswer = false   // the radio last said the adapter no longer answers
    }

    private val parts = ArrayList<Part>()
    private var on: Part? = null         // the one under way; null: the adapter is away, or being opened
    private var firstAt: Long? = null    // the first block
    private var reopens = 0
    private var freezes = 0
    private var breaks = 0

    /** The radio has said something of it. */
    val said get() = parts.any { it.said != null }

    private fun tests() = parts.mapNotNull { it.said }
    private fun elapsedS(t: Long) = firstAt?.let { (t - it) / 1000.0 } ?: 0.0

    /** The radio is up, and with [again] was opened anew for it: on with the test, for what is left. False: nothing is. */
    fun stream(engine: Engine, t: Long, again: Boolean): Boolean {
        if (again) reopens++
        val left = SECONDS - elapsedS(t)
        if (left < 1) return false
        on = Part(t).also { parts += it }
        engine.streamTest(sel, left)
        return true
    }

    fun note(st: RadioStatus, t: Long) {
        val part = on ?: return
        part.noAnswer = st.rxState == "lost"
        val test = st.test ?: return
        if (firstAt == null && test.banks > 0) firstAt = t - (test.seconds * 1000).toLong()
        part.said = test
    }

    /** There is no radio for now: the adapter was [unplugged] or no longer answered, or the stream ended for good. */
    fun lost(unplugged: Boolean) {
        val part = on ?: return
        if (unplugged || part.noAnswer) breaks++ else freezes++
        on = null
    }

    /**
     * Its time is up, or no block has come for so long and none is near ([opening]: the radio is just being opened). What
     * came in one part ends by the radio's own clock, though the stream may have stood still for good.
     */
    fun over(t: Long, opening: Boolean): Boolean {
        if (on?.said?.done == true) return true
        if (firstAt != null) return elapsedS(t) >= SECONDS + if (tests().inOnePart) LATE_S else 0
        val late = t - begunAt - NO_DATA_MS
        val near = on?.let { t - it.at < FIRST_BLOCK_MS } ?: (opening && late < OPEN_MS)
        return late >= 0 && !near
    }

    fun state(t: Long) = if (on == null) UsbCheckState.Waiting(msps)
        else UsbCheckState.Measuring(msps, elapsedS(t).toInt().coerceAtMost(SECONDS))

    /** What came of it, measured until [t]. */
    fun result(t: Long): RateCheck {
        val tests = tests()
        val whole = tests.inOnePart && tests.last().done   // the radio kept the time itself
        val seconds = if (whole) tests.sumOf { it.seconds } else elapsedS(t).coerceIn(0.0, SECONDS.toDouble())
        return RateCheck(msps, tests, seconds, reopens, freezes, breaks)
    }

    companion object {
        /** How long each rate is measured for (s). */
        const val SECONDS = 60
        /** A rate with no block at all is over after this ... */
        const val NO_DATA_MS = 30_000L
        /** ... unless a first block may be near: so long after the radio was put on the test, or while it is being opened. */
        const val FIRST_BLOCK_MS = 5_000L
        const val OPEN_MS = 15_000L
        /** How much longer than [SECONDS] the radio's own clock is waited for (s). */
        const val LATE_S = 5

        /** What came did so in one go. */
        private val List<RadioStatus.Test>.inOnePart get() = count { it.banks > 0 } == 1
    }
}

/** How one sample rate did ([RateRun]), by what the radio last said of each of the [parts], one without a block too. */
internal class RateCheck(
    val msps: Int,
    val parts: List<RadioStatus.Test>,
    /** How long it was measured for; 0: no block came. */
    val seconds: Double,
    /** How often the adapter was opened again. */
    val reopens: Int = 0,
    /** How often the stream ended for good though the adapter was there: that is held against the rate ... */
    val freezes: Int = 0,
    /** ... and how often the adapter was gone (unplugged, or no answer from it): that is not. */
    val breaks: Int = 0,
) {
    private val aSecond = msps * 1e6 / 8192   // blocks
    /** Seconds of it with no block and no radio to say so: the adapter away, or being opened again. */
    val awayS = (seconds - parts.sumOf { it.seconds }).coerceAtLeast(0.0)
    val expected = (seconds * aSecond).toLong()
    /** Blocks that did not come, or came without their samples. */
    val lost = (parts.sumOf { it.lost } + (awayS * aSecond).toLong()).coerceAtMost(expected)
    /** The seconds as said to the user, and in how many of them something was lost. */
    val saidSeconds = seconds.roundToInt()
    val badSeconds = (parts.sumOf { it.badSeconds } + ceil(awayS).toInt()).coerceAtMost(saidSeconds)
    val stale = parts.sumOf { it.stale }

    private val expectedOfParts = parts.sumOf { it.expected }
    /** The share lost while it streamed, but for what Android's resets of the port cost. */
    val share = parts.sumOf { it.lost - it.resetLost }.toDouble() / expectedOfParts.coerceAtLeast(1)

    /** Too many of its blocks had old samples in: the USB sends them too slowly. */
    val late = stale > expectedOfParts * MOST_STALE
    /** The link brought them, but the phone was too slow for so many of its blocks. */
    val phoneSlow = parts.sumOf { it.appDropped } > expectedOfParts * MOST_LOST

    /** The radio got to this rate. */
    val tried = seconds > 0 || parts.any { it.tuned }

    /** When Auto would have left this rate (s, [RadioStatus.Test.autoLeavesS]); null: it would not. */
    val autoLeavesS = parts.map { it.autoLeavesS }.firstOrNull { it >= 0 }

    /**
     * The link does not carry this rate: Auto would have left it, the stream ended, or more was lost than it should. Not
     * judged by what says nothing of the rate: the adapter gone, or its port reset.
     */
    val fails = freezes > 0 || autoLeavesS != null || share > MOST_LOST || late || tried && seconds <= 0 && breaks == 0
    /** ... or it does: for long enough to tell. */
    val carries = !fails && parts.sumOf { it.seconds } >= ENOUGH_S
    /**
     * Something was lost, and there was no picture for most of the time: that says little of a watch with one. A Galaxy Tab
     * S8+ lost blocks in 56 of 60 s at 40 MS/s with the transmitter off, and none with its picture there.
     */
    val unsure = (badSeconds > 0 || fails) && parts.sumOf { it.pictureS } * 2 < parts.sumOf { it.seconds }

    companion object {
        /** A rate has to have streamed for so long to be called good (s): Auto's rule is not asked in the first 10. */
        const val ENOUGH_S = 30.0
        /** The most of the blocks a steady link may lose (a third of a second in a minute), and have old samples in. */
        const val MOST_LOST = 0.005
        const val MOST_STALE = 0.05
    }
}
