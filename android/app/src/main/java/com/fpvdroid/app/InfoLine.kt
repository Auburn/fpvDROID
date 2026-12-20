package com.fpvdroid.app

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Canvas
import android.graphics.ColorFilter
import android.graphics.Paint
import android.graphics.PixelFormat
import android.graphics.RectF
import android.graphics.drawable.Drawable
import android.os.SystemClock
import android.text.Layout
import android.text.SpannableString
import android.text.Spanned
import android.text.format.DateUtils
import android.text.style.ForegroundColorSpan
import android.text.style.RelativeSizeSpan
import android.view.View
import android.view.ViewGroup
import android.widget.TextView
import java.util.Locale
import kotlin.math.abs
import kotlin.math.ceil
import kotlin.math.floor
import kotlin.math.min
import kotlin.math.roundToInt

/** A rectangle on the screen, px from its top left. */
internal data class Box(val left: Float, val top: Float, val right: Float, val bottom: Float)

/**
 * Where the picture lies on a screen of [w] x [h] px, shown once (no goggles) at [aspect] by [fit] and [scale]: as the
 * native screen lays it out (layout() in native/render/video_renderer.cpp). It may reach past the screen (Crop, a
 * size over 100 %).
 */
internal fun pictureBox(w: Float, h: Float, aspect: Float, fit: Int, scale: Float): Box {
    var pw = w
    var ph = h
    if (fit != Settings.STRETCH && w > 0 && h > 0 && aspect > 0) {
        val screenWider = w / h > aspect
        // Fit: the screen's short side limits the picture; Crop: its long side does
        if ((fit == Settings.FIT) == screenWider) pw = h * aspect else ph = w / aspect
    }
    pw *= scale
    ph *= scale
    return Box((w - pw) / 2, (h - ph) / 2, (w + pw) / 2, (h + ph) / 2)
}

/**
 * Where the info section lies ([InfoLine]): on the screen's black beside the picture, wherever the bars it leaves are
 * large enough; over the picture's foot only where there are none.
 */
internal sealed interface InfoPlace {
    /** Both bars beside the picture, [left] and [right] px wide: the channel's column in the one, the link's in the other. */
    data class Split(val left: Int, val right: Int) : InfoPlace

    /** One bar beside the picture, [width] px wide (the left one, or with [right] the right one): both columns in it. */
    data class Side(val width: Int, val right: Boolean) : InfoPlace

    /**
     * A line along the foot of the screen, [height] px high: in the bar under the picture (as much of it as a line
     * takes), or over the picture's foot where no bar holds it.
     */
    data class Foot(val height: Int) : InfoPlace

    companion object {
        /** A line takes a bar this high (dp): its words. A column takes one this wide. */
        const val FOOT_MIN_DP = 24f
        const val SIDE_MIN_DP = 60f

        /**
         * The place on a screen of [w] x [h] px ([density]: px a dp) whose picture is at [picture], clear of a camera
         * cutout's share of the screen's ends and foot ([cutLeft], [cutRight], [cutBottom], px).
         *
         * Both bars beside the picture where both are wide enough; else a line under it where that bar is high
         * enough; else both columns in the one bar beside it that is wide enough (a cutout takes the other); else the
         * line over the picture.
         */
        fun of(w: Int, h: Int, picture: Box, cutLeft: Int, cutRight: Int, cutBottom: Int, density: Float): InfoPlace {
            // (rounded down: not a pixel of the section on the picture)
            val foot = floor(h - picture.bottom).toInt() - cutBottom
            val left = floor(picture.left).toInt() - cutLeft
            val right = floor(w - picture.right).toInt() - cutRight
            val line = (InfoLine.ROW_DP * density).roundToInt()
            val side = SIDE_MIN_DP * density
            return when {
                left >= side && right >= side -> Split(left, right)
                foot >= FOOT_MIN_DP * density -> Foot(min(foot, line))
                left >= side -> Side(left, right = false)
                right >= side -> Side(right, right = true)
                else -> Foot(line)
            }
        }
    }
}

/**
 * What the info section keeps clear of, px: a camera cutout's share of the screen's ends ([cutLeft], [cutRight]) and of
 * its foot ([cutBottom]), and the status line's row along the top ([top]: a column without the Record button stops
 * under it; the button is level with the row's top, [statusTop], and the status line ends short of it).
 */
