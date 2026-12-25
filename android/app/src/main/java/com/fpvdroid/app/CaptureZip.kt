package com.fpvdroid.app

import java.io.FileDescriptor
import java.io.FileOutputStream
import java.io.OutputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.channels.FileChannel
import java.time.LocalDateTime
import java.util.zip.CRC32
import java.util.zip.CheckedOutputStream
import java.util.zip.Deflater
import java.util.zip.DeflaterOutputStream

/**
 * An IQ capture's .zip, made in [file] as the capture is recorded: its first entry, [first], is the samples, which the
 * radio writes into the file itself (native/radio/recording.h, [Engine.record]), stored as they are, behind the header
 * put there now. [end] fills that header in and puts the small entries and the zip's index behind them. So the
 * gigabytes are written once. ZipOutputStream cannot: every byte of an entry has to go through it, which took a second
 * copy of the recording, made once it had ended; that filled the phone's storage queue, and an app that had to read
 * code of its own back from there stood still meanwhile (an LG G7's menu stayed up over the full-screen picture until
 * the save was over, 2026-12-24).
 */
internal class CaptureZip(first: String, file: FileDescriptor) {
    /** [at]: where its header is. [size], [packed] and [crc]: known once it is written. */
    private class Entry(name: String, val at: Long, val method: Int) {
        val name = name.toByteArray()
        var crc = 0L
        var packed = 0L
        var size = 0L
        val bodyAt get() = at + HEADER_BYTES + name.size
    }

    private val out = FileOutputStream(file)   // (the file is its owner's to close)
    private val channel: FileChannel = out.channel
    private val made = LocalDateTime.now()
    private val samples = begin(first, STORED)

    /**
     * The samples are written, [bytes] of them with the CRC-32 [crc] (whatever is behind them is not theirs: a write
     * that failed partway): [rest] behind them, each entry's name and what writes it, and the index. The zip is whole
     * then.
     */
    fun end(bytes: Long, crc: Long, rest: List<Pair<String, (OutputStream) -> Unit>>) {
        check(bytes <= MOST_BYTES) { "$bytes bytes are too many for a .zip" }   // (a capture's most is 3.2 GB)
        samples.crc = crc
        samples.packed = bytes
        samples.size = bytes
        fillIn(samples)
        channel.position(samples.bodyAt + bytes)
        val entries = listOf(samples) + rest.map { (name, write) -> add(name, write) }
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

    /** An entry [name] from here on: its header, still without what is known only once it is written. */
    private fun begin(name: String, method: Int) =
        Entry(name, channel.position(), method).also { e -> put(HEADER_BYTES + e.name.size) { header(e) } }

    /** ... deflated, [write] giving its bytes. */
    private fun add(name: String, write: (OutputStream) -> Unit): Entry {
        val e = begin(name, DEFLATED)
        val deflater = Deflater(Deflater.DEFAULT_COMPRESSION, true)   // (without zlib's own header: a zip has none)
        try {
            val sum = CRC32()
            val packed = DeflaterOutputStream(out, deflater, 1 shl 16)
            val body = CheckedOutputStream(packed, sum).buffered()
            write(body)
            body.flush()
            packed.finish()
            e.crc = sum.value
            e.size = deflater.bytesRead
            e.packed = channel.position() - e.bodyAt
        } finally {
            deflater.end()
        }
        fillIn(e)
        return e
    }

    private fun fillIn(e: Entry) {
        val b = bytes(HEADER_BYTES + e.name.size) { header(e) }
        var at = e.at
        while (b.hasRemaining()) at += channel.write(b, at)
    }

    private fun put(size: Int, fill: ByteBuffer.() -> Unit) {
        val b = bytes(size, fill)
        while (b.hasRemaining()) channel.write(b)
    }

    private fun bytes(size: Int, fill: ByteBuffer.() -> Unit): ByteBuffer =
        ByteBuffer.allocate(size).order(ByteOrder.LITTLE_ENDIAN).apply(fill).apply { flip() }

    private fun ByteBuffer.header(e: Entry) {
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
