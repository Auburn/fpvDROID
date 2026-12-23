package com.fpvdroid.app

import android.content.Context
import android.os.Handler
import android.os.SystemClock
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import kotlin.math.ceil
import kotlin.math.roundToInt

/** The USB check, as [UsbCheck.state] has it. */
sealed interface UsbCheckState {
    data object Idle : UsbCheckState
    /** [doneS] seconds of [UsbCheck.SECONDS] in at [msps] MS/s. */
    data class Measuring(val msps: Int, val doneS: Int) : UsbCheckState
    /** The adapter is away in the middle of it. */
    data class Waiting(val msps: Int) : UsbCheckState
    data object Saving : UsbCheckState
    /** Over, and the report [name] in [DevFolder.PATH]: what it says, in [words]. */
    data class Saved(val words: String, val name: String) : UsbCheckState
    /** Over without a report: why, in words. */
    data class Failed(val why: String) : UsbCheckState
}

/**
 * How one sample rate did: the radio's stream test ([Engine.streamTest]) of [UsbCheck.SECONDS], in as many [parts] as
 * the adapter was opened for it. The time runs from the first block on, whatever happens to the adapter: what does not
 * come meanwhile is lost.
 */
internal class RateCheck(val sel: Int, val msps: Int) {
    /** The parts so far, each as the radio last said it, the one under way included; one without a block too. */
    val parts = ArrayList<RadioStatus.Test>()
    /** How often the adapter was opened again. */
    var reopens = 0
    /** How often the stream ended for good though the adapter was there: that is held against the rate ... */
    var freezes = 0
    /** ... and how often the adapter was gone (unplugged, or no answer from it): that is not. */
    var breaks = 0
    /** How long it was measured for (s); 0: no block came. */
    var seconds = 0.0
        private set
    /** Seconds of it with no block and no radio to say so: the adapter away, or being opened again. */
    var awayS = 0.0
        private set

    /** It is over, [elapsedS] after its first block. */
    fun over(elapsedS: Double) {
        val measured = parts.sumOf { it.seconds }
        val whole = inOnePart && parts.last().done   // the radio kept the time itself
        seconds = if (whole) measured else elapsedS
        awayS = if (whole) 0.0 else (elapsedS - measured).coerceAtLeast(0.0)
    }

    /** What came did so in one go. */
    val inOnePart get() = parts.count { it.banks > 0 } == 1
    private val perSecond = msps * 1e6 / BANK
    val expected get() = (seconds * perSecond).toLong()
    private val expectedOfParts get() = parts.sumOf { it.expected }
    private val passedOver get() = parts.sumOf { it.queueDropped }
    private val short get() = expectedOfParts - parts.sumOf { it.banks } - passedOver
    /** Fewer came than the clocks' difference and a late thread at the end explain, whatever the stream told of. */
    private val shortByMore get() = short > expectedOfParts * CLOCKS + parts.count { it.banks > 0 } * LATE_S * perSecond
    private val lostOfParts get() = parts.sumOf { it.lost }.let { if (shortByMore) maxOf(it, short) else it }
    /** Blocks that did not come, or came without their samples. */
    val lost get() = (lostOfParts + (awayS * perSecond).toLong()).coerceAtMost(expected)
    /** The seconds as said to the user, and in how many of them something was lost. */
    val saidSeconds get() = seconds.roundToInt()
    val badSeconds: Int get() {
        val inParts = maxOf(parts.sumOf { it.badSeconds }, if (shortByMore) ceil(lostOfParts / perSecond).toInt() else 0)
        return (inParts + ceil(awayS).toInt()).coerceAtMost(saidSeconds)
    }
    val stale get() = parts.sumOf { it.stale }
    /** The share lost while it streamed, but for what Android's resets of the port cost. */
    val share get() = (lostOfParts - parts.sumOf { it.resetLost }).coerceAtLeast(0).toDouble() / expectedOfParts.coerceAtLeast(1)

    /** Too many of its blocks had old samples in: the USB sends them too slowly. */
    val late get() = stale > expectedOfParts * MOST_STALE
    /** The link brought them, but the phone was too slow to work on so many of its blocks. */
    val phoneSlow get() = passedOver > expectedOfParts * MOST_LOST

    /** The radio got to this rate. */
    val tried get() = seconds > 0 || parts.any { it.tuned }