internal data class InfoFrame(val cutLeft: Int = 0, val cutRight: Int = 0, val cutBottom: Int = 0, val top: Int = 0,
                              val statusTop: Int = 0)

/**
 * The info section of the picture while it fills the screen (the menu closed): what is watched and how well it
 * arrives, in a few figures ([WatchInfo]), in two groups, and the Record button ([RecordButton]) with, while a clip
 * runs, its time. The channel's: its name, frequency, the VTX's measured offset from it and the picture's format, then
 * the phone's battery and heat. The link's: each antenna's signal, how much of the picture and of the adapter's stream
 * arrives, the processing's load, the gain, and the rate where it fell back. A figure that is not as it should be
 * turns amber, or red ([Levels]).
 *
 * It keeps to the screen's black ([InfoPlace]): the channel's column up from the foot of the left bar, the link's up
 * from the foot of the right bar against the screen's edge; all in one bar where a cutout leaves only one; or a line
 * under the picture, the channel's figures from the screen's left edge and the link's to its right edge, the same gaps
 * within each group on every screen and what room is over between them. A picture that fills the screen has the line
 * over its foot. The Record button and its time are at the top right, level with the status line, which ends short of
 * it (MenuView): in the right bar, or with a line over the picture's corner.
 *
 * Nothing moves as the figures change. Each has its place for as long as the section is up, as large as the figure's
 * widest value (its template: the digits all of one width, "tnum") or as it has been, whichever is the more, and a
 * figure that goes (the offset no longer measured, the format with no picture locked, the rate back at 40 MS/s) leaves
 * its place empty. The figures the watch may have hold theirs from the start ([Figure.always]: the rate an analog
 * watch's only, an HDZero watch never falling back), the rest (the second antenna, the gain while automatic: there or
 * not from the watch's start) from when they first come; and the places are laid out afresh each time the section
 * comes. (A value on the right grows to the left, from the screen's edge.) Where there is not room for every
 * figure, the one of the highest rank gives way, and so on (gain, the format, load, heat, battery, the offset ...: the
 * antennas, the picture's share and the channel go last).
 *
 * It lies over the whole screen, but only the Record button takes a touch: anywhere else a tap is a tap on the picture.
 * With goggles on there is no section, nor its button: it would lie across the two eyes' pictures, half in each. (A
 * clip is then started and saved by Auto-record, or before the goggles are put on.)
 */
@SuppressLint("ViewConstructor")
internal class InfoLine(ctx: Context, onRecord: () -> Unit) : ViewGroup(ctx) {
    /**
     * A figure: whether it is the link's ([link]: on the right, in its column or the line), its [rank] (the highest
     * gives way first), whether the watch may have it ([always]: its place is held from the start), and its widest words
     * ([template]; null: none known, its place is as large as it has been).
     */
    private class Figure(val view: TextView, val link: Boolean, val rank: Int, val always: () -> Boolean,
                         val template: () -> String?)

    private val all = ArrayList<Figure>()
    private var hdzero = false   // the watch's: the signal's figure is HDZero's corrupt blocks, else analog's lock

    private fun str(id: Int, vararg args: Any) = context.getString(id, *args)

    private fun figure(link: Boolean, rank: Int, always: () -> Boolean = { true }, size: Float = TEXT_SP,
                       medium: Boolean = false, template: () -> String?): TextView =
        label(context, "", size, Skin.TEXT, medium).overPicture().also {
            it.visibility = GONE
            it.maxLines = 2
            it.fontFeatureSettings = "tnum"   // every digit one width: a number that changes keeps its length
            all += Figure(it, link, rank, always, template)
            addView(it)
        }

