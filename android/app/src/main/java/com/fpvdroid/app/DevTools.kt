package com.fpvdroid.app

import android.content.Context
import android.os.Build
import android.os.Handler
import com.fpvdroid.app.RadioStatus.IqRecording.End
import java.io.File
import java.io.IOException
import java.io.OutputStream
import java.io.Writer
import org.json.JSONObject
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.concurrent.atomic.AtomicLong
import java.util.zip.Deflater
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream

/** The IQ capture, as [DevTools.capture] has it; [name]: its files' name without their endings ("rec-20261217-134602"). */
sealed interface CaptureState {
    data object Idle : CaptureState
    /** Asked for: it begins with the next samples of a watched channel (none come while scanning or sweeping). */
    data class Waiting(val name: String) : CaptureState
    data class Capturing(val name: String, val doneS: Double, val totalS: Double) : CaptureState
    /** Being packed into its .zip in [DevFolder.PATH]: [share] of its samples so far. */
    data class Saving(val name: String, val share: Float) : CaptureState
    /**
     * [name] (its .zip) in [DevFolder.PATH], [bytes] long. [whole] false: cut short (the adapter was closed), and its
     * .json made by the app from what it knew.
     */
    data class Saved(val name: String, val bytes: Long, val whole: Boolean) : CaptureState
    /** Not captured, or not saved: why, in words. */
    data class Failed(val why: String) : CaptureState
}

/** Save logs, as [DevTools.logs] has it. */
sealed interface LogsState {
    data object Idle : LogsState
    data object Saving : LogsState
    data class Saved(val name: String) : LogsState
    data class Failed(val why: String) : LogsState
}

/** What the Signal tab's Developer options say of their work. */
data class DevState(val capture: CaptureState = CaptureState.Idle, val logs: LogsState = LogsState.Idle)

/**
 * The Signal tab's Developer options, the app's side: an IQ capture, and the logs, each saved to [DevFolder.PATH].
 *
 * A capture is the radio's debug recording ([Engine.record]: PREFIX.cs16, PREFIX_b.cs16, PREFIX.seq and PREFIX.json):
 * the next seconds of the watched channel's samples, both antennas, as they come off the adapter. The DSP thread
 * writes them into the app's own folder ([folder]), the quickest place on the phone for it (320 MB a second at
 * 40 MS/s). Once the radio says the recording has ended, a worker makes one PREFIX.zip of it in [DevFolder.PATH]
 * ([saveRecording]): the samples packed losslessly as wifi-sdr's pk48 ([Engine.packCapture]: 1.6 to 3.3 times
 * smaller on the app's recordings; all of the saving, 320 MB of .cs16 in 0.9 s on a Pixel 8 Pro, where zip's own
 * deflate alone took 20 to 28 s for 5 s of capture and left it a fifth bigger), and beside it the .json (for pk48: kp_replay and hdz_replay read it, and wifi-sdr's
 * tools), the .seq and the logs ([AppLogs]); then the recording's own files go. One at a time. The activity tells it
 * at each status poll what the radio says of its recording ([update]).
 *
 * Saving the logs puts one text file there ([AppLogs]): the app's log, Android's log of the app, and what phone,
 * version and settings they are of.
 */
