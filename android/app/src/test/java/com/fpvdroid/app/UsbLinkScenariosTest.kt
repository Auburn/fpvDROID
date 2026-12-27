package com.fpvdroid.app

import android.os.SystemClock
import com.fpvdroid.app.UsbLink.State
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import java.time.Duration

/**
 * The adapter's life (UsbLink) inside the running app: the activity polls the fake's status every 250 ms and
 * UsbLink acts on it. Time is the main looper's clock; the worker thread is waited for by [settle].
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], qualifiers = AppHarness.PHONE, shadows = [RecordingUsbManager::class])
class UsbLinkScenariosTest : AppHarness() {
    private val f2 = 5760e6

    /** F2 saved, adapter plugged in with permission, radio up and watching. */
    private fun running(): android.hardware.usb.UsbDevice {
        saveChannel(5760, 'F')
        val d = adapter()
        plug(d, broadcast = false)
        launch()
        assertEquals(State.RUNNING, link.state)
        assertEquals(FakeEngine.Call("watch", listOf(f2, true)), fake.last("watch"))
        return d
    }

    /** The same with the menu closed, as in flight. */
    private fun flying(): android.hardware.usb.UsbDevice {
        val d = running()
        click(preview())
        advance(500)
        assertFalse(menu.isOpen)
        return d
    }

    private fun logged() = fake.calls("log").map { it.args[0] as String }

    // ------------------------------------------------------------------------------------------ 4. open fails
    @Test
    fun openFailureWaitsRetriesAfter2_5Then5SecondsAndTunesOnceItWorks() {
        saveChannel(5760, 'F')
        fake.openResults += listOf("boom", "boom")
        plug(adapter(), broadcast = false)
        launch()
        val failedAt = SystemClock.elapsedRealtime()

        assertEquals(State.WAITING, link.state)
        assertEquals("The radio didn't start.", link.message)
        assertEquals("boom", link.cause)
        advance(300)
        assertEquals("Trying again", headline)
        // plain words along the top; the radio's own words for it on the Signal tab, under them
        assertEquals("The radio didn't start.", detail)
        assertEquals("Try now", action)
        assertTrue(views(menu).any { it is android.widget.TextView && it.text.toString() == "The radio didn't start.\nboom" })
        assertEquals(1, fake.count("open"))
        assertEquals(1, fake.count("close"))
        assertEquals(listOf("open", "close"), fake.radioCalls().map { it.name }.filter { it == "open" || it == "close" })
        assertEquals(0, fake.count("watch"))

        advanceUntil("the first retry", 6000) { fake.count("open") == 2 }
        val first = SystemClock.elapsedRealtime() - failedAt
        val secondFailedAt = SystemClock.elapsedRealtime()
        assertTrue("first retry after $first ms, expected about 2500", first in 2450..2600)
        assertEquals(State.WAITING, link.state)
        assertEquals(2, fake.count("close"))

        advanceUntil("the second retry", 10000) { fake.count("open") == 3 }
        val second = SystemClock.elapsedRealtime() - secondFailedAt
        assertTrue("second retry after $second ms, expected about 5000", second in 4950..5100)
        assertEquals(State.RUNNING, link.state)
        assertEquals(listOf(FakeEngine.Call("watch", listOf(f2, true))), fake.calls("watch"))
    }

    @Test
    fun unplugWhileWaitingCancelsTheRetry() {
        val d = adapter()
        fake.openResults += "boom"
        plug(d, broadcast = false)
        launch()
        assertEquals(State.WAITING, link.state)
        unplug(d)
        settle()
        assertEquals(State.NO_ADAPTER, link.state)
        advance(10000)
        assertEquals(1, fake.count("open"))
        assertEquals(State.NO_ADAPTER, link.state)
    }

    // ------------------------------------------------------------------------------------------ 5. the radio dies
    /** It [says] that in plain words on the status line, with [cause] (when given) kept for the Signal tab. */
    private fun assertReopensAndTunesAgain(maxDetectMs: Long, says: String = "The radio stopped.", cause: String? = null) {
        val detect = advanceUntil("the app to close the dead radio", maxDetectMs) { fake.count("close") == 1 }
        assertEquals(State.WAITING, link.state)
        assertEquals(says, link.message)
        if (cause != null) assertEquals(cause, link.cause)
        fake.freezeBanks = false
        advanceUntil("the reopen", 3000) { fake.count("open") == 2 }
        assertEquals(State.RUNNING, link.state)
        assertEquals("", link.cause)
        assertEquals(List(2) { FakeEngine.Call("watch", listOf(f2, true)) }, fake.calls("watch"))
        lastDetect = detect
    }
    private var lastDetect = 0L

    @Test
    fun deadRadioIsClosedReopenedAndTunedAgain() {
        running()
        fake.dead = true
        assertReopensAndTunesAgain(maxDetectMs = 500)
    }

    @Test
    fun wedgedRadioIsReopenedAtOnceQuietlyAndTunedAgain() {
        running()
        click(preview())
        advance(500)
        assertFalse(menu.isOpen)
        fake.wedged = true
        val at = SystemClock.elapsedRealtime()
        // no wait as after a failure: closed and opened again within a status poll or two
        advanceUntil("the reopen", 1000) { fake.count("open") == 2 }
        assertTrue("reopened after ${SystemClock.elapsedRealtime() - at} ms", SystemClock.elapsedRealtime() - at <= 600)
        assertEquals(listOf("open", "close", "open"),
            fake.radioCalls().map { it.name }.filter { it == "open" || it == "close" })
        // the picture is held through it, asked for before the radio is closed
        val calls = fake.radioCalls().map { it.name }
        assertEquals(FakeEngine.Call("holdPicture", listOf(UsbLink.HOLD_PICTURE_MS)), fake.last("holdPicture"))
        assertTrue(calls.toString(), calls.indexOf("holdPicture") < calls.indexOf("close"))
        assertEquals(State.RUNNING, link.state)
        assertEquals(List(2) { FakeEngine.Call("watch", listOf(f2, true)) }, fake.calls("watch"))
        // a gap that fixes itself: the menu stayed closed
        assertFalse(menu.isOpen)
    }

    /** The radio wedges with the next open held: one status poll later the worker sits inside that open. */
    private fun wedgeIntoHeldOpen() = faultIntoHeldOpen { fake.wedged = true }

    /** The same for any [fault] that is cured by opening the adapter again at once. */
    private fun faultIntoHeldOpen(fault: () -> Unit) {
        fake.hold()
        fault()
        looper.idleFor(Duration.ofMillis(300))   // a status poll (no settle: the worker is about to be held)
        waitUntil("the worker inside the reopen") { fake.insideOpen == 1 }
    }

    private fun releaseUntilRunning() {
        fake.release()
        waitUntil("running again") { link.state == State.RUNNING }
        settle()
    }

    @Test
    fun wedgeWhileOpeningSaysSoAndKeepsHappeningSaysWhatToTry() {
        running()
        wedgeIntoHeldOpen()
        assertEquals(State.REOPENING, link.state)
        assertEquals("The adapter's USB link froze.", link.message)
        releaseUntilRunning()
        assertEquals("", link.message)
        // once more a few seconds later (not held), and then a third time within two minutes: the note says what to try
        advance(5000)
        fake.wedged = true
        advanceUntil("the second reopen", 1000) { fake.count("open") == 3 }
        assertEquals(State.RUNNING, link.state)
        advance(5000)
        wedgeIntoHeldOpen()
        assertEquals(4, fake.count("open"))
        assertEquals(State.REOPENING, link.state)
        assertTrue(link.message, link.message.startsWith("The USB link froze 3 times in 2 minutes"))
        releaseUntilRunning()
        assertEquals("", link.message)
        // none of it was handled as a failure (no waits, no slower retries)
        assertEquals(0, fake.calls("log").count { (it.args[0] as String).contains("(failure ") })
    }

    @Test
    fun lostAdapterStillPluggedInIsReopenedAtOnceQuietlyAndTunedAgain() {
        flying()
        fake.rxState = "lost"
        fake.rxError = "adapter lost: framing: bank 5834 part 4"
        val at = SystemClock.elapsedRealtime()
        // as after a wedge: no wait, the picture kept (asked for before the radio is closed), the menu left closed
        advanceUntil("the reopen", 1000) { fake.count("open") == 2 }
        assertTrue("reopened after ${SystemClock.elapsedRealtime() - at} ms", SystemClock.elapsedRealtime() - at <= 600)
        assertEquals(listOf("open", "holdPicture", "close", "open"),
            fake.radioCalls().map { it.name }.filter { it == "open" || it == "close" || it == "holdPicture" })
        assertEquals(FakeEngine.Call("holdPicture", listOf(UsbLink.HOLD_PICTURE_MS)), fake.last("holdPicture"))
        assertEquals(State.RUNNING, link.state)
        assertEquals(List(2) { FakeEngine.Call("watch", listOf(f2, true)) }, fake.calls("watch"))
        assertFalse(menu.isOpen)
        assertEquals("not handled as a failure", 0, logged().count { it.contains("(failure ") })
        assertTrue(logged().toString(), logged().any {
            it.contains("stopped answering while still plugged in (1 in 2 min): opening the adapter again at once; " +
                "adapter lost: framing")
        })

        // while such a reopen is under way the status line says why, over the picture
        advance(5000)
        faultIntoHeldOpen { fake.rxState = "lost" }
        assertEquals(State.REOPENING, link.state)
        assertEquals("The adapter stopped answering.", link.message)
        assertEquals("The adapter stopped answering.", detail)
        assertFalse(menu.isOpen)
        releaseUntilRunning()
        assertEquals("", link.message)
    }

    @Test
    fun lostAdapterNoLongerListedIsAFailureAndTheRetryOpensItOnceItIsBack() {
        val d = flying()
        unplug(d, broadcast = false)   // off the bus as Android lists it; its detach broadcast has not come yet
        fake.rxState = "lost"
        fake.rxError = "bulk transfer: no device"
        advanceUntil("the app to close the lost radio", 500) { fake.count("close") == 1 }
        val closedAt = SystemClock.elapsedRealtime()
        assertEquals(State.WAITING, link.state)
        assertEquals("The adapter stopped answering.", link.message)
        assertEquals("bulk transfer: no device", link.cause)
        assertEquals("no picture is kept for an adapter that is gone", 0, fake.count("holdPicture"))
        assertTrue("the menu says why the picture went", menu.isOpen)
        // a plug that lost contact for a moment: back on the bus by the retry, which opens it and tunes again
        plug(adapter(), broadcast = false)
        advanceUntil("the retry", 3000) { fake.count("open") == 2 }
        val waited = SystemClock.elapsedRealtime() - closedAt
        assertTrue("retried after $waited ms, expected about 2500", waited in 2400..2600)
        assertEquals(State.RUNNING, link.state)
        assertEquals("", link.cause)
        assertEquals(List(2) { FakeEngine.Call("watch", listOf(f2, true)) }, fake.calls("watch"))
    }

    @Test
    fun lostAdapterThatStaysGoneEndsAsNoAdapter() {
        val d = flying()
        unplug(d, broadcast = false)
        fake.rxState = "lost"
        advanceUntil("the app to close the lost radio", 500) { fake.count("close") == 1 }
        assertEquals(State.WAITING, link.state)
        advance(3000)   // the retry finds nothing to open
        assertEquals(State.NO_ADAPTER, link.state)
        assertEquals(1, fake.count("open"))
        assertTrue(menu.isOpen)
    }

    /**
     * A reopen at once whose open fails is trouble after all: the menu comes up, the picture kept for it is let
     * go, and the retries take over. The menu, having opened by itself, steps aside again when the radio is back.
     */
    private fun assertFailedReopenBringsTheMenuUp(fault: () -> Unit) {
        flying()
        fake.openResults += "rtw_read: adapter not responding"
        fault()
        advanceUntil("the failed reopen", 1000) { link.state == State.WAITING }
        assertEquals("The radio didn't start.", link.message)
        assertEquals("rtw_read: adapter not responding", link.cause)
        assertTrue("the menu says why the picture is not coming back", menu.isOpen)
        assertEquals(listOf<Any?>(UsbLink.HOLD_PICTURE_MS, 0), fake.calls("holdPicture").map { it.args[0] })
        advanceUntil("the retry", 3000) { link.state == State.RUNNING }
        assertEquals(3, fake.count("open"))
        advance(500)
        assertFalse(menu.isOpen)
        assertEquals(List(2) { FakeEngine.Call("watch", listOf(f2, true)) }, fake.calls("watch"))
    }

    @Test
    fun wedgeReopenThatFailsBringsTheMenuUpAndLetsThePictureGo() = assertFailedReopenBringsTheMenuUp { fake.wedged = true }

    @Test
    fun lossReopenThatFailsBringsTheMenuUpAndLetsThePictureGo() = assertFailedReopenBringsTheMenuUp { fake.rxState = "lost" }

    @Test
    fun unplugWhileReopeningBringsTheMenuUpAndLetsThePictureGo() {
        val d = flying()
        wedgeIntoHeldOpen()
        assertEquals(State.REOPENING, link.state)
        assertFalse(menu.isOpen)
        unplug(d)
        assertEquals(State.NO_ADAPTER, link.state)
        assertTrue("the menu says the adapter is gone", menu.isOpen)
        assertEquals(listOf<Any?>(UsbLink.HOLD_PICTURE_MS, 0), fake.calls("holdPicture").map { it.args[0] })
        fake.release()   // the open in flight lands, and stands down
        waitUntil("the close queued behind it") { fake.count("close") == 2 }
        settle()
        advance(4000)
        assertEquals(State.NO_ADAPTER, link.state)
        assertEquals(1, fake.count("watch"))
    }

    @Test
    fun adapterThatKeepsDroppingOutIsNotReopenedAtOnceForEver() {
        flying()
        // within two minutes it is opened again at once a few times, quietly, each after a healthy spell
        repeat(UsbLink.LOSS_REOPENS) { i ->
            fake.rxState = "lost"
            advanceUntil("reopen ${i + 1}", 1000) { fake.count("open") == i + 2 && link.state == State.RUNNING }
            advance(UsbLink.HEALTHY_MS + 1000)
        }
        assertFalse(menu.isOpen)
        assertEquals(0, logged().count { it.contains("(failure ") })
        // the next time it is a failure: the menu, the advice for a bad plug, and the slow retry
        fake.rxState = "lost"
        advanceUntil("the app to close the radio", 500) { link.state == State.WAITING }
        val failedAt = SystemClock.elapsedRealtime()
        assertEquals("The adapter stopped answering. ${str(R.string.link_replug)}", link.message)
        assertTrue(menu.isOpen)
        assertEquals("no picture kept that time", UsbLink.LOSS_REOPENS, fake.count("holdPicture"))
        // its line in the log counts it as one of a radio that keeps failing, with no failure before it: the line
        // ahead of it says why
        val said = logged()
        val capAt = said.indexOfFirst {
            it.startsWith("link: the adapter stopped answering while still plugged in, after ${UsbLink.LOSS_REOPENS} " +
                "reopens at once in 2 min: now handled as a failure")
        }
        val failureAt = said.indexOfFirst { it.contains("(failure ") }
        assertTrue(said.toString(), capAt in 0 until failureAt)
        assertTrue(said[failureAt], said[failureAt].endsWith("(failure ${UsbLink.PERSISTENT_FAILURES})"))
        assertEquals(UsbLink.LOSS_REOPENS, said.count { it.contains("opening the adapter again at once") })
        advanceUntil("the retry", UsbLink.SLOW_RETRY_MS + 1000) { link.state == State.RUNNING }
        val waited = SystemClock.elapsedRealtime() - failedAt
        assertTrue("retried after $waited ms, expected about ${UsbLink.SLOW_RETRY_MS}", waited >= UsbLink.SLOW_RETRY_MS - 100)
        advance(500)
        assertFalse("the menu, which opened by itself, steps aside again", menu.isOpen)
        // two minutes on, a drop-out is once more a gap that fixes itself
        advance(UsbLink.WEDGE_WINDOW_MS, step = 250)
        val opens = fake.count("open")
        fake.rxState = "lost"
        advanceUntil("the reopen at once", 1000) { fake.count("open") == opens + 1 && link.state == State.RUNNING }
        assertEquals(UsbLink.LOSS_REOPENS + 1, fake.count("holdPicture"))
        assertFalse(menu.isOpen)
    }

    @Test
    fun receiverInErrorForAMomentIsLeftAlone() {
        // the receiver reads "error" for a fifth of a second before it tries a failed retune again by itself
        running()
        fake.rxState = "error"
        advance(600)
        fake.rxState = null
        advance(8000)
        assertEquals(State.RUNNING, link.state)
        assertEquals(0, fake.count("close"))
        assertEquals(1, fake.count("open"))
    }

    @Test
    fun receiverStuckInErrorWithNoSamplesIsEndedByTheStallRule() {
        running()
        advance(1000)
        fake.rxState = "error"
        fake.freezeBanks = true
        val detect = advanceUntil("the app to close the radio", 6000) { fake.count("close") == 1 }
        assertTrue("ended after $detect ms, expected just over 4000", detect in 4000..4600)
        fake.rxState = null
        fake.freezeBanks = false
        advanceUntil("the reopen", 3000) { fake.count("open") == 2 }
        assertEquals(State.RUNNING, link.state)
    }

    @Test
    fun receiverStillClosedAtTheFirstPollAfterOpenIsNotTornDown() {
        // between open() returning and the receiver's own thread first running, its state still reads "closed"
        saveChannel(5760, 'F')
        plug(adapter(), broadcast = false)
        fake.rxState = "closed"
        launch()
        assertEquals(State.RUNNING, link.state)
        advance(500)
        fake.rxState = null
        advance(8000)
        assertEquals(State.RUNNING, link.state)
        assertEquals(0, fake.count("close"))
        assertEquals(1, fake.count("open"))
    }

    @Test
    fun radioClosedUnderTheAppIsReopenedAtOnceNotAfterAStall() {
        running()
        fake.isOpen = false   // closed by someone else: the status says "open": false, and nothing more will come
        assertReopensAndTunesAgain(maxDetectMs = 500)
    }

    @Test
    fun radioThatOpensButNeverStreamsIsRetriedLessOftenAndSaysWhatToDo() {
        running()
        fake.freezeBanks = true
        // open -> no samples for 4 s -> close -> wait -> open ..., with no healthy spell in between
        advanceUntil("the fourth failure in a row", 60000) { fake.count("close") >= UsbLink.PERSISTENT_FAILURES }
        assertEquals(State.WAITING, link.state)
        assertEquals("The adapter stopped sending data. ${str(R.string.link_replug)}", link.message)
        val closes = fake.count("close")
        // and it still recovers by itself once the stream comes back
        fake.freezeBanks = false
        advanceUntil("the reopen", UsbLink.SLOW_RETRY_MS + 1000) { link.state == State.RUNNING }
        advance(UsbLink.HEALTHY_MS + 2000)
        assertEquals(State.RUNNING, link.state)
        assertEquals("no more closes once it streams", closes, fake.count("close"))
    }

    @Test
    fun stalledBankCounterIsClosedReopenedAndTunedAgainAfterFourSeconds() {
        running()
        advance(1000)
        fake.freezeBanks = true
        assertReopensAndTunesAgain(maxDetectMs = 6000, says = "The adapter stopped sending data.")
        assertTrue("stall declared after $lastDetect ms, expected just over 4000", lastDetect in 4000..4600)
    }

    @Test
    fun banksFrozenForThreeSecondsThenMovingAgainIsNotAStall() {
        running()
        fake.freezeBanks = true
        advance(3000)
        fake.freezeBanks = false
        advance(10000)
        assertEquals(State.RUNNING, link.state)
        assertEquals(0, fake.count("close"))
        assertEquals(1, fake.count("open"))
    }

    @Test
    fun pauseInPollingIsNotMistakenForAStall() {
        running()
        advance(1000)
        controller.pause().stop()
        settle()
        advance(10000)
        // the first second back the counter has not moved yet (as when nothing was polled meanwhile)
        fake.freezeBanks = true
        controller.restart().resume()
        settle()
        advance(1000)
        fake.freezeBanks = false
        advance(6000)
        assertEquals(State.RUNNING, link.state)
        assertEquals(0, fake.count("close"))
        assertEquals(1, fake.count("open"))
    }

    // ------------------------------------------------------------------------------------------ 6. USB 3 switch
    @Test
    fun usb3SwitchWaitsForTheAdapterToComeBackAndOpensIt() {
        saveChannel(5760, 'F')
        fake.switchResults += "requested"
        val d = adapter()
        plug(d, broadcast = false)
        launch()
        assertEquals(State.SWITCHING, link.state)
        advance(300)
        assertEquals("Switching to USB 3", headline)
        assertEquals(0, fake.count("open"))

        unplug(d)   // re-enumeration: off the bus ...
        settle()
        assertEquals(State.SWITCHING, link.state)
        advance(1500)
        assertEquals(State.SWITCHING, link.state)

        val back = adapter()   // ... and back as a new (SuperSpeed) device, which needs permission again
        plug(back, permission = false)
        assertEquals(State.PERMISSION, link.state)
        answerPermission(true)
        assertEquals(State.RUNNING, link.state)
        assertEquals(1, fake.count("open"))
        assertEquals(2, fake.count("usb3Switch"))
        assertEquals(FakeEngine.Call("watch", listOf(f2, true)), fake.last("watch"))
    }

    @Test
    fun usb3SwitchWhoseAdapterNeverComesBackFailsAfter14SecondsAndTheStatusTapRetries() {
        saveChannel(5760, 'F')
        fake.switchResults += "requested"
        val d = adapter()
        plug(d, broadcast = false)
        launch()
        unplug(d)
        settle()
        advance(13500)
        assertEquals(State.SWITCHING, link.state)
        advance(1000)
        assertEquals(State.FAILED, link.state)
        assertTrue(link.message, link.message.startsWith("No adapter after the switch to USB 3"))
        assertEquals("Adapter problem", headline)
        assertEquals("Try again", action)

        // it is there after all (no broadcast came): the tap on the status opens it, asked for USB 3 again
        plug(adapter(), broadcast = false)
        tapStatus()
        assertEquals(State.RUNNING, link.state)
        assertEquals(1, fake.count("open"))
        assertEquals(2, fake.count("usb3Switch"))
        assertEquals(FakeEngine.Call("watch", listOf(f2, true)), fake.last("watch"))
    }

    /** Plugged in at USB 2 with every switch to USB 3 losing the adapter, as on a Galaxy S24 FE (issue 218). */
    private fun aPhoneThatLosesTheAdapterInTheSwitch() {
        saveChannel(5760, 'F')
        fake.superspeed = false
        fake.switchResult = "requested"
    }

    /** The adapter in hand is gone for the switch, and does not come back. */
    private fun lostInTheSwitch(d: android.hardware.usb.UsbDevice) {
        assertEquals(State.SWITCHING, link.state)
        unplug(d)
        settle()
        advance(14500)
        assertEquals(State.FAILED, link.state)
    }

    @Test
    fun anAdapterLostInTheSwitchRunsOnUsb2AtTheNextPlugInAndIsAskedAgainAtTheOneAfter() {
        aPhoneThatLosesTheAdapterInTheSwitch()
        var d = adapter()
        plug(d, broadcast = false)
        launch()
        for (round in 1..3) {
            lostInTheSwitch(d)
            assertEquals(str(R.string.link_gone_after_switch_usb2_next), link.message)
            val asked = fake.count("usb3Switch")
            assertEquals("round $round", round, asked)
            d = adapter()
            plug(d)
            assertEquals("round $round: as it is", State.RUNNING, link.state)
            assertTrue(link.usb2)
            assertEquals("not asked", asked, fake.count("usb3Switch"))
            assertEquals(FakeEngine.Call("watch", listOf(f2, true)), fake.last("watch"))
            unplug(d)
            settle()
            assertEquals(State.NO_ADAPTER, link.state)
            d = adapter()
            plug(d)   // the fault may be gone: another cable, a system update
        }
    }

    @Test
    fun tryAgainWithTheAdapterLostInTheSwitchLeavesTheNextPlugInOnUsb2() {
        aPhoneThatLosesTheAdapterInTheSwitch()
        var d = adapter()
        plug(d, broadcast = false)
        launch()
        lostInTheSwitch(d)
        repeat(2) {   // there is nothing to try: it is still away
            link.retryNow()
            settle()
            assertEquals(State.NO_ADAPTER, link.state)
        }
        d = adapter()
        plug(d)
        assertEquals(State.RUNNING, link.state)
        assertTrue(link.usb2)
        assertEquals("asked once, before it was lost", 1, fake.count("usb3Switch"))
    }

    @Test
    fun aPhoneThatHasHadUsb3IsAskedForItAgainAfterALossInTheSwitch() {
        saveChannel(5760, 'F')
        var d = adapter()
        plug(d, broadcast = false)
        launch()
        assertEquals(State.RUNNING, link.state)
        assertFalse(link.usb2)
        unplug(d)
        settle()

        aPhoneThatLosesTheAdapterInTheSwitch()
        val asked = fake.count("usb3Switch")
        for ((times, says) in listOf(1 to R.string.link_gone_after_switch, 2 to R.string.link_gone_after_switch_usb2_next)) {
            d = adapter()
            plug(d)
            assertEquals(asked + times, fake.count("usb3Switch"))
            lostInTheSwitch(d)
            assertEquals(str(says), link.message)
        }
        plug(adapter())
        assertEquals(State.RUNNING, link.state)
        assertTrue(link.usb2)
        assertEquals(asked + 2, fake.count("usb3Switch"))
    }

    @Test
    fun setToUsb2TheAdapterIsNeverAskedForUsb3() {
        saveChannel(5760, 'F')
        Settings(app).usbMode = UsbMode.USB2
        fake.superspeed = false
        var d = adapter()
        plug(d, broadcast = false)
        launch()
        repeat(3) { round ->
            assertEquals("round $round", State.RUNNING, link.state)
            assertTrue(link.usb2)
            assertEquals(FakeEngine.Call("watch", listOf(f2, true)), fake.last("watch"))
            advance(300)
            assertTrue(statsText(), statsText().startsWith(str(R.string.usb2_set_advice) + "\nUSB 2"))
            unplug(d)
            settle()
            assertEquals(State.NO_ADAPTER, link.state)
            d = adapter()
            plug(d)
        }
        assertEquals(0, fake.count("usb3Switch"))
    }

    @Test
    fun setToUsb3TheAdapterIsAskedAtEveryPlugInWhateverCameOfTheLast() {
        aPhoneThatLosesTheAdapterInTheSwitch()
        Settings(app).usbMode = UsbMode.USB3
        var d = adapter()
        plug(d, broadcast = false)
        launch()
        for (round in 1..4) {
            assertEquals("round $round", round, fake.count("usb3Switch"))
            lostInTheSwitch(d)
            assertEquals(str(R.string.link_gone_after_switch_usb3_set), link.message)
            d = adapter()
            plug(d)
        }
        assertEquals(0, fake.count("open"))
    }

    /** ... but not for ever within one: a cable without USB 3 lines brings it back at USB 2 each time. */
    @Test
    fun setToUsb3AnAdapterThatComesBackAtUsb2RunsThere() {
        saveChannel(5760, 'F')
        Settings(app).usbMode = UsbMode.USB3
        fake.superspeed = false
        fake.switchResult = "requested"   // (the chip has forgotten each time that it was asked)
        var d = adapter()
        plug(d, broadcast = false)
        launch()
        repeat(2) {
            assertEquals(State.SWITCHING, link.state)
            unplug(d)
            settle()
            d = adapter()
            plug(d)
        }
        assertEquals(State.RUNNING, link.state)
        assertTrue(link.usb2)
        assertEquals(2, fake.count("usb3Switch"))
        advance(300)
        assertTrue(statsText(), statsText().startsWith(str(R.string.usb2_advice) + "\nUSB 2"))
    }

    /** What is chosen once the adapter is lost is what its next plug-in goes by, and the status line says so at once. */
    @Test
    fun theUsbModeChosenAfterALossInTheSwitchIsTheNextPlugIns() {
        aPhoneThatLosesTheAdapterInTheSwitch()
        var d = adapter()
        plug(d, broadcast = false)
        launch()
        showTab(R.string.tab_signal)
        var asked = 1
        for ((mode, says, asks) in listOf(
            Triple(UsbMode.USB3, R.string.link_gone_after_switch_usb3_set, true),
            Triple(UsbMode.AUTO, R.string.link_gone_after_switch_usb2_next, false),
            Triple(UsbMode.USB2, R.string.link_gone_after_switch_usb2_next, false))) {
            lostInTheSwitch(d)
            pickUsb(mode)
            assertEquals("$mode", str(says), detail)
            d = adapter()
            plug(d)
            if (asks) asked++
            assertEquals("$mode", asked, fake.count("usb3Switch"))
            assertEquals("$mode", if (asks) State.SWITCHING else State.RUNNING, link.state)
            if (asks) continue
            if (mode == UsbMode.USB2) break
            unplug(d)   // and lost once more for the next
            settle()
            d = adapter()
            plug(d)
            asked++
        }
    }

    /** A picture is not interrupted for it: the chip stays as it is until it is unplugged. */
    @Test
    fun theUsbModeChosenWhileWatchingWaitsForTheNextPlugIn() {
        saveChannel(5760, 'F')
        val d = adapter()
        plug(d, broadcast = false)
        launch()
        assertFalse(link.usb2)
        showTab(R.string.tab_signal)
        assertEquals(UsbMode.AUTO, savedSettings().usbMode)
        fake.clearCalls()
        pickUsb(UsbMode.USB2)
        advance(3000)
        assertEquals(UsbMode.USB2, savedSettings().usbMode)
        assertEquals(State.RUNNING, link.state)
        for (call in listOf("close", "open", "watch", "usb3Switch")) assertEquals(call, 0, fake.count(call))
        assertFalse(statsText(), statsText().contains(str(R.string.usb2_set_advice)))   // it is at USB 3 still
        unplug(d)
        settle()
        fake.superspeed = false
        plug(adapter())
        assertEquals(State.RUNNING, link.state)
        assertTrue(link.usb2)
        assertEquals(0, fake.count("usb3Switch"))
    }

    @Test
    fun setToUsb2AnHdzeroChannelSaysHowToGetUsb3() {
        saveChannel(5760, 'F')
        Settings(app).run { hdzero = true; usbMode = UsbMode.USB2 }
        fake.superspeed = false
        plug(adapter(), broadcast = false)
        launch()
        advance(300)
        assertEquals(str(R.string.hdzero_usb2_set), detail)
        assertEquals("nothing is watched", "idle", fake.mode)
    }

    /** Asked for USB 3, with Android telling of the adapter's leaving before the call is back. */
    private fun leavesBeforeTheCallIsBack() {
        fake.holdSwitch()
        val d = adapter()
        plug(d, broadcast = false)
        launch(holdOpen = true)
        assertEquals(State.OPENING, link.state)
        val end = System.nanoTime() + 5_000_000_000
        while (fake.count("usb3Switch") == 0 && System.nanoTime() < end) Thread.sleep(1)
        assertEquals(1, fake.count("usb3Switch"))
        unplug(d)
        assertEquals(State.NO_ADAPTER, link.state)
        fake.letSwitchReturn()
        fake.release()
        settle()
    }

    @Test
    fun anAdapterGoneBeforeTheSwitchCallIsBackIsWaitedForAllTheSame() {
        saveChannel(5760, 'F')
        fake.switchResults += "requested"
        leavesBeforeTheCallIsBack()
        assertEquals(State.SWITCHING, link.state)
        plug(adapter())
        assertEquals(State.RUNNING, link.state)
        assertEquals(1, fake.count("open"))
        assertEquals(FakeEngine.Call("watch", listOf(f2, true)), fake.last("watch"))
    }

    @Test
    fun anAdapterGoneBeforeTheSwitchCallIsBackAndLostRunsOnUsb2AtTheNextPlugIn() {
        aPhoneThatLosesTheAdapterInTheSwitch()
        leavesBeforeTheCallIsBack()
        assertEquals(State.SWITCHING, link.state)
        advance(14500)
        assertEquals(State.FAILED, link.state)
        plug(adapter())
        assertEquals(State.RUNNING, link.state)
        assertEquals(1, fake.count("usb3Switch"))
    }

    /** Pulled out in the middle of the call, which then fails: that is an unplugging. */
    @Test
    fun anAdapterPulledOutDuringTheSwitchCallIsAnUnplugging() {
        saveChannel(5760, 'F')
        fake.switchResults += "failed: LIBUSB_ERROR_NO_DEVICE"
        fake.openResults += "no device"
        leavesBeforeTheCallIsBack()
        assertEquals(State.NO_ADAPTER, link.state)
        advance(20000)
        assertEquals(State.NO_ADAPTER, link.state)
    }

    @Test
    fun adapterBackAfterSwitchIsAskedForPermissionOnlyOnce() {
        fake.switchResults += "requested"
        val d = adapter()
        plug(d, broadcast = false)
        launch()
        unplug(d)
        settle()
        // the new device is on the bus a moment before Android's ATTACHED broadcast reaches the app, and the
        // switch watch (once a second) sees it first
        val back = adapter()
        plug(back, permission = false, broadcast = false)
        advance(1000)
        assertEquals(State.PERMISSION, link.state)
        assertEquals(1, permissionRequests.size)
        app.sendBroadcast(android.content.Intent(android.hardware.usb.UsbManager.ACTION_USB_DEVICE_ATTACHED)
            .putExtra(android.hardware.usb.UsbManager.EXTRA_DEVICE, back))
        settle()
        assertEquals("permission requests (one dialog per request)", 1, permissionRequests.size)
    }

    @Test
    fun usb3SwitchAdapterBackWithoutPermissionThenGoneAgainEndsAndIsNotSwitchingForEver() {
        saveChannel(5760, 'F')
        fake.switchResults += "requested"
        val d = adapter()
        plug(d, broadcast = false)
        launch()
        assertEquals(State.SWITCHING, link.state)
        unplug(d)   // re-enumeration
        settle()
        assertEquals(State.SWITCHING, link.state)
        val back = adapter()
        plug(back, permission = false)
        assertEquals(State.PERMISSION, link.state)
        advance(2000)
        unplug(back)   // gone again, well within the 14 s
        settle()
        advance(20_000)
        assertTrue("ended, not still switching: ${link.state}", link.state == State.NO_ADAPTER || link.state == State.FAILED)
        assertNotEquals(State.SWITCHING, link.state)
    }

    /**
     * Asked for USB 3, and the adapter is back as a USB 3 device (with or without [permission]) while Android has
     * yet to tell of the USB 2 device's going: its detach broadcast comes late (a Pixel 11 Pro XL: 0.9 s after the
     * USB 3 device appeared). The USB 2 device, for [unplug] to tell of at last.
     */
    private fun backAtUsb3BeforeTheOldDetachIsTold(permission: Boolean = true): android.hardware.usb.UsbDevice {
        saveChannel(5760, 'F')
        fake.switchResults += "requested"
        val old = adapter()
        plug(old, broadcast = false)
        launch()
        assertEquals(State.SWITCHING, link.state)
        unplug(old, broadcast = false)
        plug(adapter(), permission)
        return old
    }

    @Test
    fun usb3SwitchOldDetachToldOnceTheNewDeviceIsWatchingChangesNothing() {
        val old = backAtUsb3BeforeTheOldDetachIsTold()
        assertEquals(State.RUNNING, link.state)
        click(preview())
        advance(500)
        assertFalse(menu.isOpen)
        unplug(old)
        advance(500)
        assertEquals(State.RUNNING, link.state)
        assertEquals(0, fake.count("close"))
        assertFalse(menu.isOpen)
    }

    @Test
    fun usb3SwitchOldDetachToldWhileTheNewDeviceAwaitsPermissionChangesNothing() {
        val old = backAtUsb3BeforeTheOldDetachIsTold(permission = false)
        assertEquals(State.PERMISSION, link.state)
        unplug(old)
        settle()
        assertEquals(State.PERMISSION, link.state)
        answerPermission(true)
        assertEquals(State.RUNNING, link.state)
        assertEquals(FakeEngine.Call("watch", listOf(f2, true)), fake.last("watch"))
    }

    @Test
    fun usb3SwitchOldDetachToldWhileTheNewDeviceWaitsToBeTriedAgainLeavesTheRetry() {
        fake.openResults += "boom"
        val old = backAtUsb3BeforeTheOldDetachIsTold()
        assertEquals(State.WAITING, link.state)
        unplug(old)
        settle()
        assertEquals(State.WAITING, link.state)
        advanceUntil("the retry", 3000) { link.state == State.RUNNING }
        assertEquals(FakeEngine.Call("watch", listOf(f2, true)), fake.last("watch"))
    }

    /** In flight: the detach of an address the adapter has left changes nothing, and its own still takes it away. */
    @Test
    fun detachOfAnAddressTheAdapterHasLeftChangesNothingAndItsOwnStillTakesItAway() {
        val old = adapter()
        val active = flying()
        val closes = fake.count("close")
        plug(old, broadcast = false)
        unplug(old)
        advance(500)
        assertEquals(State.RUNNING, link.state)
        assertEquals(closes, fake.count("close"))
        assertFalse(menu.isOpen)
        unplug(active)
        advance(500)
        assertEquals(State.NO_ADAPTER, link.state)
    }

    @Test
    fun adapterPluggedInAgainWhileTheAppWasAwayIsStillAskedForUsb3TheThirdTime() {
        saveChannel(5760, 'F')
        var d = adapter()
        plug(d, broadcast = false)
        fake.switchResults += "requested"
        launch()
        // each round: asked for USB 3, back as a USB 3 device and watching; then 30 s in the background, where the
        // adapter is let go and no broadcast is heard, and there it is unplugged and plugged in again (at USB 2)
        for (round in 1..3) {
            assertEquals("plug-in $round", State.SWITCHING, link.state)
            unplug(d)
            settle()
            d = adapter()
            plug(d)
            assertEquals("plug-in $round", State.RUNNING, link.state)
            controller.pause().stop()
            advance(MainActivity.BACKGROUND_CLOSE_MS + 500)
            assertFalse(link.started)
            unplug(d, broadcast = false)
            d = adapter()
            plug(d, broadcast = false)
            fake.switchResults += "requested"
            controller.restart().resume()
            settle()
        }
        assertEquals("the fourth plug-in is asked like the first", State.SWITCHING, link.state)
    }

    // ------------------------------------------------------------------------------------------ 7. USB 2
    /** Plugged in at USB 2, asked for USB 3, and back at USB 2: the phone, the cable or a hub has no USB 3 lines. */
    private fun backAtUsb2AfterTheSwitch(channel: Int = 5760, hdzero: Boolean = false): android.hardware.usb.UsbDevice {
        if (channel > 0) saveChannel(channel, 'F')
        Settings(app).hdzero = hdzero
        fake.superspeed = false
        fake.switchResults += "requested"
        fake.switchResult = "already_tried"
        val d = adapter()
        plug(d, broadcast = false)
        launch()
        assertEquals("USB 3 first", State.SWITCHING, link.state)
        unplug(d)   // re-enumeration
        settle()
        val back = adapter()
        plug(back)
        assertEquals(State.RUNNING, link.state)
        assertTrue(link.usb2)
        advance(300)
        return back
    }

    @Test
    fun backAtUsb2TheRadioWatchesThereAndTheSignalTabSaysWhatThatLeavesOut() {
        backAtUsb2AfterTheSwitch()
        assertEquals(FakeEngine.Call("watch", listOf(f2, true)), fake.last("watch"))
        assertEquals("F2 · 5760 MHz", headline)
        assertTrue(statsText(), statsText().startsWith(str(R.string.usb2_advice) + "\nUSB 2"))
        advance(10000)   // and it stays up, on what the chip will not try again
        assertEquals(State.RUNNING, link.state)
        assertEquals(1, fake.count("open"))
        assertEquals(2, fake.count("usb3Switch"))
    }

    @Test
    fun backAtUsb2OnTheFirstRunItScansAsOnUsb3() {
        backAtUsb2AfterTheSwitch(channel = 0)
        assertEquals(1, fake.count("scan"))
    }

    /** No block comes through in time (a moto g56 5G): said once and left, not opened again and again for ever. */
    @Test
    fun aUsb2LinkTooSlowForVideoSaysSoAndIsLeftUntilAskedOrPluggedInAgain() {
        val d = backAtUsb2AfterTheSwitch()
        val says = str(R.string.link_usb2_too_slow, 6)
        fun fails(opens: Int) {
            fake.usb2TooSlowMBs = 6.2
            fake.rxError = "stream keeps failing: framing: bank 185: 31 banks lost in a row"
            advance(1000)
            assertEquals(State.FAILED, link.state)
            assertEquals(says, detail)
            assertEquals(fake.rxError, link.cause)
            advance(60000)
            assertEquals("left alone", listOf(opens, opens), listOf(fake.count("open"), fake.count("close")))
            assertEquals(State.FAILED, link.state)
        }
        fails(opens = 1)
        assertEquals("Try again", action)
        link.retryNow()
        settle()
        assertEquals(State.RUNNING, link.state)
        fails(opens = 2)
        unplug(d)
        settle()
        assertEquals(State.NO_ADAPTER, link.state)
        plug(adapter())
        settle()
        assertEquals("plugged in again, it is tried again", State.RUNNING, link.state)
        assertEquals(3, fake.count("open"))
    }

    /** An HDZero channel on USB 2 says what is missing, whatever else is on the air there. */
    @Test
    fun anHdzeroChannelOnUsb2SaysItNeedsUsb3AndShowsNoAnalogPicture() {
        fake.locked = true   // an analog VTX on that very channel
        backAtUsb2AfterTheSwitch(hdzero = true)
        fun says() = assertEquals(listOf("HDZero F2 · 5760 MHz", str(R.string.hdzero_needs_usb3)), listOf(headline, detail))
        says()
        assertEquals("nothing is watched", "idle", fake.mode)
        advance(3000)
        says()
    }

    @Test
    fun backAtUsb2ItsOwnAttachBroadcastComingLateChangesNothing() {
        // the switch watch can find the adapter back on the bus before Android's broadcast says so
        val back = backAtUsb2AfterTheSwitch()
        app.sendBroadcast(android.content.Intent(android.hardware.usb.UsbManager.ACTION_USB_DEVICE_ATTACHED)
            .putExtra(android.hardware.usb.UsbManager.EXTRA_DEVICE, back))
        settle()
        assertEquals(State.RUNNING, link.state)
        assertEquals("not asked again", 2, fake.count("usb3Switch"))
        assertEquals(1, fake.count("open"))
    }

    /** A new plug-in on lines that carry USB 3 is asked for it again, and comes back fast. */
    private fun plugIntoAGoodCable() {
        fake.superspeed = true
        fake.switchResults += "requested"
        fake.switchResult = "not_needed"
        val e = adapter()
        plug(e)
        advance(300)   // (where the unplugging was not seen, the radio's end is what tells)
        assertEquals(State.SWITCHING, link.state)
        unplug(e)
        settle()
        plug(adapter())
        advance(300)
        assertEquals(State.RUNNING, link.state)
        assertFalse(link.usb2)
        assertFalse(statsText(), statsText().contains(str(R.string.usb2_advice)))
        assertEquals(FakeEngine.Call("watch", listOf(f2, true)), fake.last("watch"))
    }

    @Test
    fun usb2ThenPluggedIntoAGoodCableSwitchesAndWatches() {
        val d = backAtUsb2AfterTheSwitch()
        unplug(d)
        settle()
        assertEquals(State.NO_ADAPTER, link.state)
        plugIntoAGoodCable()
    }

    @Test
    fun usb2ThenPluggedIntoAGoodCableSwitchesEvenIfTheUnpluggingWasNeverSeen() {
        val d = backAtUsb2AfterTheSwitch()
        unplug(d, broadcast = false)   // no detach broadcast comes: the radio dies
        fake.rxState = "lost"
        plugIntoAGoodCable()
    }

    @Test
    fun usb2IsFoundAgainAfterTheBackgroundWithoutAnotherSwitch() {
        backAtUsb2AfterTheSwitch()
        controller.pause().stop()
        advance(MainActivity.BACKGROUND_CLOSE_MS + 500)
        assertFalse(link.started)
        controller.restart().resume()
        settle()
        assertEquals(State.RUNNING, link.state)
        assertTrue(link.usb2)
        assertEquals("opened, closed in the background, opened again", listOf(2, 1), listOf(fake.count("open"), fake.count("close")))
    }

    // ------------------------------------------------------------------------------------------ 8. unplug
    @Test
    fun unplugWhileRunningClosesAndPlugInReopensAndTunes() {
        val d = running()
        unplug(d)
        settle()
        assertEquals(State.NO_ADAPTER, link.state)
        assertEquals(1, fake.count("close"))
        advance(300)
        assertEquals("No adapter", headline)

        advance(10000)   // nothing retries on its own with nothing plugged in
        assertEquals(1, fake.count("open"))

        plug(adapter())
        assertEquals(State.RUNNING, link.state)
        assertEquals(2, fake.count("open"))
        assertEquals(List(2) { FakeEngine.Call("watch", listOf(f2, true)) }, fake.calls("watch"))
    }

    /** Each adapter res/xml/device_filter.xml lists is opened and watched; another chip is left alone. */
    @Test
    fun everyAdapterAndroidStartsTheAppForIsOpenedAndNoOther() {
        val ids = usbFilterIds(app.resources)
        assertTrue("the harness's adapter() is one of them: $ids", 0x2357 to 0x0115 in ids)
        saveChannel(5760, 'F')
        launch()
        assertEquals(State.NO_ADAPTER, link.state)
        ids.forEachIndexed { n, (vid, pid) ->
            val id = "%04x:%04x".format(vid, pid)
            val d = adapter(vid, pid)
            plug(d)
            assertEquals("$id plugged in", State.RUNNING, link.state)
            assertEquals("$id watches", List(n + 1) { FakeEngine.Call("watch", listOf(f2, true)) }, fake.calls("watch"))
            unplug(d)
            settle()
            assertEquals("$id unplugged", State.NO_ADAPTER, link.state)
        }
        assertEquals(ids.size, fake.count("open"))
        // an 8812AU (Realtek's own id): another chip, which the radio cannot stream from, is left alone
        plug(adapter(0x0bda, 0x8812))
        advance(1000)
        assertEquals(State.NO_ADAPTER, link.state)
        assertEquals(ids.size, fake.count("open"))
    }

    @Test
    fun unplugDuringOpeningStandsDownWhenTheOpenReturns() {
        saveChannel(5760, 'F')
        val d = adapter()
        plug(d, broadcast = false)
        launch(holdOpen = true)
        waitUntil("the worker inside open") { fake.insideOpen == 1 }
        assertEquals(State.OPENING, link.state)

        unplug(d)
        assertEquals(State.NO_ADAPTER, link.state)
        fake.release()   // the open in flight now succeeds ...
        waitUntil("the close queued behind it") { fake.count("close") == 1 }
        settle()
        advance(1000)
        assertEquals(State.NO_ADAPTER, link.state)   // ... and must not bring the link up
        assertEquals(0, fake.count("watch"))
        assertEquals(0, fake.count("scan"))
        assertEquals(listOf("open", "close"), fake.radioCalls().map { it.name }.filter { it == "open" || it == "close" })
    }

    @Test
    fun openThatDragsOnSaysSoAfter25Seconds() {
        plug(adapter(), broadcast = false)
        launch(holdOpen = true)
        waitUntil("the worker inside open") { fake.insideOpen == 1 }
        looper.idleFor(Duration.ofMillis(24000))
        assertEquals(State.OPENING, link.state)
        assertEquals("A few seconds.", detail)
        looper.idleFor(Duration.ofMillis(1500))
        assertEquals(State.OPENING, link.state)
        assertTrue(detail, detail.contains("Unplug the adapter"))
        fake.release()
        waitUntil("the open to land") { link.state == State.RUNNING }
    }

    // ------------------------------------------------------------------------------------------ 9. permission
    @Test
    fun permissionDeniedThenAskedAgainThenGranted() {
        val d = adapter()
        plug(d, permission = false, broadcast = false)
        launch()
        assertEquals(State.PERMISSION, link.state)
        assertEquals(1, permissionRequests.size)
        assertEquals(d, permissionRequests[0].first)
        advance(300)
        assertEquals("Allow USB access", headline)

        answerPermission(false)
        assertEquals(State.DENIED, link.state)
        advance(300)
        assertEquals("USB access denied", headline)
        assertEquals("Ask again", action)
        advance(10000)
        assertEquals("a denial is not asked again by itself", 1, permissionRequests.size)

        tapStatus()
        assertEquals(State.PERMISSION, link.state)
        assertEquals(2, permissionRequests.size)

        answerPermission(true)
        assertEquals(State.RUNNING, link.state)
        assertEquals(1, fake.count("open"))
        assertEquals(FakeEngine.Call("scan", listOf(0.0)), fake.last("scan"))
    }
}
