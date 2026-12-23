package com.fpvdroid.app

import android.content.Context
import android.os.Handler
import android.os.SystemClock
import com.fpvdroid.app.RecordingProgress.End
import org.json.JSONException
import org.json.JSONObject
import java.io.File
import java.io.OutputStream
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.concurrent.atomic.AtomicLong
import java.util.zip.Deflater
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream
import kotlin.math.roundToInt

/** The IQ capture, as [DevTools.state] has it; [name]: its files' name without their endings ("rec-20261217-134602"). */
sealed interface CaptureState {
    data object Idle : CaptureState
    /** Asked for: it begins with the next samples of a watched channel (none come while scanning or sweeping). */
    data class Waiting(val name: String) : CaptureState
    /** [doneS] of [totalS] seconds of the stream taken. */
    data class Capturing(val name: String, val doneS: Double, val totalS: Double) : CaptureState
    /**
     * All of it taken (or cut short), the rest, held in memory where the phone stores it more slowly than it came,
     * being written out: [share] of it so far (0..1; native/radio/recording.h).
     */
    data class WritingOut(val name: String, val share: Double) : CaptureState
    /** Being put into its .zip in [DevFolder.PATH]: [share] of its samples so far. */
    data class Saving(val name: String, val share: Float) : CaptureState
    /**
     * [name] (its .zip) in [DevFolder.PATH], [bytes] long. [whole] false: cut short (the adapter was closed).
     * [leftOutPercent]: the share of its banks the radio left out, the phone not storing them as fast as they came
     * (native/radio/recording.h); 0: none, 1 at least where any were.
     */
    data class Saved(val name: String, val bytes: Long, val whole: Boolean, val leftOutPercent: Int = 0) : CaptureState
    /** Not captured, or not saved: why, in words. */
    data class Failed(val why: String) : CaptureState
}

/** Save logs, as [DevTools.state] has it. */
sealed interface LogsState {
    data object Idle : LogsState
    data object Saving : LogsState
    data class Saved(val name: String) : LogsState
    data class Failed(val why: String) : LogsState
}

/** What the Signal tab's Developer options say of their work. */
data class DevState(
    val capture: CaptureState = CaptureState.Idle,
    val logs: LogsState = LogsState.Idle,
    /** The series [capture] is of; null: it is on its own. */
    val series: Series? = null,
    val usb: UsbCheckState = UsbCheckState.Idle,
    /** The rate the next capture's size is reckoned at, MS/s. */
    val msps: Int = 40,
) {
    /** Another capture follows [capture]. */
    val more get() = series?.goesOn == true
    /** A capture is asked for, under way or being saved, or another follows. */
    val capturing get() = more || capture.let {
        it is CaptureState.Waiting || it is CaptureState.Capturing || it is CaptureState.WritingOut || it is CaptureState.Saving
    }
}

/**
 * Captures of [seconds], one after another: [nth] is the last asked for, from 1, and while the series [goesOn] another
 * follows it, [DevTools.PAUSE_S] after it is saved.
 */
data class Series(val seconds: Double, val nth: Int = 1, val goesOn: Boolean = true)

/**
 * The radio's IQ recordings as [Engine.recording] says them (native/radio/recording.h, Recording::Progress), each by
 * its prefix (a path without endings; "": none): the request [waiting] for a watch's samples, the one under way
 * ([busy]) [doneS] of [totalS] seconds in, or [writingOut] the rest of it with [written] of it (0..1) written, and the
 * last one to end ([last]) and how ([lastEnd]).
 */
class RecordingProgress(o: JSONObject) {
    enum class End { NONE, WHOLE, CUT, FAILED }

    val waiting: String = o.optString("waiting")
    val busy: String = o.optString("busy")
    val doneS = o.optDouble("done_s", 0.0)
    val totalS = o.optDouble("total_s", 0.0)
    val writingOut = o.optBoolean("writing_out")
    val written = o.optDouble("written", 0.0)
    val last: String = o.optString("last")
    val lastEnd = End.entries.firstOrNull { it.name.equals(o.optString("last_end"), ignoreCase = true) } ?: End.NONE
}

/** A zip whose deflater hands on a MB at a time, not 512 bytes: of a GB of samples, that was two million calls. */
private class WideZip(out: OutputStream) : ZipOutputStream(out) {
    init { buf = ByteArray(1 shl 20) }
}

