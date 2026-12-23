package com.fpvdroid.app

import android.os.PowerManager
import kotlin.math.abs
import kotlin.math.roundToInt

/**
 * What the info section of the full-screen picture says of the watch ([InfoLine]): where it is, what it is, how well it
 * arrives, and how the phone is keeping up. A figure is null where there is none to give.
 */
data class WatchInfo(
    /** The channel watched ("R4"; null: a frequency on none). */
    val channel: String?,
    /** Its frequency (MHz): the channel's own, or with none, the frequency chosen. */
    val mhz: Int,
    /** How far the VTX is from [mhz], as the radio measures where it is (MHz, + above); null: not measured. */
    val offsetMhz: Double? = null,
    /** The adapter streams over a USB 2 link, where the VTX's offset is not measured. */
    val usb2: Boolean = false,
    /** The picture's analog standard or HDZero mode ("NTSC", "HDZero 720p60"); null: no picture is locked. */
    val format: String? = null,
    /** Each antenna's signal over noise, dB. B's is null on an adapter with one path. */
    val snrA: Double? = null,
    val snrB: Double? = null,
    /** Diversity Best: the antenna in use (0 A, 1 B); null: both are (Combine), or there is only one. */
    val using: Int? = null,
    /** How much of the picture arrived lately ([Reception]); null: nothing to say of it. */
    val reception: Reception? = null,
    /** The blocks of samples that came over USB, % of those the adapter sent, lately. */
    val usb: Int? = null,
    /** The stream's sample rate (MS/s); null: none streams. */
    val rateMsps: Int? = null,
    /** [rateMsps] is the one the stream fell back to, 40 having kept dropping out. */
    val fellBack: Boolean = false,
    /** The adapter's gain (dB) where it is the app's to set (Auto); null: set by hand. */
    val gainDb: Int? = null,
    /** The busiest of the processing threads, % of its time. */
    val load: Int? = null,
    /** The phone's battery and heat; null: not read yet. */
    val phone: PhoneReading? = null,
    /** An HDZero watch (else analog). */
    val hdzero: Boolean = false,
)

/** How much of the picture arrived lately, as each system tells it. */
sealed interface Reception {
    /** An analog picture's lines that found their sync, %. */
    data class Lock(val percent: Int) : Reception

    /**
     * Of an HDZero picture's blocks, the share received corrupt (0..1), as the decoder judges them where it hides them
     * (HDZero's Hide bad blocks; native/dsp/hdz/blocks.h HideCount).
     */
    data class Corrupt(val share: Double) : Reception
}

/**
 * The phone as the info section shows it: its battery's charge (%) and temperature (°C), and Android's own judgement of
 * its heat ([thermal]: PowerManager.THERMAL_STATUS_*). null where the phone does not say.
 */
data class PhoneReading(val batteryPct: Int?, val batteryC: Double?, val thermal: Int = PowerManager.THERMAL_STATUS_NONE)

/** How a figure stands: as it should, low enough to watch (amber), or bad (red). */
enum class Level { OK, LOW, BAD }

/**
 * Where each figure of the info section turns amber ([Level.LOW]) and red ([Level.BAD]). A figure with no level here is
 * never coloured.
 */
object Levels {
    /** Of an analog picture's lines, those that found their sync, %: a weak one is still held under half (holding). */
    const val LOCK_LOW = 90
    const val LOCK_BAD = 50
    /** Of an HDZero picture's blocks, those received corrupt (share): from 1 in 100, a weak signal's (1 in 10: its
     * hiding holds parts of the picture for frames). */
    const val CORRUPT_LOW = 0.01
    const val CORRUPT_BAD = 0.10
    /** Of the adapter's blocks, those that came over USB, %: one in a hundred lost tears the picture. */
    const val USB_LOW = 99
    const val USB_BAD = 95
    /** The busier processing thread, %: at BAD the phone can't keep up ([KeepingUp.FULL_LOAD]). */
    const val LOAD_LOW = 85
    val LOAD_BAD = (KeepingUp.FULL_LOAD * 100).roundToInt()
    /** The VTX this far off its channel (MHz): a weak signal so far off the tuning is hard to lock. */
    const val OFFSET_LOW = 2.0
    /** The battery's charge, %. */
    const val BATTERY_LOW = 20
    const val BATTERY_BAD = 10
    /** The battery's temperature (°C) where a phone's clocks are already held back, before Android's thermal status says
     * so (a Pixel 8 Pro: from about 34, its status at 38.5). */
    const val HEAT_LOW = 38.0

    fun lock(percent: Int): Level = under(percent, LOCK_LOW, LOCK_BAD)
    fun corrupt(share: Double): Level = when {
        share >= CORRUPT_BAD -> Level.BAD
        share >= CORRUPT_LOW -> Level.LOW
        else -> Level.OK
    }
    fun reception(r: Reception): Level = when (r) {
        is Reception.Lock -> lock(r.percent)
        is Reception.Corrupt -> corrupt(r.share)
    }
    fun usb(percent: Int): Level = under(percent, USB_LOW, USB_BAD)
    fun load(percent: Int): Level = when {
        percent >= LOAD_BAD -> Level.BAD
        percent >= LOAD_LOW -> Level.LOW
        else -> Level.OK
    }
    fun offset(mhz: Double): Level = if (abs(mhz) >= OFFSET_LOW) Level.LOW else Level.OK
    fun battery(percent: Int): Level = when {
        percent <= BATTERY_BAD -> Level.BAD
        percent <= BATTERY_LOW -> Level.LOW
        else -> Level.OK
    }
    /** Red from Android's severe on; amber from its light on, or from [HEAT_LOW]. */
    fun heat(p: PhoneReading): Level = when {
        p.thermal >= PowerManager.THERMAL_STATUS_SEVERE -> Level.BAD
        p.thermal >= PowerManager.THERMAL_STATUS_LIGHT || (p.batteryC ?: 0.0) >= HEAT_LOW -> Level.LOW
        else -> Level.OK
    }

