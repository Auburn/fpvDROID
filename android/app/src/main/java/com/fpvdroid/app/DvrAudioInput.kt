package com.fpvdroid.app

import android.annotation.SuppressLint
import android.content.Context
import android.media.AudioDeviceInfo
import android.media.AudioFormat
import android.media.AudioManager
import android.media.AudioRecord
import android.media.AudioTimestamp
import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaFormat
import android.media.MediaMuxer
import android.media.MediaRecorder
import android.os.SystemClock
import android.util.Log
import java.nio.ByteOrder
import kotlin.concurrent.thread
import kotlin.math.roundToInt

/** The clip's stereo audio selection: a single mono source is centred; Both keeps Device left and VTX right. */
enum class DvrAudioSource(val usesDevice: Boolean, val usesVtx: Boolean) {
    OFF(false, false), DEVICE(true, false), VTX(false, true), BOTH(true, true)
}

/** Interleave the selected mono inputs into the stereo AAC order (left, right). */
internal fun interleaveDvrAudio(
    device: ShortArray, vtx: FloatArray, deviceCount: Int, source: DvrAudioSource,
    deviceGain: Float, vtxGain: Float, output: ShortArray,
) {
    require(output.size >= minOf(device.size, vtx.size) * 2)
    for (i in 0 until minOf(device.size, vtx.size)) {
        val deviceSample = if (source.usesDevice && i < deviceCount) device[i] / 32768f * deviceGain else 0f
        val vtxSample = if (source.usesVtx) vtx[i] * vtxGain else 0f
        // A single selected source is centred by duplicating its mono signal to L/R. Both preserves separation.
        val left = when (source) {
            DvrAudioSource.DEVICE -> deviceSample
            DvrAudioSource.VTX -> vtxSample
            DvrAudioSource.BOTH -> deviceSample
            DvrAudioSource.OFF -> 0f
        }
        val right = when (source) {
            DvrAudioSource.DEVICE -> deviceSample
            DvrAudioSource.VTX -> vtxSample
            DvrAudioSource.BOTH -> vtxSample
            DvrAudioSource.OFF -> 0f
        }
        output[i * 2] = (left.coerceIn(-1f, 1f) * 32767f).roundToInt().toShort()
        output[i * 2 + 1] = (right.coerceIn(-1f, 1f) * 32767f).roundToInt().toShort()
    }
}

