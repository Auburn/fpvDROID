package com.fpvdroid.app

import android.annotation.SuppressLint
import android.app.Activity
import android.content.Context
import android.content.Intent
import android.graphics.BitmapFactory
import android.graphics.Color
import android.hardware.display.DisplayManager
import android.hardware.usb.UsbManager
import android.os.Build
import android.os.Bundle
import android.os.Debug
import android.os.Handler
import android.os.HandlerThread
import android.os.Looper
import android.os.SystemClock
import android.view.Display
import android.view.Gravity
import android.view.MotionEvent
import android.view.Surface
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.View
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.view.WindowManager
import android.widget.FrameLayout
import android.widget.Toast
import com.fpvdroid.app.RadioStatus.Mode
import java.io.File
import kotlin.math.abs
import kotlin.math.roundToInt

/**
 * fpvDROID: one screen. The picture fills it; the menu ([MenuView]) lies over a black screen with the picture moved
 * into its preview (tapping that closes the menu), and is open when the app starts. With the menu closed there is
 * nothing on screen but the picture, and the menu's status line along the top while it has something to say: a tap
 * brings up a MENU button for three seconds. Where there is no picture, full size or small, the screen shows colour
 * bars naming the chosen channel (NO SIGNAL before there is one).
 *
 * USB stream test (for the first hardware check):  adb shell am start -n com.fpvdroid.app/.MainActivity --es mode usbtest
 */
/**
 * Where the log and the recordings go: the app's folder on shared storage (Android/data/com.fpvdroid.app/files,
 * readable over USB without root), or its private folder when shared storage is not there. Android answers null
 * then, which happens: for the first seconds after a boot, and whenever the volume is not mounted.
 */
internal fun Context.dataDir(): File = getExternalFilesDir(null) ?: filesDir

private const val RETUNE_FINAL_ACQUIRE_MS = 1_300L
private const val RETUNE_FINAL_RESTORE_MS = 500L
private const val RETUNE_FINAL_TIMEOUT_MS = 4_000L
private const val RETUNE_CANDIDATE_TIMEOUT_MS = 4_000L
private const val RETUNE_CANDIDATE_WINDOW_MS = 1_300L
private const val RETUNE_MIN_LOCK_FRACTION = 0.50f
private const val RETUNE_MIN_FPS = 20.0
private const val RETUNE_MIN_STATIC_LINES = 20L
private const val REQUEST_SAVE_DIAGNOSTICS = 1480
private const val STATE_PENDING_DIAGNOSTICS_EXPORT = "pending_diagnostics_export"

class MainActivity : Activity(), MenuView.Listener, UsbLink.Events {
    private val ui = Handler(Looper.getMainLooper())
    private val engine = Engine.get()
    private lateinit var settings: Settings
    private lateinit var link: UsbLink

    private lateinit var root: FrameLayout
    private lateinit var video: SurfaceView
    private lateinit var menu: MenuView
    private lateinit var hint: MenuHint
    private var opticalOverlay: OpticalLatencyOverlay? = null
    private var opticalWasMenuOpen = false
    // Dense raster telemetry is drained away from the UI thread. The 2048-row batch is
    // validated against a conservative 66 ms effective poll interval (33 ms delay + 33 ms work).
    private var opticalPollThread: HandlerThread? = null
    private var opticalPollHandler: Handler? = null
    private val opticalPoll = object : Runnable {
        override fun run() {
            val overlay = opticalOverlay ?: return
            try {
                overlay.updateCapture(engine.opticalLines(2048))
            } catch (e: Exception) {
                ui.post { if (opticalOverlay === overlay) overlay.updateCaptureError() }
                engine.log("optical: decoder telemetry poll failed ($e)")
            }
            if (opticalOverlay === overlay) opticalPollHandler?.postDelayed(this, 33L)
        }
    }
    private lateinit var appOverlay: AppInfoOverlay
    // Status polling already runs at 4 Hz. Keep only a bounded ten-second history; export I/O is user-triggered.
    private val diagnosticsCapture = DiagnosticsCapture()
    private var pendingDiagnosticsExport: String? = null
    private var lastCpuSampleMs = 0L
    private var lastCpuWallMs = 0L
    private var lastMemorySampleMs = 0L
    private var memoryPssMb: Double? = null
    private var latestPictureDelayMs: Double? = null
    /**
     * The menu opened itself, because there was no picture to show and a reason to give (the adapter gone, a
     * radio being started again): it closes itself when the picture is back, unless it has been touched since.
     */
    private var menuAuto = false
    private var foreground = false
    /** At the link's last change the radio was running, or being opened again at once with its picture kept. */
    private var wasUp = false
    private val surfaceToken = Any()

    /**
     * What the radio is doing, as far as this screen knows: what its status last said ([RadioStatus.mode]), or
     * what it has been told to do since (a mode call takes effect in the radio before it returns). null: no radio
     * is running, or its status did not say.
     */
    private var mode: Mode? = null
    // what the radio last said
    private var found: List<Found> = emptyList()
    private var noVideoFound = false       // the last scan came back empty
    private val keepingUp = KeepingUp(engine::log)
    private lateinit var phone: PhoneState
    /** Which refresh rate the display is asked for ([matchDisplay]). [word]: its name in the "refresh" debug extra. */
    private enum class RefreshAsk(val word: String) {
        FIELD("field"),   // the camera's field rate, so that frames do not beat against the refresh
        MAX("max"),       // the fastest the display has
        NONE("none"),     // none of its own: whatever the display runs at
    }
    private var asked: Pair<RefreshAsk, Float>? = null   // what the display was last asked for, and FIELD's rate (Hz)
    private var displayFor: RadioStatus.Video? = null   // the last picture watched, which the display fits (null: none)
    private var viewGiven: ViewOpts? = null              // the view the engine was last given
    /** Debug ("refresh" extra: "field", "max" or "none"): in place of what [matchDisplay] would ask for. */
    private var refreshOverride: RefreshAsk? = null
    private var toldRefresh = 0f           // the display's refresh rate as last told to the engine ([tellRefresh])
    private var flyingHz = 0f              // ... and as it was with the menu closed, the picture alone (0: not seen yet)
    private val displayWatch = object : DisplayManager.DisplayListener {
        override fun onDisplayAdded(displayId: Int) {}
        override fun onDisplayRemoved(displayId: Int) {}
        override fun onDisplayChanged(displayId: Int) {
            if (displayId == shownOn()?.displayId) tellRefresh()
        }
    }
    private var scanOnReturn = false       // a scan is owed: the first one, or one the background cut short
    private var scanStartedAt = 0L         // when the last scan began (elapsedRealtime); 0: none this session
    private var statusBroken = false
    /**
     * The Spectrum tab wants the radio sweeping: from when it is opened (or Sweep is pressed) until a channel is
     * picked, another tab is opened or the menu is closed. Opening the menu again does not start it by itself.
     */
    private var sweepOn = false

    // One-shot analog retune. The decoder is given an acquisition window and a measurement window at each step.
    private var retuneSweep: RetuneSweep? = null
    private var retuneCandidateStartedAt = 0L
    private val retuneCandidateWindow = RetuneCandidateWindow(
        measurementWindowMs = RETUNE_CANDIDATE_WINDOW_MS,
        tuneTimeoutMs = RETUNE_CANDIDATE_TIMEOUT_MS,
    )
    private var retuneTerminalPending = false
    private var retuneFinalBestFailed = false

