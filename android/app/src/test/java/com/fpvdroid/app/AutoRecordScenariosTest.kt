package com.fpvdroid.app

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotSame
import org.junit.Assert.assertSame
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/** Auto-record: one clip of a reception, through each loss of the picture shorter than 10 s. Against the fake native side. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], qualifiers = AppHarness.PHONE, shadows = [RecordingUsbManager::class])
class AutoRecordScenariosTest : MenuScenarioSteps() {
    private fun pictureGoes() {
        check(fake.screenGeneration % 2 == 1L) { "there is no picture" }
        fake.locked = false
        fake.screenGeneration++
    }

    /** The picture is back on the screen; [locked]: and the decoder says what it is. */
    private fun pictureComes(locked: Boolean = true) {
        check(fake.screenGeneration % 2 == 0L) { "there is a picture" }
        fake.locked = locked
        fake.screenGeneration++
    }

    /** Auto-record's clip of the channel's picture under way: what says that it has been saved. */
    private fun recording(): (String) -> Unit {
        savedSettings().autoRecord = true
        running()
        fake.locked = true
        advance(1500)
        assertFalse(fake.clipStopped)
        return checkNotNull(fake.clipDone) { "no clip was started" }
    }

    /** The Record button's, with Auto-record off. */
    private fun recordingByHand(): (String) -> Unit {
        running()
        fake.locked = true
        advance(300)
        closeTheMenu()
        tapOn(recordButton(R.string.record))
        return checkNotNull(fake.clipDone)
    }

    private fun turnAutoRecordOn() {
        activity.onBackPressed()
        fades()
        showTab(R.string.tab_dvr)
        click(control(R.string.dvr_auto_record))
        assertTrue(savedSettings().autoRecord)
    }

    /** The clip has ended and is saved. */
    private fun saved(clip: (String) -> Unit) {
        assertTrue("the clip should have ended", fake.clipStopped)
        assertSame(clip, fake.clipDone)
        clip("Saved test clip")
        settle()
    }

    private fun assertGoesOn(clip: (String) -> Unit) {
        assertFalse("the clip should go on", fake.clipStopped)
        assertSame("no other clip", clip, fake.clipDone)
    }

    @Test
    fun aPictureBackWithinTheWaitGoesOnInTheSameClip() {
        val clip = recording()
        // each loss has the whole wait to itself
        repeat(3) {
            pictureGoes()
            advance(9000)
            assertGoesOn(clip)
            pictureComes()
            advance(1500)
            assertGoesOn(clip)
        }
    }

    /** The wait is for a picture: one that takes its time to lock again is back all the same. */
    @Test
    fun aPictureBackButNotYetLockedEndsTheWait() {
        val clip = recording()
        pictureGoes()
        advance(9000)
        pictureComes(locked = false)
        advance(5000)
        assertGoesOn(clip)
        fake.locked = true
        advance(1500)
        assertGoesOn(clip)
    }

    @Test
    fun aPictureNotBackWithinTheWaitSavesTheClipAndAutoRecordIsArmedAgain() {
        val clip = recording()
        pictureGoes()
        advance(9500)
        assertGoesOn(clip)
        advance(1000)
        saved(clip)
        advance(3000)
        assertSame("nothing to record", clip, fake.clipDone)
        pictureComes()
        advance(700)
        assertSame("a second of lock comes first", clip, fake.clipDone)
        advance(800)
        assertNotSame(clip, fake.clipDone)
        assertFalse(fake.clipStopped)
    }

    @Test
    fun anotherChannelDuringTheWaitEndsTheClipAtOnce() {
        val clip = recording()
        pictureGoes()
        advance(3000)
        assertGoesOn(clip)
        showTab(R.string.tab_channel)
        click(tile("F4"))
        saved(clip)
        pictureComes()
        advance(1500)
        assertNotSame(clip, fake.clipDone)
    }

    /** The same channel tuned again, for a setting, is no other channel. */
    @Test
    fun aRetuneOfTheSameChannelDuringTheWaitKeepsTheClip() {
        val clip = recording()
        pictureGoes()
        advance(3000)
        showTab(R.string.tab_signal)
        val watches = fake.calls("watch").size
        pickRate(SampleRate.R20)
        assertEquals(watches + 1, fake.calls("watch").size)
        advance(3000)
        pictureComes()
        advance(1500)
        assertGoesOn(clip)
    }

    /** 540p90 and 540p60 have pictures of one size: nothing on the native side tells them apart. */
    @Test
    fun anotherHdzeroModeDuringTheWaitEndsTheClipAtOnce() {
        savedSettings().hdzero = true
        fake.hdzStd = FakeEngine.Std("HDZero 540p90", 90.0)
        val clip = recording()
        assertEquals(VideoStd.HDZERO_540P90, fake.clipStd)
        pictureGoes()
        advance(3000)
        assertGoesOn(clip)
        fake.hdzStd = FakeEngine.Std("HDZero 540p60", 60.0)
        pictureComes()
        advance(300)
        saved(clip)
        advance(1500)
        assertNotSame(clip, fake.clipDone)
        assertEquals(VideoStd.HDZERO_540P60, fake.clipStd)
    }

    @Test
    fun anotherStandardDuringTheWaitEndsTheClipAtOnce() {
        val clip = recording()
        assertEquals(VideoStd.NTSC, fake.clipStd)
        pictureGoes()
        advance(3000)
        fake.videoStd = FakeEngine.Std("PAL", 50.0)
        pictureComes()
        advance(300)
        saved(clip)
        advance(1500)
        assertNotSame(clip, fake.clipDone)
        assertEquals(VideoStd.PAL, fake.clipStd)
    }

    /** Stopped while it waited, the clip ends at once and none follows it when the picture is back in time. */
    @Test
    fun aClipStoppedByHandDuringTheWaitIsNotStartedAgain() {
        val clip = recording()
        closeTheMenu()
        pictureGoes()
        advance(3000)
        assertGoesOn(clip)
        tapOn(recordButton(R.string.record_stop))
        saved(clip)
        pictureComes()
        advance(3000)
        assertSame("stopped by hand", clip, fake.clipDone)
        // a loss that would have ended the clip arms it again
        pictureGoes()
        advance(10_500)
        pictureComes()
        advance(1500)
        assertNotSame(clip, fake.clipDone)
    }

    @Test
    fun aClipStoppedByHandIsFollowedByOneOnAnotherChannel() {
        val clip = recording()
        closeTheMenu()
        tapOn(recordButton(R.string.record_stop))
        saved(clip)
        advance(3000)
        assertSame("stopped by hand", clip, fake.clipDone)
        activity.onBackPressed()
        fades()
        showTab(R.string.tab_channel)
        click(tile("F4"))
        advance(1500)
        assertNotSame(clip, fake.clipDone)
    }

    /** One found for a moment in the noise, say: the clip ends, and the picture's next one is not held back. */
    @Test
    fun aMomentOfAnotherStandardIsFollowedByAClipOfTheFirst() {
        val clip = recording()
        pictureGoes()
        advance(3000)
        fake.videoStd = FakeEngine.Std("PAL", 50.0)
        pictureComes()
        advance(500)
        saved(clip)
        fake.videoStd = FakeEngine.Std("NTSC", 59.94)
        advance(1500)
        assertNotSame(clip, fake.clipDone)
        assertEquals(VideoStd.NTSC, fake.clipStd)
    }

    /** The encoder, say, or the storage: no other is tried at once, nor after a loss a clip goes on through. */
    @Test
    fun aClipThatFailsIsNotStartedAgainUntilThePictureHasBeenLostForLong() {
        val clip = recording()
        pictureGoes()
        advance(2000)
        pictureComes()
        advance(1500)
        assertGoesOn(clip)
        clip("Recording failed")
        settle()
        advance(3000)
        assertSame("failed", clip, fake.clipDone)
        pictureGoes()
        advance(2000)
        pictureComes()
        advance(1500)
        assertSame("failed", clip, fake.clipDone)
        pictureGoes()
        advance(10_500)
        pictureComes()
        advance(1500)
        assertNotSame(clip, fake.clipDone)
    }

    /** Nothing polls once the app has left the screen: the wait does not run on there. */
    @Test
    fun leavingTheAppDuringTheWaitEndsTheClip() {
        val clip = recording()
        pictureGoes()
        advance(3000)
        assertGoesOn(clip)
        controller.pause().stop()
        settle()
        saved(clip)
    }

    /** With Auto-record off a clip waits for as long as it takes. */
    @Test
    fun manualRecordingPassesIndependentConfiguredAudioGainsToRecorder() {
        savedSettings().apply {
            dvrAudioSource = DvrAudioSource.BOTH
            dvrDeviceGain = 0.65f
            dvrVtxGain = 1.75f
        }
        running()
        fake.locked = true
        advance(300)
        closeTheMenu()
        tapOn(recordButton(R.string.record))
        assertEquals(DvrAudioSource.BOTH, fake.clipAudio)
        assertEquals(0.65f, fake.clipDeviceGain, 0f)
        assertEquals(1.75f, fake.clipVtxGain, 0f)
    }

    @Test
    fun aClipFromTheRecordButtonHasNoWait() {
        val clip = recordingByHand()
        pictureGoes()
        advance(30_000, step = 250)
        assertGoesOn(clip)
        pictureComes()
        advance(1500)
        assertGoesOn(clip)
    }

    @Test
    fun turnedOnAfterAClipByHandItStartsOne() {
        val clip = recordingByHand()
        tapOn(recordButton(R.string.record_stop))
        saved(clip)
        turnAutoRecordOn()
        advance(1500)
        assertNotSame(clip, fake.clipDone)
    }

    @Test
    fun turnedOnDuringAClipByHandItTakesThatOneOver() {
        val clip = recordingByHand()
        turnAutoRecordOn()
        advance(1500)
        assertGoesOn(clip)
        closeTheMenu()
        tapOn(recordButton(R.string.record_stop))
        saved(clip)
        advance(3000)
        assertSame("stopped by hand", clip, fake.clipDone)
    }
}
