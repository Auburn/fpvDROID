package com.fpvdroid.app

import android.animation.ValueAnimator
import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapShader
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.LinearGradient
import android.graphics.Matrix
import android.graphics.Paint
import android.graphics.Path
import android.graphics.RectF
import android.graphics.Shader
import android.view.View
import android.widget.TextView
import kotlin.math.cos
import kotlin.math.max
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
 * One channel in the picker: its name with a mark for how good it is to use ([rating]), its frequency, and when a scan found
 * video on it, signal bars and a picture of it ([still]) behind them all. The one [chosen] is white; over a picture it has a
 * white edge instead.
 */
class ChannelTile(ctx: Context) : View(ctx) {
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val name = Paint(Paint.ANTI_ALIAS_FLAG).apply { typeface = Skin.MEDIUM; textSize = sp(19f) }
    private val freq = Paint(Paint.ANTI_ALIAS_FLAG).apply { typeface = Skin.REGULAR; textSize = sp(11.5f) }
    private val box = RectF()
    private val picture = Paint(Paint.ANTI_ALIAS_FLAG or Paint.FILTER_BITMAP_FLAG)
    private val shade = Paint()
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

    /** Fills the tile, its middle where the shapes differ. */
    var still: Bitmap? = null
        set(v) { if (field !== v) { field = v; placeStill(); invalidate() } }

    init { isClickable = true; isFocusable = true }

    override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) = placeStill()

    private fun placeStill() {
        val b = still ?: return
        val scale = max(width.toFloat() / b.width, height.toFloat() / b.height)
        picture.shader = BitmapShader(b, Shader.TileMode.CLAMP, Shader.TileMode.CLAMP).apply {
            setLocalMatrix(Matrix().apply {
                setScale(scale, scale)
                postTranslate((width - b.width * scale) / 2, (height - b.height * scale) / 2)
            })
        }
        // dark under the words and the bars, clear between them
        shade.shader = LinearGradient(0f, 0f, width.toFloat(), 0f,
            intArrayOf(Color.argb(200, 0, 0, 0), Color.argb(40, 0, 0, 0), Color.argb(40, 0, 0, 0), Color.argb(200, 0, 0, 0)),
            floatArrayOf(0.25f, 0.5f, 0.6f, 0.82f), Shader.TileMode.CLAMP)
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
        val still = still
        val white = if (still == null) sel else 0f   // how much of the ground is: over a picture, none
        val edge = dp(if (still == null) 1f else 1f + 2f * sel)
        val inset = max(dp(0.75f), edge / 2)
        box.set(inset, inset, width - inset, height - inset)
        paint.style = Paint.Style.FILL
        paint.color = Skin.mix(if (isPressed) Skin.FILL_STRONG else Skin.FILL, Color.argb(235, 255, 255, 255), white)
        if (still != null) {
            c.drawRoundRect(box, r, r, picture)
            c.drawRoundRect(box, r, r, shade)
        }
        if (still == null || isPressed) c.drawRoundRect(box, r, r, paint)
        paint.style = Paint.Style.STROKE
        paint.strokeWidth = edge
        paint.color = Skin.mix(Skin.STROKE, if (still == null) Color.TRANSPARENT else Color.WHITE, sel)
        c.drawRoundRect(box, r, r, paint)
        paint.style = Paint.Style.FILL
        val left = dp(14f)
        name.color = Skin.mix(Skin.TEXT, Skin.ON_LIGHT, white)
        freq.color = Skin.mix(if (still == null) Skin.TEXT_2 else Skin.TEXT, Color.argb(170, 16, 18, 22), white)
        val mid = height / 2f
        c.drawText(ch.name, left, mid + dp(1f), name)
        drawMark(c, paint, rating, left + name.measureText(ch.name) + dp(13f), mid + dp(1f) - name.textSize * 0.36f, dp(11f), white)
        c.drawText("${ch.mhz}", left, mid + dp(17f), freq)
        drawBars(c, paint, width - dp(13f), mid + dp(8f), dp(3.2f), bars,
            Skin.mix(Skin.ACCENT, Skin.ACCENT_ON_LIGHT, white), Skin.mix(Skin.FILL_STRONG, Color.argb(50, 0, 0, 0), white))
    }

    override fun drawableStateChanged() {
        super.drawableStateChanged()
        invalidate()
    }
}
