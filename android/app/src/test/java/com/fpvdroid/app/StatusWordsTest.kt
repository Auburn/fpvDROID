package com.fpvdroid.app

import org.junit.Assert.assertEquals
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config

/** The lines put together from several texts (strings.xml), word for word in English. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35])
class StatusWordsTest {
    private val words = StatusWords(RuntimeEnvironment.getApplication())

    private fun figures(status: String, delay: String? = null) =
        words.figures(RadioStatus.parse("{$status}"), delay?.let { PictureDelay.parse("{$it}") })

    @Test
    fun figuresOfTheRadio() {
        assertEquals("USB 2 · processing 0% · 0 dropped · 0 restarts", figures(""))
        assertEquals("USB 3 · 40 MS/s · gain 30 dB · processing 46% · 6 dropped · 1 restart",
            figures(""""usb3":true,"watch_msps":40,"gain_auto":true,"gain_db":30,"dsp_load":0.456,"decode_load":0.2,
                "dropped":1,"stream_dropped":2,"decode_dropped":3,"restarts":1"""))
        // by hand the gain is on the slider above; 40 gave way to 20
        assertEquals("USB 3 · 20 MS/s (40 kept dropping out) · processing 0% · 0 dropped · 12 restarts",
            figures(""""usb3":true,"watch_msps":20,"fallback":true,"gain_db":12,"restarts":12"""))
    }

    @Test
    fun figuresOfThePictureAndTheAntennas() {
        val radio = "USB 2 · processing 0% · 0 dropped · 0 restarts"
        val antennas = """"snr_a":24.4,"snr_b":18.6,"snr_c":26,"active":1"""
        val drawn = """"expected_top_ms":8.6,"expected_bottom_ms":7.2,"expected_slow_ms":20.8,"front":true,"refresh_hz":120"""
        assertEquals("$radio\nPicture delay 9 ms at the top, 7 at the bottom, drawn straight to the screen · 5% over 21 ms" +
            " · 120 Hz display\nAntenna A 24 dB · B 19 dB · together 26 dB", figures(""""antennas":{"diversity":"combine",$antennas}""", drawn))
        assertEquals("$radio\nAntenna A 24 dB · B 19 dB · combined",
            figures(""""kind":"hdzero","antennas":{"diversity":"combine",$antennas}"""))
        assertEquals("$radio\nAntenna A 24 dB · B 19 dB · using B", figures(""""antennas":{"diversity":"best",$antennas}"""))
        assertEquals("nothing measured, one antenna", radio, figures(""""antennas":{"diversity":"off",$antennas}""", ""))
    }

    @Test
    fun whatIsWatched() {
        assertEquals("HDZero R4 · 5769 MHz", words.channel("R4", 5769.0, true))
        assertEquals("5772 MHz", words.channel(null, 5771.6, false))
        fun picture(video: String) = RadioStatus.parse("""{"video":{"locked":true,$video}}""").video!!
        assertEquals("NTSC · 60 fps · 27 dB", words.picture(picture(""""std":"NTSC","colour":true,"fps":59.94"""), 27.3, false))
        val grey = picture(""""std":"PAL","colour":false,"fps":50""")
        assertEquals("PAL · black and white · 50 fps", words.picture(grey, null, false))
        assertEquals("the link is why", "PAL · black and white (USB 2) · 50 fps", words.picture(grey, null, true))
    }
}