    // the channel's, top down, and the phone's under it
    val channel = figure(link = false, rank = 0, size = CHANNEL_SP, medium = true) { "W8" }
    val mhz = figure(link = false, rank = 5) { str(R.string.mhz, 5888) }
    val offset = figure(link = false, rank = 7) { str(R.string.info_offset, "\u22128.8") }
    val format = figure(link = false, rank = 11) { null }
    // (a place as wide as the figure mostly is: one wider, such as a full battery, widens it from the start)
    val battery = figure(link = false, rank = 8) { str(R.string.info_battery, 88) }
    val heat = figure(link = false, rank = 9) { str(R.string.info_heat, 88.0) }
    // the link's, top down
    val antennaA = figure(link = true, rank = 1) { str(R.string.info_antenna_a, 88.0) }
    val antennaB = figure(link = true, rank = 2, always = { false }) { str(R.string.info_antenna_b, 88.0) }
    val signal = figure(link = true, rank = 3) {
        if (hdzero) str(R.string.info_corrupt, "88") else str(R.string.info_lock, 100)
    }
    val usb = figure(link = true, rank = 4) { str(R.string.info_usb, 100) }
    val load = figure(link = true, rank = 10) { str(R.string.info_load, 88) }
    // (its place held from the start, for analog: it comes in the middle of a flight, if at all; an HDZero watch is at 40
    // MS/s whatever, and has none)
    val rate = figure(link = true, rank = 6, always = { !hdzero }) { str(R.string.info_rate, 88) }
    val gain = figure(link = true, rank = 12, always = { false }) { str(R.string.info_gain, 88) }

    /** Every figure, in its order: the channel's, then the link's. */
    val figures: List<TextView> = all.map { it.view }

    // The two groups: the channel's, the link's; and the link's as the line has them, the rate's place first (an analog
    // watch holds it, and mostly has nothing in it: next to the gap in the middle, where its blank is not seen)
    private val channelSide = all.filter { !it.link }
    private val linkSide = all.filter { it.link }
    private val linkInLine = linkSide.sortedBy { it.view !== rate }

    /** How long the clip under way has run, under the Record button. */
    val time = label(ctx, "", TEXT_SP, Skin.TEXT).overPicture().apply {
        visibility = GONE
        maxLines = 1
        fontFeatureSettings = "tnum"
        addView(this)
    }
    val record = RecordButton(ctx).apply {
        setOnClickListener { onRecord() }
        addView(this)
    }
    private val glyph = BatteryGlyph().also {
        it.setBounds(0, 0, dpi(17f), dpi(8.5f))
        battery.setCompoundDrawablesRelative(it, null, null, null)
        battery.compoundDrawablePadding = dpi(5f)
    }

    private var place: InfoPlace = InfoPlace.Foot(dpi(ROW_DP))
    private var frame = InfoFrame()
    // While the section is up: the figures that have a place (from the start, or since they came), each place's size
    // (px: as large as its figure has been, or its template, whichever is the more), and those with no room
    private val held = HashSet<View>()
    private val slotW = HashMap<View, Int>()
    private val slotH = HashMap<View, Int>()
    private val dropped = HashSet<View>()
    private var shown = false   // showing, or coming

    init {
        alpha = 0f
        visibility = INVISIBLE
    }

    /** Laid out for [to] within [frame] from the next layout on, its places afresh. */
    fun place(to: InfoPlace, frame: InfoFrame) {
        if (to == place && frame == this.frame) return
        place = to
        this.frame = frame
        // a figure on two lines in a narrow column keeps to the screen's edge: the link's column's, or the right bar's
        // (a line's figures are on one line each)
        for (f in all) {
            val end = when (to) {
                is InfoPlace.Split -> f.link
                is InfoPlace.Side -> to.right
                is InfoPlace.Foot -> false
            }
            f.view.gravity = if (end) android.view.Gravity.END else android.view.Gravity.START
        }
        forget()
        requestLayout()
    }

    /** The places start again (the section comes, or goes elsewhere). */
    private fun forget() {
        held.clear()
        slotW.clear()
        slotH.clear()
        dropped.clear()
    }

    /** What [st] has for the section, with the menu closed; with it open, or with [goggles] on, the section is away. */
    fun render(st: MenuState, menuOpen: Boolean, goggles: Boolean) {
        val want = !menuOpen && !goggles
        // (also while it is away: the button is right the moment the section comes)
        record.state = st.record
        record.visibility = if (st.record == RecordState.Off) GONE else VISIBLE
        if (want) {
            showFigures(st.info)
            val since = (st.record as? RecordState.Recording)?.since
            time.say(since?.let { DateUtils.formatElapsedTime((SystemClock.elapsedRealtime() - it).coerceAtLeast(0) / 1000) })
        }
        show(want)
    }

