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
        return dir
    }

    private fun unpack(context: Context, dir: File) {
        val names = context.assets.list(ASSETS).orEmpty()
        if (names.isEmpty()) return
        val installed = context.packageManager.getPackageInfo(context.packageName, 0).lastUpdateTime.toString()
        val marker = File(dir, MARKER)
        if (marker.isFile && marker.readText() == installed && names.all { File(dir, it).isFile }) return
        marker.delete()
        for (name in names) {
            val part = File(dir, "$name.part")   // whole or not at all
            context.assets.open("$ASSETS/$name").use { from -> part.outputStream().use { from.copyTo(it, 1 shl 16) } }
            val to = File(dir, name)
            to.delete()
            if (!part.renameTo(to)) throw java.io.IOException("cannot write $to")
        }
        marker.writeText(installed)
    }
}
