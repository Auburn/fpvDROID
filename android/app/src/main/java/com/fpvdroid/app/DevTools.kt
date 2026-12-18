package com.fpvdroid.app

import android.content.Context
import android.os.Handler
import com.fpvdroid.app.RecordingProgress.End
import org.json.JSONException
import org.json.JSONObject
import java.io.File
import java.io.IOException
import java.io.OutputStream
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.concurrent.atomic.AtomicLong
import java.util.zip.Deflater
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream

/** The IQ capture, as [DevTools.state] has it; [name]: its files' name without their endings ("rec-20261217-134602"). */
sealed interface CaptureState {
    data object Idle : CaptureState
    /** Asked for: it begins with the next samples of a watched channel (none come while scanning or sweeping). */
    data class Waiting(val name: String) : CaptureState
    data class Capturing(val name: String, val doneS: Double, val totalS: Double) : CaptureState
    /** Being packed into its .zip in [DevFolder.PATH]: [share] of its samples so far. */
    data class Saving(val name: String, val share: Float) : CaptureState
    /** [name] (its .zip) in [DevFolder.PATH], [bytes] long. [whole] false: cut short (the adapter was closed). */
    data class Saved(val name: String, val bytes: Long, val whole: Boolean) : CaptureState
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
data class DevState(val capture: CaptureState = CaptureState.Idle, val logs: LogsState = LogsState.Idle)

/**
 * The radio's IQ recordings as [Engine.recording] says them (native/radio/recording.h, Recording::Progress), each by
 * its prefix (a path without endings; "": none): the request [waiting] for a watch's samples, the one under way
 * ([busy]) [doneS] of [totalS] seconds in, and the last one to end ([last]) and how ([lastEnd]).
 */
class RecordingProgress(o: JSONObject) {
    enum class End { NONE, WHOLE, CUT, FAILED }

    val waiting: String = o.optString("waiting")
    val busy: String = o.optString("busy")
    val doneS = o.optDouble("done_s", 0.0)
    val totalS = o.optDouble("total_s", 0.0)
    val last: String = o.optString("last")
    val lastEnd = End.entries.firstOrNull { it.name.equals(o.optString("last_end"), ignoreCase = true) } ?: End.NONE
}

/**
 * The Signal tab's Developer options, the app's side: an IQ capture, and the logs, each saved to [DevFolder.PATH].
 *
 * A capture is the radio's debug recording ([Engine.record]: PREFIX.cs16, PREFIX_b.cs16, PREFIX.seq and PREFIX.json):
 * the next seconds of the watched channel's samples, both antennas, as they come off the adapter. The DSP thread
 * writes them into the app's own folder ([dataDir]), the quickest place on the phone for it (320 MB a second at
 * 40 MS/s). The activity has this follow the radio's recording at each refresh ([poll]), whatever the adapter is
 * doing: one is cut short by the adapter closing. Once it has ended, a worker makes one PREFIX.zip of it in
 * [DevFolder.PATH] ([saveRecording]): the samples packed losslessly as wifi-sdr's pk48 ([Engine.packCapture]: 1.6 to
 * 3.3 times smaller on the app's recordings; all of the saving, 320 MB of .cs16 in 0.9 s on a Pixel 8 Pro, where
 * zip's own deflate alone took 20 to 28 s for 5 s of capture and left it a fifth bigger), and beside it the .json
 * (for pk48: kp_replay and hdz_replay read it, and wifi-sdr's tools), the .seq and the logs ([AppLogs]); then the
 * recording's own files go. One at a time.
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
) {
    private val shelf get() = DevFolder.get(context)
    private val res get() = context.resources
    private val offUi = OffUi(ui)

    // ------------------------------------------------------------------------------------------ IQ capture
    private var asked: String? = null   // the capture asked for (its prefix: a path without endings), until it ends
    private var captureState: CaptureState = CaptureState.Idle
    private var saving: Saving? = null  // the recording being packed into its .zip

    /** A recording being packed: its [name], the [bytes] of its .cs16 files, and how many of them have been [read]. */
    private class Saving(val name: String, val bytes: Long) {
        val read = AtomicLong()
        val state get() = CaptureState.Saving(name, if (bytes > 0) read.get().toFloat() / bytes else 0f)
    }

