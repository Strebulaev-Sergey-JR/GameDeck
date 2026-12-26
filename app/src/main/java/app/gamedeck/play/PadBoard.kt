package app.gamedeck.play

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.Path
import android.view.View
import app.gamedeck.R
import app.gamedeck.themed
import kotlin.math.abs
import kotlin.math.hypot
import kotlin.math.roundToInt

/** The brushes every control is painted with, as visible as the player wants them. */
class PadLook(context: Context, opacity: Int) {
    val unit = context.resources.displayMetrics.density
    private val accent = context.themed(R.attr.accent) and 0x00FFFFFF

    /** The words on the mouse's buttons, in the order of their presses. */
    private val mouse = context.resources.getStringArray(R.array.mouse_labels)

    val fill = Paint(Paint.ANTI_ALIAS_FLAG)
    val lit = Paint(Paint.ANTI_ALIAS_FLAG)
    val edge = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        strokeWidth = 1.5f * unit
    }
    val chosen = Paint(edge).apply {
        strokeWidth = 3 * unit
        color = accent or (0xFF shl 24)
    }
    val text = Paint(Paint.ANTI_ALIAS_FLAG).apply { textAlign = Paint.Align.CENTER }

    var opacity = 0
        set(value) {
            field = value
            fun faded(alpha: Int) = (alpha * value / PadLayout.OPACITY).coerceIn(0, 255) shl 24
            fill.color = 0x101820 or faded(0x59)
            lit.color = accent or faded(0x99)
            edge.color = 0xFFFFFF or faded(0x80)
            text.color = 0xFFFFFF or faded(0xD2)
        }

    init {
        this.opacity = opacity
    }

    fun label(press: Press): String =
        press.label.ifEmpty { mouse[press.index - Press.of("MOUSE_LEFT")!!.index] }
}

/**
 * One control as it is drawn. It paints itself again only when what it shows has changed, and only
 * its own place on the screen; the knob of a stick goes with its finger.
 */
@SuppressLint("ViewConstructor")
class PadPart(context: Context, private val look: PadLook, control: Control) : View(context) {
    var control = control
        set(value) {
            field = value
            press = if (value.kind == Control.Kind.BUTTON) Press.of(value.does) else null
            steer = if (value.kind == Control.Kind.BUTTON) null else Steer.of(value.does)
            name = press?.let(look::label) ?: ""
            invalidate()
        }

    var press: Press? = null
        private set
    var steer: Steer? = null
        private set
    private var name = ""

    /** How many fingers hold a button. */
    var held = 0

    /** When the first of them came, and whether it came down near an edge of the screen. */
    var heldSince = 0L
    var fromEdge = false

    /** The finger that holds a stick or a directional pad, or -1. */
    var finger = -1

    /** The directions held: 1 up, 2 right, 4 down, 8 left. */
    var directions = 0

    /** Where the knob of a stick is, from the middle of the stick: under the finger that holds it. */
    var knobX = 0f
    var knobY = 0f

    /** Marked by the editor. */
    var chosen = false
        set(value) {
            field = value
            invalidate()
        }

    init {
        this.control = control
    }

    /** How far a point is from this control's edge; inside it is less than nothing. */
    fun distance(x: Float, y: Float): Float {
        val round = minOf(width, height) / 2f
        val aside = maxOf(0f, abs(x - (left + right) / 2f) - (width / 2f - round))
        val above = maxOf(0f, abs(y - (top + bottom) / 2f) - (height / 2f - round))
        return hypot(aside, above) - round
    }

    private val arrow = Path()

    override fun onSizeChanged(width: Int, height: Int, oldWidth: Int, oldHeight: Int) {
        val size = width * 0.085f
        arrow.rewind()
        arrow.moveTo(0f, -size * 0.9f)
        arrow.lineTo(size, size * 0.8f)
        arrow.lineTo(-size, size * 0.8f)
        arrow.close()
    }

    override fun onDraw(canvas: Canvas) {
        when (control.kind) {
            Control.Kind.BUTTON -> button(canvas)
            Control.Kind.STICK -> stick(canvas)
            Control.Kind.CROSS -> cross(canvas)
        }
    }

    private fun body(canvas: Canvas, brush: Paint) {
        val inset = brush.strokeWidth / 2
        val round = minOf(width, height) / 2f
        canvas.drawRoundRect(inset, inset, width - inset, height - inset, round, round, brush)
    }

    private fun button(canvas: Canvas) {
        body(canvas, if (held > 0) look.lit else look.fill)
        body(canvas, if (chosen) look.chosen else look.edge)
        val text = look.text
        text.textSize = height * if (name.length > 2) 0.34f else 0.44f
        // A long name on a round button gets smaller letters rather than going over the edge.
        val room = width * 0.8f
        val wide = text.measureText(name)
        if (wide > room) text.textSize *= room / wide
        canvas.drawText(name, width / 2f, height / 2f - (text.ascent() + text.descent()) / 2, text)
    }

    private fun stick(canvas: Canvas) {
        body(canvas, look.fill)
        body(canvas, if (chosen) look.chosen else look.edge)
        val x = width / 2f + knobX
        val y = height / 2f + knobY
        val radius = width * KNOB
        canvas.drawCircle(x, y, radius, if (finger >= 0) look.lit else look.fill)
        canvas.drawCircle(x, y, radius - look.unit, look.edge)
    }

    private fun cross(canvas: Canvas) {
        body(canvas, look.fill)
        body(canvas, if (chosen) look.chosen else look.edge)
        val middle = width / 2f
        val out = width * 0.32f
        for (direction in 0..3) {
            canvas.save()
            canvas.rotate(direction * 90f, middle, middle)
            canvas.translate(middle, middle - out)
            if (directions and (1 shl direction) != 0) canvas.drawCircle(0f, 0f, width * 0.165f, look.lit)
            canvas.drawPath(arrow, look.text)
            canvas.restore()
        }
    }

    companion object {
        /** How large the knob of a stick is, in widths of the whole. */
        const val KNOB = 0.19f
    }
}

/** The controls of a layout, each in its place. What touching them does is up to who shows them. */
@SuppressLint("ViewConstructor")
open class PadBoard(context: Context, layout: PadLayout) : Board(context) {
    protected val look = PadLook(context, layout.opacity)
    protected val parts = ArrayList<PadPart>()

    /** Pixels in one dp of a layout. */
    protected var scale = look.unit
        private set

    init {
        for (control in layout.controls) parts += PadPart(context, look, control)
    }

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        val width = MeasureSpec.getSize(widthMeasureSpec)
        val height = MeasureSpec.getSize(heightMeasureSpec)
        // Small screens get a smaller pad, so it never covers itself.
        scale = look.unit * minOf(1f, width / look.unit / ReadyPads.WIDTH, height / look.unit / ReadyPads.HEIGHT)
        for (part in parts) settle(part, width, height)
        super.onMeasure(widthMeasureSpec, heightMeasureSpec)
    }

    /** Puts a control where its layout wants it, and on the screen in any case. */
    protected fun settle(part: PadPart, width: Int, height: Int) {
        val control = part.control
        val wide = (control.width * scale).roundToInt()
        val high = (control.height * scale).roundToInt()
        val x = (control.left(width / scale) * scale).roundToInt()
        val y = (control.top(height / scale) * scale).roundToInt()
        val left = x.coerceIn(0, maxOf(0, width - wide))
        val top = y.coerceIn(0, maxOf(0, height - high))
        place(part, left, top, left + wide, top + high)
    }
}