    private fun showFigures(info: WatchInfo?) {
        if (info != null) hdzero = info.hdzero
        channel.say(info?.channel)
        mhz.say(info?.let { str(R.string.mhz, it.mhz) }, Skin.TEXT_2)
        offset.say(info?.offsetMhz?.let { str(R.string.info_offset, signed(it)) }, Skin.TEXT_2, info?.offsetMhz?.let(Levels::offset))
        format.say(info?.format, Skin.TEXT_2)
        // Best: the antenna in use stands out from the one waiting
        antennaA.say(info?.snrA?.let { str(R.string.info_antenna_a, it) }, if (info?.using == 1) Skin.TEXT_3 else Skin.TEXT)
        antennaB.say(info?.snrB?.let { str(R.string.info_antenna_b, it) }, if (info?.using == 0) Skin.TEXT_3 else Skin.TEXT)
        // an analog picture's lines in sync, or an HDZero picture's blocks received corrupt
        val lock = info?.lock
        val corrupt = info?.corrupt
        signal.say(lock?.let { str(R.string.info_lock, it) } ?: corrupt?.let { str(R.string.info_corrupt, percent(it)) },
            level = lock?.let(Levels::lock) ?: corrupt?.let(Levels::corrupt))
        usb.say(info?.usb?.let { str(R.string.info_usb, it) }, level = info?.usb?.let(Levels::usb))
        val p = info?.phone
        battery.say(p?.batteryPct?.let { str(R.string.info_battery, it) }, Skin.TEXT_2, p?.batteryPct?.let(Levels::battery))
        battery.contentDescription = p?.batteryPct?.let { str(R.string.a11y_battery, it) }
        glyph.level = (p?.batteryPct ?: 0) / 100f
        glyph.color = battery.currentTextColor
        heat.say(p?.batteryC?.let { str(R.string.info_heat, it) }, Skin.TEXT_2, p?.let(Levels::heat))
        load.say(info?.load?.let { str(R.string.info_load, it) }, level = info?.load?.let(Levels::load))
        gain.say(info?.gainDb?.let { str(R.string.info_gain, it) })
        rate.say(info?.fallbackMsps?.let { str(R.string.info_rate, it) }, level = Level.LOW)
    }

    /** The link's figures, whose names ("Lock", "USB") are smaller than their numbers ([styled]). */
    private fun named(v: View) = all.any { it.view === v && it.link }

    /** [words] ([color] as it is, amber or red by [level]), their unit (and name) as [styled] has it; none: the figure goes. */
    private fun TextView.say(words: String?, color: Int = Skin.TEXT, level: Level? = null) {
        val c = when (level) {
            Level.BAD -> Skin.ERROR
            Level.LOW -> Skin.WARN
            else -> color
        }
        // (the unit's colour is the figure's: styled again when that changes)
        if (words != null && (text.toString() != words || currentTextColor != c)) text = styled(words, c, named(this))
        visibility = if (words == null) GONE else VISIBLE
        if (currentTextColor != c) setTextColor(c)
    }

    /** In as the menu closes, with it, its places afresh; away at once as the menu opens (its card comes up there). */
    private fun show(want: Boolean) {
        if (want == shown) return
        shown = want
        animate().cancel()
        if (want) {
            forget()
            requestLayout()
            visibility = VISIBLE
            animate().alpha(1f).setDuration(MenuView.CLOSE_MS).start()
        } else {
            alpha = 0f
            visibility = INVISIBLE
        }
    }

    // ------------------------------------------------------------------------------------------ layout
    private fun View.on() = visibility != GONE
    private fun Figure.placed() = always() || view in held
    /** Of [figs], those with a place and room for it. */
    private fun laid(figs: List<Figure>) = figs.filter { it.placed() && it.view !in dropped }
    private val disc get() = dpi(RecordButton.DISC_DP)
    private val spare get() = dpi((RecordButton.SIZE_DP - RecordButton.DISC_DP) / 2)   // round the disc, in its touch target
    private val stack get() = dpi(STACK_GAP_DP)
    private fun width(v: View) = slotW[v] ?: 0
    private fun height(v: View) = slotH[v] ?: 0

    /** A column's width for its words, in a bar [bar] px wide. */
    private fun columnWidth(bar: Int) = (bar - dpi(SIDE_PAD_DP) - dpi(SIDE_GAP_DP)).coerceAtLeast(0)

    /** The bar a figure's column is in. */
    private fun bar(p: InfoPlace, f: Figure) = when (p) {
        is InfoPlace.Split -> if (f.link) p.right else p.left
        is InfoPlace.Side -> p.width
        is InfoPlace.Foot -> 0
    }

