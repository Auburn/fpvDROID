package com.fpvdroid.app

import android.content.Intent
import android.view.View
import android.widget.LinearLayout
import android.widget.TextView
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import java.io.File

/**
 * The Signal tab's Developer options: an IQ capture (one zip: the samples packed, their .json, .seq and the logs) and the
 * logs alone, saved to Download/fpvDROID. Against the fake native side (the recording and its packing: kp_radio_tests).
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], qualifiers = AppHarness.PHONE, shadows = [RecordingUsbManager::class])
class DevOptionsScenariosTest : MenuScenarioSteps() {
    private fun row(title: Int) = control(title).parent as SettingRow
    private fun words(title: Int) = row(title).detailView.text.toString()

    private fun openDevOptions() {
        showTab(R.string.tab_signal)
        click(pill(R.string.dev_options))
        layOut()
    }

    /** The prefix (a path without endings) of the recording the radio is asked for, once it is: its zip is begun first,
     * off the UI thread. */
    private fun asked(): String {
        waitUntil("a recording asked for") { fake.recordingAsked != null }
        return fake.recordingAsked!!
    }

    /** Let time pass until the row titled [title] says what [cond] wants (work off the UI thread, then a poll). */
    private fun waitForWords(title: Int, what: String, cond: (String) -> Boolean) = waitUntil(what) {
        advance(50)
        cond(words(title))
    }

    @Test
    fun aButtonAtTheFootOfTheSignalTabShowsTheDeveloperOptions() {
        running()
        showTab(R.string.tab_signal)
        val button = pill(R.string.dev_options)
        val foot = button.parent as LinearLayout
        val page = foot.parent as LinearLayout
        assertTrue(button.isShown)
        // the build's version at the other end of the button's row, there without opening anything
        layOut()
        val version = foot.getChildAt(1) as TextView
        assertTrue(version.isShown && version.left >= button.right)
        assertEquals("fpvDROID ${BuildConfig.VERSION_NAME} · ${BuildConfig.GIT_COMMIT}", version.text.toString())
        assertEquals(1, version.lineCount)
        // under everything else the tab has (its settings and its figures), with only its own rows after it, hidden
        assertTrue(page.indexOfChild(foot) > page.indexOfChild(row(R.string.gain)))
        val after = (page.indexOfChild(foot) + 1 until page.childCount).map { page.getChildAt(it) }
        assertTrue(after.isNotEmpty() && after.all { it.visibility == View.GONE })
        assertTrue(after.contains(row(R.string.dev_capture)))
        click(button)
        assertTrue(row(R.string.dev_capture_length).isShown && row(R.string.dev_capture).isShown)
        assertTrue(row(R.string.dev_logs).isShown && row(R.string.dev_files).isShown)
        assertEquals(str(R.string.dev_options_hide), button.text.toString())
        // the size of a capture at the length and the sample rate set
        assertEquals("About 1.6 GB at 40 MS/s, both antennas, before packing", words(R.string.dev_capture_length))
        layOut()
        pick(control(R.string.dev_capture_length) as Segmented, 2, 3)
        assertEquals("About 3.2 GB at 40 MS/s, both antennas, before packing", words(R.string.dev_capture_length))
        click(pill(R.string.dev_options_hide))
        assertFalse(row(R.string.dev_capture).isShown)
        assertEquals(str(R.string.dev_options), button.text.toString())
    }

    /** On USB 2 a capture is of the 5 MS/s that link carries, whatever the sample rate set. */
    @Test
    fun aCaptureOnUsb2IsReckonedAtItsOwnRate() {
        fake.superspeed = false
        running()
        openDevOptions()
        assertEquals("About 200 MB at 5 MS/s, both antennas, before packing", words(R.string.dev_capture_length))
    }

    @Test
    fun aCaptureIsOneZipOfTheSamplesPackedWithTheirJsonSeqAndLogs() {
        File(app.getExternalFilesDir(null) ?: app.filesDir, "fpvdroid.log").writeText("12:00:00.000 I status: watch 5760.0 MHz\n")
        running()
        openDevOptions()
        pick(control(R.string.dev_capture_length) as Segmented, 0, 3)   // 2 s
        click(pill(R.string.dev_capture_button))
        val prefix = asked()
        val name = File(prefix).name
        assertEquals(2.0, fake.last("record")!!.args[0])
        assertTrue(name, name.matches(Regex("rec-\\d{8}-\\d{6}")))
        assertEquals(activity.dataDir().absolutePath, File(prefix).parent)
        advance(300)
        assertEquals(str(R.string.dev_capture_waiting), words(R.string.dev_capture))
        assertEquals(str(R.string.cancel), (control(R.string.dev_capture) as PillButton).text.toString())

        fake.recordingRuns(doneS = 1.5)
        advance(300)
        assertEquals("Capturing 1.5 of 2 s", words(R.string.dev_capture))
        assertEquals(str(R.string.dev_capture_running), (control(R.string.dev_capture) as PillButton).text.toString())
        assertFalse(control(R.string.dev_capture).isEnabled)
        click(pill(R.string.save))   // the logs meanwhile
        waitUntil("the logs saved") { folder.files.keys.any { it.startsWith("fpvdroid-log-") } }
        // all of it taken, what the phone could not store as fast as it came still being written out
        fake.recordingWritesOut(0.6)
        advance(300)
        assertEquals("Writing to the phone, 60%", words(R.string.dev_capture))
        assertFalse(control(R.string.dev_capture).isEnabled)

        fake.recordingEnds("whole")
        waitForWords(R.string.dev_capture, "the capture saved") { it.startsWith("Saved") }
        // one file: the zip
        assertEquals(setOf("$name.zip"), folder.files.keys.filter { it.startsWith(name) }.toSet())
        val zip = folder.files.getValue("$name.zip")
        assertEquals("application/zip", zip.mime)
        assertEquals("Saved $name.zip · ${sizeWords(app.resources, zip.bytes.size.toLong())}", words(R.string.dev_capture))
        // the samples as the radio packed them, its .seq and its .json as they are
        val entries = unzip(zip.bytes)
        assertEquals(listOf("$name.pk48", "$name.json", "$name.seq", "$name-log.txt"), entries.keys.toList())
        assertArrayEquals(ByteArray(1000) { it.toByte() }, entries.getValue("$name.pk48"))
        assertArrayEquals(ByteArray(1000) { it.toByte() }, entries.getValue("$name.seq"))
        val json = org.json.JSONObject(entries.getValue("$name.json").decodeToString())
        assertEquals("pk48", json.getString("format"))
        assertEquals("$name.pk48", json.getString("pk48"))
        assertEquals(250L, json.getLong("samples"))
        assertEquals(4096, json.getInt("bank_samples"))
        assertEquals("ab", json.getString("path"))
        assertEquals(4, json.getInt("dma"))
        assertEquals("$name.seq", json.getString("seq"))
        assertEquals(40000000L, json.getLong("sample_rate"))
        assertEquals(5770000000L, json.getLong("centre_hz"))
        assertEquals(-1000000L, json.getLong("shift_hz"))
        assertEquals(0L, json.getLong("left_out"))
        assertFalse(json.has("cut_short"))
        // the logs, as Save logs writes them
        val log = entries.getValue("$name-log.txt").decodeToString()
        // which build: its version and commit
        assertTrue(log, log.startsWith("fpvDROID ${BuildConfig.VERSION_NAME} ${BuildConfig.GIT_COMMIT} ") && log.contains("==== fpvdroid.log ====\n12:00:00.000 I status: watch"))
        // the radio's own files gone once it is saved
        assertTrue(activity.dataDir().listFiles()!!.none { it.name.startsWith(name) })
        assertTrue(control(R.string.dev_capture).isEnabled)
        assertEquals(str(R.string.dev_capture_button), (control(R.string.dev_capture) as PillButton).text.toString())
    }

    /** A zip's entries, in order: name to bytes. */
    private fun unzip(bytes: ByteArray): Map<String, ByteArray> {
        val out = LinkedHashMap<String, ByteArray>()
        java.util.zip.ZipInputStream(bytes.inputStream()).use { z ->
            while (true) {
                val e = z.nextEntry ?: break
                out[e.name] = z.readBytes()
            }
        }
        return out
    }

    @Test
    fun aCaptureCutShortByTheAdapterGoingIsSavedAndOneThatCannotBeginSaysSo() {
        val adapter = running()
        openDevOptions()
        click(pill(R.string.dev_capture_button))
        val name = File(asked()).name
        fake.recordingRuns(doneS = 0.5)
        advance(300)
        // cut short with some of it still in memory: written out, not still being captured
        fake.recordingWritesOut(0.3, cutShort = true)
        advance(300)
        assertEquals("Writing to the phone, 30%", words(R.string.dev_capture))
        unplug(adapter)   // the radio closes: what was written stays, its .json saying it was cut short
        settle()
        assertEquals(UsbLink.State.NO_ADAPTER, link.state)
        waitForWords(R.string.dev_capture, "the capture saved") { it.startsWith("Cut short") }
        val zip = folder.files.getValue("$name.zip")
        assertEquals("Cut short when the adapter closed. Saved what came: $name.zip · ${sizeWords(app.resources, zip.bytes.size.toLong())}",
            words(R.string.dev_capture))
        // the radio's .json says it was cut short
        val entries = unzip(zip.bytes)
        assertEquals(listOf("$name.pk48", "$name.json", "$name.seq", "$name-log.txt"), entries.keys.toList())
        val json = org.json.JSONObject(entries.getValue("$name.json").decodeToString())
        assertEquals("pk48", json.getString("format"))
        assertTrue(json.getBoolean("cut_short"))
        assertEquals(40000000L, json.getLong("sample_rate"))
        assertEquals(5770000000L, json.getLong("centre_hz"))
        assertEquals(250L, json.getLong("samples"))
        assertEquals(4096, json.getInt("bank_samples"))
        assertTrue(activity.dataDir().listFiles()!!.none { it.name.startsWith(name) })

        // asked for with no adapter: it waits for the next watch, whose file cannot be opened
        click(pill(R.string.dev_capture_button))
        val second = File(asked()).name
        fake.recordingFails()
        advance(300)
        assertEquals(str(R.string.dev_capture_not_written), words(R.string.dev_capture))
        assertTrue(control(R.string.dev_capture).isEnabled)
        waitUntil("its zip gone") { folder.open.isEmpty() }
        assertFalse(folder.files.containsKey("$second.zip"))
    }

    @Test
    fun aCaptureWaitingCanBeTakenBack() {
        running()
        openDevOptions()
        click(pill(R.string.dev_capture_button))
        asked()
        advance(300)
        assertEquals(1, folder.open.size)   // its zip, begun
        click(pill(R.string.cancel))
        assertEquals(FakeEngine.Call("record", listOf(0.0, "")), fake.last("record"))
        advance(300)
        assertEquals(str(R.string.dev_capture_detail), words(R.string.dev_capture))
        waitUntil("its zip gone") { folder.open.isEmpty() }
        assertTrue(folder.files.isEmpty())
        // and a new one can be asked for at once
        click(pill(R.string.dev_capture_button))
        asked()
        assertTrue((fake.last("record")!!.args[0] as Double) > 0)
    }

    /** Cancel pressed before the zip it goes into is there: the radio is never asked. */
    @Test
    fun aCaptureTakenBackBeforeItsZipIsBegunIsNeverAskedFor() {
        running()
        openDevOptions()
        val begun = java.util.concurrent.CountDownLatch(1)
        folder.slowToCreate = begun
        click(pill(R.string.dev_capture_button))
        click(pill(R.string.cancel))
        assertEquals(str(R.string.dev_capture_detail), words(R.string.dev_capture))   // at once
        begun.countDown()
        waitUntil("the zip begun, and gone") { folder.created == 1 && folder.open.isEmpty() }
        advance(300)
        assertEquals(0, askedFor())
        assertTrue(folder.files.isEmpty())
    }

    @Test
    fun aCaptureWhoseZipCannotBeBegunSaysWhy() {
        running()
        openDevOptions()
        folder.full = true
        click(pill(R.string.dev_capture_button))
        waitForWords(R.string.dev_capture, "it cannot be saved") { it.startsWith("Not saved") }
        assertEquals("Not saved: the folder is full", words(R.string.dev_capture))
        assertEquals(0, askedFor())
        assertTrue(control(R.string.dev_capture).isEnabled)
    }

    /** The app closed for good during a capture: nothing of its zip is left on the phone, nor, from the next capture on,
     * what the radio wrote beside it, which it ends only as it closes, after the app. */
    @Test
    fun aCaptureUnderWayWhenTheAppClosesLeavesNothing() {
        running()
        openDevOptions()
        click(pill(R.string.dev_capture_button))
        val name = File(asked()).name
        fake.recordingRuns(doneS = 1.0)
        advance(300)
        val dir = activity.dataDir()
        // not a capture's of now: the "record" debug extra's, and one that 1.2.2 kept
        val kept = listOf("rec-134602.json", "rec-20261224-120000.pk48", "rec-20261224-120000.json").map { File(dir, it) }
        kept.forEach { it.writeText("x") }
        controller.pause().stop().destroy()
        waitUntil("its zip gone") { folder.open.isEmpty() }
        assertTrue(folder.files.isEmpty())
        settle()

        running()
        openDevOptions()
        click(pill(R.string.dev_capture_button))
        asked()
        assertTrue(dir.listFiles()!!.none { it.name.startsWith(name) })
        assertTrue(kept.all { it.delete() })
    }

    /** The app closed for good while a capture's zip was still being begun: it goes once it has been. */
    @Test
    fun aCaptureWhoseZipIsBeingBegunWhenTheAppClosesLeavesNothing() {
        running()
        openDevOptions()
        val begun = java.util.concurrent.CountDownLatch(1)
        folder.slowToCreate = begun
        control(R.string.dev_capture).performClick()
        controller.pause().stop().destroy()
        begun.countDown()
        waitUntil("the zip begun, and gone") { folder.created == 1 && folder.open.isEmpty() }
        assertEquals(0, askedFor())
        assertTrue(folder.files.isEmpty())
    }

    @Test
    fun oneTheRadioHadBegunWhenTakenBackRunsToItsEndAndIsSaved() {
        running()
        openDevOptions()
        click(pill(R.string.dev_capture_button))
        val name = File(asked()).name
        fake.recordingRuns(doneS = 0.2)   // taken up before the next poll could say so
        click(pill(R.string.cancel))
        advance(300)
        assertEquals("Capturing 0.2 of 5 s", words(R.string.dev_capture))
        assertFalse(control(R.string.dev_capture).isEnabled)
        fake.recordingEnds()
        waitForWords(R.string.dev_capture, "the capture saved") { it.startsWith("Saved") }
        assertTrue(folder.files.containsKey("$name.zip"))
        assertTrue(activity.dataDir().listFiles()!!.none { it.name.startsWith(name) })
    }

    @Test
    fun aFailedSaveSaysWhyLeavesNothingAndTheNextCaptureCanBeMade() {
        running()
        openDevOptions()
        click(pill(R.string.dev_capture_button))
        val name = File(asked()).name
        folder.failOn = "$name.zip"
        fake.recordingRuns(doneS = 5.0)
        fake.recordingEnds()
        waitForWords(R.string.dev_capture, "the save failed") { it.startsWith("Not saved") }
        assertEquals("Not saved: no room for $name.zip", words(R.string.dev_capture))
        assertTrue(control(R.string.dev_capture).isEnabled)
        // neither a zip nor what the radio wrote beside it
        assertTrue(folder.open.isEmpty() && folder.files.isEmpty())
        assertTrue(activity.dataDir().listFiles()!!.none { it.name.startsWith(name) })

        // the next one, under its own name though made in the same second
        folder.failOn = null
        click(pill(R.string.dev_capture_button))
        val second = File(asked()).name
        assertTrue(second != name)
        fake.recordingRuns(doneS = 5.0)
        fake.recordingEnds()
        waitForWords(R.string.dev_capture, "the second capture saved") { it.startsWith("Saved") }
        assertTrue(folder.files.containsKey("$second.zip"))
    }

    /** The recordings asked for so far. */
    private fun askedFor() = fake.calls.count { it.name == "record" && it.args[0] as Double > 0 }

    /** The [nth] recording is asked for by now (its zip is begun first, off the UI thread), and no more. */
    private fun assertAsked(nth: Int) {
        waitUntil("recording $nth asked for") { askedFor() >= nth }
        assertEquals(nth, askedFor())
    }

    /** Repeat captures on, and the first of them asked for. */
    private fun repeatCaptures() {
        openDevOptions()
        click(control(R.string.dev_capture_again))
        click(pill(R.string.dev_capture_button))
        assertAsked(1)
    }

    /** The recording asked for is taken whole: the name of it, once it is saved. */
    private fun captured(): String {
        val name = File(asked()).name
        fake.recordingRuns(doneS = 5.0)
        fake.recordingEnds()
        waitForWords(R.string.dev_capture, "the capture saved") { it.contains("Saved $name.zip") }
        return name
    }

    private fun captureButton() = control(R.string.dev_capture) as PillButton

    @Test
    fun repeatedCapturesEachBeginTwoSecondsAfterTheLastIsSavedUntilStopped() {
        running()
        openDevOptions()
        assertEquals("One after another until stopped. Each starts 2 s after the last one is saved", words(R.string.dev_capture_again))
        pick(control(R.string.dev_capture_length) as Segmented, 0, 3)   // 2 s
        click(control(R.string.dev_capture_again))
        click(pill(R.string.dev_capture_button))
        val first = File(asked()).name
        advance(300)
        assertEquals("Capture 1 · " + str(R.string.dev_capture_waiting), words(R.string.dev_capture))
        assertEquals(str(R.string.cancel), captureButton().text.toString())
        // what the series goes by is settled
        assertFalse(control(R.string.dev_capture_length).isEnabled || control(R.string.dev_capture_again).isEnabled)

        // recorded, but its zip slow to store: nothing more is asked for however long that takes
        val stored = java.util.concurrent.CountDownLatch(1)
        folder.slow = stored
        fake.recordingRuns(doneS = 2.0)
        fake.recordingEnds()
        waitForWords(R.string.dev_capture, "the capture being saved") { it.startsWith("Capture 1 · Saving to ") }
        advance(6000)
        assertEquals(1, askedFor())
        assertTrue(words(R.string.dev_capture), words(R.string.dev_capture).startsWith("Capture 1 · Saving to "))
        assertEquals(str(R.string.dev_capture_stop), captureButton().text.toString())
        assertTrue(captureButton().isEnabled)
        folder.slow = null
        stored.countDown()
        waitForWords(R.string.dev_capture, "the capture saved") { it.startsWith("Capture 1 · Saved") }
        val size = sizeWords(app.resources, folder.files.getValue("$first.zip").bytes.size.toLong())
        assertEquals("Capture 1 · Saved $first.zip · $size. The next one starts in 2 s", words(R.string.dev_capture))
        assertEquals(str(R.string.dev_capture_stop), captureButton().text.toString())

        // saved: 2 s more (and a refresh), and the next, as long as the first
        advance(1500)
        assertEquals(1, askedFor())
        advance(800)
        assertAsked(2)
        assertEquals(2.0, fake.last("record")!!.args[0])
        val second = File(asked()).name
        assertTrue(second != first)
        fake.recordingRuns(doneS = 0.5)
        advance(300)
        assertEquals("Capture 2 · Capturing 0.5 of 2 s", words(R.string.dev_capture))

        // stopped: the one under way runs to its end and is saved, and none follows it
        click(captureButton())
        assertEquals(str(R.string.dev_capture_running), captureButton().text.toString())
        assertFalse(captureButton().isEnabled)
        assertTrue(control(R.string.dev_capture_length).isEnabled && control(R.string.dev_capture_again).isEnabled)
        fake.recordingEnds()
        waitForWords(R.string.dev_capture, "the second capture saved") { it.startsWith("Capture 2 · Saved") }
        assertEquals("Capture 2 · Saved $second.zip · " +
            sizeWords(app.resources, folder.files.getValue("$second.zip").bytes.size.toLong()), words(R.string.dev_capture))
        assertEquals(str(R.string.dev_capture_button), captureButton().text.toString())
        advance(6000)
        assertEquals(2, askedFor())
        assertEquals(setOf("$first.zip", "$second.zip"), folder.files.keys.toSet())
    }

    @Test
    fun repeatedCapturesCanBeStoppedBetweenTwoAndWhileOneWaits() {
        running()
        repeatCaptures()
        captured()
        click(captureButton())
        assertEquals(str(R.string.dev_capture_button), captureButton().text.toString())
        assertFalse(words(R.string.dev_capture), words(R.string.dev_capture).contains("next one"))
        advance(6000)
        assertEquals(1, askedFor())

        // begun again, from 1; the second waits for samples and is taken back
        click(captureButton())
        captured()
        advance(2500)
        assertAsked(3)
        assertEquals("Capture 2 · " + str(R.string.dev_capture_waiting), words(R.string.dev_capture))
        click(captureButton())
        assertEquals(call("record", 0.0, ""), fake.last("record"))
        advance(6000)
        assertEquals(3, askedFor())
        assertEquals(str(R.string.dev_capture_detail), words(R.string.dev_capture))

        // off: one capture, on its own
        click(control(R.string.dev_capture_again))
        click(captureButton())
        captured()
        assertTrue(words(R.string.dev_capture), words(R.string.dev_capture).startsWith("Saved"))
        advance(6000)
        assertEquals(4, askedFor())
    }

    @Test
    fun repeatedCapturesGoOnAfterTheAdapterComesBackAndEndWhenOneIsNotSaved() {
        val adapter = running()
        repeatCaptures()
        fake.recordingRuns(doneS = 0.5)
        unplug(adapter)
        settle()
        waitForWords(R.string.dev_capture, "the capture saved") { it.startsWith("Capture 1 · Cut short") }
        advance(2500)
        assertAsked(2)   // it waits for the adapter
        assertEquals("Capture 2 · " + str(R.string.dev_capture_waiting), words(R.string.dev_capture))

        val name = File(asked()).name
        folder.failOn = "$name.zip"
        fake.recordingRuns(doneS = 5.0)
        fake.recordingEnds()
        waitForWords(R.string.dev_capture, "the save failed") { it.contains("Not saved") }
        assertEquals("Capture 2 · Not saved: no room for $name.zip", words(R.string.dev_capture))
        assertEquals(str(R.string.dev_capture_button), captureButton().text.toString())
        advance(6000)
        assertEquals(2, askedFor())
    }

    @Test
    fun aCaptureWithBanksLeftOutSaysHowMuchOfItWas() {
        running()
        openDevOptions()
        click(pill(R.string.dev_capture_button))
        val name = File(asked()).name
        fake.recordingRuns(doneS = 5.0)
        fake.recordingEnds(samples = 4096L * 87 + 100, leftOut = 12)   // 88 banks in it, 12 of 100 left out
        waitForWords(R.string.dev_capture, "the capture saved") { it.startsWith("Saved") }
        val zip = folder.files.getValue("$name.zip")
        assertEquals("Saved $name.zip · ${sizeWords(app.resources, zip.bytes.size.toLong())}. " +
            "12% of it left out: the phone stored it too slowly", words(R.string.dev_capture))
        // one bank of thousands: 1 %, not 0
        assertEquals(1, DevTools.leftOutPercent(org.json.JSONObject("{\"samples\":40960000,\"bank_samples\":4096,\"left_out\":1}")))
        assertEquals(0, DevTools.leftOutPercent(org.json.JSONObject("{\"samples\":40960000,\"bank_samples\":4096}")))
    }

    @Test
    fun savingTheLogsWritesOneTextFileWithTheAppsLogInIt() {
        File(app.getExternalFilesDir(null) ?: app.filesDir, "fpvdroid.log").writeText("12:00:00.000 I status: watch 5760.0 MHz\n")
        running()
        openDevOptions()
        click(pill(R.string.save))
        waitUntil("the logs saved") { folder.files.keys.any { it.startsWith("fpvdroid-log-") } }
        val (name, saved) = folder.files.entries.single { it.key.startsWith("fpvdroid-log-") }.toPair()
        assertTrue(name, name.matches(Regex("fpvdroid-log-\\d{8}-\\d{6}\\.txt")))
        assertEquals("text/plain", saved.mime)
        val text = saved.bytes.decodeToString()
        assertTrue(text, text.startsWith("fpvDROID "))
        assertTrue(text, text.contains("\nsettings: ") && text.contains("=5760"))   // the channel saved
        assertTrue(text, text.contains("==== fpvdroid.log ====\n12:00:00.000 I status: watch 5760.0 MHz\n"))
        assertTrue(text, text.contains("==== logcat ===="))
        waitForWords(R.string.dev_logs, "the logs said saved") { it.startsWith("Saved") }
        assertEquals("Saved $name in Download/fpvDROID", words(R.string.dev_logs))
    }

    @Test
    fun openShowsTheirFolderOnceThereIsOne() {
        running()
        openDevOptions()
        click(control(R.string.dev_files))
        waitUntil("the folder shown") { shadowOf(activity).peekNextStartedActivity() != null }
        var opened = shadowOf(activity).nextStartedActivity
        assertEquals(Intent.ACTION_VIEW, opened.action)
        assertEquals("content://com.android.externalstorage.documents/document/primary%3ADownload", opened.data.toString())
        folder.files["x.txt"] = FakeDevFolder.Saved("text/plain", ByteArray(1))
        click(control(R.string.dev_files))
        waitUntil("the folder shown") { shadowOf(activity).peekNextStartedActivity() != null }
        opened = shadowOf(activity).nextStartedActivity
        assertEquals("content://com.android.externalstorage.documents/document/primary%3ADownload%2FfpvDROID",
            opened.data.toString())
    }
}
