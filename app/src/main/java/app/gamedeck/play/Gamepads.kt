package app.gamedeck.play

import android.content.Context
import android.hardware.input.InputManager
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import app.amphora.sdk.internal.driver.WineDriver
import kotlin.math.hypot
import kotlin.math.roundToInt

/** What one controller holds down. Sticks run -32768..32767 with up positive, triggers 0..32767. */
class PadState {
    var buttons = 0
    var lx = 0
    var ly = 0
    var rx = 0
    var ry = 0
    var lt = 0
    var rt = 0

    fun send(id: Int) {
        val hatX = if (buttons and LEFT != 0) -1 else if (buttons and RIGHT != 0) 1 else 0
        val hatY = if (buttons and UP != 0) -1 else if (buttons and DOWN != 0) 1 else 0
        WineDriver.wine_gamepad_update(id, buttons, lx, ly, rx, ry, lt, rt, hatX, hatY)
    }

    companion object {
        // The bits are the runtime's (include/wine/android_gamepad.h), laid out like XInput.
        const val A = 1 shl 0
        const val B = 1 shl 1
        const val X = 1 shl 2
        const val Y = 1 shl 3
        const val LB = 1 shl 4
        const val RB = 1 shl 5
        const val BACK = 1 shl 6
        const val START = 1 shl 7
        const val L3 = 1 shl 8
        const val R3 = 1 shl 9
        const val UP = 1 shl 10
        const val RIGHT = 1 shl 11
        const val DOWN = 1 shl 12
        const val LEFT = 1 shl 13
        const val GUIDE = 1 shl 16
        const val FULL = 32767

        fun stick(value: Float) = (value.coerceIn(-1f, 1f) * FULL).roundToInt()
    }
}

/**
 * What the buttons of a controller do for the game, by their place in [names]. Kept as the changed
 * ones only: "A=B,B=A".
 */
class PadButtons(words: String) {
    private val target = IntArray(names.size) { it }

    init {
        for (pair in words.split(',')) {
            val from = names.indexOf(pair.substringBefore('='))
            val to = names.indexOf(pair.substringAfter('=', ""))
            if (from >= 0 && to >= 0) target[from] = to
        }
    }

    val changed get() = target.withIndex().any { it.index != it.value }

    operator fun get(button: Int) = target[button]

    fun with(button: Int, does: Int) = PadButtons(words(target.copyOf().also { it[button] = does }))

    override fun toString() = words(target)

    /** What the game is told when [real] is held. */
    fun turn(real: PadState, into: PadState) {
        into.lx = real.lx
        into.ly = real.ly
        into.rx = real.rx
        into.ry = real.ry
        into.lt = 0
        into.rt = 0
        var buttons = real.buttons and PadState.GUIDE
        for (from in target.indices) {
            val pressed = when (from) {
                LEFT_TRIGGER -> real.lt
                RIGHT_TRIGGER -> real.rt
                else -> if (real.buttons and (1 shl from) != 0) PadState.FULL else 0
            }
            if (pressed == 0) continue
            when (val to = target[from]) {
                LEFT_TRIGGER -> into.lt = maxOf(into.lt, pressed)
                RIGHT_TRIGGER -> into.rt = maxOf(into.rt, pressed)
                // A trigger that acts as a button does so from a third of its way.
                else -> if (pressed > PadState.FULL / 3) buttons = buttons or (1 shl to)
            }
        }
        into.buttons = buttons
    }

    companion object {
        /** In the order of their bits, and the triggers after them. */
        val names: List<String> = Press.all.filter { it.kind == Press.Kind.PAD || it.name == "LT" || it.name == "RT" }.map { it.name }
        val labels: List<String> = names.map { Press.of(it)!!.full }
        private val LEFT_TRIGGER = names.indexOf("LT")
        private val RIGHT_TRIGGER = names.indexOf("RT")

        private fun words(target: IntArray) =
            target.indices.filter { target[it] != it }.joinToString(",") { "${names[it]}=${names[target[it]]}" }
    }
}

/**
 * Controllers as the game sees them: Xbox-style pads, which is what Windows games expect. Real ones
 * are passed through as they are plugged in; the on-screen one is one more.
 */
class Gamepads(context: Context) : InputManager.InputDeviceListener {
    private class Device(
        val rightX: Int,
        val rightY: Int,
        val leftTrigger: Int,
        val rightTrigger: Int,
        val leftDead: Float,
        val rightDead: Float,
    ) {
        /** What the player holds, and what the game is told. */
        val real = PadState()
        val told = PadState()
        var hatMask = 0
    }

    private val input = context.getSystemService(InputManager::class.java)
    private val devices = HashMap<Int, Device>()
    private val rumble = Rumble(context)
    private var screenPad = false

    // The player's own wishes, see [GameSettings].
    private var buttons: PadButtons? = null
    private var stickSpeed = 1f
    private var cameraSpeed = 1f