/**
 * The Signal tab's Developer options, the app's side: an IQ capture, and the logs, each saved to [DevFolder.PATH].
 *
 * A capture is the radio's debug recording ([Engine.record]: PREFIX.pk48, PREFIX.seq and PREFIX.json): the next
 * seconds of the watched channel's samples, both antennas, as they come off the adapter, packed losslessly as
 * wifi-sdr's pk48 while they come (1.6 to 3.3 times smaller than the 320 MB a second of them at 40 MS/s; zip's own
 * deflate took 20 to 28 s for 5 s of capture and left it a fifth bigger). The radio writes them into the app's own
 * folder ([dataDir]), the quickest place on the phone for it, and leaves out of the recording what the phone cannot
 * store as fast as it comes (native/radio/recording.h), the live picture going on. The activity has this follow the
 * radio's recording at each refresh ([poll]), whatever the adapter is doing: one is cut short by the adapter closing.
 * Once it has ended, a worker makes one PREFIX.zip of it in [DevFolder.PATH] ([save]): the .pk48 as it is,
 * its .json (in wifi-sdr's keys for pk48: kp_replay and hdz_replay read it, and wifi-sdr's tools), the .seq and the
 * logs ([AppLogs]); then the recording's own files go. One at a time; or a series of them, one after another until
 * [stopCapture], each asked for [PAUSE_S] after the one before is wholly saved, so that none is taken while the phone
 * is still storing another. A series also ends with a capture that could not be made or saved (no room left, say); one
 * cut short by the adapter closing is saved and the series goes on, the next waiting for the adapter to be back.
 *
 * Saving the logs puts one text file there ([AppLogs]): the app's log, Android's log of the app, and what phone,
 * version and settings they are of.
 */
