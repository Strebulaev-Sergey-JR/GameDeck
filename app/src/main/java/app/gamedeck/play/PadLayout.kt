package app.gamedeck.play

import android.content.Context
import android.view.KeyEvent
import android.view.MotionEvent
import app.gamedeck.R
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.IOException

/** What a button on the screen can press: a button of the controller, a key, or one of the mouse. */
class Press private constructor(val index: Int, val name: String, val label: String, val kind: Kind, val code: Int) {
    enum class Kind { PAD, LEFT_TRIGGER, RIGHT_TRIGGER, KEY, MOUSE, WHEEL }

    /** [label] for a list, where there is room to name what only has a sign. */
    val full get() = when (name) {
        "BACK" -> "Back $label"
        "START" -> "Start $label"
        else -> label
    }

    companion object {
        val all: List<Press> = ArrayList<Press>().apply {
            fun put(name: String, label: String, kind: Kind, code: Int) {
                add(Press(size, name, label, kind, code))
            }
            fun key(label: String, code: Int) = put(KeyEvent.keyCodeToString(code), label, Kind.KEY, code)

            // The first fourteen are in the order of their bits, see [PadState].
            listOf("A", "B", "X", "Y", "LB", "RB", "⧉", "☰", "L3", "R3", "↑", "→", "↓", "←").forEachIndexed { bit, label ->
                put(PAD_NAMES[bit], label, Kind.PAD, 1 shl bit)
            }
            put("LT", "LT", Kind.LEFT_TRIGGER, 0)
            put("RT", "RT", Kind.RIGHT_TRIGGER, 0)
            put("MOUSE_LEFT", "", Kind.MOUSE, MotionEvent.BUTTON_PRIMARY)
            put("MOUSE_RIGHT", "", Kind.MOUSE, MotionEvent.BUTTON_SECONDARY)
            put("MOUSE_MIDDLE", "", Kind.MOUSE, MotionEvent.BUTTON_TERTIARY)
            put("WHEEL_UP", "", Kind.WHEEL, 1)
            put("WHEEL_DOWN", "", Kind.WHEEL, -1)
            key("␣", KeyEvent.KEYCODE_SPACE)
            key("Enter", KeyEvent.KEYCODE_ENTER)
            key("Esc", KeyEvent.KEYCODE_ESCAPE)
            key("Tab", KeyEvent.KEYCODE_TAB)
            key("Shift", KeyEvent.KEYCODE_SHIFT_LEFT)
            key("Ctrl", KeyEvent.KEYCODE_CTRL_LEFT)
            key("Alt", KeyEvent.KEYCODE_ALT_LEFT)
            key("↑", KeyEvent.KEYCODE_DPAD_UP)
            key("→", KeyEvent.KEYCODE_DPAD_RIGHT)
            key("↓", KeyEvent.KEYCODE_DPAD_DOWN)
            key("←", KeyEvent.KEYCODE_DPAD_LEFT)
            for (letter in 0..25) key(('A' + letter).toString(), KeyEvent.KEYCODE_A + letter)
            for (digit in 1..9) key(digit.toString(), KeyEvent.KEYCODE_0 + digit)
            key("0", KeyEvent.KEYCODE_0)
            for (number in 1..12) key("F$number", KeyEvent.KEYCODE_F1 + number - 1)
            key("Bksp", KeyEvent.KEYCODE_DEL)
            key("Del", KeyEvent.KEYCODE_FORWARD_DEL)
            key("Ins", KeyEvent.KEYCODE_INSERT)
            key("Home", KeyEvent.KEYCODE_MOVE_HOME)
            key("End", KeyEvent.KEYCODE_MOVE_END)
            key("PgUp", KeyEvent.KEYCODE_PAGE_UP)
            key("PgDn", KeyEvent.KEYCODE_PAGE_DOWN)
            key("Caps", KeyEvent.KEYCODE_CAPS_LOCK)
            key("`", KeyEvent.KEYCODE_GRAVE)
            key("-", KeyEvent.KEYCODE_MINUS)
            key("=", KeyEvent.KEYCODE_EQUALS)
            key("[", KeyEvent.KEYCODE_LEFT_BRACKET)
            key("]", KeyEvent.KEYCODE_RIGHT_BRACKET)
            key(";", KeyEvent.KEYCODE_SEMICOLON)
            key("'", KeyEvent.KEYCODE_APOSTROPHE)
            key(",", KeyEvent.KEYCODE_COMMA)
            key(".", KeyEvent.KEYCODE_PERIOD)
            key("/", KeyEvent.KEYCODE_SLASH)
            key("\\", KeyEvent.KEYCODE_BACKSLASH)
        }

        private val byName = all.associateBy { it.name }

        fun of(name: String): Press? = byName[name]
    }
}