    /** When Auto would have left this rate (s, [RadioStatus.Test.autoLeavesS]); null: it would not. It only ever leaves 40. */
    val autoLeavesS get() = parts.map { it.autoLeavesS }.firstOrNull { it >= 0 && msps == 40 }

    /**
     * The link does not carry this rate: Auto would have left it, the stream ended, or more was lost than it should. Not
     * judged by what says nothing of the rate: the adapter gone, or its port reset.
     */
    val fails get() = freezes > 0 || autoLeavesS != null || share > MOST_LOST || late ||
        tried && seconds <= 0 && breaks == 0
    /** ... or it does: for long enough to tell. */
    val carries get() = !fails && parts.sumOf { it.seconds } >= ENOUGH_S

    companion object {
        const val BANK = 8192   // samples in a block
        /** How far the two clocks may be apart: 200 ppm, some times what their crystals are good for. */
        const val CLOCKS = 2e-4
        /** The blocks still on their way as a test ends: more than the transfers posted hold (s). */
        const val LATE_S = 0.05
        /** A rate has to have streamed for so long to be called good (s): Auto's rule is not asked in the first 10. */
        const val ENOUGH_S = 30.0
        /** The most of the blocks a steady link may lose (a third of a second in a minute), and have old samples in. */
        const val MOST_LOST = 0.005
        const val MOST_STALE = 0.05
    }
}

/**
 * The USB check of the Signal tab's Developer options: whether this phone's USB link carries the adapter's data as fast as
 * it comes, at 40 and then at 20 MS/s, in an analog watch that counts it; and a text file of it in [DevFolder.PATH] to
 * send with a bug report ([UsbReport]).
 *
 * It is for the phones with which that goes wrong. So it goes on when the adapter is lost and opened again ([UsbLink]
 * does that), counts what that cost, and always ends: a rate is over [SECONDS] after its first block, or [NO_DATA_MS]
 * after it was begun if none came (a little later where one may be near), and all of it is over once the adapter is away
 * and the link has given up on it for [GONE_MS]. With no radio to begin with and none coming, or the adapter on a USB 2
 * link, which has room for neither rate, the report says that at once.
 *
 * The activity tells it of the link ([linkChanged], [radioUp]) and of every status ([note], [poll]). All on the UI thread.
 */