internal class DevTools(
    private val context: Context,
    private val engine: Engine,
    private val folder: () -> File,
    private val ui: Handler,
    /** The log file the engine writes ([Engine.init]). */
    private val logFile: () -> File,
) {
    private val shelf get() = DevFolder.get(context)
    private val res get() = context.resources
    private var closed = false

    // ------------------------------------------------------------------------------------------ IQ capture
    private var asked: String? = null      // the capture asked for (its prefix: a path without endings), until it ends
    private var captureState: CaptureState = CaptureState.Idle
    private var captureMsps = 0.0                    // the rate it was asked at (a cut one's .json has no other)
    private var saving: Pair<String, Long>? = null   // the capture being packed: its name, its .cs16 bytes
    private val moved = AtomicLong()                 // ... of which read so far

    val capture: CaptureState
        get() = saving?.let { (name, bytes) -> CaptureState.Saving(name, if (bytes > 0) moved.get().toFloat() / bytes else 0f) }
            ?: captureState

    /** A capture is asked for, under way or being saved: another waits for it to end. */
    val capturing get() = asked != null && captureState !is CaptureState.Idle || saving != null

    /**
     * Capture the next [seconds] of the watched channel, at [msps] (the watch's rate, for the room it needs). Not
     * while one is [capturing].
     */
    fun startCapture(seconds: Double, msps: Double) {
        if (capturing) return
        val dir = folder()
        // written there, then packed into the shared folder on the same storage while it is still there: room for
        // it twice (pk48 is never bigger than the words, but for a few bytes a bank)
        val need = captureBytes(seconds, msps) * 2 + ROOM_SPARE
        val free = dir.usableSpace
        if (free < need) {
            captureState = CaptureState.Failed(res.getString(R.string.dev_capture_no_room, sizeWords(res, need), sizeWords(res, free)))
            engine.log("dev: no room for an IQ capture of ${seconds.toInt()} s: ${free / 1_000_000} MB free")
            return
        }
        // its own name: a recording kept from a save that failed may have this second's
        val stamp = "rec-${stamp()}"
        val name = generateSequence(1) { it + 1 }.map { if (it == 1) stamp else "$stamp-$it" }
            .first { n -> listOf(".cs16", ".zip").none { File(dir, n + it).exists() } }
        val prefix = File(dir, name).absolutePath
        asked = prefix
        captureMsps = msps
        captureState = CaptureState.Waiting(name)
        engine.log("dev: IQ capture of ${seconds.toInt()} s -> $name")
        engine.record(seconds, prefix)
    }

    /** A capture still waiting for samples is taken back (one under way runs to its end). */
    fun cancelCapture() {
        if (captureState !is CaptureState.Waiting) return
        engine.record(0.0, "")
        captureState = CaptureState.Idle   // [asked] stays until the radio says the request has gone ([update])
        engine.log("dev: IQ capture taken back")
    }

    /** At each status poll: what the radio says of its recording. */
    fun update(rec: RadioStatus.IqRecording?) {
        val prefix = asked ?: return
        rec ?: return
        when {
            rec.last == prefix -> ended(prefix, rec.lastEnd)
            // under way: also one taken back too late, which the radio had taken up already
            rec.busy == prefix -> captureState = CaptureState.Capturing(File(prefix).name, rec.doneS, rec.totalS)
            captureState is CaptureState.Idle && !rec.waiting -> asked = null   // taken back
        }
    }

    private fun ended(prefix: String, end: End) {
        asked = null
        if (end == End.FAILED || !File("$prefix.cs16").exists()) {
            captureState = CaptureState.Failed(res.getString(R.string.dev_capture_not_written))
            return
        }
        saveRecording(prefix, captureMsps)
    }

    /**
     * The recording [prefix] (a path without endings: PREFIX.cs16, and PREFIX_b.cs16, .seq and .json where there are)
     * made into PREFIX.zip in [DevFolder.PATH], off the UI thread, and its own files deleted once it is; [capture]
     * says how it goes. [msps]: its rate, for a .json the app must make (a recording cut short has none). Also the
     * "pack" debug extra's, for a recording already in the app's folder.
     */
    fun saveRecording(prefix: String, msps: Double) {
        if (saving != null) return
        val name = File(prefix).name
        val a = File("$prefix.cs16")
        val b = File("${prefix}_b.cs16").takeIf { it.exists() }
        val seq = File("$prefix.seq").takeIf { it.exists() }
        val json = File("$prefix.json").takeIf { it.exists() }
        if (!a.exists()) {
            engine.log("dev: $name not saved: no $name.cs16")
            captureState = CaptureState.Failed(res.getString(R.string.dev_capture_not_written))
            return
        }
        val meta = json?.let { runCatching { JSONObject(it.readText()) }.getOrNull() }
        val whole = meta != null
        // the radio's banks, as the .seq counts them; and the instants both files have (its .json's, whole)
        val bank = meta?.optInt("bank_samples", BANK)?.takeIf { it > 0 && it % 32 == 0 } ?: BANK
        val samples = listOfNotNull(a.length() / 4, b?.let { it.length() / 4 }, meta?.optLong("samples")?.takeIf { it > 0 }).min()
        val raw = a.length() + (b?.length() ?: 0)
        moved.set(0)
        saving = name to raw
        Thread({
            val zipName = "$name.zip"
            val result = try {
                val bytes = shelf.put(zipName, "application/zip") { out ->
                    // (its deflater hands on 512 bytes at a time: buffered, or a GB is a million writes)
                    val zip = ZipOutputStream(out.buffered(1 shl 20))
                    // the samples stored as they are packed: deflate gains ~7 % more over pk48 for ten times the time
                    zip.setLevel(Deflater.NO_COMPRESSION)
                    zip.putNextEntry(ZipEntry("$name.pk48"))
                    val packed = engine.packCapture(a.path, b?.path ?: "", samples, bank) { buf, len, read ->
                        zip.write(buf, 0, len)
                        moved.set(read)
                    }
                    if (packed < 0) throw IOException("$name.cs16 could not be packed")
                    zip.closeEntry()
                    zip.setLevel(Deflater.DEFAULT_COMPRESSION)
                    zip.putNextEntry(ZipEntry("$name.json"))
                    zip.write(pk48Json(meta, name, samples, bank, b != null, seq != null, msps).toString().toByteArray())
                    zip.write('\n'.code)
                    zip.closeEntry()
                    seq?.let {
                        zip.putNextEntry(ZipEntry(it.name))
                        it.inputStream().use { inp -> inp.copyTo(zip) }
                        zip.closeEntry()
                    }
                    zip.putNextEntry(ZipEntry("$name-log.txt"))
                    AppLogs.write(context, logFile(), zip)
                    zip.closeEntry()
                    zip.finish()
                    zip.flush()
                }
                for (f in listOfNotNull(a, b, seq, json)) f.delete()
                engine.log("dev: $zipName saved to ${DevFolder.PATH}, ${bytes / 1_000_000} MB of ${raw / 1_000_000} MB" +
                    if (whole) "" else ", cut short")
                CaptureState.Saved(zipName, bytes, whole)
            } catch (e: Exception) {
                engine.log("dev: $zipName not saved ($e)")
                CaptureState.Failed(res.getString(R.string.dev_capture_not_saved, e.message ?: e.toString()))
            }
            ui.post {
                saving = null
                captureState = result
            }
        }, "IQ capture save").start()
    }

    /**
     * The .json of the capture's .pk48: the recording's own ([meta]; null, cut short: what the app knows, at [msps]),
     * in the keys wsdr_probe writes for pk48 (its README, "Recording format"), so that wifi-sdr's tools/pk48.py reads
     * it too: "format" pk48, the banks it is packed in ("bank_samples", the .seq's too), the instants it holds
     * ("samples": the last bank is filled out with zeros), "path" ab and "dma" 4 for both antennas in it. Its
     * "path_b" goes: path B is in the .pk48 (tools/iq_file.h reads it as NAME_b.pk48).
     */
    private fun pk48Json(meta: JSONObject?, name: String, samples: Long, bank: Int, withB: Boolean, withSeq: Boolean,
                         msps: Double): JSONObject {
        val o = meta?.let { JSONObject(it.toString()) } ?: JSONObject()
            .put("sample_rate", (msps * 1e6).toLong()).put("source", "fpvDROID watch").put("cut_short", true)
        o.put("format", "pk48")
        o.put("pk48", "$name.pk48")
        o.put("samples", samples)
        o.put("bank_samples", bank)
        o.put("path", if (withB) "ab" else "a")
        if (withB) o.put("dma", 4)
        o.remove("path_b")
        if (withSeq) o.put("seq", "$name.seq") else o.remove("seq")
        return o
    }

    // ------------------------------------------------------------------------------------------ logs
    var logs: LogsState = LogsState.Idle
        private set

    /** Save the logs ([AppLogs]) as one text file. */
    fun saveLogs() {
        if (logs == LogsState.Saving) return
        logs = LogsState.Saving
        val name = "fpvdroid-log-${stamp()}.txt"
        engine.log("dev: saving the logs as $name")
        Thread({
            val result = try {
                shelf.put(name, "text/plain") { out -> AppLogs.write(context, logFile(), out) }
                LogsState.Saved(name)
            } catch (e: Exception) {
                engine.log("dev: logs not saved ($e)")
                LogsState.Failed(e.message ?: e.toString())
            }
            ui.post { if (!closed) logs = result }
        }, "Save logs").start()
    }

    /** Whether there is anything of this install's in [DevFolder.PATH], asked off the UI thread; [then] on it. */
    fun anySaved(then: (Boolean) -> Unit) {
        Thread({
            val any = try { shelf.count() > 0 } catch (e: RuntimeException) { false }
            ui.post { if (!closed) then(any) }
        }, "Developer files").start()
    }

    /** The activity has gone: nothing more is said of what comes back. */
    fun close() {
        closed = true
    }

    companion object {
        /** Spare room left on the phone after a capture, besides what [startCapture] works out it needs. */
        const val ROOM_SPARE = 200_000_000L

        /** The radio's bank (8192 instants): a recording without a .json to say its own is packed in these. */
        const val BANK = 8192

        /** A capture's bytes as the radio writes them: two antennas' int16 I/Q pairs, [msps] million a second each. */
        fun captureBytes(seconds: Double, msps: Double) = (seconds * msps * 1e6).toLong() * 4 * 2

        private fun stamp() = SimpleDateFormat("yyyyMMdd-HHmmss", Locale.US).format(Date())

    }
}