    /** How wide [words] are in [v] (its size, its digits, its unit and name as [styled] has them, its battery sign). */
    private fun widthOf(v: TextView, words: String) =
        ceil(Layout.getDesiredWidth(styled(words, v.currentTextColor, named(v)), v.paint)).toInt() + v.totalPaddingLeft +
            v.totalPaddingRight

    /** A line of [v]'s words, px high. */
    private fun lineOf(v: TextView) = v.paint.fontMetricsInt.let { it.descent - it.ascent }

    override fun onMeasure(wSpec: Int, hSpec: Int) {
        val w = MeasureSpec.getSize(wSpec)
        val h = MeasureSpec.getSize(hSpec)
        setMeasuredDimension(w, h)
        val free = MeasureSpec.makeMeasureSpec(0, MeasureSpec.UNSPECIFIED)
        val p = place
        for (f in all) {
            val v = f.view
            if (v.on()) held += v
            if (!f.placed()) continue
            val room = if (p is InfoPlace.Foot) Int.MAX_VALUE else columnWidth(bar(p, f))
            if (v.on()) v.measure(if (p is InfoPlace.Foot) free else MeasureSpec.makeMeasureSpec(room, MeasureSpec.AT_MOST), free)
            val widest = f.template()?.let { widthOf(v, it) } ?: 0
            val lines = if (widest > room) 2 else 1
            slotW[v] = maxOf(width(v), if (v.on()) v.measuredWidth else 0, min(widest, room))
            slotH[v] = maxOf(height(v), if (v.on()) v.measuredHeight else 0, lines * lineOf(v))
        }
        time.measure(free, free)
        slotH[time] = maxOf(height(time), if (time.on()) time.measuredHeight else 0, lineOf(time))
        val touch = MeasureSpec.makeMeasureSpec(dpi(RecordButton.SIZE_DP), MeasureSpec.EXACTLY)
        record.measure(touch, touch)
        fit(w, h)
    }

    /** The figures that have no room, highest rank first, into [dropped]. */
    private fun fit(w: Int, h: Int) {
        dropped.clear()
        when (place) {
            is InfoPlace.Split -> {
                fitColumn(channelSide, h, record = false)
                fitColumn(linkSide, h, record = true)
            }
            is InfoPlace.Side -> fitColumn(all, h, record = true)
            is InfoPlace.Foot -> while (lineWidth() > w) dropped += laid(all).maxByOrNull { it.rank }?.view ?: break
        }
    }

    /** [figs] up from the foot of a bar, under the status line's row, or with [record] under the Record button's. */
    private fun fitColumn(figs: List<Figure>, h: Int, record: Boolean) {
        val room = h - frame.cutBottom - dpi(SIDE_PAD_DP) - if (record) recordBottom() else frame.top
        while (columnHeight(figs) > room) dropped += laid(figs).maxByOrNull { it.rank }?.view ?: break
    }

    /** Where the Record button's place at the top of its bar ends: its disc, its time under it, the gap after. */
    private fun recordBottom() = frame.statusTop + disc + dpi(TIME_GAP_DP) + height(time) + dpi(RECORD_GAP_DP)

    /** Where the Record button's disc is across a screen [w] px wide, at the top (the status line ends short of it). */
    fun recordAtTop(w: Int): IntRange {
        val left = frame.cutLeft + dpi(SIDE_PAD_DP)
        val right = w - frame.cutRight - dpi(SIDE_PAD_DP)
        val p = place
        return if (p is InfoPlace.Side && !p.right) left..left + disc else right - disc..right
    }

    private fun columnHeight(figs: List<Figure>): Int {
        val laid = laid(figs)
        return laid.sumOf { height(it.view) } + (laid.size - 1).coerceAtLeast(0) * stack
    }

    /** The line's two groups, with room, each in its order. */
    private fun lineGroups() = laid(channelSide) to laid(linkInLine)

    /** The space after [f] in its group of the line: after the channel's name, or a figure's. */
    private fun lineGap(f: Figure) = dpi(if (f.view === channel) CHANNEL_GAP_DP else GAP_DP)

    /** A group of the line's figures, px across: their places and the gaps between them. */
    private fun groupWidth(figs: List<Figure>) = figs.sumOf { width(it.view) } + figs.dropLast(1).sumOf { lineGap(it) }

