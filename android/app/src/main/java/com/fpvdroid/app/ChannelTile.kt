package com.fpvdroid.app

import android.animation.ValueAnimator
import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Canvas
import android.graphics.Bitmap
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Path
import android.graphics.Rect
import android.graphics.RectF
import android.view.View
import android.widget.TextView
import kotlin.math.cos
import kotlin.math.max
import kotlin.math.min
import kotlin.math.sin

/**
 * How good a channel is to use ([Rating]), [size] px across in the middle of [cx], [cy]: a star on the best, a dot on one
 * that Wi-Fi or digital video is on, nothing on the others. [onLight]: this much of the way to a white ground under it (0..1).
 */
fun drawMark(c: Canvas, paint: Paint, rating: Rating, cx: Float, cy: Float, size: Float, onLight: Float = 0f) {
    paint.style = Paint.Style.FILL
    when (rating) {
        Rating.BEST -> {
            paint.color = Skin.mix(Skin.ACCENT, Skin.ACCENT_ON_LIGHT, onLight)
            val star = Path()
            for (i in 0 until 10) {
                val r = size / 2 * if (i % 2 == 0) 1.08f else 0.48f
                val a = Math.PI * (i / 5.0 - 0.5)
                val x = cx + r * cos(a).toFloat()
                val y = cy + r * sin(a).toFloat()
                if (i == 0) star.moveTo(x, y) else star.lineTo(x, y)
            }
            star.close()
            c.drawPath(star, paint)
        }
        Rating.TAKEN -> {
            paint.color = Skin.mix(Skin.WARN, Skin.WARN_ON_LIGHT, onLight)
            c.drawCircle(cx, cy, size * 0.36f, paint)
        }
        Rating.FAIR -> {}
    }
}

/** What a mark on the channels' tiles means ([drawMark]): the mark, and [words] beside it. */
@SuppressLint("ViewConstructor", "AppCompatCustomView")
class MarkLabel(ctx: Context, private val rating: Rating, words: String) : TextView(ctx) {
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG)

    init {
        asLabel(words, 12.5f, Skin.TEXT_2)
        maxLines = 1
        setPadding(dpi(17f), 0, 0, 0)
    }

    override fun onDraw(c: Canvas) {
        super.onDraw(c)
        drawMark(c, paint, rating, dp(6f), height / 2f, dp(11f))
    }
}

/**
 * One channel in the picker: its name with a mark for how good it is to use ([rating]), its frequency, and signal bars when
 * a scan found video on it.
 */
class ChannelTile(ctx: Context) : View(ctx) {
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val name = Paint(Paint.ANTI_ALIAS_FLAG).apply { typeface = Skin.MEDIUM; textSize = sp(19f) }
    private val freq = Paint(Paint.ANTI_ALIAS_FLAG).apply { typeface = Skin.REGULAR; textSize = sp(11.5f) }
    private val box = RectF()
    private val nameBox = RectF()
    private val freqBox = RectF()
    private val barsBox = RectF()
    private val clipPath = Path()
    private val imageSrc = Rect()
    private val image = Paint(Paint.ANTI_ALIAS_FLAG or Paint.FILTER_BITMAP_FLAG)
    private var _snapshot: Bitmap? = null
    var snapshot: Bitmap?
        get() = _snapshot
        set(v) { if (_snapshot !== v) { _snapshot = v; updateLabelTextSizes(); invalidate() } }
    private var sel = 0f
    private var anim: ValueAnimator? = null

    var channel: Channel? = null
        set(v) { field = v; describe(); invalidate() }
    var rating = Rating.FAIR
        set(v) { if (field != v) { field = v; describe(); invalidate() } }
    var bars = 0
        set(v) { if (field != v) { field = v; invalidate() } }
    var chosen = false
        set(v) {
            if (field == v) return
            field = v
            isSelected = v
            anim?.cancel()
            val to = if (v) 1f else 0f
            if (!isLaidOut) { sel = to; invalidate(); return }
            anim = ValueAnimator.ofFloat(sel, to).apply {
                duration = 160
                addUpdateListener { sel = it.animatedValue as Float; invalidate() }
                start()
            }
        }

    init { isClickable = true; isFocusable = true }

    private fun updateLabelTextSizes() {
        if (_snapshot == null) {
            name.textSize = sp(19f)
            freq.textSize = sp(11.5f)
        } else {
            name.textSize = min(sp(16f), height * 0.32f)
            freq.textSize = min(sp(11.5f), height * 0.25f)
        }
    }

