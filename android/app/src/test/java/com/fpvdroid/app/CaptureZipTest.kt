package com.fpvdroid.app

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File
import java.io.FileOutputStream
import java.io.OutputStream
import java.io.RandomAccessFile
import java.util.zip.CRC32
import java.util.zip.ZipEntry
import java.util.zip.ZipFile
import java.util.zip.ZipInputStream

/** An IQ capture's zip, its samples written into it by someone else, as other programs read it. */
class CaptureZipTest {
    @get:Rule val folder = TemporaryFolder()

    private val samples = ByteArray(100_000) { (it * it shr 5).toByte() }
    private val log = "a line of the log\n".repeat(20_000)

    private fun crc(b: ByteArray) = CRC32().apply { update(b) }.value

    /** The zip with [written] put where the samples go, [samples] of it told of as theirs. */
    private fun zip(written: ByteArray = samples): File {
        val f = folder.newFile()
        RandomAccessFile(f, "rw").use { file ->
            val zip = CaptureZip("rec-1.pk48", file.fd)
            FileOutputStream(file.fd).write(written)   // the radio, from where the file stands
            zip.end(samples.size.toLong(), crc(samples), listOf(
                "rec-1.json" to { out: OutputStream -> out.write("{}\n".toByteArray()) },
                "rec-1.seq" to { _: OutputStream -> },
                "rec-1-log.txt" to { out: OutputStream -> for (c in log.chunked(7)) out.write(c.toByteArray()) }))
        }
        return f
    }

    private fun assertWhole(f: File) {
        val want = mapOf("rec-1.pk48" to samples, "rec-1.json" to "{}\n".toByteArray(), "rec-1.seq" to ByteArray(0),
            "rec-1-log.txt" to log.toByteArray())
        // by the index at its end, as file apps and unzip read it (each entry's CRC checked as it is read) ...
        ZipFile(f).use { z ->
            assertEquals(want.keys.toList(), z.entries().toList().map { it.name })
            for ((name, bytes) in want) assertArrayEquals(name, bytes, z.getInputStream(z.getEntry(name)).readBytes())
            val e = z.getEntry("rec-1.pk48")
            assertEquals(ZipEntry.STORED, e.method)
            assertTrue("made just now: ${e.time}", kotlin.math.abs(e.time - System.currentTimeMillis()) < 60_000)
            assertTrue(z.getEntry("rec-1-log.txt").compressedSize < log.length / 10)
        }
        // ... and from its start on, header by header
        ZipInputStream(f.inputStream()).use { z ->
            for ((name, bytes) in want) {
                assertEquals(name, z.nextEntry.name)
                assertArrayEquals(name, bytes, z.readBytes())
            }
            assertEquals(null, z.nextEntry)
        }
    }

    @Test
    fun itReadsAsAnyZip() = assertWhole(zip())

    /** The phone was full partway through a write: what came of it lies behind the samples, and is written over. */
    @Test
    fun whatIsBehindTheSamplesIsNotKept() {
        val f = zip(samples + ByteArray(500_000) { 0x55 })
        assertWhole(f)
        assertEquals(zip().length(), f.length())
    }

    /** Its sizes are 32 bits: the longest capture at the highest rate, not packed at all, has to fit. */
    @Test
    fun theLongestCaptureFits() {
        assertTrue(DevTools.captureBytes(DevOptions.LENGTHS_S.max(), 40) * 1.01 < CaptureZip.MOST_BYTES)
        RandomAccessFile(folder.newFile(), "rw").use { file ->
            assertThrows(IllegalStateException::class.java) {
                CaptureZip("rec-1.pk48", file.fd).end(CaptureZip.MOST_BYTES + 1, 0, emptyList())
            }
        }
    }
}
