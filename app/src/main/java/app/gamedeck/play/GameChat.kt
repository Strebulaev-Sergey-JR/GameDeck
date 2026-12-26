package app.gamedeck.play

import android.Manifest
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.os.Handler
import android.os.Looper
import android.view.Gravity
import android.view.View
import android.view.WindowInsets
import android.widget.FrameLayout
import android.widget.TextView
import app.gamedeck.R
import app.gamedeck.Session
import app.gamedeck.SessionStore
import app.gamedeck.ask
import app.gamedeck.px
import app.gamedeck.steam.CallView
import app.gamedeck.steam.Chat
import app.gamedeck.steam.ChatAlerts
import app.gamedeck.steam.ChatWatch
import app.gamedeck.steam.Message
import app.gamedeck.steam.Peer
import app.gamedeck.steam.Ring
import app.gamedeck.steam.Voice
import app.gamedeck.toast

/**
 * Friends and talking with them while a game is played: the chat of the game's process, the panel
 * beside the game, what is said over it of new messages and calls, and the call's own screen. The
 * game goes on meanwhile; while the panel or the call's screen is up, nothing pressed reaches it.
 * The chat is made only once it is wanted.
 */
class GameChat(private val game: GameActivity, private val root: FrameLayout) {
    private val handler = Handler(Looper.getMainLooper())
    private val session: Session? by lazy { SessionStore(game).load() }
    private var made: Chat? = null
    private var panel: GamePanel? = null
    private var call: View? = null
    private var popup: View? = null
    private var ringing: View? = null
    private var visible = false

    /** What waits for leave to use the microphone. */
    private var waiting: (() -> Unit)? = null

    /** A call to take once the game is on view. */
    private var taking: Pair<Long, String>? = null

    /** Whether something of this is over the game and has all that is pressed. */
    val covering get() = panel != null || call != null

    private val prefs get() = game.getSharedPreferences("game_chat", Context.MODE_PRIVATE)

    /** Whether messages are shown over the game. */
    var popups: Boolean
        get() = prefs.getBoolean("popups", true)
        set(value) {
            prefs.edit().putBoolean("popups", value).apply()
        }

    val unread get() = made?.unread() ?: 0

    private fun chat(): Chat? = made ?: session?.let { Chat.of(game, it) }?.also {
        made = it
        it.changed = { panel?.changed() }
        it.alerts = ::told
        val app = game.applicationContext
        it.seen = { friend -> ChatAlerts.clear(app, friend) }
    }

    private val keep = object : Runnable {
        override fun run() {
            made?.keep()
            handler.postDelayed(this, EVERY)
        }
    }

    /** Stays connected through the game: a call has to be heard even with the word of messages turned off. */
    fun listen() {
        handler.removeCallbacks(keep)
        chat()?.watch(true) ?: return
        handler.postDelayed(keep, EVERY)
    }

    fun shown() {
        visible = true
        Ring.screen = ::ring
        panel?.shown()
        taking?.let { (friend, who) ->
            taking = null
            dial(friend, who)
        }
    }

    fun hidden() {
        visible = false
        panel?.hidden()
        dismissPopup()
        ring(null)
        Ring.screen = null
    }

    private fun told(friend: Long, who: String, message: Message) {
        if (visible) {
            if (popups) pop(friend, who, ChatAlerts.words(game, message))
        } else if (ChatAlerts.enabled(game) && !ChatWatch.running(game)) {
            ChatAlerts.post(game.applicationContext, friend, who, message)
        }
    }

    private fun top(width: Int) = FrameLayout.LayoutParams(width, -2, Gravity.TOP or Gravity.CENTER_HORIZONTAL).apply {
        // Under the way into the menu, and clear of the camera.
        val cut = root.rootWindowInsets?.getInsets(WindowInsets.Type.displayCutout())
        topMargin = root.px(36) + (cut?.top ?: 0)
    }

    /** A message said over the game for a few seconds; a touch answers it. */
    private fun pop(friend: Long, who: String, words: String) {
        dismissPopup()
        val shown = TextView(game, null, 0, R.style.Body).apply {
            text = "$who: $words"
            maxLines = 2
            ellipsize = android.text.TextUtils.TruncateAt.END
            maxWidth = px(360)
            setBackgroundResource(R.drawable.bg_menu)
            setPadding(px(16), px(10), px(16), px(10))
            elevation = px(8).toFloat()
            // A gamepad's presses belong to the game.
            isFocusable = false
            setOnClickListener {
                dismissPopup()
                openTalk(Peer(friend), who)
            }
        }
        popup = shown
        root.addView(shown, top(-2))
        handler.postDelayed(gone, POPUP)
    }

