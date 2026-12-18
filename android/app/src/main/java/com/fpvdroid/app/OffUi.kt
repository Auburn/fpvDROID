package com.fpvdroid.app

import android.os.Handler

/**
 * Work that may be slow (MediaStore, files, the phone's list of encoders) done off the UI thread, each on a thread of
 * its own, its answer brought back to [ui]. Once [close]d (the activity has gone), what comes back is dropped.
 */
internal class OffUi(private val ui: Handler) {
    /** The activity has gone: nothing more is said of what comes back. The UI thread's. */
    var closed = false
        private set

    /** [work] on a thread named [name]; [then] its answer on the UI thread ([failed]'s, if it threw). */
    fun <T> run(name: String, work: () -> T, failed: (Exception) -> T, then: (T) -> Unit) {
        Thread({
            val answer = try { work() } catch (e: Exception) { failed(e) }
            ui.post { if (!closed) then(answer) }
        }, name).start()
    }

    fun close() {
        closed = true
    }
}
