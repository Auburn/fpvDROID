package com.fpvdroid.app

import android.Manifest
import android.app.Activity
import android.content.pm.PackageManager
import android.widget.Toast

/**
 * The DVR tab's Record microphone. [Settings.dvrMic] is on only while Android allows the app the microphone, which it is
 * asked for in one place: when the switch is turned on ([turnOn]). Android gives its answer to the [activity], which
 * passes it on ([answered]). [show]: the switch is to follow the setting.
 */
internal class MicSwitch(private val activity: Activity, private val settings: Settings,
                         private val log: (String) -> Unit, private val show: () -> Unit) {
    private val allowed get() = activity.checkSelfPermission(PERMISSION) == PackageManager.PERMISSION_GRANTED

    fun turnOn() = if (allowed) follow() else activity.requestPermissions(arrayOf(PERMISSION), REQUEST)

    fun answered(request: Int) {
        if (request == REQUEST) follow()
    }

    /**
     * The app is back on screen: Android can have taken the microphone back meanwhile (allowed "only this time", or in
     * its settings). The switch goes off and says so now, not in the middle of a flight; asking again waits for a tap.
     */
    fun check() {
        if (settings.dvrMic && !allowed) follow()
    }

    private fun follow() {
        settings.dvrMic = allowed
        if (!allowed && settings.dvrAudioSource.usesDevice) {
            settings.dvrAudioSource = if (settings.dvrAudioSource.usesVtx) DvrAudioSource.VTX else DvrAudioSource.OFF
        }
        show()
        log("DVR: Device microphone ${if (allowed) "available" else "not allowed"}")
        if (!allowed) Toast.makeText(activity, R.string.dvr_mic_not_allowed, Toast.LENGTH_LONG).show()
    }

    private companion object {
        const val PERMISSION = Manifest.permission.RECORD_AUDIO
        const val REQUEST = 1
    }
}
