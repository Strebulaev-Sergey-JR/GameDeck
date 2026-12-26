package app.gamedeck.play

import android.annotation.SuppressLint
import android.app.Activity
import android.view.MotionEvent
import android.view.View
import android.view.ViewConfiguration
import android.widget.FrameLayout
import android.widget.SeekBar
import android.widget.TextView
import app.gamedeck.R
import app.gamedeck.ask
import app.gamedeck.choose
import kotlin.math.abs
import kotlin.math.roundToInt

/**
 * Where the player puts the on-screen controls: dragged by hand over the running game, with a small
 * window for everything else, which can be dragged out of the way too.
 */
@SuppressLint("ViewConstructor")
class PadEditor(
    private val activity: Activity,
    private val appId: Int,
    private val asKeys: Boolean,
    private val done: () -> Unit,
) : FrameLayout(activity) {
    private var layout = PadLayout.load(activity, appId, asKeys)
    /** As it was when the editor was opened, for taking all changes back. */
    private val before = layout
    private var board = Sheet(layout)
    /** What was deleted, the last one last. */
    private val deleted = ArrayList<Control>()
    private val panel: View = activity.layoutInflater.inflate(R.layout.pad_editor, this, false)
    private val name: TextView = panel.findViewById(R.id.pad_name)
    private val size: SeekBar = panel.findViewById(R.id.pad_size)
    private val opacity: SeekBar = panel.findViewById(R.id.pad_opacity)
    private val steers = resources.getStringArray(R.array.steers)

    private fun showOpacity() {
        opacity.progress = (layout.opacity - LEAST_OPACITY) * opacity.max / (100 - LEAST_OPACITY)
    }

    init {
        setBackgroundColor(0x66000000)
        // Nothing under this is to be touched.
        isClickable = true
        addView(board, LayoutParams(-1, -1))
        addView(panel)
        panel.setOnTouchListener(Dragged())
        size.setOnSeekBarChangeListener(
            Slid {
                board.resize(it / size.max.toFloat())
                offer()
            },
        )
        opacity.setOnSeekBarChangeListener(
            Slid {
                board.fade(LEAST_OPACITY + it * (100 - LEAST_OPACITY) / opacity.max)
                offer()
            },
        )
        showOpacity()
        click(R.id.pad_done) { close() }
        click(R.id.pad_change) { change() }
        click(R.id.pad_add) { add() }
        // With nothing chosen the same button brings back what was deleted.
        click(R.id.pad_delete) { if (board.chosen != null) board.delete() else board.restore() }
        click(R.id.pad_undo) {
            deleted.clear()
            replace(before)
            showOpacity()
        }
        click(R.id.pad_ready) { ready() }
        show()
    }

    private fun click(id: Int, does: () -> Unit) = panel.findViewById<View>(id).setOnClickListener { does() }

    fun save() {
        layout = board.layout()
        layout.save(activity, appId, asKeys)
    }

    fun close() {
        save()
        done()
    }

    /** Says what is chosen and offers what can be done with it. */
    private fun show() {
        val control = board.chosen?.control
        name.text = when {
            control == null -> activity.getString(R.string.edit_hint)
            control.kind == Control.Kind.BUTTON -> word(Press.of(control.does)!!)
            else -> steers[Steer.of(control.does)!!.ordinal]
        }
        for (id in listOf(R.id.pad_change, R.id.pad_size, R.id.pad_size_name)) enable(id, control != null)
        if (control != null) size.progress = (board.share(control) * size.max).roundToInt()
        offer()
    }

    private fun enable(id: Int, on: Boolean) = panel.findViewById<View>(id).run {
        isEnabled = on
        alpha = if (on) 1f else 0.4f
    }

    /** What can be taken back now. */
    private fun offer() {
        val back = board.chosen == null && deleted.isNotEmpty()
        panel.findViewById<TextView>(R.id.pad_delete).setText(if (back) R.string.restore else R.string.delete)
        enable(R.id.pad_delete, back || board.chosen != null)
        val now = board.layout()
        panel.findViewById<View>(R.id.pad_undo).visibility =
            if (now.controls != before.controls || now.opacity != before.opacity) View.VISIBLE else View.GONE
    }

    private fun replace(next: PadLayout) {
        layout = next
        removeView(board)
        board = Sheet(next)
        addView(board, 0, LayoutParams(-1, -1))
        show()
    }

    /** A button's name in a list, where there is room for words. */
    private fun word(press: Press): String = when {
        press.kind == Press.Kind.MOUSE || press.kind == Press.Kind.WHEEL ->
            resources.getStringArray(R.array.mouse_buttons)[press.index - Press.of("MOUSE_LEFT")!!.index]
        press.name == "KEYCODE_SPACE" -> activity.getString(R.string.key_space)
        press.kind == Press.Kind.PAD && press.code >= PadState.UP -> "${steers[Steer.DPAD.ordinal]} ${press.label}"
        else -> press.full
    }

    private fun choosePress(now: String?, chosen: (String) -> Unit) {
        val (pad, others) = Press.all.partition { it.kind in setOf(Press.Kind.PAD, Press.Kind.LEFT_TRIGGER, Press.Kind.RIGHT_TRIGGER) }
        // Without a controller for the game its buttons would do nothing.
        val presses = if (asKeys) others else pad + others
        activity.choose(activity.getString(R.string.pad_button), presses.map(::word), presses.indexOfFirst { it.name == now }) {
            chosen(presses[it].name)
        }
    }

    private fun chooseSteer(kind: Control.Kind, now: String?, chosen: (String) -> Unit) {
        val able = Steer.entries.filter { steer ->
            (kind == Control.Kind.STICK || steer.presses.isNotEmpty()) &&
                !(asKeys && steer in setOf(Steer.LEFT_STICK, Steer.RIGHT_STICK, Steer.DPAD))
        }
        activity.choose(
            resources.getStringArray(R.array.control_kinds)[kind.ordinal], able.map { steers[it.ordinal] }, able.indexOfFirst { it.name == now },
        ) { chosen(able[it].name) }
    }

    private fun choose(kind: Control.Kind, now: String?, chosen: (String) -> Unit) =
        if (kind == Control.Kind.BUTTON) choosePress(now, chosen) else chooseSteer(kind, now, chosen)

    private fun change() {
        val part = board.chosen ?: return
        choose(part.control.kind, part.control.does) {
            part.control = part.control.copy(does = it)
            show()
        }
    }

    private fun add() {
        activity.choose(activity.getString(R.string.pad_add), resources.getStringArray(R.array.control_kinds).asList(), -1) { which ->
            val kind = Control.Kind.entries[which]
            choose(kind, null) { board.add(kind, it) }
        }
    }

    private fun ready() {
        val layouts = PadLayout.ready(asKeys)
        val now = board.layout()
        activity.choose(
            activity.getString(R.string.pad_layouts_title), resources.getStringArray(PadLayout.names(asKeys)).asList(),
            layouts.indexOfFirst { it.controls == now.controls },
        ) {
            fun take() {
                deleted.clear()
                replace(PadLayout(layouts[it].controls, now.opacity))
            }
            // A layout of the player's own is not thrown away without a word.
            if (layouts.any { ready -> ready.controls == now.controls }) take()
            else activity.ask(activity.getString(R.string.pad_replace_question), R.string.pad_replace) { take() }
        }
    }

    /** The controls, which here are only moved. */
    @SuppressLint("ClickableViewAccessibility")
    private inner class Sheet(layout: PadLayout) : PadBoard(activity, layout) {
        private val slop = ViewConfiguration.get(activity).scaledTouchSlop
        private var downX = 0f
        private var downY = 0f
        private var fromLeft = 0f
        private var fromTop = 0f
        private var moving = false

        var chosen: PadPart? = null
            private set(value) {
                field?.chosen = false
                field = value
                value?.chosen = true
            }

        fun layout() = PadLayout(parts.map { it.control }, look.opacity)

        /** This view's size in the units of a layout. */
        private val across get() = width / scale
        private val along get() = height / scale

        /** Puts a control at a place, and remembers it from the edges it is nearer to. */
        private fun put(part: PadPart, left: Float, top: Float, wide: Float = part.control.width, high: Float = part.control.height) {
            val x = left.coerceIn(0f, maxOf(0f, across - wide))
            val y = top.coerceIn(0f, maxOf(0f, along - high))
            part.control = part.control.copy(
                x = if (x + wide / 2 > across / 2) x - across else x,
                y = if (y + high / 2 > along / 2) y - along else y,
                width = wide,
                height = high,
            )
            settle(part, width, height)
        }

        override fun onTouchEvent(event: MotionEvent): Boolean {
            when (event.actionMasked) {
                MotionEvent.ACTION_DOWN -> {
                    chosen = parts.filter { it.distance(event.x, event.y) <= CATCH * scale }
                        .minByOrNull { it.distance(event.x, event.y) }
                    downX = event.x
                    downY = event.y
                    fromLeft = (chosen?.left ?: 0) / scale
                    fromTop = (chosen?.top ?: 0) / scale
                    moving = false
                    show()
                }
                MotionEvent.ACTION_MOVE -> {
                    val part = chosen ?: return true
                    if (abs(event.x - downX) > slop || abs(event.y - downY) > slop) moving = true
                    if (moving) {
                        put(part, grid(fromLeft + (event.x - downX) / scale), grid(fromTop + (event.y - downY) / scale))
                        offer()
                    }
                }
            }
            return true
        }

        /** In steps, so that buttons are easily put in line. */
        private fun grid(place: Float) = (place / GRID).roundToInt() * GRID

        private fun least(kind: Control.Kind) = if (kind == Control.Kind.BUTTON) 28f else 72f

        private fun most(kind: Control.Kind) = if (kind == Control.Kind.BUTTON) 110f else 220f

        /** How large a control is between the smallest and the largest it can be. */
        fun share(control: Control) =
            ((control.height - least(control.kind)) / (most(control.kind) - least(control.kind))).coerceIn(0f, 1f)

        fun resize(share: Float) {
            val part = chosen ?: return
            val now = part.control
            val high = least(now.kind) + share * (most(now.kind) - least(now.kind))
            val wide = high * now.width / now.height
            put(part, part.left / scale + (part.width / scale - wide) / 2, part.top / scale + (part.height / scale - high) / 2, wide, high)
        }

        fun fade(opacity: Int) {
            look.opacity = opacity
            for (part in parts) part.invalidate()
        }

        fun delete() {
            val part = chosen ?: return
            chosen = null
            parts.remove(part)
            removeView(part)
            deleted += part.control
            show()
        }

        fun restore() {
            val part = PadPart(activity, look, if (deleted.isEmpty()) return else deleted.removeAt(deleted.lastIndex))
            parts += part
            settle(part, width, height)
            chosen = part
            show()
        }

        fun add(kind: Control.Kind, does: String) {
            val size = if (kind == Control.Kind.BUTTON) 46f else 112f
            val part = PadPart(activity, look, Control(kind, does, 0f, 0f, size, size))
            parts += part
            // Below the window, where nothing covers it.
            put(part, (across - size) / 2, along - size - GRID * 2)
            chosen = part
            show()
        }
    }

    /** Lets the window be pushed aside by any place on it that is not a button. */
    private class Dragged : View.OnTouchListener {
        private var fromX = 0f
        private var fromY = 0f

        @SuppressLint("ClickableViewAccessibility")
        override fun onTouch(view: View, event: MotionEvent): Boolean {
            when (event.actionMasked) {
                MotionEvent.ACTION_DOWN -> {
                    fromX = view.x - event.rawX
                    fromY = view.y - event.rawY
                }
                MotionEvent.ACTION_MOVE -> {
                    val parent = view.parent as View
                    view.x = (fromX + event.rawX).coerceIn(0f, maxOf(0f, (parent.width - view.width).toFloat()))
                    view.y = (fromY + event.rawY).coerceIn(0f, maxOf(0f, (parent.height - view.height).toFloat()))
                }
            }
            return true
        }
    }

    private class Slid(private val to: (Int) -> Unit) : SeekBar.OnSeekBarChangeListener {
        override fun onProgressChanged(bar: SeekBar, progress: Int, byHand: Boolean) {
            if (byHand) to(progress)
        }

        override fun onStartTrackingTouch(bar: SeekBar) = Unit

        override fun onStopTrackingTouch(bar: SeekBar) = Unit
    }

    private companion object {
        const val GRID = 4f
        const val CATCH = 14f
        const val LEAST_OPACITY = 15
    }
}
