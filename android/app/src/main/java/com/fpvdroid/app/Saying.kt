package com.fpvdroid.app

import android.content.Context
import android.content.res.Configuration
import java.util.Locale

/**
 * Something the app says (strings.xml), not in a language yet: for what is both shown and written down. The screen shows
 * it in the phone's language ([text]); the log and the saved reports have it in English ([english]), for whoever gets
 * them with a bug report.
 */
fun interface Saying {
    /** In the language of [ctx]. */
    fun text(ctx: Context): String

    /** As values/strings.xml has it. */
    fun english(ctx: Context): String =
        text(ctx.createConfigurationContext(Configuration().apply { setLocale(Locale.ENGLISH) }))
}

/** The text [id] with [args] filled in, a [Saying] among them in the same language. */
fun saying(id: Int, vararg args: Any) = Saying { ctx ->
    if (args.isEmpty()) ctx.getString(id)
    else ctx.getString(id, *Array(args.size) { i -> args[i].let { if (it is Saying) it.text(ctx) else it } })
}

/** Something went wrong that the app has words for, the text [id]. Its message is for the log: in English. */
internal class Trouble(context: Context, id: Int) : IllegalStateException(saying(id).english(context)) {
    val says = saying(id)
}

/** What went wrong, to be shown: in the app's words where it has any, else in Android's own. */
internal fun Throwable.inWords(): Saying =
    if (this is Trouble) says else Saying { message ?: javaClass.simpleName }