    private fun lineWidth(): Int {
        val (left, right) = lineGroups()
        return frame.cutLeft + frame.cutRight + 2 * dpi(SIDE_PAD_DP) + groupWidth(left) + dpi(MIDDLE_DP) + groupWidth(right)
    }

    override fun onLayout(changed: Boolean, l: Int, t: Int, r: Int, b: Int) {
        val w = r - l
        val h = b - t
        for (f in all) if (!f.placed() || f.view in dropped) f.view.layout(0, 0, 0, 0)
        val pad = dpi(SIDE_PAD_DP)
        val left = frame.cutLeft + pad
        val right = w - frame.cutRight - pad
        // the words against the screen's edge: the left column's from its left, the right one's to its right
        when (val p = place) {
            is InfoPlace.Split -> {
                recordAt(right - disc)
                column(channelSide, left, end = false, h)
                column(linkSide, right, end = true, h)
            }
            is InfoPlace.Side -> {
                recordAt(if (p.right) right - disc else left)
                column(all, if (p.right) right else left, end = p.right, h)
            }
            is InfoPlace.Foot -> {
                recordAt(right - disc)
                line(p, w, h)
            }
        }
    }

    /** The Record button at the top, level with the status line, its disc from [x], and its time in the middle under it
     * ([recordBottom]). */
    private fun recordAt(x: Int) {
        val y = frame.statusTop
        record.layout(x - spare, y - spare, x + disc + spare, y + disc + spare)
        if (time.on()) {
            val tx = x + (disc - time.measuredWidth) / 2
            val ty = y + disc + dpi(TIME_GAP_DP)
            time.layout(tx, ty, tx + time.measuredWidth, ty + time.measuredHeight)
        }
    }

    /**
     * [figs] one under another, the last at the foot of the bar ([h]: the screen's height), each in its place: from
     * [edge], or with [end] to it.
     */
    private fun column(figs: List<Figure>, edge: Int, end: Boolean, h: Int) {
        var bottom = h - frame.cutBottom - dpi(SIDE_PAD_DP)
        for (f in laid(figs).asReversed()) {
            val v = f.view
            val top = bottom - height(v)
            val x = if (end) edge - v.measuredWidth else edge
            if (v.on()) v.layout(x, top, x + v.measuredWidth, top + v.measuredHeight)
            bottom = top - stack
        }
    }

    /**
     * The line, in the middle of the bar's [Foot.height] at the foot of the screen: the channel's figures from the left
     * edge, the link's to the right edge (as far in as a column is), each in its place, the same gaps within each group
     * on every screen and the room over in the middle.
     */
    private fun line(p: InfoPlace.Foot, w: Int, h: Int) {
        val foot = h - frame.cutBottom
        val cy = foot - p.height / 2
        fun at(v: View, x: Int) {
            if (!v.on()) return
            val y = cy - v.measuredHeight / 2
            v.layout(x, y, x + v.measuredWidth, y + v.measuredHeight)
        }
        val (left, right) = lineGroups()
        var x = frame.cutLeft + dpi(SIDE_PAD_DP)
        for (f in left) {
            at(f.view, x)
            x += width(f.view) + lineGap(f)
        }
        var end = w - frame.cutRight - dpi(SIDE_PAD_DP)
        for (f in right.asReversed()) {   // (each to its place's right end)
            at(f.view, end - f.view.measuredWidth)
            end -= width(f.view) + lineGap(f)
        }
    }