    fun set(settings: GameSettings) {
        buttons = PadButtons(settings.padButtons).takeIf { it.changed }
        stickSpeed = settings.stickSpeed / 100f
        cameraSpeed = settings.cameraSpeed / 100f
        rumble.on = settings.vibration
        if (!settings.vibration) rumble.stop()
    }

    fun start() {
        input.registerInputDeviceListener(this, Handler(Looper.getMainLooper()))
        input.inputDeviceIds.forEach(::onInputDeviceAdded)
    }

    val connected: Boolean get() = devices.isNotEmpty()

    fun setScreenPad(on: Boolean) {
        if (on == screenPad) return
        screenPad = on
        val flags = if (rumble.inPhone) FLAG_RUMBLE else 0
        if (on) WineDriver.wine_gamepad_connect(SCREEN_ID, XBOX_VENDOR, XBOX_PRODUCT, VERSION, BUS_USB, flags, "Screen controller")
        else WineDriver.wine_gamepad_disconnect(SCREEN_ID)
    }

    fun sendScreenPad(state: PadState) {
        if (screenPad) state.send(SCREEN_ID)
    }

    override fun onInputDeviceAdded(deviceId: Int) {
        val device = input.getInputDevice(deviceId) ?: return
        if (device.isVirtual || deviceId in devices || !isGamepad(device)) return
        fun has(axis: Int) = device.getMotionRange(axis) != null
        fun first(vararg axes: Int) = axes.firstOrNull { has(it) } ?: -1
        // The controller says itself how far its sticks may be off when nobody touches them.
        fun dead(x: Int, y: Int) =
            maxOf(DEAD_ZONE, device.getMotionRange(x)?.flat ?: 0f, device.getMotionRange(y)?.flat ?: 0f).coerceAtMost(MOST_DEAD)
        val flags = if (hasRumble(device)) FLAG_RUMBLE else 0
        // Games choose button pictures and layouts by these numbers, so the real ones go through.
        val vendor = device.vendorId.takeIf { it > 0 } ?: XBOX_VENDOR
        val product = device.productId.takeIf { it > 0 } ?: XBOX_PRODUCT
        if (!WineDriver.wine_gamepad_connect(deviceId, vendor, product, VERSION, BUS_UNKNOWN, flags, device.name)) return
        val rightX = if (has(MotionEvent.AXIS_Z)) MotionEvent.AXIS_Z else MotionEvent.AXIS_RX
        val rightY = if (has(MotionEvent.AXIS_RZ)) MotionEvent.AXIS_RZ else MotionEvent.AXIS_RY
        devices[deviceId] = Device(
            rightX, rightY,
            first(MotionEvent.AXIS_LTRIGGER, MotionEvent.AXIS_BRAKE),
            first(MotionEvent.AXIS_RTRIGGER, MotionEvent.AXIS_GAS),
            dead(MotionEvent.AXIS_X, MotionEvent.AXIS_Y),
            dead(rightX, rightY),
        )
    }

    override fun onInputDeviceRemoved(deviceId: Int) {
        if (devices.remove(deviceId) != null) WineDriver.wine_gamepad_disconnect(deviceId)
    }

    override fun onInputDeviceChanged(deviceId: Int) = onInputDeviceAdded(deviceId)

    private fun send(id: Int, device: Device) {
        val buttons = buttons
        if (buttons == null) {
            device.real.send(id)
        } else {
            buttons.turn(device.real, device.told)
            device.told.send(id)
        }
    }

    /** Lets go of all that is held, for when the game is not to hear the controllers for a while. */
    fun release() {
        for ((id, device) in devices) {
            device.real.run {
                buttons = 0
                lx = 0
                ly = 0
                rx = 0
                ry = 0
                lt = 0
                rt = 0
            }
            device.hatMask = 0
            send(id, device)
        }
    }

    /** True when the key was a controller's. */
    fun key(event: KeyEvent): Boolean {
        val device = devices[event.deviceId] ?: return false
        val down = event.action == KeyEvent.ACTION_DOWN
        val state = device.real
        when (event.keyCode) {
            KeyEvent.KEYCODE_BUTTON_L2 -> if (device.leftTrigger < 0) state.lt = if (down) PadState.FULL else 0
            KeyEvent.KEYCODE_BUTTON_R2 -> if (device.rightTrigger < 0) state.rt = if (down) PadState.FULL else 0
            else -> {
                val bit = button(event.keyCode)
                if (bit == 0) return false
                state.buttons = if (down) state.buttons or bit else state.buttons and bit.inv()
            }
        }
        send(event.deviceId, device)
        return true
    }