    private var logs: LogsState = LogsState.Idle

    /** What the Developer options say of their work. */
    val state get() = DevState(saving?.state ?: captureState, logs)

    /** A capture is asked for, under way or being saved: another waits for it to end. */
    val capturing get() = asked != null || saving != null

    /** Capture the next [seconds] of the watched channel. Not while one is [capturing]. */
    fun startCapture(seconds: Double) {
        if (capturing) return
        val dir = context.dataDir()
        // written there, then packed into the shared folder on the same storage while it is still there: room for
        // it twice (pk48 is never bigger than the words, but for a few bytes a bank)
        val need = captureBytes(seconds, settings) * 2 + ROOM_SPARE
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
        captureState = CaptureState.Waiting(name)
        engine.log("dev: IQ capture of ${seconds.toInt()} s -> $name")
        engine.record(seconds, prefix)
    }

    /** A capture still waiting for samples is taken back: [poll] says so, or that the radio had begun it already. */
    fun cancelCapture() {
        if (captureState !is CaptureState.Waiting) return
        engine.record(0.0, "")
        engine.log("dev: IQ capture taken back")
    }

    /** At each refresh, whatever the adapter is doing: the capture asked for, as the radio says of its recordings. */
    fun poll() {
        val prefix = asked ?: return
        val rec = try {
            RecordingProgress(JSONObject(engine.recording()))
        } catch (e: JSONException) {
            return
        }
        when (prefix) {
            rec.last -> ended(prefix, rec.lastEnd)
            rec.busy -> captureState = CaptureState.Capturing(File(prefix).name, rec.doneS, rec.totalS)
            rec.waiting -> {}
            else -> {   // taken back, or another asked for in its place
                asked = null
                captureState = CaptureState.Idle
            }
        }
    }

    private fun ended(prefix: String, end: End) {
        asked = null
        if (end == End.FAILED) captureState = CaptureState.Failed(res.getString(R.string.dev_capture_not_written))
        else saveRecording(prefix)
    }

    /**
     * The recording [prefix] (a path without endings: PREFIX.cs16 and PREFIX.json, and PREFIX_b.cs16 and PREFIX.seq
     * where there are) made into PREFIX.zip in [DevFolder.PATH], off the UI thread, and its own files deleted once it
     * is; [state] says how it goes. Also the "pack" debug extra's, for a recording already in the app's folder.
     */
    fun saveRecording(prefix: String) {
        if (saving != null) return
        val name = File(prefix).name
        val a = File("$prefix.cs16")
        val b = File("${prefix}_b.cs16").takeIf { it.exists() }
        val seq = File("$prefix.seq").takeIf { it.exists() }
        val json = File("$prefix.json")
        // the radio's own account of it (recording.h): its samples, its banks, whether it was cut short
        val meta = runCatching { JSONObject(json.readText()) }.getOrNull()
        if (!a.exists() || meta == null) {
            engine.log("dev: $name not saved: no $name.cs16 or $name.json")
            captureState = CaptureState.Failed(res.getString(R.string.dev_capture_not_written))
            return
        }
        val whole = !meta.optBoolean("cut_short")
        val raw = a.length() + (b?.length() ?: 0)
        val save = Saving(name, raw)
        saving = save
        val zipName = "$name.zip"
        offUi.run<CaptureState>("IQ capture save", {
            val bytes = shelf.put(zipName, "application/zip") { out -> zip(out, name, a, b, seq, meta, save.read) }
            for (f in listOfNotNull(a, b, seq, json)) f.delete()
            engine.log("dev: $zipName saved to ${DevFolder.PATH}, ${bytes / 1_000_000} MB of ${raw / 1_000_000} MB" +
                if (whole) "" else ", cut short")
            CaptureState.Saved(zipName, bytes, whole)
        }, { e ->
            engine.log("dev: $zipName not saved ($e)")
            CaptureState.Failed(res.getString(R.string.dev_capture_not_saved, e.message ?: e.toString()))
        }) { result ->
            saving = null
            captureState = result
        }
    }

