package com.fpvdroid.app

import android.content.Context
import java.io.File

/**
 * Where fpvOS's replies and layouts are: the app's own folder, which the user can copy them into. An APK built with
 * them (android/private-assets/fpvos, docs/development.md) unpacks them there, once for each installation of it.
 */
object FpvosFiles {
    private const val ASSETS = "fpvos"
    private const val MARKER = ".unpacked"

    fun dir(context: Context, log: (String) -> Unit = {}): File {
        val dir = File(context.getExternalFilesDir(null) ?: context.filesDir, ASSETS).apply { mkdirs() }
        try {
            unpack(context, dir)
        } catch (e: java.io.IOException) {
            log("fpvos: files not unpacked ($e)")   // the radio then says which one is missing
        }
        writeDeviceId(context, dir, log)
        return dir
    }

    // What the receiver ID is worked out from (native/fpvos/solo.h): Android's ID of this phone for this app, which a
    // reinstall keeps. Written each time, so a copy of the folder from another phone does not bring its ID along.
    private fun writeDeviceId(context: Context, dir: File, log: (String) -> Unit) {
        val id = android.provider.Settings.Secure.getString(context.contentResolver, android.provider.Settings.Secure.ANDROID_ID)
        if (id.isNullOrEmpty()) return
        try {
            File(dir, "device.id").writeText(id)
        } catch (e: java.io.IOException) {
            log("fpvos: no device ID written ($e)")
        }
    }

    /** Every file under assets/fpvos, as a path relative to it ("join.bin", "own/G.u8"). */
    private fun assetFiles(context: Context, sub: String = ""): List<String> {
        val here = if (sub.isEmpty()) ASSETS else "$ASSETS/$sub"
        val out = ArrayList<String>()
        for (name in context.assets.list(here).orEmpty()) {
            val rel = if (sub.isEmpty()) name else "$sub/$name"
            if (context.assets.list("$ASSETS/$rel").orEmpty().isNotEmpty()) out += assetFiles(context, rel) else out += rel
        }
        return out
    }

    private fun unpack(context: Context, dir: File) {
        val names = assetFiles(context)
        if (names.isEmpty()) return
        val installed = context.packageManager.getPackageInfo(context.packageName, 0).lastUpdateTime.toString()
        val marker = File(dir, MARKER)
        if (marker.isFile && marker.readText() == installed && names.all { File(dir, it).isFile }) return
        marker.delete()
        for (name in names) {
            val to = File(dir, name)
            to.parentFile?.mkdirs()
            val part = File(dir, "$name.part")   // whole or not at all
            context.assets.open("$ASSETS/$name").use { from -> part.outputStream().use { from.copyTo(it, 1 shl 16) } }
            to.delete()
            if (!part.renameTo(to)) throw java.io.IOException("cannot write $to")
        }
        marker.writeText(installed)
    }
}