/**
 * The text Save logs writes: what it is of (the app's version, the phone, its Android and the app's settings), the
 * app's log (fpvdroid.log: the radio's status every five seconds while watching, and everything the app and radio
 * say; its last [TAIL] bytes, where it is longer), and Android's log of the app (logcat: the app's own lines, which
 * hold a crash's stack and what Android's USB side said; an app sees only its own).
 */
internal object AppLogs {
    const val TAIL = 16L shl 20

    fun write(context: Context, log: File, out: OutputStream) {
        val w = out.bufferedWriter()
        val pkg = context.packageManager.getPackageInfo(context.packageName, 0)
        w.line("fpvDROID ${pkg.versionName} (${context.packageName}), ${Build.MANUFACTURER} ${Build.MODEL}, " +
            "Android ${Build.VERSION.RELEASE} (API ${Build.VERSION.SDK_INT})")
        w.line("saved ${SimpleDateFormat("yyyy-MM-dd HH:mm:ss Z", Locale.US).format(Date())}")
        val settings = context.getSharedPreferences("settings", Context.MODE_PRIVATE).all.toSortedMap()
        w.line("settings: " + settings.entries.joinToString(", ") { "${it.key}=${it.value}" })
        w.line("")
        w.line("==== ${log.name} ====")
        tail(log, w)
        w.line("")
        w.line("==== logcat ====")
        logcat(w)
        w.flush()
    }

    /** The end of [log], from the first whole line of its last [TAIL] bytes. */
    private fun tail(log: File, w: Writer) {
        if (!log.exists()) return w.line("(none)")
        log.inputStream().buffered().use { inp ->
            val skip = (log.length() - TAIL).coerceAtLeast(0)
            if (skip > 0) {
                var left = skip
                while (left > 0) left -= inp.skip(left).takeIf { it > 0 } ?: break
                while (true) {
                    val c = inp.read()
                    if (c < 0 || c == '\n'.code) break
                }
                w.line("(the first ${skip / 1_000_000} MB left out)")
            }
            inp.reader().copyTo(w)
        }
    }

    private fun logcat(w: Writer) {
        try {
            val p = ProcessBuilder("logcat", "-d", "-v", "threadtime").redirectErrorStream(true).start()
            p.inputStream.bufferedReader().use { it.copyTo(w) }
            p.waitFor()
        } catch (e: IOException) {
            w.line("(not readable: $e)")
        }
    }

    private fun Writer.line(s: String) {
        write(s)
        write("\n")
    }
}