    private val gone = Runnable(::dismissPopup)

    private fun dismissPopup() {
        handler.removeCallbacks(gone)
        popup?.let(root::removeView)
        popup = null
    }

    private fun ring(of: Ring.Call?) {
        ringing?.let(root::removeView)
        ringing = null
        if (of == null) return
        dismissPopup()
        val card = game.layoutInflater.inflate(R.layout.ring_card, root, false)
        card.findViewById<TextView>(R.id.ring_words).text = game.getString(R.string.call_incoming, of.name)
        card.findViewById<View>(R.id.ring_decline).setOnClickListener { of.decline(game) }
        card.findViewById<View>(R.id.ring_accept).setOnClickListener { answer(of.friend, of.name) }
        ringing = card
        root.addView(card, top(root.px(320)))
    }

    fun answer(friend: Long, who: String) {
        Ring.stop(game)
        dial(friend, who)
    }

    /** A notification of a call was pressed to take it. */
    fun take(intent: Intent) {
        val friend = intent.getLongExtra(Ring.EXTRA_FRIEND, 0)
        if (friend == 0L) return
        Ring.stop(game)
        taking = friend to intent.getStringExtra(Ring.EXTRA_NAME).orEmpty()
    }

    /** Calls a friend, after asking: a touch by mistake would ring them. */
    fun call(friend: Long, who: String) = game.ask(game.getString(R.string.call_ask, who), R.string.steam_call) { dial(friend, who) }

    private fun dial(friend: Long, who: String) = withMicrophone {
        Voice.dial(game, friend, who)
        showCall()
    }

    fun withMicrophone(work: () -> Unit) {
        if (game.checkSelfPermission(Manifest.permission.RECORD_AUDIO) == PackageManager.PERMISSION_GRANTED) return work()
        waiting = work
        game.requestPermissions(arrayOf(Manifest.permission.RECORD_AUDIO), MICROPHONE)
    }

    fun permitted(code: Int, results: IntArray) {
        if (code != MICROPHONE) return
        val work = waiting ?: return
        waiting = null
        if (results.firstOrNull() == PackageManager.PERMISSION_GRANTED) work() else game.toast(R.string.steam_no_microphone)
    }

    private fun open(): GamePanel? {
        game.closeMenu()
        closeCall()
        dismissPopup()
        panel?.let { return it }
        val chat = chat()
        val opened = GamePanel(game, root, this, chat, session?.steamId.orEmpty())
        panel = opened
        root.addView(opened.view)
        opened.view.isFocusableInTouchMode = true
        opened.view.requestFocus()
        opened.view.requestApplyInsets()
        // Over the panel.
        ringing?.bringToFront()
        game.cover()
        return opened
    }

    fun openFriends() {
        open()?.showFriends()
    }

    private fun openTalk(peer: Peer, who: String) {
        open()?.showTalk(peer, who)
    }

    fun openGuides() {
        open()?.showGuides()
    }

    fun closePanel() {
        val open = panel ?: return
        panel = null
        open.close()
        root.removeView(open.view)
        game.cover()
    }

    fun showCall() {
        game.closeMenu()
        closePanel()
        closeCall()
        val shade = FrameLayout(game).apply {
            setBackgroundColor(game.getColor(R.color.shade))
            setOnClickListener { closeCall() }
            setOnGenericMotionListener { _, _ -> true }
        }
        val shown = CallView(shade, over = ::closeCall)
        shade.addView(shown.view)
        call = shade
        root.addView(shade)
        ringing?.bringToFront()
        game.cover()
        shade.findViewById<View>(R.id.call_microphone).requestFocus()
    }

    private fun closeCall() {
        val open = call ?: return
        call = null
        root.removeView(open)
        game.cover()
    }

    /** Back: out of what is open. */
    fun back() {
        if (call != null) closeCall() else panel?.back()
    }

    /** The screen goes, and with it all that was shown; the call, which the app's process holds, goes on. */
    fun close() {
        closePanel()
        closeCall()
        hidden()
        handler.removeCallbacksAndMessages(null)
        made?.let {
            it.alerts = null
            it.changed = {}
            it.watch(false)
        }
    }

    private companion object {
        const val MICROPHONE = 7
        const val POPUP = 6_000L
        const val EVERY = 60_000L
    }
}