    // USB stream test
    private val testPlan = ArrayDeque<Pair<Int, Double>>()
    private var testRunning = false
    private val testResults = mutableListOf<String>()
    private var testRequested = false

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        pendingDiagnosticsExport = savedInstanceState?.getString(STATE_PENDING_DIAGNOSTICS_EXPORT)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        settings = Settings(this)
        engine.init(dataDir().absolutePath + "/fpvdroid.log")
        engine.log("start, ${Build.MANUFACTURER} ${Build.MODEL} Android ${Build.VERSION.RELEASE}")
        phone = PhoneState(this, engine::log)
        phone.say(android.os.SystemClock.elapsedRealtime())
        applyPicture()
        applySignal()
        applyView()
        showChannel()
        loadOsdFont()
        engine.setBackdrop(true, true)
        buildUi()
        matchDisplay()   // Max screen Hz holds the display's fastest mode with or without a picture
        link = UsbLink(this, engine, this)
        handleIntent(intent)
        link.start()
    }

    override fun onSaveInstanceState(outState: Bundle) {
        pendingDiagnosticsExport?.let { outState.putString(STATE_PENDING_DIAGNOSTICS_EXPORT, it) }
        super.onSaveInstanceState(outState)
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        handleIntent(intent)
        if (intent.action == UsbManager.ACTION_USB_DEVICE_ATTACHED) link.onAttachedIntent()
    }

    /**
     * adb shell am start -n com.fpvdroid.app/.MainActivity [--es mode usbtest] [--ef gain 30] [--ef record 3] [--ez testcard true]
     * Picture delay: [--ez vsync true] (the Picture tab's Vsync), [--es refresh field|max|none] (the display rate
     * asked for, in place of what Max screen Hz says: the field rate, the display's fastest, or none),
     * [--ez menu false] (the menu closed, the picture full size, as when flying; true opens it).
     * USB debugging: [--es env WSDR_URB_DEPTH=64,OTHER=1] (wifi-sdr / devourer switches, in place from the next
     * open; KEY= removes one), [--ez soak true] (a 40 MS/s stream test after every open instead of watching: how long
     * the link holds up, open after open).
     */
    private fun handleIntent(i: Intent?) {
        i ?: return
        if (i.hasExtra("testcard")) engine.testCard(i.getBooleanExtra("testcard", false))
        i.getStringExtra("env")?.split(',')?.forEach { kv ->
            val k = kv.substringBefore('=').trim()
            if (k.isNotEmpty()) engine.setDebugEnv(k, kv.substringAfter('=', "").trim())
        }
        if (i.hasExtra("soak")) {
            soak = i.getBooleanExtra("soak", false)
            engine.log("debug: soak $soak")
        }
        if (i.getStringExtra("mode") == "usbtest") {
            testRequested = true
            if (::link.isInitialized && link.state == UsbLink.State.RUNNING) startTest()
        }
        if (i.hasExtra("gain")) {   // the same as the menu's Gain: below 0 automatic, else that many dB
            val g = i.getFloatExtra("gain", -1f)
            settings.gainAuto = g < 0
            if (g >= 0) settings.gainDb = g.coerceAtMost(Settings.GAIN_MAX)
            engine.log("debug: gain ${if (g < 0) "automatic" else "$g dB"}")
            if (::menu.isInitialized) menu.syncGain()
            onSignal()
        }
        if (i.hasExtra("vsync")) {   // the same as the Picture tab's Vsync
            settings.vsync = i.getBooleanExtra("vsync", false)
            engine.log("debug: vsync ${settings.vsync}")
            if (::menu.isInitialized) menu.syncVsync()
            applyPicture()
        }
        if (i.hasExtra("menu") && ::menu.isInitialized) {
            val open = i.getBooleanExtra("menu", true)
            engine.log("debug: menu ${if (open) "open" else "closed"}")
            if (open) openMenu() else closeMenu()
        }
        i.getStringExtra("refresh")?.let {
            refreshOverride = RefreshAsk.entries.firstOrNull { ask -> ask.word == it }
            engine.log("debug: display refresh ${refreshOverride?.word ?: "as the settings say"}")
            asked = null
            if (::video.isInitialized) matchDisplay()
        }
        if (i.hasExtra("record")) {
            val secs = i.getFloatExtra("record", 3f).toDouble()
            val name = "rec-" + java.text.SimpleDateFormat("HHmmss", java.util.Locale.US).format(java.util.Date())
            engine.record(secs, dataDir().absolutePath + "/" + name)
        }
    }

    override fun onStart() {
        super.onStart()
        foreground = true
        ui.removeCallbacks(closeInBackground)
        ui.removeCallbacks(poll)
        ui.post(poll)
        getSystemService(DisplayManager::class.java)?.registerDisplayListener(displayWatch, ui)
        tellRefresh()   // it may have changed while the app was away
        if (!link.started) {
            // the adapter was let go in the background: it takes a few seconds to come back (onRadioUp then
            // tunes), and until then the menu says so instead of a black screen saying nothing
            link.start()
            showMenuForTrouble()
        }
        // back from the background, where decoding was stopped
        if (link.state == UsbLink.State.RUNNING) {
            if (scanOnReturn || mode == Mode.IDLE) resume()
        } else {
            showMenuForTrouble()   // the adapter went, or the radio died, while nobody was looking
        }
    }

    override fun onResume() {
        super.onResume()
        hideSystemBars()
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) hideSystemBars()
    }

    override fun onStop() {
        if (opticalOverlay != null) stopOpticalLatencyPreview()
        foreground = false
        cancelRetune(restoreOriginal = true)
        ui.removeCallbacks(poll)
        getSystemService(DisplayManager::class.java)?.unregisterDisplayListener(displayWatch)
        // nobody is watching: no reason to keep two cores decoding
        if (link.state == UsbLink.State.RUNNING && !testRunning) {
            if (mode == Mode.SCAN) scanOnReturn = true   // cut short: start it over when the app is back
            engine.idle()
            mode = Mode.IDLE
        }
        // ... nor, after a while, to keep the adapter streaming and warm: it is opened again on return
        if (!testRunning) ui.postDelayed(closeInBackground, BACKGROUND_CLOSE_MS)
        super.onStop()
    }

    private val closeInBackground = Runnable {
        engine.log("in the background for ${BACKGROUND_CLOSE_MS / 1000} s: closing the adapter")
        link.stop()
        mode = null
        wasUp = false
    }

    override fun onDestroy() {
        if (opticalOverlay != null) stopOpticalLatencyPreview()
        opticalPollHandler?.removeCallbacks(opticalPoll)
        opticalPollThread?.quitSafely()
        opticalPollThread = null
        opticalPollHandler = null
        ui.removeCallbacksAndMessages(null)
        link.stop()
        super.onDestroy()
    }

    /** Back goes up: from the picture to the menu, from the menu out of the app. */
    @Deprecated("Deprecated in Java")
    override fun onBackPressed() {
        if (opticalOverlay != null) { stopOpticalLatencyPreview(); return }
        if (menu.isOpen) {
            @Suppress("DEPRECATION") super.onBackPressed()
        } else openMenu()
    }

    // ---------------------------------------------------------------------------------------- settings -> native
    private fun applyPicture() {
        engine.setPicture(settings.comb, settings.smoothLines, !settings.vsync)
        engine.setOsd(settings.osd)
        engine.setHdzHide(settings.hdzHide)
        // Max screen Hz asks the display for another refresh rate
        if (::video.isInitialized) matchDisplay()
    }

    /**
     * True when something changed that a watch only takes when it starts: the native side knows which of its
     * settings those are, and whether this is a change (Engine).
     */
    private fun applySignal(): Boolean {
        val rate = engine.setWatchRate(if (settings.rate40) 1 else 2)
        val gain = engine.setGain(if (settings.gainAuto) -1.0 else settings.gainDb.toDouble())
        engine.setDiversity(settings.diversity.code)
        engine.setBlindSpotRepair(settings.blindSpotRepair)
        return engine.setOffsetTuning(settings.offsetTune) || rate || gain
    }

    /**
     * The engine has the view the settings make ([Settings.view]): given when it is another than the last. So this is
     * also asked at every status ([refresh]), for what changes the view from outside the View tab: an HDZero VTX said
     * its shape, or the channel's system changed.
     */
    private fun applyView() {
        val view = settings.view
        if (view == viewGiven) return
        engine.setView(view)
        if (view.aspect != viewGiven?.aspect && ::menu.isInitialized) menu.requestLayout()   // the preview takes its shape
        viewGiven = view
    }

    /** The picture fills the screen ([MenuView.pictureFull]), or sits in the menu's preview over the black backdrop. */
    private fun showPicture() {
        engine.setBackdrop(!menu.pictureFull, false)
        applyBrightness()
    }

    /** The picture's own brightness while it fills the screen ([Settings.pictureBrightness]); the phone's in the menu. */
    private fun applyBrightness() {
        val to = if (menu.pictureFull) settings.pictureBrightness else WindowManager.LayoutParams.BRIGHTNESS_OVERRIDE_NONE
        val lp = window.attributes
        if (lp.screenBrightness == to) return
        lp.screenBrightness = to
        window.attributes = lp
    }

    /**
     * Where there is no picture, the screen's card names the chosen channel ("R8"; a frequency off every channel by
     * its MHz), or says NO SIGNAL when none has been chosen yet.
     */
    private fun showChannel() {
        if (settings.exactFrequencyMode && settings.exactFrequencyMhz > 0) {
            val tuned = settings.exactFrequencyMhz + settings.frequencyCorrectionMhz
            engine.setCardLabel("Exact %.2f MHz".format(tuned))
            return
        }
        val mhz = settings.channelMhz
        val name = if (mhz <= 0) "" else channelAt(mhz.toDouble())?.name ?: "$mhz"
        engine.setCardLabel(if (name.isNotEmpty() && settings.hdzero) "HDZero $name" else name)
    }

    /**
     * HDZero's OSD font, the goggles' (assets/osd/BTFL_000.bmp, from hdzero-goggle: MIT), to the radio, which draws the
     * flight controller's characters with it into the picture. Off the main thread: it is a 1.3 MB bitmap.
     */
    private fun loadOsdFont() {
        Thread {
            try {
                val b = assets.open("osd/BTFL_000.bmp").use { BitmapFactory.decodeStream(it) } ?: return@Thread
                val px = IntArray(b.width * b.height)
                b.getPixels(px, 0, b.width, 0, 0, b.width, b.height)
                if (!engine.setOsdFont(px, b.width, b.height)) engine.log("osd: font not taken (${b.width} x ${b.height})")
                b.recycle()
            } catch (e: Exception) {
                engine.log("osd: no font ($e)")
            }
        }.start()
    }

    /** The channel [mhz] is on, the chosen band's if two share it; null: on none (a transmitter off every channel). */
    private fun channelAt(mhz: Double) = Channels.nearest(mhz, settings.band, Channels.SAME_CHANNEL_MHZ)

    /** The frequency for the chosen channel: where a scan measured its transmitter, if it found one, else the nominal one. */
    private fun channelHz(): Double {
        if (settings.exactFrequencyMode && !settings.hdzero && settings.exactFrequencyMhz > 0) {
            val mhz = settings.exactFrequencyMhz + settings.frequencyCorrectionMhz
            return if (mhz.isFinite() && mhz in Settings.MIN_TUNE_MHZ..Settings.MAX_TUNE_MHZ) mhz * 1e6 else 0.0
        }
        val mhz = settings.channelMhz
        if (mhz <= 0) return 0.0
        val seen = found.filter { it.hdz == settings.hdzero && abs(it.mhz - mhz) < Channels.SAME_CHANNEL_MHZ }
            .maxByOrNull { it.snrDb }
        return (seen?.mhz ?: mhz.toDouble()) * 1e6
    }

    private fun tune(fresh: Boolean) {
        if (link.state != UsbLink.State.RUNNING || testRunning) return
        val hz = channelHz()
        if (hz <= 0) return
        noVideoFound = false
        scanOnReturn = false   // a channel has been chosen since: no scan is owed any more
        engine.watch(hz, fresh, settings.hdzero)
        mode = Mode.WATCH
    }

    /** The same channel again, for a setting that only takes effect on a tune. */
    private fun retune() {
        if (mode == Mode.WATCH) tune(fresh = false)
    }

    private fun sweepWanted() = sweepOn && foreground

    /** The Spectrum tab's sweep, over the span of the channels it shows. */
    private fun startSweep() {
        if (link.state != UsbLink.State.RUNNING || testRunning) return
        val (lo, hi) = Plans.of(settings).span
        engine.sweep(lo * 1e6, hi * 1e6)
        mode = Mode.SWEEP
    }

    /**
     * The radio does what this screen wants of it now: a scan that is owed, else the Spectrum tab's sweep, else the
     * chosen channel; with none chosen, a scan to find one when [firstRun] (the radio has just come up), else nothing.
     */
    private fun resume(firstRun: Boolean = false) {
        if (link.state != UsbLink.State.RUNNING || testRunning) return
        when {
            scanOnReturn -> onScan()
            sweepWanted() -> startSweep()
            settings.channelMhz > 0 -> tune(fresh = true)
            firstRun -> onScan()
            mode != Mode.IDLE -> { engine.idle(); mode = Mode.IDLE }
        }
    }

    /**
     * The radio sweeps while the Spectrum tab wants it to (a scan under way keeps the radio until it ends, and then
     * hands over: [radioState]); a sweep it no longer wants gives way to the channel.
     */
    private fun syncSweep() {
        when {
            !sweepWanted() -> if (mode == Mode.SWEEP) resume()
            mode != Mode.SCAN && mode != Mode.SWEEP -> startSweep()
        }
    }

    // ---------------------------------------------------------------------------------------- MenuView.Listener
    override fun onOpticalLatencyTest() = startOpticalLatencyPreview()

    override fun onDiagnosticsExport() {
        // Freeze the requested interval before the document picker backgrounds this activity.
        pendingDiagnosticsExport = diagnosticsCapture.exportJson(SystemClock.elapsedRealtimeNanos())
        val intent = Intent(Intent.ACTION_CREATE_DOCUMENT).apply {
            addCategory(Intent.CATEGORY_OPENABLE)
            type = "application/json"
            putExtra(Intent.EXTRA_TITLE, "fpvdroid-telemetry-10s.json")
        }
        try {
            startActivityForResult(intent, REQUEST_SAVE_DIAGNOSTICS)
        } catch (e: Exception) {
            pendingDiagnosticsExport = null
            engine.log("diagnostics: cannot open document picker ($e)")
            Toast.makeText(this, "Cannot open document picker", Toast.LENGTH_SHORT).show()
        }
    }

    @Deprecated("Deprecated in Java")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        if (requestCode != REQUEST_SAVE_DIAGNOSTICS) return
        if (resultCode != RESULT_OK) {
            pendingDiagnosticsExport = null
            return
        }
        val uri = data?.data ?: run {
            pendingDiagnosticsExport = null
            return
        }
        try {
            // Never rebuild the capture here: the document picker may have backgrounded or
            // recreated the activity. Export only the exact snapshot frozen before launch.
            val json = pendingDiagnosticsExport ?: run {
                engine.log("diagnostics: frozen capture unavailable; refusing to export a different interval")
                Toast.makeText(this, "Telemetry capture expired; please try again", Toast.LENGTH_LONG).show()
                return
            }
            pendingDiagnosticsExport = null
            contentResolver.openOutputStream(uri)?.bufferedWriter(Charsets.UTF_8)?.use { it.write(json) }
                ?: throw java.io.IOException("Document provider returned no output stream")
            engine.log("diagnostics: exported ${diagnosticsCapture.sampleCount()} status samples")
            Toast.makeText(this, "Telemetry capture saved", Toast.LENGTH_SHORT).show()
        } catch (e: Exception) {
            engine.log("diagnostics: export failed ($e)")
            Toast.makeText(this, "Telemetry export failed", Toast.LENGTH_LONG).show()
        }
    }
    override fun onTune() {
        // A manual channel choice takes precedence over an in-progress local retune.
        menu.clearRetuneSelection()
        cancelRetune(restoreOriginal = false)
        sweepOn = false
        showChannel()
        tune(fresh = true)
    }

    override fun onSweep(on: Boolean) {
        sweepOn = on && menu.isOpen
        if (!sweepOn) cancelRetune(restoreOriginal = true)
        syncSweep()
        refresh()
    }

    override fun onRetune(frequencyMhz: Double) {
        startRetune(frequencyMhz)
    }

    override fun onSpectrumSpan() {
        if (mode == Mode.SWEEP) startSweep()   // the sweep moves to the new span
    }

    override fun onScan() {
        if (link.state != UsbLink.State.RUNNING || testRunning) return
        menu.clearRetuneSelection()
        cancelRetune(restoreOriginal = false)
        scanOnReturn = false
        settings.clearExactFrequency()
        noVideoFound = false
        scanStartedAt = android.os.SystemClock.elapsedRealtime()
        found = emptyList()   // what earlier scans saw is history: this one starts from nothing
        engine.scan(channelHz(), settings.hdzero)
        mode = Mode.SCAN
        refresh()
    }

    override fun onView() {
        applyView()
        applyBrightness()
    }

    override fun onPicture() = applyPicture()

    override fun onSignal() {
        if (applySignal()) retune()
    }

    /** A view slider is being dragged, or was let go: while it is, the picture fills the screen, so the change can be judged. */
    override fun onPeek(on: Boolean) = showPicture()

    /** The menu and the video fill the same screen: the preview's place in the menu is its place on the Surface. */
    override fun onPreview(left: Int, top: Int, right: Int, bottom: Int, radius: Float) {
        // The optical test owns the preview rectangle; the closing menu keeps reporting its own.
        if (opticalOverlay == null) engine.setPreview(left, top, right, bottom, radius)
    }

    /** A finger on the menu: whoever opened it, it now stays until it is closed. */
    override fun onTouched() {
        menuAuto = false
    }

    override fun onStatusAction() = link.retryNow()

    override fun onClose() = closeMenu()

    // ---------------------------------------------------------------------------------------- UsbLink.Events
    override fun onLinkChanged() {
        val running = link.state == UsbLink.State.RUNNING
        val reopening = link.state == UsbLink.State.REOPENING
        if (!running) {
            if (opticalOverlay != null) stopOpticalLatencyPreview()
            cancelRetune(restoreOriginal = false)
            mode = null
            testRunning = false
            // the picture has just gone, with nothing on screen to say why: the menu does (and steps aside
            // again by itself once the radio is back, see onRadioUp). Not for the few seconds of a reopen after the
            // USB data path wedged: on some phones that comes every minute or so, and fixes itself. A reopen that
            // ends without a running radio (its open failed, the adapter was unplugged meanwhile) has not.
            if (wasUp && foreground && !reopening) showMenuForTrouble()
        }
        wasUp = running || reopening
        refresh()
    }

    private fun showMenuForTrouble() {
        if (!::menu.isInitialized || menu.isOpen) return
        openMenu()
        menuAuto = true
    }

    override fun onRadioUp() {
        applyPicture()
        applySignal()
        keepingUp.radioUp()
        if (menuAuto) closeMenu()   // it only came up to say the picture was away
        when {
            testRequested || soak -> startTest()
            !foreground -> {   // it came up with nobody watching: wait, and on return tune, or scan if this is the first run
                engine.idle()
                mode = Mode.IDLE
                scanOnReturn = settings.channelMhz <= 0
            }
            // a scan cut short before the adapter was let go, the Spectrum tab waiting for the radio, the channel;
            // on the first run, a scan to find something to show
            else -> resume(firstRun = true)
        }
        refresh()
    }

    // ---------------------------------------------------------------------------------------- optical latency setup
    /**
     * Show the optical target only while a decoded live picture is locked. The native inset remains the existing
     * receiver picture. This runs a bounded optical loopback sequence after contrast-based analysis of the decoded raster. Results use a compositor
     * present-fence timestamp where available, otherwise an explicitly labelled HWUI frame-commit proxy.
     */
    private fun startOpticalLatencyPreview() {
        if (opticalOverlay != null) return
        if (link.state != UsbLink.State.RUNNING || mode != Mode.WATCH) {
            engine.log("optical: unavailable without a running live watch")
            return
        }
        val locked = try { RadioStatus.parse(engine.status()).video?.locked == true }
            catch (_: Exception) { false }
        if (!locked) {
            engine.log("optical: unavailable until decoded video is locked")
            return
        }
        opticalWasMenuOpen = menu.isOpen
        menu.close()
        sweepOn = false
        engine.setBackdrop(true, true)
        val density = resources.displayMetrics.density
        val w = root.width
        val h = root.height
        if (w <= 0 || h <= 0) {
            engine.setBackdrop(false, true)
            if (opticalWasMenuOpen) menu.open()
            return
        }
        val insetW = minOf((w * 0.30f).toInt(), (h * 0.46f).toInt())
        val insetH = (insetW * 9f / 16f).toInt()
        val margin = (16f * density + 0.5f).toInt()
        engine.setPreview(margin, h - margin - insetH, margin + insetW, h - margin, 8f * density)
        val overlay = OpticalLatencyOverlay(
            this,
            { engine.startOpticalMeasurement() },
            { engine.abortOpticalMeasurement() },
            { engine.finishOpticalMeasurement() },
            { stopOpticalLatencyPreview() },
        ) { white, frameTimeNs, presentationTimeNs, presentFence ->
            engine.recordOpticalFrameCommit(white, frameTimeNs, presentationTimeNs, presentFence)
        }
        opticalOverlay = overlay
        root.addView(overlay, FrameLayout.LayoutParams(-1, -1))
        engine.setOpticalCapture(true)
        // Keep one serial consumer for the lifetime of this Activity. Reusing the same HandlerThread
        // prevents an in-flight old poll from overlapping a new session and violating the SPSC queue contract.
        if (opticalPollThread == null) {
            val worker = HandlerThread("optical-telemetry").apply { start() }
            opticalPollThread = worker
            opticalPollHandler = Handler(worker.looper)
        }
        opticalPollHandler?.removeCallbacks(opticalPoll)
        opticalPollHandler?.post(opticalPoll)
        engine.log("optical: target preview opened; contrast-based measurement ready")
    }

    private fun stopOpticalLatencyPreview() {
        val overlay = opticalOverlay ?: return
        opticalPollHandler?.removeCallbacks(opticalPoll)
        engine.abortOpticalMeasurement()
        engine.setOpticalCapture(false)
        // Keep the worker alive but idle: a later preview reuses the same serial consumer.
        overlay.stopSequence()
        root.removeView(overlay)
        opticalOverlay = null
        engine.setBackdrop(false, true)
        if (opticalWasMenuOpen) {
            menu.open()
            showPicture()
        } else {
            tellRefresh()
        }
        // The optical target temporarily moves the native preview; restore the menu's measured rectangle.
        menu.restorePreviewPosition()
        opticalWasMenuOpen = false
        refresh()
    }

    // ---------------------------------------------------------------------------------------- USB stream test
    private fun startTest() {
        testRequested = false
        testPlan.clear(); testResults.clear()
        if (soak) {
            testPlan.add(1 to SOAK_S)   // 40 MS/s until it fails (the next open starts another)
        } else {
            testPlan.add(1 to 60.0)   // 40 MS/s for 60 s
            testPlan.add(2 to 60.0)   // 20 MS/s for 60 s
        }
        nextTest()
    }

    private fun nextTest() {
        val t = testPlan.removeFirstOrNull()
        if (t == null) {
            testRunning = false
            engine.log("usbtest: all done: ${testResults.joinToString(" | ")}")
            engine.log("usbtest: now decoding for the rest of the session")
            applySignal()
            resume(firstRun = true)
            return
        }
        testRunning = true
        engine.log("usbtest: rate_sel ${t.first} for ${t.second} s")
        engine.streamTest(t.first, t.second)
        mode = Mode.TEST
    }


    // ---------------------------------------------------------------------------------------- one-shot local retune
    private fun startRetune(centreMhz: Double) {
        if (link.state != UsbLink.State.RUNNING || testRunning || !centreMhz.isFinite() ||
            centreMhz !in (RetuneSweep.MIN_TUNE_HZ / 1e6)..(RetuneSweep.MAX_TUNE_HZ / 1e6)) return
        cancelRetune(restoreOriginal = false)
        val centreHz = centreMhz * 1e6
        val run = RetuneSweep(halfRangeHz = settings.retuneRangeMhz * 1e6)
        if (!run.start(centreHz)) {
            menu.setRetuneStatus("Cannot plan a bounded sweep at this frequency", false)
            return
        }
        // Persist the selected centre, but do not tune to it merely because it was selected in the graph.
        settings.exactFrequencyMode = true
        settings.frequencyCorrectionMhz = 0f // a fine correction belongs to the previously selected carrier
        settings.chooseExactFrequency(centreMhz, channelAt(centreMhz))
        menu.syncChannel()
        showChannel()
        sweepOn = false
        retuneSweep = run
        retuneFinalBestFailed = false
        menu.setRetuneStatus("Preparing local analog retune…", true)
        run.currentHz?.let { tuneRetuneCandidate(it) }
    }

    private fun tuneRetuneCandidate(frequencyHz: Double) {
        engine.watch(frequencyHz, fresh = true, hdzero = false)
        mode = Mode.WATCH
        retuneCandidateStartedAt = android.os.SystemClock.elapsedRealtime()
        retuneCandidateWindow.start(retuneCandidateStartedAt)
        menu.setRetuneStatus(
            "Checking %.2f MHz".format(frequencyHz / 1e6),
            true,
            sweepPositionMhz = frequencyHz / 1e6,
        )
    }

    private fun processRetune(st: RadioStatus) {
        val run = retuneSweep ?: return
        val now = android.os.SystemClock.elapsedRealtime()
        if (run.phase == RetunePhase.MEASURING) {
            val frequencyHz = run.currentHz ?: return
            // A failed tune must not leave the one-shot action busy indefinitely. Wait for the requested
            // frequency, then give the decoder its full acquisition/measurement window; if the tune never
            // appears in status, record this candidate as unusable and continue within a fixed bound.
            val matchesCandidate = st.mode == Mode.WATCH && !st.hdzero &&
                kotlin.math.abs(st.watchHz - frequencyHz) <= 1.0
            val progress = retuneCandidateWindow.update(now, matchesCandidate)
            if (progress == RetuneCandidateProgress.WAITING) return
            val video = st.video.takeIf { matchesCandidate && progress == RetuneCandidateProgress.READY }
            val usable = video != null && video.locked && video.decodedFrames > 0L &&
                video.lockFraction >= RETUNE_MIN_LOCK_FRACTION && video.fps >= RETUNE_MIN_FPS &&
                video.staticNoiseLines >= RETUNE_MIN_STATIC_LINES
            val measurement = RetuneMeasurement(
                frequencyHz = frequencyHz,
                usableVideo = usable,
                decodedFrames = video?.decodedFrames ?: 0L,
                staticNoise = video?.staticNoise ?: 1f,
                lockFraction = video?.lockFraction ?: 0f,
                syncSnrDb = video?.syncSnrDb ?: 0f,
                colourValid = video?.colour == true,
                burstErrorRad = video?.burstErrorRad ?: 0f,
            )
            if (!run.submit(measurement)) return
            val target = run.advance() ?: return
            if (run.phase == RetunePhase.MEASURING) {
                tuneRetuneCandidate(target)
            } else {
                // Explicitly retune the final choice or the original centre before reporting completion.
                retuneTerminalPending = true
                retuneFinalBestFailed = false
                tuneRetuneCandidate(target)
            }
            return
        }
        if (!retuneTerminalPending) return
        val terminalHz = when (run.phase) {
            RetunePhase.TUNE_BEST -> run.decision?.frequencyHz ?: run.originalHz
            RetunePhase.RESTORE_ORIGINAL -> run.originalHz
            else -> return
        }
        val matchesTerminal = st.mode == Mode.WATCH && !st.hdzero &&
            kotlin.math.abs(st.watchHz - terminalHz) <= 1.0
        val progress = retuneCandidateWindow.update(now, matchesTerminal)
        when (run.phase) {
            RetunePhase.TUNE_BEST -> {
                // The selected candidate is not final until a fresh decoder generation has reacquired
                // usable video. If it cannot reacquire, restore the user's selected centre instead.
                if (progress == RetuneCandidateProgress.WAITING) return
                val video = st.video.takeIf {
                    matchesTerminal && progress == RetuneCandidateProgress.READY &&
                        retuneCandidateWindow.matchedElapsedMs(now) >= RETUNE_FINAL_ACQUIRE_MS
                }
                val usable = video != null && video.locked && video.decodedFrames > 0L &&
                    video.lockFraction >= RETUNE_MIN_LOCK_FRACTION && video.fps >= RETUNE_MIN_FPS &&
                    video.staticNoiseLines >= RETUNE_MIN_STATIC_LINES
                // Once the requested frequency is confirmed, allow the decoder up to four seconds
                // to produce a fresh usable picture; the initial 1.3 s is only the minimum settle time.
                if (!usable && progress != RetuneCandidateProgress.TIMED_OUT &&
                    retuneCandidateWindow.matchedElapsedMs(now) < RETUNE_FINAL_TIMEOUT_MS) return
                if (usable) {
                    val bestMhz = terminalHz / 1e6
                    run.confirmFinalTune()
                    settings.chooseExactFrequency(bestMhz, channelAt(bestMhz))
                    menu.syncChannel()
                    showChannel()
                    menu.setRetuneStatus("Best picture: %.2f MHz".format(bestMhz), false, bestMhz)
                    retuneSweep = null
                    retuneTerminalPending = false
                    retuneFinalBestFailed = false
                    return
                }
                val originalHz = run.cancel() ?: return
                retuneFinalBestFailed = true
                tuneRetuneCandidate(originalHz)
                retuneTerminalPending = true
                return
            }
            RetunePhase.RESTORE_ORIGINAL -> {
                if (progress == RetuneCandidateProgress.TIMED_OUT) {
                    menu.setRetuneStatus("Restore not confirmed; check receiver at %.2f MHz".format(terminalHz / 1e6),
                        false)
                } else {
                    if (!matchesTerminal || retuneCandidateWindow.matchedElapsedMs(now) < RETUNE_FINAL_RESTORE_MS) return
                    run.confirmRestored()
                    val originalMhz = run.originalHz / 1e6
                    val message = if (retuneFinalBestFailed)
                        "Best candidate did not reacquire; restored %.2f MHz".format(originalMhz)
                    else "No usable video; restored %.2f MHz".format(originalMhz)
                    menu.setRetuneStatus(message, false, originalMhz)
                }
                retuneSweep = null
                retuneTerminalPending = false
                retuneFinalBestFailed = false
            }
            else -> return
        }
    }

    /** Cancel safely; when the receiver is available, restore the selected centre before leaving the workflow. */
    private fun cancelRetune(restoreOriginal: Boolean) {
        val run = retuneSweep ?: return
        val originalHz = if (restoreOriginal) run.cancel() else null
        if (originalHz != null && link.state == UsbLink.State.RUNNING && !testRunning) {
            engine.watch(originalHz, fresh = true, hdzero = false)
            mode = Mode.WATCH
            run.confirmRestored()
            menu.setRetuneStatus("Retune cancelled; restored %.2f MHz".format(originalHz / 1e6), false,
                originalHz / 1e6)
        } else {
            menu.setRetuneStatus("Retune cancelled", false)
        }
        retuneSweep = null
        retuneTerminalPending = false
        retuneFinalBestFailed = false
    }

    // ---------------------------------------------------------------------------------------- status
    private val poll = object : Runnable {
        override fun run() {
            refresh()
            ui.postDelayed(this, 250)
        }
    }

    private fun refresh() {
        if (!::menu.isInitialized) return
        val running = link.state == UsbLink.State.RUNNING
        val st = if (running) radioState() else linkState()
        if (!running && ::appOverlay.isInitialized) appOverlay.showInfo(null)
        applyView()   // the picture's shape, as the status just said it, on the system picked
        // closed, the menu still shows its status line over the picture
        menu.render(if (running && menu.showsSpectrum) st.copy(spectrum = spectrum()) else st)
    }

    /** What the radio has seen of the span the Spectrum tab shows. */
    private fun spectrum(): Spectrum? {
        val (lo, hi) = Plans.of(settings).span
        return Spectrum.parse(engine.spectrum(lo * 1e6, hi * 1e6))
    }

    private fun linkState(): MenuState = linkHeadline().let { st ->
        // trouble: the Signal tab says it again, with the radio's own words for what went wrong (the status line
        // keeps to plain words, and a small screen may cut even those short)
        if (st.tone == Tone.WARN || st.tone == Tone.ERROR)
            st.copy(stats = listOf(st.detail, link.cause).filter { it.isNotEmpty() }.joinToString("\n"))
        else st
    }

    private fun linkHeadline(): MenuState = when (link.state) {
        UsbLink.State.NO_ADAPTER -> MenuState(Tone.IDLE, "No adapter", "Plug the Wi-Fi adapter into the phone's USB port.")
        UsbLink.State.PERMISSION -> MenuState(Tone.BUSY, "Allow USB access", "Android is asking whether fpvDROID may use the adapter.")
        UsbLink.State.DENIED -> MenuState(Tone.WARN, "USB access denied", "fpvDROID can't use the adapter without it.", "Ask again")
        UsbLink.State.SWITCHING -> MenuState(Tone.BUSY, "Switching to USB 3", "The adapter restarts itself. This takes a few seconds.")
        UsbLink.State.OPENING -> MenuState(Tone.BUSY, "Starting the radio", link.message.ifEmpty { "About five seconds." })
        UsbLink.State.REOPENING -> MenuState(Tone.BUSY, "Restarting the radio", link.message.ifEmpty { "A few seconds." })
        UsbLink.State.WAITING -> MenuState(Tone.WARN, "Trying again", link.message, "Try now")
        UsbLink.State.FAILED -> MenuState(Tone.ERROR, "Adapter problem", link.message, "Try again")
        // (asked for USB 3 before and back without it: only plugging it in again makes the adapter try once more,
        // which is what has brought a good cable's link back; trying again from here would change nothing)
        UsbLink.State.USB2 -> if (link.switchSpent) MenuState(Tone.WARN, "USB 2 link", USB2_REPLUG_ADVICE)
            else MenuState(Tone.WARN, "USB 2 link", "Video needs USB 3. Use a USB 3 OTG adapter or cable, with no hub.", "Try again")
        UsbLink.State.RUNNING -> MenuState()
    }

    private fun radioState(): MenuState {
        // a status that is not JSON at all (cut short, or something else) must not take the app down with it
        val statusJson = engine.status()
        diagnosticsCapture.record(SystemClock.elapsedRealtimeNanos(), statusJson, engine.latency())
        val st = try {
            RadioStatus.parse(statusJson)
        } catch (e: org.json.JSONException) {
            if (!statusBroken) engine.log("status: unreadable ($e)")
            statusBroken = true
            if (::appOverlay.isInitialized) appOverlay.showInfo(null)
            return MenuState(Tone.BUSY, "Working", radioReady = !testRunning, found = found)
        }
        statusBroken = false
        link.check(st)
        if (link.state != UsbLink.State.RUNNING) {
            if (::appOverlay.isInitialized) appOverlay.showInfo(null)
            return linkState()
        }
        val before = mode
        mode = st.mode   // what the radio says it is doing; `mode` may move on below (the end of a stream test tunes)
        val v = st.video
        val locked = v?.locked ?: false
        val watchHz = st.watchHz

        // What the menu shows as found is what the last scan saw (a transmitter that has since landed is not
        // "found", and its old frequency is no guide to tuning). The radio lists only its last scan's pilots too, but
        // it empties the list when its own thread takes a scan up, and before this activity's first scan the list
        // may be one from before.
        val sinceScan = android.os.SystemClock.elapsedRealtime() - scanStartedAt
        found = if (scanStartedAt == 0L) emptyList() else st.pilots
            .filter { it.mhz > 0 && it.ageS * 1000 <= sinceScan + 1500 }   // seen in this scan
            .map { Found(it.mhz, it.name, it.snrDb, it.std, it.hdz) }
        // a scan has just ended: it left the radio on the channel it judged best, and the picker follows; a sweep
        // the Spectrum tab was waiting for starts now
        if (before == Mode.SCAN && st.mode != Mode.SCAN) {
            noVideoFound = found.isEmpty()
            if (st.mode == Mode.WATCH) adoptChannel(watchHz / 1e6, st.hdzero)
            if (sweepWanted()) startSweep()
        }
        if (testRunning && st.mode == Mode.IDLE) {
            st.test?.let { if (it.done) { testResults.add(it.json); nextTest() } }
        }
        if (mode == Mode.WATCH && locked) {
            displayFor = v
            matchDisplay()
            noVideoFound = false   // there is a picture after all: what the scan missed no longer matters
            // an HDZero VTX says what shape its picture is: kept for its next watch too, and the view follows (refresh)
            v?.wide?.let { if (it != settings.hdzWide) settings.hdzWide = it }
        }

        processRetune(st)

        val now = android.os.SystemClock.elapsedRealtime()
        val overloaded = keepingUp.update(st, mode == Mode.WATCH, now)
        // in the log beside the radio's own status line of a watch, and through a stream test, which has none
        if (mode == Mode.WATCH || testRunning) phone.watching(now)
        val dropped = st.streamDropped + st.queueDropped + st.decodeDropped   // lost anywhere on the way, for the Signal tab

        val undecoded = st.undecodedMode?.let { undecodedModeAdvice(it) }
        val exactTuning = settings.exactFrequencyMode && !st.hdzero && settings.exactFrequencyMhz > 0
        val name = if (exactTuning) null else channelAt(watchHz / 1e6)?.name
        val where = (if (st.hdzero) "HDZero " else "") + (if (name != null) "$name · " else
            if (exactTuning) "Exact · " else "") +
            if (exactTuning) "%.2f MHz".format(watchHz / 1e6)
            else "${(watchHz / 1e6).roundToInt()} MHz"   // finite: RadioStatus
        val stats = buildString {
            append(if (st.usb3) "USB 3" else "USB 2")
            if (st.watchMsps > 0) append(" · %.0f MS/s".format(st.watchMsps))
            if (st.fallback) append(" (40 kept dropping out)")
            if (st.watchMsps > 0 && st.gainAuto) append(" · gain %.0f dB".format(st.gainDb))
            append(" · processing %.0f%%".format(st.load * 100))
            append(" · $dropped dropped · ${st.restarts} restarts")
            if (overloaded) keepingUp.triggerReason?.let { append("\nKeep-up trigger: $it") }
            if (mode == Mode.WATCH && locked) pictureDelay()?.let {
                append("\n").append(it)
            }
            st.fusion?.takeIf { it.active }?.let { f ->
                append("\nFusion: ${f.fusedRows} fused · ${f.fallbackARows + f.fallbackBRows} fallback")
                if (f.contributionAPercent != null && f.contributionBPercent != null) {
                    append("\nFusion output contribution (last ${f.contributionWindowMs} ms): A ${"%.1f".format(f.contributionAPercent)}% / B ${"%.1f".format(f.contributionBPercent)}%")
                } else append("\nFusion output contribution: N/A (no output pixels yet)")
                append(" · ${f.clockState} · queues ${f.queueA}/${f.queueB}")
                append(" · queue high-water ${f.queueHighWaterA}/${f.queueHighWaterB}")
                if (f.lastOverflowTimeANs > 0L || f.lastOverflowTimeBNs > 0L) {
                    append(" · last overflow A ${if (f.lastOverflowTimeANs > 0L) f.lastOverflowTimeANs.toString() else "N/A"} ns / B ${if (f.lastOverflowTimeBNs > 0L) f.lastOverflowTimeBNs.toString() else "N/A"} ns (native steady clock)")
                }
                append(" · skew ${"%.1f".format(f.pairSkewUs)} µs")
                if (f.clockUncertaintyValid) {
                    append(" · clock ±${"%.1f".format(f.clockUncertaintyUs)} µs")
                    append(" · ${"%.0f".format(f.clockDriftPpm)} ppm")
                } else append(" · clock acquiring")
                if (f.registrationValid) append(" · registration confidence ${"%.0f".format(f.registrationConfidence * 100)}% (last pair)")
                if (f.overflowA + f.overflowB > 0) append(" · queue overflows ${f.overflowA + f.overflowB}")
                if (f.pairRejections + f.registrationRejections + f.staleRejections + f.skewRejections + f.mismatchRejections + f.invalidClockRejections + f.holdoverRejections > 0) {
                    append("\nFusion rejects: ${f.pairRejections} pair · ${f.registrationRejections} registration · ${f.staleRejections} stale")
                    append(" · ${f.skewRejections} skew · ${f.mismatchRejections} mismatch · ${f.invalidClockRejections} clock · ${f.holdoverRejections} holdover")
                }
                if (f.fallbackWaitExpiries + f.fallbackWithoutSource + f.registrationFallbacks > 0) {
                    append("\nFallback: ${f.fallbackWaitExpiries} wait expiries · ${f.registrationFallbacks} registration · ${f.fallbackWithoutSource} no eligible source")
                }
                append("\nAssembly: ${f.assemblerCompletedFields} fields · ${f.assemblerPublishedBatches} batches · ${f.assemblerAcceptedRows} rows · ${f.assemblerRejectedRows} rejected")
                val assemblyState = when {
                    f.assemblerActiveRows > 0 -> "assembling field at row ${f.assemblerActiveRows}"
                    f.assemblerWaitingForRowZero -> "waiting for clean row-zero restart"
                    f.assemblerCompletedFields > 0 -> "complete fields published"
                    f.fusedRows + f.fallbackARows + f.fallbackBRows > 0 -> "runtime rows emitted; awaiting row zero"
                    else -> "no runtime output rows"
                }
                append("\nAssembly state: $assemblyState · ${f.assemblerAbortedFields} aborted fields")
                if (f.assemblerRejectedRows > 0) {
                    append(" (start ${f.assemblerFieldStartRejects}, order ${f.assemblerRowOrderRejects}, invalid ${f.assemblerInvalidRows}; last reason ${when (f.assemblerLastReject) { 1 -> "invalid input"; 2 -> "field did not start at row 0"; 3 -> "row discontinuity"; else -> "none" }})")
                }
                append("\nFrame gate: ${f.frameGateForwarded} forwarded · ${f.frameGateHidden} hidden")
                st.render?.let { r ->
                    append("\nAndroid output: ${r.framesPosted} posted · ${r.renderSubmissions} renders · ${r.swapSuccesses} swaps ok · ${r.swapFailures} failed · surface ${if (r.surfaceReady) "ready" else "missing"}")
                    if (r.swapFailures > 0) append(" · EGL error 0x${r.lastSwapError.toString(16)}")
                }
            }
            st.antennas?.let { a ->
                val each = "\nAntenna A %s · B %s".format(
                    a.snrA?.let { "%.0f dB".format(it) } ?: "N/A",
                    a.snrB?.let { "%.0f dB".format(it) } ?: "N/A")
                when (a.diversity) {
                    // (HDZero combines carrier by carrier, in its decoder: there is no figure for the two together)
                    Diversity.COMBINE -> append(each).append(if (st.hdzero) " · combined" else " · together ${a.snrC?.let { "%.0f dB".format(it) } ?: "N/A"}")
                    Diversity.BEST -> append(each).append(" · using ").append(if (a.active == 1) "B" else "A")
                    Diversity.FUSION -> append(each).append(" · independently decoded A/B")
                    Diversity.OFF -> {}
                }
            }
        }
        updateAppOverlay(st, watchHz)

        val base = MenuState(radioReady = !testRunning, scanning = mode == Mode.SCAN, scanStep = st.scanStep,
            scanSteps = st.scanSteps, found = found, scanFoundNothing = noVideoFound, stats = stats,
            locked = mode == Mode.WATCH && locked, sweeping = mode == Mode.SWEEP)
        return when (mode) {
            Mode.SCAN -> base.copy(tone = Tone.BUSY, headline = "Scanning", detail = "Looking for video on every channel.")
            Mode.SWEEP -> base.copy(tone = Tone.BUSY, headline = "Spectrum", detail = "Picture paused while sweeping.")
            Mode.TEST -> base.copy(tone = Tone.BUSY, headline = "USB test", detail = st.test?.let {
                "%.0f MS/s · %.0f s\n%d of %d blocks · %d gaps · %d restarts".format(it.rateMsps, it.seconds,
                    it.banks, it.expected, it.seqGaps, it.restarts)
            } ?: "Starting…")
            Mode.WATCH -> when {
                // the VTX says it is in a mode the decoder does not take: no picture will come, whatever else is so
                undecoded != null -> base.copy(tone = Tone.WARN, headline = where, detail = undecoded,
                    stats = "$undecoded\n$stats")
                // again on the Signal tab (a small screen may cut the status line short), where the sample rate is
                overloaded && st.hdzero -> base.copy(tone = Tone.WARN, headline = where, detail = HDZERO_OVERLOAD_ADVICE,
                    stats = "$HDZERO_OVERLOAD_ADVICE\n$stats")
                overloaded -> base.copy(tone = Tone.WARN, headline = where, detail = OVERLOAD_ADVICE,
                    stats = "$OVERLOAD_ADVICE Or set Sample rate to 20.\n$stats")
                locked -> base.copy(tone = Tone.LIVE, headline = where, detail = buildString {
                    append(v?.std ?: "")
                    if (v?.colour == false) append(" · black and white")
                    append(" · %.0f fps".format(v?.fps ?: 0.0))
                    st.snrDb?.let { append(" · %.0f dB".format(it)) }
                })
                noVideoFound -> base.copy(tone = Tone.BUSY, headline = where,
                    detail = "Scan found no video. Still looking on this channel…")
                else -> base.copy(tone = Tone.BUSY, headline = where, detail = "Looking for a picture…")
            }
            Mode.IDLE, null -> base.copy(tone = Tone.IDLE, headline = "Ready",
                detail = if (noVideoFound) "Scan found no video. Pick a channel or scan again." else "Pick a channel, or scan.")
        }
    }

    /** The radio is on [mhz] by its own choice (after a scan), as HDZero or not: the picker and the saved channel follow. */
    /** Process CPU as a share of the phone's total available CPU capacity (0..100%). */
    private fun processCpuPercent(): Double? {
        val nowWall = android.os.SystemClock.elapsedRealtime()
        val nowCpu = android.os.Process.getElapsedCpuTime()
        if (lastCpuWallMs == 0L) {
            lastCpuWallMs = nowWall
            lastCpuSampleMs = nowCpu
            return null
        }
        val elapsedWall = nowWall - lastCpuWallMs
        val elapsedCpu = nowCpu - lastCpuSampleMs
        lastCpuWallMs = nowWall
        lastCpuSampleMs = nowCpu
        if (elapsedWall <= 0L || elapsedCpu < 0L || elapsedWall < 250L) return null
        val cores = Runtime.getRuntime().availableProcessors().coerceAtLeast(1)
        return (elapsedCpu.toDouble() / (elapsedWall * cores) * 100.0).coerceIn(0.0, 100.0)
    }

    /** PSS includes the app's private and proportional shared resident memory. Sample at 1 Hz, not every poll. */
    private fun processMemoryMb(): Double? {
        val now = android.os.SystemClock.elapsedRealtime()
        if (memoryPssMb == null || now - lastMemorySampleMs >= 1000L) {
            val info = Debug.MemoryInfo()
            Debug.getMemoryInfo(info)
            memoryPssMb = info.totalPss / 1024.0
            lastMemorySampleMs = now
        }
        return memoryPssMb
    }

    private fun updateAppOverlay(st: RadioStatus, watchHz: Double) {
        if (!::appOverlay.isInitialized) return
        if (!settings.appInfoOverlay || menu.isOpen || mode != Mode.WATCH) {
            appOverlay.showInfo(null)
            return
        }

        val mhz = watchHz.takeIf { it.isFinite() && it > 0.0 }?.div(1e6)
        val channel = mhz?.let { channelAt(it) }
        val channelLabel = when {
            channel != null -> (if (st.hdzero) "HDZero " else "") + channel.name
            mhz != null -> "Exact"
            else -> "No channel"
        }
        val frequency = mhz?.let { "%.2f MHz".format(java.util.Locale.US, it) } ?: "frequency unavailable"
        val receiver = st.antennas?.let { antennas ->
            when (antennas.diversity) {
                Diversity.OFF -> "A"
                Diversity.BEST -> if (antennas.active == 1) "B" else "A"
                Diversity.COMBINE -> "Combine"
                Diversity.FUSION -> "A/B fusion"
            }
        } ?: "RX ?"
        val lines = mutableListOf("RX $receiver  ·  $channelLabel  ·  $frequency")

        val video = st.video
        val signal = st.snrDb?.takeIf { it.isFinite() }?.let { "SNR %.0f dB".format(java.util.Locale.US, it) }
        val standard = video?.std?.takeIf { it.isNotBlank() }
        val fps = video?.fps?.takeIf { it.isFinite() && it > 0.0 }
            ?.let { "%.1f fps".format(java.util.Locale.US, it) }
        val videoInfo = listOfNotNull(signal, standard, fps).joinToString("  ·  ")
        if (videoInfo.isNotEmpty()) lines += videoInfo

        val cpu = processCpuPercent()?.let { "CPU %.0f%%".format(java.util.Locale.US, it) } ?: "CPU --"
        val memory = processMemoryMb()?.let { "RAM %.0f MB".format(java.util.Locale.US, it) } ?: "RAM --"
        lines += "$cpu  ·  $memory"

        val delay = if (video?.locked == true) latestPictureDelayMs
            ?.takeIf { it.isFinite() && it > 0.0 }
            ?.let { if (st.antennas?.diversity == Diversity.FUSION) "pipeline estimate ~%.0f ms (adapter line capture→display; steady clock, median over ~1 s; not end-to-end)".format(java.util.Locale.US, it) else "delay ~%.0f ms".format(java.util.Locale.US, it) } else null
        val lock = if (video?.locked == true) "VIDEO LOCKED" else "SEARCHING FOR VIDEO"
        lines += listOfNotNull(delay, lock).joinToString("  ·  ")
        appOverlay.showInfo(lines.joinToString("\n"))
    }

    private fun adoptChannel(mhz: Double, hdz: Boolean) {
        if (!mhz.isFinite() || mhz <= 0) return
        // a transmitter further than that from a channel is not on it: it is kept by its own frequency
        val ch = channelAt(mhz)
        val to = ch?.mhz ?: mhz.roundToInt()
        if (to == settings.channelMhz && (ch == null || ch.band == settings.band) && hdz == settings.hdzero) return
        settings.choose(ch, mhz, hdz)
        menu.syncChannel()
        showChannel()
    }

    /**
     * Ask for a display mode that suits the picture ([displayFor]). Max screen Hz: the fastest the display has, at its
     * resolution, which shows each picture, or each strip of it, sooner. That one is held ([holdMode]) from the
     * start, with or without a picture. Without Max screen Hz: the camera's field rate once there is a picture, so
     * that frames do not beat against the refresh. That only works on a display with such a mode: a panel with only
     * 60 and 120 Hz asked for 59.94 goes to 60, which neither matches nor is fast.
     */
    private fun matchDisplay() {
        val ask = refreshOverride ?: if (settings.maxScreenHz) RefreshAsk.MAX else RefreshAsk.FIELD
        holdMode(if (ask == RefreshAsk.MAX) fastestMode() else null)
        if (Build.VERSION.SDK_INT < 30) return
        // the picture's rate as the radio says it, to the hundredth as a display's modes go: an NTSC camera's 59.94
        // fields a second, an HDZero 720p60 VTX's 59.9991 frames a second as 60
        val field = ((displayFor?.rate ?: 0.0) * 100).roundToInt() / 100f
        if (ask == RefreshAsk.FIELD && field == 0f) return   // no picture yet whose rate to match
        val key = ask to if (ask == RefreshAsk.FIELD) field else 0f
        if (key == asked) return
        val surface = video.holder.surface ?: return
        if (!surface.isValid) return
        asked = key
        val (hz, how) = when (ask) {
            RefreshAsk.FIELD -> field to Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE
            RefreshAsk.MAX -> fastestRefresh() to Surface.FRAME_RATE_COMPATIBILITY_DEFAULT
            RefreshAsk.NONE -> 0f to Surface.FRAME_RATE_COMPATIBILITY_DEFAULT
        }
        try {
            surface.setFrameRate(hz, how)
            val picture = displayFor?.std.orEmpty().ifEmpty { "no" }
            engine.log("display: asked for ${if (ask == RefreshAsk.NONE) "no rate" else "$hz Hz"} ($picture picture)")
        } catch (e: Exception) {
            engine.log("setFrameRate: $e")
        }
        flyingHz = 0f   // that was with the request before
        tellRefresh()
    }

    /** The display's fastest mode at the resolution it is in (null: not known). */
    private fun fastestMode(): Display.Mode? {
        val d = shownOn() ?: return null
        val now = d.mode
        return d.supportedModes.filter { it.physicalWidth == now.physicalWidth && it.physicalHeight == now.physicalHeight }
            .maxByOrNull { it.refreshRate }
    }

    /** The fastest refresh rate the display has at the resolution it is in (0: not known). */
    private fun fastestRefresh(): Float = fastestMode()?.refreshRate ?: 0f

    /**
     * Max screen Hz: the window asks for the display mode itself ([m]; null: none). That is firmer than the
     * Surface's rate alone (setFrameRate), which the system weighs against what else is on screen, and it holds
     * whether or not the picture is coming. Battery Saver, heat and the phone's own refresh-rate setting still
     * come first.
     */
    private fun holdMode(m: Display.Mode?) {
        val id = m?.modeId ?: 0
        val lp = window.attributes
        if (lp.preferredDisplayModeId == id) return
        lp.preferredDisplayModeId = id
        window.attributes = lp
        engine.log(if (m == null) "display: no mode held" else "display: holding mode $id (${m.refreshRate} Hz)")
    }

    /** The display the activity is on. */
    private fun shownOn(): Display? {
        if (Build.VERSION.SDK_INT >= 30) {
            try {
                return display
            } catch (e: UnsupportedOperationException) {
                // not tied to a display yet (seen under Robolectric in onStart): the window manager's is the same
            }
        }
        @Suppress("DEPRECATION")
        return windowManager.defaultDisplay
    }

    /**
     * The display's refresh rate as it is now (what [matchDisplay] asked for is not always what the display does).
     * To the engine when it changed: the picture-delay readout needs it where the display's own timing is out of
     * date (front-buffer drawing). And to the menu, under Max screen Hz, with the rate the screen had while the menu
     * was closed: an open menu can hold it at a faster one.
     */
    private fun tellRefresh() {
        val hz = shownOn()?.mode?.refreshRate ?: return
        if (hz != toldRefresh) {
            toldRefresh = hz
            engine.setDisplayRefresh(hz)
            engine.log("display: now $hz Hz")
        }
        if (!::menu.isInitialized) return
        if (!menu.isOpen) flyingHz = hz
        menu.showScreenHz(hz, flyingHz)
    }

    /**
     * How old the picture is on screen, for the Signal tab: from the adapter taking its top and bottom lines to the
     * display showing them, or, where the display does not say when it shows a frame, to the frame being handed
     * to it. null: nothing measured.
     */
    private fun pictureDelay(): String? {
        val d = try { PictureDelay.parse(engine.latency()) } catch (e: org.json.JSONException) { return null }
        // as far along as the display lets it be measured
        val (ends, how) = d.shown?.let { it to ", display-reported presentation time" }
            ?: d.expected?.let { it to if (d.front) ", front-buffer draw + half-refresh estimate" else ", compositor estimate" }
            ?: d.queued?.let { it to ", timestamp ends at display queue handoff" }
            ?: run { latestPictureDelayMs = null; return null }
        latestPictureDelayMs = ends.topMs.takeIf { it.isFinite() && it > 0.0 }
        val hz = if (d.refreshHz > 0) " · %.0f Hz display".format(d.refreshHz) else ""
        return "Adapter line capture→display pipeline (steady clock; median, ~1 s): %.0f ms top, %.0f ms bottom".format(ends.topMs, ends.bottomMs) + how + hz + " (not end-to-end)"
    }

    // ---------------------------------------------------------------------------------------- UI
    private fun dp(v: Float) = v * resources.displayMetrics.density

    @SuppressLint("ClickableViewAccessibility")
    private fun buildUi() {
        root = FrameLayout(this).apply { setBackgroundColor(Color.BLACK) }
        video = SurfaceView(this)
        video.holder.addCallback(object : SurfaceHolder.Callback {
            override fun surfaceCreated(h: SurfaceHolder) {
                asked = null
                surfaceOwner = surfaceToken
                engine.setSurface(h.surface)
                matchDisplay()   // a new Surface has no rate of its own yet
            }
            override fun surfaceChanged(h: SurfaceHolder, f: Int, w: Int, ht: Int) = engine.redraw()
            override fun surfaceDestroyed(h: SurfaceHolder) {
                // the native screen is one for the process: an earlier activity, going away late, must not take
                // the Surface of the one that has replaced it
                if (surfaceOwner !== surfaceToken) return
                surfaceOwner = null
                engine.setSurface(null)
            }
        })
        root.addView(video, FrameLayout.LayoutParams(-1, -1))

        appOverlay = AppInfoOverlay(this)
        root.addView(appOverlay, FrameLayout.LayoutParams(-2, -2, Gravity.TOP or Gravity.START)
            .apply { leftMargin = video.dpi(16f); topMargin = video.dpi(16f) })

        hint = MenuHint(this).apply {
            alpha = 0f
            visibility = View.GONE
            setOnClickListener { openMenu() }
        }
        root.addView(hint, FrameLayout.LayoutParams(-2, -2, Gravity.BOTTOM or Gravity.CENTER_HORIZONTAL)
            .apply { bottomMargin = dp(30f).roundToInt() })

        menu = MenuView(this, settings, this)
        root.addView(menu, FrameLayout.LayoutParams(-1, -1))

        // a tap on the picture: the MENU button, for three seconds
        var downX = 0f
        var downY = 0f
        root.setOnTouchListener { _, e ->
            when (e.actionMasked) {
                MotionEvent.ACTION_DOWN -> { downX = e.x; downY = e.y }
                MotionEvent.ACTION_UP -> if (!menu.isOpen && abs(e.x - downX) < dp(16f) && abs(e.y - downY) < dp(16f)) showHint()
            }
            true
        }
        setContentView(root)
    }

    private val hideHint = Runnable {
        hint.animate().alpha(0f).setDuration(450).withEndAction { hint.visibility = View.GONE }.start()
    }

    private fun showHint() {
        ui.removeCallbacks(hideHint)
        hint.animate().cancel()
        hint.visibility = View.VISIBLE
        hint.animate().alpha(1f).setDuration(140).start()
        ui.postDelayed(hideHint, HINT_MS)
    }

    private fun openMenu() {
        if (menu.isOpen) return
        menuAuto = false
        ui.removeCallbacks(hideHint)
        hint.animate().cancel()
        hint.alpha = 0f
        hint.visibility = View.GONE
        menu.open()
        showPicture()
        refresh()
    }

    private fun closeMenu() {
        if (!menu.isOpen) return
        menu.close()   // all but its status line, which stays over the picture while it has something to say
        cancelRetune(restoreOriginal = true)
        tellRefresh()   // from here on the screen's rate is the one it flies at
        menuAuto = false
        sweepOn = false
        syncSweep()   // a sweep under way gives way to the picture
        showPicture()
    }

    /**
     * The whole display, bars hidden, and laid out under a camera cutout too: the picture and the MENU button
     * are centred on the screen itself (goggles need the two pictures either side of its middle), and the menu
     * keeps clear of the cutout by its own padding.
     */
    private fun hideSystemBars() {
        if (Build.VERSION.SDK_INT >= 30) {
            window.setDecorFitsSystemWindows(false)
            window.insetsController?.let {
                it.hide(WindowInsets.Type.systemBars())
                it.systemBarsBehavior = WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            }
        } else {   // Android 10: the flags that came before the insets controller
            @Suppress("DEPRECATION")
            window.decorView.systemUiVisibility = View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY or
                View.SYSTEM_UI_FLAG_FULLSCREEN or View.SYSTEM_UI_FLAG_HIDE_NAVIGATION or
                View.SYSTEM_UI_FLAG_LAYOUT_STABLE or View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN or
                View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
        }
    }

    companion object {
        const val HINT_MS = 3000L
        const val BACKGROUND_CLOSE_MS = 30000L
        /** Said while [KeepingUp] has the phone falling behind. */
        const val OVERLOAD_ADVICE = "The phone can't keep up. Turn off Comb filter or Smooth lines, or set Diversity to Best or Off."
        const val HDZERO_OVERLOAD_ADVICE = "The phone can't keep up with HDZero. Set Diversity to Best or Off."
        /** Said on a USB 2 link that the adapter has already been asked to leave ([UsbLink.switchSpent]). */
        const val USB2_REPLUG_ADVICE = "Video needs USB 3. ${UsbLink.REPLUG} If it is USB 2 again, use a USB 3 OTG adapter or cable, with no hub."
        /** The VTX is in an HDZero [mode] ("1080p24") the decoder does not take (dsp/hdz/mode.h: the ones it does). */
        fun undecodedModeAdvice(mode: String) =
            "The VTX is in $mode, which fpvDROID can't show yet. Set it to 720p60, 1080p30 or one of its 540p modes."

        /** The activity whose SurfaceView the native screen is drawing on, by its token (main thread only). */
        private var surfaceOwner: Any? = null
        /** Debug ("soak" extra): after every open, a 40 MS/s stream test of [SOAK_S] instead of a watch or scan. */
        private var soak = false
        const val SOAK_S = 600.0
    }
}