internal class UsbCheck(private val context: Context, private val engine: Engine, private val settings: Settings,
                        private val phone: PhoneState, private val link: () -> UsbLink, ui: Handler, private val logFile: File,
                        /** The radio is the app's again. */
                        private val over: () -> Unit) {
    private val offUi = OffUi(ui)
    private var plan = emptyList<RateCheck>()
    private var at = 0                  // which of the plan is being measured
    private val rate get() = plan[at]
    private val begun get() = plan.take(at + 1)
    private var soaking = false
    private var streaming = false       // the radio is on this rate's test
    private var part = false            // ... and its last part is the one under way
    private var begunAt = 0L            // this rate (elapsedRealtime) ...
    private var firstAt = 0L            // ... and its first block; 0: none yet
    private var startedAt = 0L          // the check
    private var goneAt = 0L             // the link gave up (0: it has not)
    private var goneBefore = false      // ... before the check began
    private var wasUp = false           // there has been a radio since the check began
    private var noAnswer = false        // the radio last said the adapter no longer answers
    private var toldFallback = false
    private var hot = false             // Android called the phone hot meanwhile
    private var trouble = ""            // what the link last said was wrong, in the status line's words ...
    private var troubleOf: UsbLink.State? = null  // ... and in which state
    private var streamedAt = 0L         // when the radio was last put on a test
    private val events = ArrayList<Event>()

    /** What happened, [atMs] into the check. */
    class Event(val atMs: Long, val what: String)

    var state: UsbCheckState = UsbCheckState.Idle
        private set
    /** The radio is this check's, or would be if it were there. */
    var running = false
        private set
    /** The "soak" debug extra's test, which goes on with the app away. */
    val soaks get() = running && soaking

    private fun now() = SystemClock.elapsedRealtime()
    /** The radio is up on a USB 2 link, which has room for neither rate. */
    private val onUsb2 get() = link().let { it.state == UsbLink.State.RUNNING && it.usb2 }

    /** Begin. False: not while one is [running] or being saved. */
    fun start(): Boolean {
        if (running || state == UsbCheckState.Saving) return false
        engine.log("usbtest: ${RATES.joinToString(" and ") { "${it.second} MS/s" }}, $SECONDS s each")
        begin(RATES.map { (sel, msps) -> RateCheck(sel, msps) }, soak = false)
        state = UsbCheckState.Measuring(rate.msps, 0)
        beginRate()
        if (link().state == UsbLink.State.RUNNING) radioUp() else linkChanged()
        goneBefore = goneAt > 0
        return true
    }

    /** The "soak" debug extra: [seconds] at 40 MS/s, for the log alone, and over when the adapter goes. */
    fun soak(seconds: Double) {
        begin(listOf(RateCheck(1, 40)), soak = true)
        stream(seconds)
    }

    private fun begin(rates: List<RateCheck>, soak: Boolean) {
        plan = rates
        at = 0
        soaking = soak
        streaming = false
        goneAt = 0
        goneBefore = false
        wasUp = false
        noAnswer = false
        toldFallback = false
        hot = false
        trouble = ""
        troubleOf = null
        events.clear()
        startedAt = now()
        running = true
    }

    private fun beginRate() {
        firstAt = 0
        begunAt = now()
        say("${rate.msps} MS/s")
        phoneNow()
    }

    private fun stream(seconds: Double) {
        streaming = true
        streamedAt = now()
        part = false
        engine.streamTest(rate.sel, seconds)
    }

    /** Taken back: nothing is saved. */
    fun stop() {
        if (!running) return
        engine.log("usbtest: stopped")
        running = false
        state = UsbCheckState.Idle
        over()
    }

    /** The app is no longer on the screen: Android slows it down there, and the figures would be of that. */
    fun left() {
        if (!running || soaking) return
        stop()
        state = UsbCheckState.Failed(context.getString(R.string.usb_check_left))
    }

    /** The radio is up, at the start or again: on with the rate, for what is left of its time. */
    fun radioUp() {
        if (!running || soaking) return
        if (onUsb2) {
            say("the adapter: on USB 2")
            trouble = context.getString(R.string.usb_check_usb2)
            endRate()
            return finish()
        }
        if (wasUp) {
            rate.reopens++
            say("the adapter is open again")
        }
        wasUp = true
        goneAt = 0
        val left = if (firstAt == 0L) SECONDS.toDouble() else SECONDS - (now() - firstAt) / 1000.0
        if (left < 1) rateOver() else stream(left)
    }

    /** The link has changed, and there is no radio for now. */
    fun linkChanged() {
        val l = link()
        if (!running || l.state == UsbLink.State.RUNNING) return
        if (soaking) {
            running = false
            return
        }
        if (streaming) if (noAnswer || l.state == UsbLink.State.NO_ADAPTER) rate.breaks++ else rate.freezes++
        streaming = false
        noAnswer = false
        say(listOf("the adapter: " + l.state.name.lowercase(Locale.US).replace('_', ' '), l.message, l.cause)
            .filter { it.isNotEmpty() }.joinToString("; "))
        if (l.state in TROUBLE) {
            trouble = StatusWords(context).link(l).let {
                if (l.state == UsbLink.State.DENIED) "${it.headline}. ${it.detail}" else it.detail
            }
            troubleOf = l.state
        } else if (troubleOf == UsbLink.State.PERMISSION) trouble = ""   // (answered)
        goneBefore = false
        goneAt = if (l.state in GIVEN_UP) now() else 0
    }

    /** The radio's figures, before anything is made of them: the link may be about to close it over this status. */
    fun note(st: RadioStatus) {
        if (!running || !streaming) return
        noAnswer = st.rxState == "lost"
        if (st.fallback && !toldFallback) say("(Auto had gone to 20 MS/s before this check)")
        toldFallback = true
        val test = st.test ?: return
        if (firstAt == 0L && test.banks > 0) firstAt = now() - (test.seconds * 1000).toLong()
        if (part) rate.parts[rate.parts.size - 1] = test else rate.parts += test
        part = true
    }

    /** At each refresh, with the radio up or not, after [note]. It may end here ([running]). */
    fun poll() {
        if (!running) return
        val done = streaming && part && rate.parts.last().done
        if (soaking) {
            if (!done) return
            engine.log("usbtest: soak over: ${rate.parts.last().json}")
            running = false
            return over()
        }
        val t = now()
        // (the first reading may be from long before)
        if ((phone.reading(t)?.thermal ?: 0) > 0 && t - startedAt > PhoneState.READ_EVERY_MS) hot = true
        val doneS = if (firstAt == 0L) 0.0 else (t - firstAt) / 1000.0
        when {
            // (measured until then: what follows is a wait)
            goneAt > 0 -> if (goneBefore || t - goneAt >= GONE_MS) {
                endRate(goneAt)
                finish()
            }
            // (the first part ends by the radio's own clock; the stream may have stood still for good, though)
            done || doneS >= SECONDS + (if (rate.inOnePart) LATE_S else 0) -> rateOver()
            firstAt == 0L && t - begunAt >= NO_DATA_MS && !aboutToCome(t) -> if (wasUp) rateOver() else finish()
        }
        if (running) state = when {
            !streaming -> UsbCheckState.Waiting(rate.msps)
            else -> UsbCheckState.Measuring(rate.msps, if (firstAt == 0L) 0 else ((t - firstAt) / 1000).toInt().coerceAtMost(SECONDS))
        }
    }

    /** A first block may be near: the radio is just on the test, or just being opened. */
    private fun aboutToCome(t: Long) = when {
        streaming -> t - streamedAt < FIRST_BLOCK_MS
        else -> link().state.let { it == UsbLink.State.OPENING || it == UsbLink.State.REOPENING } && t - begunAt < NO_DATA_MS + OPEN_MS
    }

    /** The rate was measured [until] then. */
    private fun endRate(until: Long = now()) =
        rate.over(if (firstAt == 0L) 0.0 else ((until - firstAt) / 1000.0).coerceIn(0.0, SECONDS.toDouble()))

    private fun rateOver() {
        endRate()
        if (at == plan.size - 1) return finish()
        streaming = false
        at++
        beginRate()
        if (link().state == UsbLink.State.RUNNING) stream(SECONDS.toDouble())   // (else radioUp does)
    }

    private fun say(what: String) {
        events += Event(now() - startedAt, what)
        engine.log("usbtest: $what")
    }

    /** The phone's heat and clocks as they are now, into [events]. */
    private fun phoneNow() {
        val began = startedAt
        val t = now() - began
        offUi.run("USB check phone", { phone.text() }, { "$it" }) { if (startedAt == began) events += Event(t, "phone: $it") }
    }

    private fun finish() {
        running = false
        streaming = false
        engine.log("usbtest: all done: " + begun.flatMap { it.parts }.joinToString(" | ") { it.json })
        save()
        over()
    }

    private fun save() {
        state = UsbCheckState.Saving
        val words = words()
        val name = "fpvdroid-usb-check-${SimpleDateFormat("yyyyMMdd-HHmmss", Locale.US).format(Date())}.txt"
        val rates = if (wasUp) begun else emptyList()
        val soFar = events.toList()
        val t = now() - startedAt
        offUi.run<UsbCheckState>("USB check save", {
            val report = UsbReport(words, rates, soFar + Event(t, "phone: ${phone.text()}"))
            DevFolder.get(context).put(name, "text/plain") { out ->
                report.write(context, out)
                AppLogs.write(context, settings, logFile, out)
            }
            engine.log("usbtest: saved as $name")
            UsbCheckState.Saved(words, name)
        }, { e ->
            engine.log("usbtest: not saved ($e)")
            UsbCheckState.Failed(words + " " + context.getString(R.string.dev_capture_not_saved, e.message ?: e.toString()))
        }) { state = it }
    }

    // ------------------------------------------------------------------------------------------ what came of it
    /** In plain words: how each rate did, then what to do. */
    private fun words(): String {
        if (!wasUp) return withoutRadio()
        val said = begun.map { r ->
            when {
                r.saidSeconds > 0 && r.badSeconds == 0 && r.late ->
                    context.getString(R.string.usb_check_late, r.msps, (100.0 * r.stale / r.expected.coerceAtLeast(1)).roundToInt())
                r.saidSeconds > 0 && r.badSeconds == 0 -> context.getString(R.string.usb_check_no_drops, r.msps, r.saidSeconds)
                r.saidSeconds > 0 -> context.getString(R.string.usb_check_drops, r.msps, r.badSeconds, r.saidSeconds)
                r.tried -> context.getString(R.string.usb_check_no_data, r.msps)
                else -> context.getString(R.string.usb_check_not_tried, r.msps)
            }
        }
        val breaks = begun.sumOf { r -> r.breaks + r.parts.sumOf { it.portResets }.toInt() }
        return (said + listOfNotNull(
            if (breaks > 0) context.resources.getQuantityString(R.plurals.usb_check_breaks, breaks, breaks) else null,
            rateAdvice(breaks), phoneAdvice(), linkNow(),
            if (hot && begun.any { it.fails }) context.getString(R.string.usb_check_hot) else null)).joinToString(" ")
    }

    /** Which rate to use. Nothing, where the check did not get to both, or could not tell of one that matters. */
    private fun rateAdvice(breaks: Int): String? {
        if (at < plan.size - 1 || plan.any { !it.tried }) return null
        val (at40, at20) = plan
        fun less(a: RateCheck, b: RateCheck) = a.seconds > 0 && (b.seconds <= 0 || b.badSeconds > 0 && a.badSeconds * 2 <= b.badSeconds)
        return when {
            at40.carries -> if (breaks == 0) context.getString(R.string.usb_check_use_40) else null
            !at40.fails -> null
            // (what Auto leaves 40 for may still be less than 20 loses)
            at20.carries && at40.autoLeavesS != null && at40.share < at20.share && less(at40, at20) ->
                context.getString(R.string.usb_check_better_at_40)
            at20.carries -> context.getString(R.string.usb_check_use_20)
            !at20.fails -> null
            less(at20, at40) -> context.getString(R.string.usb_check_less, at20.msps)
            less(at40, at20) -> context.getString(R.string.usb_check_less, at40.msps)
            else -> context.getString(R.string.usb_check_neither)
        }
    }

    /** What a phone too slow for a rate can do. */
    private fun phoneAdvice(): String? {
        val slow = begun.lastOrNull { it.phoneSlow } ?: return null
        return context.getString(R.string.usb_check_phone_slow, slow.msps) + when {
            slow !== plan.last() -> if (slow.fails) "" else " " + context.getString(R.string.usb_check_phone_slow_rate)
            settings.diversity == Diversity.COMBINE -> " " + context.getString(R.string.usb_check_phone_slow_best)
            else -> ""
        }
    }

    /** What is wrong with the link as the check ends, if anything is. */
    private fun linkNow(): String? = when {
        link().state == UsbLink.State.NO_ADAPTER -> context.getString(R.string.usb_check_gone)
        link().state in TROUBLE || onUsb2 -> trouble
        else -> null
    }

    /** There was no radio at all: what the link said, or what is plugged in instead of an adapter. */
    private fun withoutRadio(): String {
        val other = if (link().state == UsbLink.State.NO_ADAPTER) UsbReport.others(context).firstOrNull() else null
        return if (other != null) context.getString(R.string.usb_check_unknown, other)
        else trouble.ifEmpty { context.getString(R.string.usb_check_no_start, (NO_DATA_MS / 1000).toInt()) }
    }

    /** The activity has gone. */
    fun close() {
        running = false
        offUi.close()
    }

    companion object {
        /** How long each rate is measured for (s). */
        const val SECONDS = 60
        /** The rates, in order: the radio's number for each, and its MS/s. */
        val RATES = listOf(1 to 40, 2 to 20)
        /** A rate with no block at all is over after this. */
        const val NO_DATA_MS = 30_000L
        /** The link has given up on the adapter for so long: so does the check. */
        const val GONE_MS = 10_000L
        /** ... unless a first block may be near: so long after the radio was put on the test, or while it is being opened. */
        const val FIRST_BLOCK_MS = 5_000L
        const val OPEN_MS = 15_000L
        /** How much longer than [SECONDS] the radio's own clock is waited for (s). */
        const val LATE_S = 5
        /** The link's states that nothing but the user ends, or Android giving the adapter back. */
        private val GIVEN_UP = setOf(UsbLink.State.NO_ADAPTER, UsbLink.State.DENIED, UsbLink.State.FAILED)
        /** ... and those whose words on the status line say what is wrong. */
        private val TROUBLE = GIVEN_UP + setOf(UsbLink.State.PERMISSION, UsbLink.State.WAITING)
    }
}