    override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) {
        super.onSizeChanged(w, h, oldw, oldh)
        updateLabelTextSizes()
    }

    /** For a screen reader: "R4, 5769 megahertz", and what the mark says. */
    private fun describe() {
        val name = channel?.let { context.getString(R.string.a11y_channel, it.name, it.mhz) }
        val mark = when (rating) {
            Rating.BEST -> R.string.channel_best
            Rating.TAKEN -> R.string.channel_taken
            Rating.FAIR -> null
        }
        contentDescription = if (name == null || mark == null) name
            else context.getString(R.string.a11y_noted, name, context.getString(mark))
    }

    override fun onMeasure(w: Int, h: Int) = setMeasuredDimension(resolveSize(dpi(120f), w), resolveSize(dpi(60f), h))

    override fun onDraw(c: Canvas) {
        val ch = channel ?: return
        val r = dp(14f)
        val inset = dp(0.75f)
        box.set(inset, inset, width - inset, height - inset)

        // Transparent channel surface: the live FPV image remains visible behind the picker.
        paint.style = Paint.Style.FILL
        paint.color = if (isPressed) Color.argb(28, 255, 255, 255) else Color.TRANSPARENT
        c.drawRoundRect(box, r, r, paint)

        val bitmap = _snapshot
        if (bitmap != null) {
            c.save()
            clipPath.reset()
            clipPath.addRoundRect(box, r, r, Path.Direction.CW)
            c.clipPath(clipPath)
            image.alpha = if (sel > 0.5f) 155 else 235
            val destinationAspect = box.width() / box.height().coerceAtLeast(1f)
            val sourceAspect = bitmap.width.toFloat() / bitmap.height.coerceAtLeast(1)
            if (sourceAspect > destinationAspect) {
                val cropWidth = (bitmap.height * destinationAspect).toInt().coerceIn(1, bitmap.width)
                val leftCrop = (bitmap.width - cropWidth) / 2
                imageSrc.set(leftCrop, 0, leftCrop + cropWidth, bitmap.height)
            } else {
                val cropHeight = (bitmap.width / destinationAspect).toInt().coerceIn(1, bitmap.height)
                val topCrop = (bitmap.height - cropHeight) / 2
                imageSrc.set(0, topCrop, bitmap.width, topCrop + cropHeight)
            }
            c.drawBitmap(bitmap, imageSrc, box, image)
            paint.color = Color.argb(48, 0, 0, 0)
            c.drawRoundRect(box, r, r, paint)
            c.restore()
        }

        val left = if (bitmap != null) dp(8f) else dp(14f)
        val nameBaseline = if (bitmap != null) height * 0.38f else height / 2f + dp(1f)
        val freqBaseline = if (bitmap != null) height * 0.82f else height / 2f + dp(17f)
        name.color = Color.WHITE
        freq.color = Color.WHITE
        val nameMetrics = name.fontMetrics
        val freqMetrics = freq.fontMetrics
        val nameRight = left + name.measureText(ch.name) + dp(26f)
        nameBox.set(left - dp(3f), max(0f, nameBaseline + nameMetrics.ascent - dp(3f)),
            min(width - dp(3f), nameRight), min(height.toFloat(), nameBaseline + nameMetrics.descent + dp(3f)))
        val freqText = "${ch.mhz}"
        freqBox.set(left - dp(3f), max(0f, freqBaseline + freqMetrics.ascent - dp(3f)),
            min(width - dp(3f), left + freq.measureText(freqText) + dp(5f)),
            min(height.toFloat(), freqBaseline + freqMetrics.descent + dp(3f)))
        paint.color = Color.argb(155, 8, 11, 15)
        c.drawRoundRect(nameBox, dp(5f), dp(5f), paint)
        c.drawRoundRect(freqBox, dp(5f), dp(5f), paint)
        c.drawText(ch.name, left, nameBaseline, name)
        drawMark(c, paint, rating, left + name.measureText(ch.name) + dp(13f),
            nameBaseline - name.textSize * 0.36f, dp(11f))
        c.drawText(freqText, left, freqBaseline, freq)

        val barsRight = width - dp(13f)
        val barsBottom = if (bitmap != null) height - dp(13f) else height / 2f + dp(8f)
        barsBox.set(barsRight - dp(28f), barsBottom - dp(19f), barsRight + dp(6f), barsBottom + dp(5f))
        paint.color = Color.argb(155, 8, 11, 15)
        c.drawRoundRect(barsBox, dp(7f), dp(7f), paint)
        drawBars(c, paint, barsRight, barsBottom, dp(3.2f), bars,
            Skin.ACCENT, Skin.FILL_STRONG)

        paint.style = Paint.Style.STROKE
        paint.strokeWidth = dp(1f)
        paint.color = Skin.mix(Skin.STROKE, Color.TRANSPARENT, sel)
        c.drawRoundRect(box, r, r, paint)
    }

    override fun drawableStateChanged() {
        super.drawableStateChanged()
        invalidate()
    }
}