/** One 48 kHz stereo AAC track. A single selected source is duplicated to L/R; Both keeps Device left and VTX right. */
internal class DvrAudioInput(
    private val context: Context,
    private val engine: Engine,
    private val source: DvrAudioSource,
    private val deviceGain: Float = 1f,
    private val vtxGain: Float = 1f,
) : DvrAudioTrack {
    @Volatile override var failed = false
        private set
    @Volatile private var running = false
    @Volatile private var formatReady = false
    @Volatile private var eosQueued = false
    private var recorder: AudioRecord? = null
    private var codec: MediaCodec? = null
    private var worker: Thread? = null
    private var eosWorker: Thread? = null
    private val clock = SoundClock(BLOCK.toLong())
    private val frames = SoundFrames()
    private val info = MediaCodec.BufferInfo()
    private var mux: MediaMuxer? = null
    private var track = -1
    private var samplesSent = 0L
    private var audioEnabled = false

    /** Start the stereo AAC encoder and its independent capture worker. */
    @SuppressLint("MissingPermission")
    fun start() {
        check(source != DvrAudioSource.OFF)
        val audioCodec = MediaCodec.createEncoderByType(MediaFormat.MIMETYPE_AUDIO_AAC)
        try {
            val format = MediaFormat.createAudioFormat(MediaFormat.MIMETYPE_AUDIO_AAC, RATE, 2).apply {
                setInteger(MediaFormat.KEY_AAC_PROFILE, MediaCodecInfo.CodecProfileLevel.AACObjectLC)
                setInteger(MediaFormat.KEY_BIT_RATE, BIT_RATE)
                setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, BLOCK * 4)
            }
            audioCodec.configure(format, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
            audioCodec.start()
            codec = audioCodec
        } catch (e: Exception) {
            audioCodec.release()
            throw e
        }

        if (source.usesDevice) {
            val minimum = AudioRecord.getMinBufferSize(RATE, AudioFormat.CHANNEL_IN_MONO, AudioFormat.ENCODING_PCM_16BIT)
            check(minimum > 0) { "48 kHz Device capture is not supported" }
            val mic = AudioRecord.Builder().setAudioSource(MediaRecorder.AudioSource.MIC)
                .setAudioFormat(AudioFormat.Builder().setSampleRate(RATE).setChannelMask(AudioFormat.CHANNEL_IN_MONO)
                    .setEncoding(AudioFormat.ENCODING_PCM_16BIT).build())
                .setBufferSizeInBytes(maxOf(minimum * 3, BLOCK * 8)).build()
            check(mic.state == AudioRecord.STATE_INITIALIZED) { mic.release(); "Cannot initialize Device audio capture" }
            val builtin = context.getSystemService(AudioManager::class.java).getDevices(AudioManager.GET_DEVICES_INPUTS)
                .firstOrNull { it.type == AudioDeviceInfo.TYPE_BUILTIN_MIC }
            checkNotNull(builtin) { mic.release(); "The built-in Device microphone is unavailable" }
            check(mic.setPreferredDevice(builtin)) { mic.release(); "Cannot select the built-in Device microphone" }
            recorder = mic
        }

        if (source.usesVtx) {
            engine.setDvrAudioEnabled(true)
            audioEnabled = true
        }
        running = true
        worker = thread(name = "DVR audio input", isDaemon = true) { capture() }
    }

    private fun capture() {
        val mic = recorder
        val audioCodec = codec ?: return
        val device = ShortArray(BLOCK)
        val vtx = FloatArray(BLOCK)
        val vtxRead = FloatArray(BLOCK)
        val stereo = ShortArray(BLOCK * 2)
        val vtxFifo = FloatArray(FIFO_SIZE)
        var vtxCount = 0
        var vtxPhase = 0.0
        var vtxIntegral = 0.0
        var nextBlockNs = System.nanoTime()
        val timestamp = AudioTimestamp()

        fun appendVtx(samples: FloatArray, count: Int) {
            if (count <= 0) return
            val take = minOf(count, samples.size, vtxFifo.size)
            val skip = count - take
            val overflow = maxOf(0, vtxCount + take - vtxFifo.size)
            if (overflow > 0) {
                System.arraycopy(vtxFifo, overflow, vtxFifo, 0, vtxCount - overflow)
                vtxCount -= overflow
                vtxPhase = (vtxPhase - overflow).coerceAtLeast(0.0)
            }
            System.arraycopy(samples, skip, vtxFifo, vtxCount, take)
            vtxCount += take
        }

        try {
            mic?.startRecording()
            while (running) {
                var deviceCount = if (mic != null) mic.read(device, 0, BLOCK, AudioRecord.READ_BLOCKING) else 0
                if (mic != null) {
                    check(deviceCount >= 0) { "Device audio capture failed ($deviceCount)" }
                    if (deviceCount < BLOCK) device.fill(0, deviceCount, BLOCK)
                } else {
                    val wait = nextBlockNs - System.nanoTime()
                    if (wait > 0) {
                        Thread.sleep(wait / 1_000_000L, (wait % 1_000_000L).toInt())
                    }
                    device.fill(0)
                    deviceCount = BLOCK
                }

                vtx.fill(0f)
                if (source.usesVtx) {
                    val dropped = engine.readDvrAudioDropped()
                    if (dropped > 0) {
                        val gap = minOf(dropped, FIFO_SIZE.toLong()).toInt()
                        appendVtx(FloatArray(gap), gap)
                    }
                    val got = engine.readDvrAudio(vtx)
                    appendVtx(vtx, got.coerceAtLeast(0))
                    while (true) {
                        val extra = engine.readDvrAudio(vtxRead)
                        if (extra <= 0) break
                        appendVtx(vtxRead, extra)
                    }
                        if (vtxCount == 0) {
                            vtxPhase = 0.0
                            vtxIntegral = 0.0
                        } else {
                            val error = (vtxCount - BLOCK).toDouble()
                            vtxIntegral = (vtxIntegral + error * 0.001).coerceIn(-500.0, 500.0)
                            val ppm = (error * 100.0 + vtxIntegral).coerceIn(-500.0, 500.0)
                            val step = 1.0 + ppm * 1e-6
                            for (i in 0 until BLOCK) {
                                val at = vtxPhase
                                val index = at.toInt()
                                val fraction = (at - index).toFloat()
                                vtx[i] = when {
                                    index >= vtxCount -> 0f
                                    index + 1 < vtxCount -> vtxFifo[index] + (vtxFifo[index + 1] - vtxFifo[index]) * fraction
                                    else -> vtxFifo[index]
                                }
                                vtxPhase += step
                            }
                            val consumed = vtxPhase.toInt().coerceIn(0, vtxCount)
                            if (consumed > 0) {
                                System.arraycopy(vtxFifo, consumed, vtxFifo, 0, vtxCount - consumed)
                                vtxCount -= consumed
                                vtxPhase -= consumed
                            }
                        }
                }

                interleaveDvrAudio(device, vtx, deviceCount, source, deviceGain, vtxGain, stereo)

                val countedNs = samplesSent * 1_000_000_000L / RATE
                val cameAtNs = System.nanoTime() - BLOCK.toLong() * 1_000_000_000L / RATE
                val heardAtNs = if (mic != null &&
                    mic.getTimestamp(timestamp, AudioTimestamp.TIMEBASE_MONOTONIC) == AudioRecord.SUCCESS) {
                    minOf(cameAtNs, timestamp.nanoTime +
                        (samplesSent - timestamp.framePosition) * 1_000_000_000L / RATE)
                } else cameAtNs
                clock.heard(countedNs, heardAtNs)

                var queued = false
                while (running && !queued) {
                    val index = audioCodec.dequeueInputBuffer(20_000)
                    if (index < 0) continue
                    val input = checkNotNull(audioCodec.getInputBuffer(index))
                    input.clear()
                    input.order(ByteOrder.LITTLE_ENDIAN)
                    val shorts = input.asShortBuffer()
                    val n = minOf(BLOCK, shorts.remaining() / 2)
                    shorts.put(stereo, 0, n * 2)
                    audioCodec.queueInputBuffer(index, 0, n * 4, samplesSent * 1_000_000L / RATE, 0)
                    samplesSent += n
                    queued = true
                }
                nextBlockNs += BLOCK.toLong() * 1_000_000_000L / RATE
            }
        } catch (e: Exception) {
            if (running) {
                failed = true
                Log.w("fpvDROID", "DVR: audio capture stopped", e)
            }
        }
    }

    /** Wait until the AAC encoder exposes its output format and at least one output frame. */
    override fun ready(): Boolean = safe {
        val deadline = SystemClock.elapsedRealtime() + START_TIMEOUT_MS
        while ((!formatReady || frames.none) && running && SystemClock.elapsedRealtime() < deadline) take(20_000)
        check(formatReady && !frames.none) { "DVR audio encoder did not produce an AAC frame" }
    } && !failed

    override fun joinTo(mux: MediaMuxer) {
        safe {
            if (!formatReady) check(ready()) { "DVR audio format is unavailable" }
            track = mux.addTrack(checkNotNull(codec).outputFormat)
            this.mux = mux
        }
    }

    /** Drain encoded AAC frames and write only those no later than the last video picture. */
    override fun upTo(pictureUs: Long) {
        safe {
            while (take(0)) { }
            if (pictureUs >= 0) frames.upTo(pictureUs, ::write)
        }
    }

    override fun end(pictureUs: Long) {
        safe {
            stopInput()
            val deadline = SystemClock.elapsedRealtime() + EOS_TIMEOUT_MS
            var ended = false
            while (!ended && SystemClock.elapsedRealtime() < deadline) {
                val index = checkNotNull(codec).dequeueOutputBuffer(info, 20_000)
                when {
                    index == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED -> formatReady = true
                    index >= 0 -> {
                        if (info.size > 0 && info.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG == 0) {
                            val bytes = ByteArray(info.size)
                            checkNotNull(codec!!.getOutputBuffer(index)).get(bytes)
                            frames.add(SoundFrame(bytes, info.presentationTimeUs + clock.aheadNs / 1000))
                        }
                        ended = info.flags and MediaCodec.BUFFER_FLAG_END_OF_STREAM != 0
                        codec!!.releaseOutputBuffer(index, false)
                    }
                }
            }
            check(ended) { "Timed out finishing DVR audio" }
            if (pictureUs >= 0) {
                frames.upTo(pictureUs, ::write)
                frames.end(pictureUs, ::write)
            }
        }
        close()
    }

    private fun take(waitUs: Long): Boolean {
        val c = codec ?: return false
        val index = c.dequeueOutputBuffer(info, waitUs)
        when {
            index == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED -> formatReady = true
            index >= 0 -> {
                if (info.size > 0 && info.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG == 0) {
                    val bytes = ByteArray(info.size)
                    checkNotNull(c.getOutputBuffer(index)).get(bytes)
                    frames.add(SoundFrame(bytes, info.presentationTimeUs + clock.aheadNs / 1000))
                }
                c.releaseOutputBuffer(index, false)
            }
        }
        return index != MediaCodec.INFO_TRY_AGAIN_LATER
    }

    private fun write(data: ByteArray, us: Long) {
        val output = mux ?: return
        info.set(0, data.size, us, MediaCodec.BUFFER_FLAG_KEY_FRAME)
        output.writeSampleData(track, java.nio.ByteBuffer.wrap(data), info)
    }

    private inline fun safe(work: () -> Unit): Boolean {
        if (failed) return false
        return try { work(); true } catch (e: Exception) {
            failed = true
            Log.w("fpvDROID", "DVR: audio track failed", e)
            false
        }
    }

    private fun stopInput() {
        if (!running && eosQueued) return
        if (!running && worker == null && samplesSent == 0L) {
            recorder?.release()
            recorder = null
            if (audioEnabled) {
                engine.setDvrAudioEnabled(false)
                audioEnabled = false
            }
            return
        }
        running = false
        try { recorder?.stop() } catch (_: Exception) {}
        worker?.interrupt()
        worker?.join(1000)
        worker = null
        recorder?.release()
        recorder = null
        if (audioEnabled) {
            engine.setDvrAudioEnabled(false)
            audioEnabled = false
        }
        if (!eosQueued && eosWorker == null) {
            eosWorker = thread(name = "DVR audio EOS", isDaemon = true) {
                try {
                    var index = -1
                    val deadline = SystemClock.elapsedRealtime() + EOS_TIMEOUT_MS
                    while (index < 0 && SystemClock.elapsedRealtime() < deadline) index = checkNotNull(codec).dequeueInputBuffer(10_000)
                    check(index >= 0) { "Timed out finishing DVR audio input" }
                    checkNotNull(codec).queueInputBuffer(index, 0, 0,
                        samplesSent * 1_000_000L / RATE, MediaCodec.BUFFER_FLAG_END_OF_STREAM)
                    eosQueued = true
                } catch (e: Exception) {
                    failed = true
                    Log.w("fpvDROID", "DVR: audio EOS failed", e)
                }
            }
        }
    }

    override fun close() {
        stopInput()
        // EOS may still be waiting for an encoder input slot. Never release the codec underneath that worker.
        eosWorker?.join(EOS_TIMEOUT_MS + 250)
        if (eosWorker?.isAlive == true) {
            eosWorker?.interrupt()
            eosWorker?.join(1000)
        }
        runCatching { recorder?.release() }
        recorder = null
        runCatching { codec?.stop() }
        runCatching { codec?.release() }
        codec = null
    }

    companion object {
        private const val RATE = 48_000
        private const val BLOCK = 480
        private const val FIFO_SIZE = 4_800
        private const val BIT_RATE = 128_000
        private const val START_TIMEOUT_MS = 2_000L
        private const val EOS_TIMEOUT_MS = 5_000L

        fun start(context: Context, engine: Engine, source: DvrAudioSource,
                  deviceGain: Float = 1f, vtxGain: Float = 1f): DvrAudioInput? {
            if (source == DvrAudioSource.OFF) return null
            val input = DvrAudioInput(context, engine, source, deviceGain.coerceIn(0f, 2f), vtxGain.coerceIn(0f, 2f))
            return try {
                input.start()
                input
            } catch (e: Exception) {
                input.close()
                Log.w("fpvDROID", "DVR: cannot start audio source $source", e)
                null
            }
        }
    }
}
