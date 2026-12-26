package app.gamedeck.play

import android.text.format.DateUtils
import android.view.View
import android.widget.Button
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.TextView
import app.gamedeck.R
import app.gamedeck.Rows
import app.gamedeck.ask
import app.gamedeck.choose
import app.gamedeck.px
import app.gamedeck.steam.Ring
import app.gamedeck.steam.Voice

/** The menu over a running game: what is needed at once, and a second page for how it is controlled. */
class GameMenu(private val game: GameActivity, root: FrameLayout, private val social: GameChat) {
    val view: View = game.layoutInflater.inflate(R.layout.game_menu, root, false)
    private val name: TextView = view.findViewById(R.id.menu_name)
    private val back: Button = view.findViewById(R.id.menu_back)
    private val left: LinearLayout = view.findViewById(R.id.menu_left)
    private val right: LinearLayout = view.findViewById(R.id.menu_right)
    private var second = false

    /** The talk and the incoming call the first page was made for, and its rows about them. */
    private var talk: Voice.Talking? = null
    private var caller: Ring.Call? = null
    private var talkRows: Rows? = null

    /** A talk goes on by itself: its time and buttons are kept up, and the rows come and go with it. */
    private val tick = object : Runnable {
        override fun run() {
            if (!second) {
                val now = Voice.current(game)
                if ((now == null) != (talk == null) || Ring.current !== caller) {
                    showFirst()
                } else {
                    talk = now
                    talkRows?.refresh()
                }
            }
            view.postDelayed(this, 1000)
        }
    }

    init {
        view.setOnClickListener { game.closeMenu() }
        back.setOnClickListener { back() }
        // In the middle of the screen, and never wider than it.
        // A screen too narrow for two columns has them one under the other.
        if (root.width < root.px(WIDTH)) {
            view.findViewById<LinearLayout>(R.id.menu_rows).orientation = LinearLayout.VERTICAL
            for (column in listOf(left, right)) column.layoutParams = LinearLayout.LayoutParams(-1, -2)
        }
        view.findViewById<View>(R.id.menu_panel).layoutParams.width = minOf(root.width - root.px(20), root.px(WIDTH))
        showFirst()
        view.addOnAttachStateChangeListener(object : View.OnAttachStateChangeListener {
            override fun onViewAttachedToWindow(v: View) {
                view.postDelayed(tick, 1000)
            }

            override fun onViewDetachedFromWindow(v: View) {
                view.removeCallbacks(tick)
            }
        })
    }

    /** A call that rings or goes on comes before all else. */
    private fun talking() {
        talk = Voice.current(game)
        caller = Ring.current
        talkRows = null
        if (talk == null && caller == null) return
        val rows = Rows(left, compact = true)
        talkRows = rows
        rows.group()
        caller?.let { ringing ->
            rows.action(R.drawable.ic_call, R.string.call_accept, detail = { game.getString(R.string.call_incoming, ringing.name) }, opens = false) {
                game.closeMenu()
                social.answer(ringing.friend, ringing.name)
            }
            rows.action(R.drawable.ic_close, R.string.call_decline, danger = true) {
                ringing.decline(game)
                showFirst()
            }
        }
        if (talk == null) return
        rows.action(R.drawable.ic_call, R.string.steam_voice_title, value = ::said) { social.showCall() }
        rows.toggle(R.drawable.ic_mic, R.string.call_mic, on = { talk?.muted == false }) { Voice.toggleMicrophone(game) }
        rows.toggle(R.drawable.ic_speaker, R.string.call_speaker, on = { Voice.speaker(game) }) { Voice.toggleSpeaker(game) }
        rows.action(R.drawable.ic_close, R.string.call_end, danger = true) { Voice.leave(game) }
    }

    /** Who the talk is with and for how long. */
    private fun said(): String? {
        val now = talk ?: return null
        val time = if (now.since == 0L) {
            game.getString(R.string.call_calling)
        } else {
            DateUtils.formatElapsedTime((System.currentTimeMillis() - now.since) / 1000)
        }
        return listOfNotNull(now.name, time).joinToString(" · ")
    }

    /** From the second page to the first one, and from that to the game. */
    fun back() = if (second) showFirst() else game.closeMenu()

    fun focus() = back.requestFocus()

    private fun page(second: Boolean, title: String, wayBack: Int): Pair<Rows, Rows> {
        this.second = second
        name.text = title
        back.setText(wayBack)
        left.removeAllViews()
        right.removeAllViews()
        return Rows(left, compact = true) to Rows(right, compact = true)
    }