private val PAD_NAMES =
    listOf("A", "B", "X", "Y", "LB", "RB", "BACK", "START", "L3", "R3", "UP", "RIGHT", "DOWN", "LEFT")

/** What a stick or a directional pad moves. [presses] are what it holds down when that is not a stick: up, right, down, left. */
enum class Steer(vararg names: String) {
    LEFT_STICK,
    RIGHT_STICK,
    DPAD("UP", "RIGHT", "DOWN", "LEFT"),
    WASD("KEYCODE_W", "KEYCODE_D", "KEYCODE_S", "KEYCODE_A"),
    ARROWS("KEYCODE_DPAD_UP", "KEYCODE_DPAD_RIGHT", "KEYCODE_DPAD_DOWN", "KEYCODE_DPAD_LEFT"),
    MOUSE;

    val presses: List<Press> = names.map { Press.of(it)!! }

    companion object {
        fun of(name: String) = entries.firstOrNull { it.name == name }
    }
}

/** Where the controls of the on-screen controller are, for one game. */
data class PadLayout(val controls: List<Control>, val opacity: Int = OPACITY) {
    fun save(context: Context, appId: Int, asKeys: Boolean) {
        val file = file(context, appId, asKeys)
        // A ready one as it is needs no file, and gets better with the app.
        if (this == ready(asKeys).first()) {
            file.delete()
            return
        }
        val list = JSONArray()
        for (control in controls) {
            list.put(
                JSONObject().put("kind", control.kind.name).put("does", control.does)
                    .put("x", control.x.toDouble()).put("y", control.y.toDouble())
                    .put("width", control.width.toDouble()).put("height", control.height.toDouble()),
            )
        }
        file.parentFile?.mkdirs()
        val next = File(file.path + ".new")
        next.writeText(JSONObject().put("opacity", opacity).put("controls", list).toString())
        if (!next.renameTo(file)) throw IOException("could not write $file")
    }

    companion object {
        const val OPACITY = 60

        private fun file(context: Context, appId: Int, asKeys: Boolean) =
            File(context.filesDir, "pads/$appId-${if (asKeys) "keys" else "pad"}.json")

        fun load(context: Context, appId: Int, asKeys: Boolean): PadLayout {
            val file = file(context, appId, asKeys)
            if (!file.isFile) return ready(asKeys).first()
            return try {
                val json = JSONObject(file.readText())
                val list = json.getJSONArray("controls")
                PadLayout(
                    (0 until list.length()).map { list.getJSONObject(it) }.map {
                        Control(
                            Control.Kind.valueOf(it.getString("kind")), it.getString("does"),
                            it.getDouble("x").toFloat(), it.getDouble("y").toFloat(),
                            it.getDouble("width").toFloat(), it.getDouble("height").toFloat(),
                        )
                    }.filter(::known),
                    json.optInt("opacity", OPACITY),
                )
            } catch (e: Exception) {
                ready(asKeys).first()
            }
        }

        /** The names of the [ready] layouts. */
        fun names(asKeys: Boolean) = if (asKeys) R.array.key_layouts else R.array.pad_layouts

        fun ready(asKeys: Boolean): List<PadLayout> = if (asKeys) KEYS else PADS

        private val PADS = ReadyPads.PADS.map { PadLayout(it) }
        private val KEYS = ReadyPads.KEYS.map { PadLayout(it) }

        private fun known(control: Control) =
            if (control.kind == Control.Kind.BUTTON) Press.of(control.does) != null else Steer.of(control.does) != null
    }
}