    /** True when the movement was a controller's sticks, triggers or pad. */
    fun motion(event: MotionEvent): Boolean {
        val device = devices[event.deviceId] ?: return false
        if (!event.isFromSource(InputDevice.SOURCE_JOYSTICK) || event.action != MotionEvent.ACTION_MOVE) return false
        val state = device.real
        val leftX = event.getAxisValue(MotionEvent.AXIS_X)
        val leftY = event.getAxisValue(MotionEvent.AXIS_Y)
        val left = pushed(leftX, leftY, device.leftDead, stickSpeed)
        state.lx = PadState.stick(leftX * left)
        state.ly = PadState.stick(-leftY * left)
        val rightX = event.getAxisValue(device.rightX)
        val rightY = event.getAxisValue(device.rightY)
        val right = pushed(rightX, rightY, device.rightDead, stickSpeed * cameraSpeed)
        state.rx = PadState.stick(rightX * right)
        state.ry = PadState.stick(-rightY * right)
        if (device.leftTrigger >= 0) state.lt = PadState.stick(event.getAxisValue(device.leftTrigger).coerceAtLeast(0f))
        if (device.rightTrigger >= 0) state.rt = PadState.stick(event.getAxisValue(device.rightTrigger).coerceAtLeast(0f))
        val hatX = event.getAxisValue(MotionEvent.AXIS_HAT_X)
        val hatY = event.getAxisValue(MotionEvent.AXIS_HAT_Y)
        var hat = 0
        if (hatX < -0.5f) hat = hat or PadState.LEFT
        if (hatX > 0.5f) hat = hat or PadState.RIGHT
        if (hatY < -0.5f) hat = hat or PadState.UP
        if (hatY > 0.5f) hat = hat or PadState.DOWN
        // Only undo what the hat itself pressed: some pads send the directions as keys instead.
        state.buttons = state.buttons and device.hatMask.inv() or hat
        device.hatMask = hat
        send(event.deviceId, device)
        return true
    }

    /**
     * How many times its own reading a stick counts. The dead middle is round, and what is outside it
     * starts from nothing, so that slow movements are possible in every direction.
     */
    private fun pushed(x: Float, y: Float, dead: Float, speed: Float): Float {
        val far = hypot(x, y)
        if (far <= dead) return 0f
        return minOf(1f, (far - dead) / (OUTER - dead) * speed) / far
    }

    fun rumble(id: Int, low: Int, high: Int, milliseconds: Int) = rumble.play(id, low, high, milliseconds)

    /** The game stops where it is, and must not leave a motor running. */
    fun quiet() = rumble.stop()

    private fun hasRumble(device: InputDevice) =
        Build.VERSION.SDK_INT >= Build.VERSION_CODES.S && device.vibratorManager.vibratorIds.isNotEmpty()

    private fun isGamepad(device: InputDevice): Boolean {
        val pad = device.sources and InputDevice.SOURCE_GAMEPAD == InputDevice.SOURCE_GAMEPAD
        val stick = device.sources and InputDevice.SOURCE_JOYSTICK == InputDevice.SOURCE_JOYSTICK
        if (!pad && !stick) return false
        return device.hasKeys(KeyEvent.KEYCODE_BUTTON_A).any { it } || device.getMotionRange(MotionEvent.AXIS_X) != null
    }

    private fun button(keyCode: Int) = when (keyCode) {
        KeyEvent.KEYCODE_BUTTON_A -> PadState.A
        KeyEvent.KEYCODE_BUTTON_B -> PadState.B
        KeyEvent.KEYCODE_BUTTON_X -> PadState.X
        KeyEvent.KEYCODE_BUTTON_Y -> PadState.Y
        KeyEvent.KEYCODE_BUTTON_L1 -> PadState.LB
        KeyEvent.KEYCODE_BUTTON_R1 -> PadState.RB
        KeyEvent.KEYCODE_BUTTON_SELECT -> PadState.BACK
        KeyEvent.KEYCODE_BUTTON_START -> PadState.START
        KeyEvent.KEYCODE_BUTTON_THUMBL -> PadState.L3
        KeyEvent.KEYCODE_BUTTON_THUMBR -> PadState.R3
        KeyEvent.KEYCODE_BUTTON_MODE -> PadState.GUIDE
        KeyEvent.KEYCODE_DPAD_UP -> PadState.UP
        KeyEvent.KEYCODE_DPAD_DOWN -> PadState.DOWN
        KeyEvent.KEYCODE_DPAD_LEFT -> PadState.LEFT
        KeyEvent.KEYCODE_DPAD_RIGHT -> PadState.RIGHT
        else -> 0
    }

    companion object {
        const val SCREEN_ID = 100_000
        private const val XBOX_VENDOR = 0x045e
        private const val XBOX_PRODUCT = 0x028e
        private const val VERSION = 0x0114
        private const val BUS_UNKNOWN = 0
        private const val BUS_USB = 1
        private const val FLAG_RUMBLE = 1

        private const val DEAD_ZONE = 0.08f
        private const val MOST_DEAD = 0.25f

        /** Few sticks reach the very edge in every direction. */
        private const val OUTER = 0.98f
    }
}