internal class DevTools(
    private val context: Context,
    private val engine: Engine,
    private val settings: Settings,
    ui: Handler,
    /** The log file the engine writes ([Engine.init]). */
    private val logFile: File,
    /** The rate a capture's size and the room it needs are reckoned at, MS/s: the one a watch is asked to run at (one
     * that has fallen back to 20 takes half as much). */
    private val msps: () -> Int,
) {
    private val shelf get() = DevFolder.get(context)
    private val res get() = context.resources
    private val offUi = OffUi(ui)

    // ------------------------------------------------------------------------------------------ IQ capture
    private var asked: String? = null   // the capture asked for (its prefix: a path without endings), until it ends
    private var captureState: CaptureState = CaptureState.Idle
    private var saving: Saving? = null  // the recording being put into its .zip

    /** A recording being saved: its [name], the [bytes] of its .pk48, and how many of them have been [read]. */
    private class Saving(val name: String, val bytes: Long) {
        val read = AtomicLong()
        val state get() = CaptureState.Saving(name, if (bytes > 0) read.get().toFloat() / bytes else 0f)
    }

    private val names = HashSet<String>()  // the captures' so far
    private var overAt = 0L             // when the last capture was over, saved or not (elapsedRealtime)
    private var series: Series? = null  // the series the last capture asked for is of; null: it is on its own

    private var logs: LogsState = LogsState.Idle

    /** What the Developer options say of their work. */
    val state get() = DevState(saving?.state ?: captureState, logs, series, msps = msps())

    /** A capture is asked for, under way or being saved, or its series goes on: nothing else is begun until it is over. */
    private val busy get() = asked != null || saving != null || state.more

    /** Capture the next [seconds] of the watched channel, and [again] and again until [stopCapture]. Not while [busy]. */
    fun startCapture(seconds: Double, again: Boolean) {
        if (busy) return
        series = if (again) Series(seconds) else null
        capture(seconds)
    }

    private fun capture(seconds: Double) {
        val dir = context.dataDir()
        // written there, then copied into the shared folder on the same storage while it is still there: room for
        // it twice (pk48 is never bigger than the words, but for a few bytes a bank)
        val need = captureBytes(seconds, msps()) * 2 + ROOM_SPARE
        val free = dir.usableSpace
        if (free < need) {
            over(CaptureState.Failed(res.getString(R.string.dev_capture_no_room, sizeWords(res, need), sizeWords(res, free))))
            engine.log("dev: no room for an IQ capture of ${seconds.toInt()} s: ${free / 1_000_000} MB free")
            return
        }
        // its own name: a recording kept from a save that failed may have this second's, or, the phone's clock set
        // back, one before it, which the radio would say has ended
        val stamp = "rec-${stamp()}"
        val name = generateSequence(1) { it + 1 }.map { if (it == 1) stamp else "$stamp-$it" }
            .first { n -> n !in names && listOf(".pk48", ".zip").none { File(dir, n + it).exists() } }
        names += name
        val prefix = File(dir, name).absolutePath
        asked = prefix
        captureState = CaptureState.Waiting(name)
        engine.log("dev: IQ capture of ${seconds.toInt()} s -> $name" + (series?.let { ", number ${it.nth} of a series" } ?: ""))
        engine.record(seconds, prefix)
    }

    /**
     * No more captures: a series ends with the one under way, which runs to its end and is saved. One still waiting for
     * samples is taken back: [poll] says so, or that the radio had begun it already.
     */
    fun stopCapture() {
        series = series?.copy(goesOn = false)
        if (state.capture !is CaptureState.Waiting) return
        engine.record(0.0, "")
        engine.log("dev: IQ capture taken back")
    }

    /**
     * At each refresh, whatever the adapter is doing: the capture asked for, as the radio says of its recordings, or
     * the next of a series, once it is due.
     */
    fun poll() {
        val prefix = asked ?: return goOn()
        val rec = try {
            RecordingProgress(JSONObject(engine.recording()))
        } catch (e: JSONException) {
            return
        }
        when (prefix) {
            rec.last -> ended(prefix, rec.lastEnd)
            rec.busy -> captureState =
                if (rec.writingOut) CaptureState.WritingOut(File(prefix).name, rec.written)
                else CaptureState.Capturing(File(prefix).name, rec.doneS, rec.totalS)
            rec.waiting -> {}
            else -> {   // taken back, or another asked for in its place
                asked = null
                over(CaptureState.Idle)
            }
        }
    }

    /** The next capture of a series that goes on, once the last has been saved for [PAUSE_S]. */
    private fun goOn() {
        val s = series?.takeIf { it.goesOn } ?: return
        if (saving != null || SystemClock.elapsedRealtime() < overAt + PAUSE_S * 1000) return
        series = s.copy(nth = s.nth + 1)
        capture(s.seconds)
    }

    /** The capture is over, and [how]. One that was not saved ends its series. */
    private fun over(how: CaptureState) {
        captureState = how
        overAt = SystemClock.elapsedRealtime()
        if (how !is CaptureState.Saved) series = series?.copy(goesOn = false)
    }

    private fun ended(prefix: String, end: End) {
        asked = null
        if (end == End.FAILED) over(CaptureState.Failed(res.getString(R.string.dev_capture_not_written)))
        else save(prefix)
    }

    /**
     * The "pack" debug extra's: a recording already in the app's folder, [prefix], made into its .zip as a capture is.
     * Not while [busy].
     */
    fun pack(prefix: String) {
        if (busy) return engine.log("dev: ${File(prefix).name} not packed: a capture is under way")
        series = null
        save(prefix)
    }

    /**
     * The recording [prefix] (a path without endings: PREFIX.pk48 and PREFIX.json, and PREFIX.seq where there is one)
     * made into PREFIX.zip in [DevFolder.PATH], off the UI thread, and its own files deleted once it is; [state] says
     * how it goes.
     */
    private fun save(prefix: String) {
        val name = File(prefix).name
        val pk = File("$prefix.pk48")
        val seq = File("$prefix.seq").takeIf { it.exists() }
        val json = File("$prefix.json")
        // the radio's own account of it (recording.h): its samples, its banks, whether it was cut short, the banks
        // it left out
        val meta = runCatching { JSONObject(json.readText()) }.getOrNull()
        if (!pk.exists() || meta == null) {
            engine.log("dev: $name not saved: no $name.pk48 or $name.json")
            over(CaptureState.Failed(res.getString(R.string.dev_capture_not_written)))
            return
        }
        val whole = !meta.optBoolean("cut_short")
        val leftOut = meta.optLong("left_out")
        val now = Saving(name, pk.length())
        saving = now
        val zipName = "$name.zip"
        offUi.run<CaptureState>("IQ capture save", {
            val bytes = shelf.put(zipName, "application/zip") { out -> zip(out, name, pk, json, seq, now.read) }
            for (f in listOfNotNull(pk, seq, json)) f.delete()
            engine.log("dev: $zipName saved to ${DevFolder.PATH}, ${bytes / 1_000_000} MB" +
                (if (whole) "" else ", cut short") + if (leftOut > 0) ", $leftOut banks left out" else "")
            CaptureState.Saved(zipName, bytes, whole, leftOutPercent(meta))
        }, { e ->
            engine.log("dev: $zipName not saved ($e)")
            CaptureState.Failed(res.getString(R.string.dev_capture_not_saved, e.message ?: e.toString()))
        }) { result ->
            saving = null
            over(result)
        }
    }

    /**
     * The capture's zip into [out]: NAME.pk48 (stored), NAME.json, NAME.seq and NAME-log.txt. [read]: the bytes of
     * the .pk48 put in so far.
     */
    private fun zip(out: OutputStream, name: String, pk: File, json: File, seq: File?, read: AtomicLong) {
        val zip = WideZip(out.buffered())   // (buffered for the zip's own fields, which come a byte at a time)
        // the samples stored as the radio packed them: deflate gains ~7 % more over pk48 for ten times the time
        zip.setLevel(Deflater.NO_COMPRESSION)
        zip.putNextEntry(ZipEntry(pk.name))
        pk.inputStream().use { inp ->
            val buf = ByteArray(1 shl 20)
            while (true) {
                val n = inp.read(buf)
                if (n < 0) break
                zip.write(buf, 0, n)
                read.addAndGet(n.toLong())
            }
        }
        zip.closeEntry()
        zip.setLevel(Deflater.DEFAULT_COMPRESSION)
        for (f in listOfNotNull(json, seq)) {
            zip.putNextEntry(ZipEntry(f.name))
            f.inputStream().use { inp -> inp.copyTo(zip) }
            zip.closeEntry()
        }
        zip.putNextEntry(ZipEntry("$name-log.txt"))
        AppLogs.write(context, settings, logFile, zip)
        zip.closeEntry()
        zip.finish()
        zip.flush()
    }

    // ------------------------------------------------------------------------------------------ logs
    /** Save the logs ([AppLogs]) as one text file. */
    fun saveLogs() {
        if (logs == LogsState.Saving) return
        logs = LogsState.Saving
        val name = "fpvdroid-log-${stamp()}.txt"
        engine.log("dev: saving the logs as $name")
        offUi.run<LogsState>("Save logs", {
            shelf.put(name, "text/plain") { out -> AppLogs.write(context, settings, logFile, out) }
            LogsState.Saved(name)
        }, { e ->
            engine.log("dev: logs not saved ($e)")
            LogsState.Failed(e.message ?: e.toString())
        }) { logs = it }
    }

    /** Whether there is anything of this install's in [DevFolder.PATH], asked off the UI thread; [then] on it. */
    fun anySaved(then: (Boolean) -> Unit) = offUi.run("Developer files", { shelf.count() > 0 }, { false }, then)

    /** The activity has gone: nothing more is said of what comes back. */
    fun close() = offUi.close()

    companion object {
        /** From one capture of a series being saved to the next being asked for (s). */
        const val PAUSE_S = 2

        /** Spare room left on the phone after a capture, besides what [capture] works out it needs. */
        const val ROOM_SPARE = 200_000_000L

        /**
         * A capture's bytes before packing, the most its .pk48 can take: the adapter's 8-byte words (two antennas'
         * I/Q), [msps] million a second.
         */
        fun captureBytes(seconds: Double, msps: Int) = (seconds * msps * 1e6).toLong() * 8

        /**
         * The share of a recording's banks the radio left out, in percent, from its .json ([meta]: recording.h's
         * "left_out", and the banks its "samples" fill): 1 at least where any were.
         */
        fun leftOutPercent(meta: JSONObject): Int {
            val left = meta.optLong("left_out")
            if (left <= 0) return 0
            val bank = meta.optLong("bank_samples").coerceAtLeast(1)
            val kept = (meta.optLong("samples") + bank - 1) / bank
            return (100.0 * left / (kept + left)).roundToInt().coerceAtLeast(1)
        }

        private fun stamp() = SimpleDateFormat("yyyyMMdd-HHmmss", Locale.US).format(Date())
    }
}