    private fun under(percent: Int, low: Int, bad: Int) = when {
        percent < bad -> Level.BAD
        percent < low -> Level.LOW
        else -> Level.OK
    }
}

/**
 * The info section's figures, from one status poll to the next: those that are a share or a mean of the last
 * [WINDOW_MS] are worked out here, from what the radio counts and says at each poll.
 */
internal class WatchFigures {
    private val usb = RecentShare(WINDOW_MS)
    private val corrupt = RecentShare(WINDOW_MS)
    private val lock = RecentMean(WINDOW_MS)
    private val offset = RecentMean(WINDOW_MS)
    private var watched: Pair<Int, Boolean>? = null   // the frequency and the system counted for

    /** No watch: what was counted before says nothing of what comes. (Another channel clears them itself.) */
    fun clear() {
        watched = null
        usb.clear()
        corrupt.clear()
        lock.clear()
        offset.clear()
    }

    /**
     * The figures of the watch on [channel] (null: on none) at [mhz], after the radio said [st]; the phone read
     * [phone]. [now]: ms of the uptime clock.
     */
    fun update(st: RadioStatus, channel: String?, mhz: Int, phone: PhoneReading?, now: Long): WatchInfo {
        if (watched != mhz to st.hdzero) {   // another channel's figures are no measure of this one
            clear()
            watched = mhz to st.hdzero
        }
        val v = st.video
        val a = st.antennas
        // (HDZero's "lock" is its picture or none: its blocks say more. None decoded lately, none of them: no picture,
        // or hiding off, which does not judge them)
        val reception = if (st.hdzero) {
            st.hdzBlocks?.let { b -> corrupt.update(b.bad, b.all - b.bad, now) }?.let { Reception.Corrupt(it) }
        } else {
            v?.let { lock.update(it.lock, now) }?.let { Reception.Lock((it * 100).roundToInt().coerceIn(0, 100)) }
        }
        val streaming = st.watchMsps > 0
        return WatchInfo(
            channel = channel,
            mhz = mhz,
            offsetMhz = offset.update(st.carrierMhz?.let { it - mhz }, now),
            usb2 = streaming && !st.usb3,
            format = v?.takeIf { it.locked }?.std?.ifEmpty { null },
            snrA = a?.snrA ?: st.snrDb,   // (one path: the watch's own figure is antenna A's)
            snrB = a?.snrB,
            using = a?.takeIf { it.diversity == Diversity.BEST }?.active,
            reception = reception,
            // blocks the adapter's stream gave up on never came; ones the app's own queues lost did (KeepingUp)
            usb = if (st.banks >= 0) usb.update(st.banks, st.streamDropped, now)?.let { (it * 100).roundToInt() } else null,
            rateMsps = if (streaming) st.watchMsps.roundToInt() else null,
            fellBack = st.fallback && streaming,
            gainDb = if (st.gainAuto && streaming) st.gainDb.roundToInt() else null,
            load = (st.load * 100).roundToInt().coerceIn(0, 100),
            phone = phone,
            hdzero = st.hdzero,
        )
    }

    companion object {
        /** Long enough to be steady on a figure polled four times a second, short enough to follow a fade. */
        const val WINDOW_MS = 2000L
    }
}

/**
 * Of two counts that only rise, the first one's share (0..1) of what the last [windowMs] added to both: blocks that
 * came of those that came or were lost, blocks corrupt of those corrupt or not. A count that has gone down is a new
 * counter (the adapter opened again, another watch), and counts not heard of for longer than the window have not been
 * followed: either way it starts over.
 */
internal class RecentShare(private val windowMs: Long) {
    private class Seen(val at: Long, val first: Long, val second: Long)
    private val seen = ArrayDeque<Seen>()

    fun clear() = seen.clear()

    /** After the counts stood at [first] and [second] at [now] (ms). null: nothing to measure from, or nothing added. */
    fun update(first: Long, second: Long, now: Long): Double? {
        seen.lastOrNull()?.let { if (now - it.at > windowMs || first < it.first || second < it.second) seen.clear() }
        seen.addLast(Seen(now, first, second))
        // measured from the newest count that is a whole window old (the one before it, until there is such a one)
        while (seen.size > 2 && seen[1].at <= now - windowMs) seen.removeFirst()
        if (seen.size < 2) return null
        val a = first - seen.first().first
        val b = second - seen.first().second
        return if (a + b <= 0) null else a.toDouble() / (a + b)
    }
}

/** The mean of what a figure was at each poll of the last [windowMs] where it had one; null: none in the window. */
internal class RecentMean(private val windowMs: Long) {
    private val seen = ArrayDeque<Pair<Long, Double>>()

    fun clear() = seen.clear()

    fun update(value: Double?, now: Long): Double? {
        if (value != null) seen.addLast(now to value)
        while (seen.isNotEmpty() && seen.first().first <= now - windowMs) seen.removeFirst()
        return if (seen.isEmpty()) null else seen.sumOf { it.second } / seen.size
    }
}
