package com.fpvdroid.app

import android.content.Context
import android.os.Build
import java.io.File
import java.io.IOException
import java.io.OutputStream
import java.io.Writer
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

/**
 * The text Save logs writes (the Signal tab's Developer options, [DevTools]), and an IQ capture holds: what it is of
 * (the app's version, the phone, its Android and the app's settings), the app's log (fpvdroid.log: the radio's status
 * every five seconds while watching, and everything the app and radio say; its last [TAIL] bytes, where it is
 * longer), and Android's log of the app (logcat: the app's own lines, which hold a crash's stack and what Android's
 * USB side said; an app sees only its own).
 */
internal object AppLogs {
    const val TAIL = 16L shl 20

    fun write(context: Context, settings: Settings, log: File, out: OutputStream) {
        val w = out.bufferedWriter()
        val pkg = context.packageManager.getPackageInfo(context.packageName, 0)
        w.line("fpvDROID ${pkg.versionName} ${BuildConfig.GIT_COMMIT} (${context.packageName}), ${Build.MANUFACTURER} ${Build.MODEL}, " +
            "Android ${Build.VERSION.RELEASE} (API ${Build.VERSION.SDK_INT})")
        w.line("saved ${SimpleDateFormat("yyyy-MM-dd HH:mm:ss Z", Locale.US).format(Date())}")
        w.line("settings: " + settings.all().entries.joinToString(", ") { "${it.key}=${it.value}" })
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