    private fun words(array: Int) = game.resources.getStringArray(array).asList()

    private fun pick(rows: Rows, icon: Int, name: Int, words: List<String>, notes: List<String>?, now: () -> Int, chosen: (Int) -> Unit) {
        rows.action(icon, name, value = { words.getOrNull(now()) }) {
            game.choose(game.getString(name), words, now(), notes) {
                chosen(it)
                rows.refresh()
            }
        }
    }

    private fun showFirst() {
        // On the left what is done with the game as it goes on, on the right where it leads.
        val (rows, more) = page(false, game.title(), R.string.resume_game)
        talking()
        rows.group()
        rows.action(R.drawable.ic_keyboard, R.string.keyboard, opens = false) {
            game.closeMenu()
            game.showKeyboard()
        }
        rows.action(R.drawable.ic_camera, R.string.screenshot, opens = false) {
            game.closeMenu()
            game.takeScreenshot()
        }
        rows.toggle(R.drawable.ic_ratio, R.string.picture_stretched, on = { game.settings.stretch }) {
            game.change(game.settings.copy(stretch = it))
            game.fit()
        }

        more.group()
        more.action(R.drawable.ic_people, R.string.game_chat, value = { social.unread.takeIf { it > 0 }?.toString() }) {
            social.openFriends()
        }
        more.action(R.drawable.ic_help, R.string.game_guides, shown = { game.appId > 0 }) { social.openGuides() }
        more.action(R.drawable.ic_gamepad, R.string.group_controls) { showControls() }
        // Steam's own window and the programs of the tests are no game with achievements.
        more.action(R.drawable.ic_badge, R.string.achievements, shown = { game.appId > 0 }) {
            game.showAchievements(game.appId, game.title())
        }

        more.group()
        more.action(R.drawable.ic_library, R.string.game_minimise, opens = false) { game.minimise() }
        more.action(R.drawable.ic_exit, R.string.quit_game, danger = true) {
            game.ask(game.getString(R.string.quit_question), R.string.quit_game) {
                game.closeMenu()
                game.quit()
            }
        }
        more.action(R.drawable.ic_copy, R.string.report_problem) {
            game.closeMenu()
            game.sendReport()
        }
    }

    /** Everything about how the game is controlled. */
    private fun showControls() {
        val (rows, more) = page(true, game.getString(R.string.group_controls), R.string.back)
        rows.group()
        pick(rows, R.drawable.ic_gamepad, R.string.controls, words(R.array.controls), words(R.array.control_notes), { game.settings.controls.ordinal }) {
            game.change(game.settings.copy(controls = Controls.entries[it]))
        }
        rows.action(R.drawable.ic_layers, R.string.edit_controls, shown = { game.padShown }) { game.editControls() }
        pick(rows, R.drawable.ic_touch, R.string.touch, words(R.array.touch_modes), words(R.array.touch_notes), { game.settings.touch.ordinal }) {
            game.change(game.settings.copy(touch = Touch.entries[it]))
        }
        rows.toggle(R.drawable.ic_bolt, R.string.vibration, on = { game.settings.vibration }) {
            game.change(game.settings.copy(vibration = it))
        }
        rows.action(R.drawable.ic_gamepad, R.string.controller_buttons, value = { padButtonWords(game, game.settings) }) {
            choosePadButtons(game, { game.settings }) {
                game.change(it)
                rows.refresh()
            }
        }

        more.group()
        speed(more, R.drawable.ic_stick, R.string.stick_speed, { game.settings.stickSpeed }) { game.settings.copy(stickSpeed = it) }
        speed(more, R.drawable.ic_camera, R.string.camera_speed, { game.settings.cameraSpeed }) { game.settings.copy(cameraSpeed = it) }
        speed(more, R.drawable.ic_speed, R.string.mouse_speed, { game.settings.mouseSpeed }) { game.settings.copy(mouseSpeed = it) }
        if (Tilt.possible(game)) {
            pick(more, R.drawable.ic_phone, R.string.tilting, words(R.array.tilt_modes), words(R.array.tilt_notes), { game.settings.tilting.ordinal }) {
                game.change(game.settings.copy(tilting = Tilting.entries[it]))
            }
        }
        focus()
    }

    private fun speed(rows: Rows, icon: Int, name: Int, now: () -> Int, changed: (Int) -> GameSettings) {
        rows.action(icon, name, value = { game.getString(R.string.percent, now()) }) {
            chooseSpeed(game, game.getString(name), now()) {
                game.change(changed(it))
                rows.refresh()
            }
        }
    }

    private companion object {
        const val WIDTH = 640
    }
}
