package com.fpvdroid.app

import java.io.ByteArrayOutputStream
import java.io.FileDescriptor
import java.io.FileOutputStream
import java.io.OutputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.time.LocalDateTime
import java.util.zip.CRC32
import java.util.zip.CheckedOutputStream
import java.util.zip.Deflater
import java.util.zip.DeflaterOutputStream

/**
 * An IQ capture's .zip, made in [file] as the capture is recorded: its first entry, [first], is the samples, which the
 * radio writes into the file itself (native/radio/recording.h, [Engine.record]), stored as they are, from where the
 * file stands once this is made: behind the room for their header. [end] writes that header, the small entries behind
 * the samples, and the zip's index. So the gigabytes are written once. ZipOutputStream cannot: every byte of an entry
 * has to go through it, which took a second copy of the recording, made once it had ended; that filled the phone's
 * storage queue, and an app that had to read code of its own back from there stood still meanwhile (an LG G7's menu
 * stayed up over the full-screen picture until the save was over, 2026-12-24).
 */
internal class CaptureZip(private val first: String, file: FileDescriptor) {
    /** One of the small entries: its [name], and what writes it. */
    class Part(val name: String, val write: (OutputStream) -> Unit)

    /** An entry as its header and its line in the index have it; [at]: where its header is. */
    private class Entry(val name: ByteArray, val at: Long, val method: Int, val crc: Long, val packed: Long, val size: Long)

    private val out = FileOutputStream(file)   // (the file is its owner's to close)
    private val channel = out.channel
    private val made = LocalDateTime.now()
    private val samplesAt = HEADER_BYTES + first.toByteArray().size.toLong()

    init {
        channel.position(samplesAt)
    }

    /**
     * The samples are written, [bytes] of them with the CRC-32 [crc] (whatever is behind them is not theirs: a write
     * that failed partway): their header, [rest] behind them, and the index. The zip is whole then.
     */
    fun end(bytes: Long, crc: Long, rest: List<Part>) {
        check(bytes <= MOST_BYTES) { "$bytes bytes are too many for a .zip" }   // (a capture's most is 3.2 GB)
        val samples = Entry(first.toByteArray(), 0, STORED, crc, bytes, bytes)
        channel.position(0)
        header(samples)
        channel.position(samplesAt + bytes)
        val entries = listOf(samples) + rest.map(::deflated)
        val indexAt = channel.position()
        for (e in entries) put(INDEX_BYTES + e.name.size) {
            putInt(0x02014b50).putShort(VERSION)
            described(e)
            // no comment, disk 0, no attributes
            putShort(0).putShort(0).putShort(0).putInt(0).putInt(e.at.toInt()).put(e.name)
        }
        val indexBytes = channel.position() - indexAt
        put(END_BYTES) {
            putInt(0x06054b50).putShort(0).putShort(0).putShort(entries.size.toShort()).putShort(entries.size.toShort())
            putInt(indexBytes.toInt()).putInt(indexAt.toInt()).putShort(0)
        }
        channel.truncate(channel.position())
    }

    /** [part] written here, deflated: in memory first (the log, the biggest, is a few MB then), for its header has its
     * sizes and comes before it. */
    private fun deflated(part: Part): Entry {
        val sum = CRC32()
        val packed = ByteArrayOutputStream()
        val deflater = Deflater(Deflater.DEFAULT_COMPRESSION, true)   // (without zlib's own header: a zip has none)
        try {
            CheckedOutputStream(DeflaterOutputStream(packed, deflater), sum).buffered().use(part.write)
            val e = Entry(part.name.toByteArray(), channel.position(), DEFLATED, sum.value, packed.size().toLong(), deflater.bytesRead)
            header(e)
            packed.writeTo(out)
            return e
        } finally {
            deflater.end()
        }
    }

    private fun header(e: Entry) = put(HEADER_BYTES + e.name.size) {
        putInt(0x04034b50)
        described(e)
        put(e.name)
    }

    /** What an entry's header and its line in the index both say, from the version a reader needs on. */
    private fun ByteBuffer.described(e: Entry) {
        val t = made
        putShort(VERSION).putShort(0).putShort(e.method.toShort())
        putShort((t.hour shl 11 or (t.minute shl 5) or (t.second / 2)).toShort())
        putShort((t.year - 1980 shl 9 or (t.monthValue shl 5) or t.dayOfMonth).toShort())
        putInt(e.crc.toInt()).putInt(e.packed.toInt()).putInt(e.size.toInt()).putShort(e.name.size.toShort()).putShort(0)
    }

    private fun put(size: Int, fill: ByteBuffer.() -> Unit) =
        out.write(ByteBuffer.allocate(size).order(ByteOrder.LITTLE_ENDIAN).apply(fill).array())

    companion object {
        /** The most the samples may take: without the zip64 extension sizes and places are 32 bits (and the log and the
         * index come behind them). */
        const val MOST_BYTES = 0xF0000000L
        private const val STORED = 0
        private const val DEFLATED = 8
        private const val VERSION: Short = 20   // 2.0: deflate
        private const val HEADER_BYTES = 30     // without the name
        private const val INDEX_BYTES = 46      // ... an entry's in the index
        private const val END_BYTES = 22
    }
}