    /**
     * The capture's zip into [out]: NAME.pk48 (stored), NAME.json, NAME.seq and NAME-log.txt. [read]: the bytes of
     * the .cs16 files read so far.
     */
    private fun zip(out: OutputStream, name: String, a: File, b: File?, seq: File?, meta: JSONObject, read: AtomicLong) {
        // (its deflater hands on 512 bytes at a time: buffered, or a GB is a million writes)
        val zip = ZipOutputStream(out.buffered(1 shl 20))
        // the samples stored as they are packed: deflate gains ~7 % more over pk48 for ten times the time
        zip.setLevel(Deflater.NO_COMPRESSION)
        zip.putNextEntry(ZipEntry("$name.pk48"))
        val samples = meta.optLong("samples")
        val packed = engine.packCapture(a.path, b?.path ?: "", samples, meta.optInt("bank_samples")) { buf, len, done ->
            zip.write(buf, 0, len)
            read.set(done)
        }
        if (packed < 0) throw IOException("$name.cs16 could not be packed")
        zip.closeEntry()
        zip.setLevel(Deflater.DEFAULT_COMPRESSION)
        zip.putNextEntry(ZipEntry("$name.json"))
        zip.write(pk48Json(meta, name, b != null, seq != null).toString().toByteArray())
        zip.write('\n'.code)
        zip.closeEntry()
        seq?.let {
            zip.putNextEntry(ZipEntry(it.name))
            it.inputStream().use { inp -> inp.copyTo(zip) }
            zip.closeEntry()
        }
        zip.putNextEntry(ZipEntry("$name-log.txt"))
        AppLogs.write(context, settings, logFile, zip)
        zip.closeEntry()
        zip.finish()
        zip.flush()
    }

    /**
     * The .json of the capture's .pk48: the recording's own ([meta]), in the keys wsdr_probe writes for pk48 (its
     * README, "Recording format"), so that wifi-sdr's tools/pk48.py reads it too: "format" pk48, "path" ab and "dma" 4
     * for both antennas in it; "bank_samples" and "samples" as the radio wrote them (the .pk48's banks, its last one
     * filled out with zeros). Its "path_b" goes: path B is in the .pk48 (tools/iq_file.h reads it as NAME_b.pk48).
     */
    private fun pk48Json(meta: JSONObject, name: String, withB: Boolean, withSeq: Boolean) =
        JSONObject(meta.toString()).apply {
            put("format", "pk48")
            put("pk48", "$name.pk48")
            put("path", if (withB) "ab" else "a")
            if (withB) put("dma", 4)
            remove("path_b")
            if (withSeq) put("seq", "$name.seq") else remove("seq")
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
        /** Spare room left on the phone after a capture, besides what [startCapture] works out it needs. */
        const val ROOM_SPARE = 200_000_000L

        /** The rate a capture's size and the room it needs are reckoned at, MS/s: the one set (a watch that has fallen
         * back to 20 takes half as much). */
        fun captureMsps(s: Settings) = if (s.rate40) 40 else 20

        /** A capture's bytes as the radio writes them: two antennas' int16 I/Q pairs, [captureMsps] million a second. */
        fun captureBytes(seconds: Double, s: Settings) = (seconds * captureMsps(s) * 1e6).toLong() * 4 * 2

        private fun stamp() = SimpleDateFormat("yyyyMMdd-HHmmss", Locale.US).format(Date())
    }
}
