package com.fpvdroid.app

import android.app.Activity
import android.app.AlertDialog
import android.content.ActivityNotFoundException
import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.Handler
import android.view.Gravity
import android.widget.ImageButton
import android.widget.LinearLayout
import android.widget.TextView
import android.widget.Toast
import java.io.IOException
import java.net.HttpURLConnection
import java.net.URL

/** A release of the app: its [version] ("1.3.0"), and that as a versionCode counts it (10300, as build.gradle.kts does). */
data class Release(val version: String, val code: Int) {
    companion object {
        private val PAGE = Regex(""".*/releases/tag/v((\d+)\.(\d\d?)\.(\d\d?))""")

        /** The one whose page on GitHub is [url]; null: that is no release's, or its tag is no version (vX.Y.Z). */
        fun at(url: String): Release? {
            val (version, major, minor, patch) = PAGE.matchEntire(url)?.destructured ?: return null
            return Release(version, major.toInt() * 10000 + minor.toInt() * 100 + patch.toInt())
        }
    }
}

/**
 * Where GitHub's link to the project's latest release leads: the page of the last one published, never a draft or a
 * pre-release (so not the rolling main build). Slow, and it throws without a network: not on the UI thread.
 */
fun interface LatestRelease {
    fun page(): String

    companion object {
        /** The project's releases, as a user would type it. */
        const val RELEASES = "github.com/Auburn/fpvDROID/releases"
        private const val LINK = "https://$RELEASES/latest"
        /** The latest one's APK (the readme's link). */
        const val APK = "$LINK/download/fpvdroid.apk"
        private const val TIMEOUT_MS = 10_000

        /** A test's, which must not go out to the network. */
        @Volatile var standIn: LatestRelease? = null

        /** null: this build is not signed with the release key, so Android would install no release over it. */
        fun get(): LatestRelease? = standIn ?: if (BuildConfig.RELEASE_KEY) LatestRelease(::follow) else null

        private fun follow(): String {
            val http = URL(LINK).openConnection() as HttpURLConnection
            try {
                http.requestMethod = "HEAD"   // the address says it all: the page itself is not fetched
                http.connectTimeout = TIMEOUT_MS
                http.readTimeout = TIMEOUT_MS
                http.setRequestProperty("User-Agent", "fpvDROID")   // Android's own names the phone
                val code = http.responseCode   // asks, and follows the link: http.url is where it led from here on
                if (code != HttpURLConnection.HTTP_OK) throw IOException("HTTP $code")
                return http.url.toString()
            } finally {
                http.disconnect()
            }
        }
    }
}

/**
 * The pop-up at the app's start that says a newer release is out: Update downloads it in the browser, Skip this version
 * says no more of that one ([Settings.updateSkipped]), and its cross (or Back) closes it until the next start.
 */
internal class UpdatePopup(private val activity: Activity, private val settings: Settings, ui: Handler,
                           private val log: (String) -> Unit) {
    private val offUi = OffUi(ui)
    private var dialog: AlertDialog? = null

    /** Look for a newer release, and tell of it if [welcome] says that a pop-up is by the time the answer is here. */
    fun check(welcome: () -> Boolean) {
        val github = LatestRelease.get() ?: return
        offUi.run("update check", { Release.at(github.page()) }, { log("update: no answer ($it)"); null }) {
            it?.let { latest ->
                log("update: the latest release is ${latest.version}")
                if (latest.code > maxOf(BuildConfig.VERSION_CODE, settings.updateSkipped) && welcome()) show(latest)
            }
        }
    }

    private fun show(release: Release) {
        val title = activity.getString(R.string.update_title, release.version)
        val builder = AlertDialog.Builder(activity)
        dialog = builder.setMessage(activity.getString(R.string.update_detail, BuildConfig.VERSION_NAME))
            .setPositiveButton(R.string.update) { _, _ -> download() }
            .setNegativeButton(R.string.update_skip) { _, _ -> settings.updateSkipped = release.code }
            .create().apply {
                setTitle(title)   // (the window's, for a screen reader: what shows is the bar)
                setCustomTitle(titleBar(builder.context, title) { cancel() })
                setCanceledOnTouchOutside(false)   // it comes up as the menu is being used: a tap meant for that is no answer
                show()
            }
    }

    /** [title] as a dialog's own looks, with a cross at its end that does [close]. */
    private fun titleBar(ctx: Context, title: String, close: () -> Unit) = LinearLayout(ctx).apply {
        gravity = Gravity.CENTER_VERTICAL
        setPaddingRelative(dpi(24f), dpi(8f), dpi(12f), 0)
        addView(TextView(ctx).apply {
            setTextAppearance(android.R.style.TextAppearance_Material_DialogWindowTitle)
            text = title
        }, LinearLayout.LayoutParams(0, -2, 1f))
        addView(ImageButton(ctx, null, android.R.attr.borderlessButtonStyle).apply {
            setImageResource(R.drawable.ic_close)
            contentDescription = ctx.getString(R.string.close)
            setOnClickListener { close() }
        }, LinearLayout.LayoutParams(dpi(48f), dpi(48f)))
    }

    private fun download() = try {
        activity.startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(LatestRelease.APK)))
    } catch (_: ActivityNotFoundException) {
        Toast.makeText(activity, activity.getString(R.string.update_no_browser, LatestRelease.RELEASES), Toast.LENGTH_LONG).show()
    }

    /** The menu it is over has closed, or the activity is going: it goes too, and an answer still to come is dropped. */
    fun close() {
        offUi.close()
        dialog?.dismiss()
    }
}