    companion object {
        /** A line's height (dp): its words in the middle of it at the foot, the MENU button's hint above it. A bar under
         * the picture may hold less of it. */
        const val ROW_DP = 56f
        /** The words, and the channel's name, sp. */
        const val TEXT_SP = 12.5f
        const val CHANNEL_SP = 22f
        /** Between two figures of a line, after the channel's name, and between its two groups at the least (dp): every
         * figure of an analog watch with two antennas and automatic gain fits in an unfolded foldable's, 760 dp. */
        const val GAP_DP = 12f
        const val CHANNEL_GAP_DP = 10f
        const val MIDDLE_DP = 24f
        /** A column: from the screen's edge, and from the picture; between two figures; from the Record button to its
         * time (clear of its touch target); and from the time to the figures (dp). */
        const val SIDE_PAD_DP = 12f
        const val SIDE_GAP_DP = 6f
        const val STACK_GAP_DP = 5f
        const val TIME_GAP_DP = 10f
        const val RECORD_GAP_DP = 12f

        /** A figure's units, as its words end with them (the longest first), and how much smaller and dimmer each is;
         * and how much smaller a name is. */
        private val UNITS = listOf("MS/s", "MHz", "\u00B0C", "dB", "%")
        const val UNIT_SIZE = 0.78f
        const val UNIT_DIM = 0.7f
        const val NAME_SIZE = 0.78f

        /**
         * [words] in [color], the unit they end with (dB, %, MHz, °C, MS/s) smaller than the number before it and a
         * little dimmer, in its colour: the number is what is read. With [named], the name before the number ("Lock",
         * "USB": the words up to its first digit or sign) smaller too, in the figure's colour. Words with neither are as
         * they are.
         */
        fun styled(words: String, color: Int, named: Boolean = false): CharSequence {
            val unit = UNITS.firstOrNull { words.endsWith(it) }
            val name = if (!named) 0 else words.indexOfFirst { it.isDigit() || it in "+-\u2212\u00B1<" }.coerceAtLeast(0)
            if (unit == null && name == 0) return words
            return SpannableString(words).apply {
                if (name > 0) setSpan(RelativeSizeSpan(NAME_SIZE), 0, name, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE)
                if (unit != null) {
                    val at = words.length - unit.length
                    setSpan(RelativeSizeSpan(UNIT_SIZE), at, words.length, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE)
                    val dim = Skin.alpha(color, (android.graphics.Color.alpha(color) * UNIT_DIM).roundToInt())
                    setSpan(ForegroundColorSpan(dim), at, words.length, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE)
                }
            }
        }

        /** A share (0..1) as a whole percentage, without the sign: "12"; "<1" for some that would read as none, "0" for none. */
        fun percent(share: Double): String {
            val p = share * 100
            return when {
                p <= 0 -> "0"
                p < 0.5 -> "<1"
                else -> p.roundToInt().toString()
            }
        }

        /** A signed offset to a tenth: "+1.3", "−0.4" (a minus sign), "±0.0". */
        fun signed(mhz: Double): String {
            val tenths = (mhz * 10).roundToInt()
            val digits = String.format(Locale.getDefault(), "%.1f", abs(tenths) / 10.0)
            return (if (tenths > 0) "+" else if (tenths < 0) "\u2212" else "\u00B1") + digits
        }
    }
}

/** A battery on its side, beside the battery's figure: its outline, filled to [level] (0..1), in [color]. */
private class BatteryGlyph : Drawable() {
    var level = 1f
        set(v) {
            if (field != v) { field = v; invalidateSelf() }
        }
    var color = Skin.TEXT
        set(v) {
            if (field != v) { field = v; invalidateSelf() }
        }
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val box = RectF()

    override fun draw(c: Canvas) {
        val b = bounds
        val unit = b.height() / 8.5f   // a dp, as the bounds are set
        val stroke = 1.2f * unit
        val nub = 1.6f * unit
        paint.color = color
        paint.style = Paint.Style.STROKE
        paint.strokeWidth = stroke
        box.set(b.left + stroke / 2, b.top + stroke / 2, b.right - nub - stroke / 2, b.bottom - stroke / 2)
        c.drawRoundRect(box, 1.8f * unit, 1.8f * unit, paint)
        paint.style = Paint.Style.FILL
        val cy = b.exactCenterY()
        box.set(b.right - nub, cy - 1.8f * unit, b.right.toFloat(), cy + 1.8f * unit)
        c.drawRoundRect(box, 0.6f * unit, 0.6f * unit, paint)
        val inset = stroke + 1f * unit
        val left = b.left + inset
        val right = b.right - nub - inset
        box.set(left, b.top + inset, left + (right - left) * level.coerceIn(0f, 1f), b.bottom - inset)
        c.drawRoundRect(box, 0.6f * unit, 0.6f * unit, paint)
    }

    override fun setAlpha(alpha: Int) {
        paint.alpha = alpha
        invalidateSelf()
    }

    override fun setColorFilter(filter: ColorFilter?) {
        paint.colorFilter = filter
        invalidateSelf()
    }

    @Deprecated("Deprecated in Java")
    override fun getOpacity() = PixelFormat.TRANSLUCENT
}
