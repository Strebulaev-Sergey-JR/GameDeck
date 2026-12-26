package app.gamedeck.play

import android.app.Activity
import android.app.AlertDialog
import android.content.Intent
import android.content.res.ColorStateList
import android.net.Uri
import android.os.Bundle
import android.speech.RecognitionListener
import android.speech.RecognizerIntent
import android.speech.SpeechRecognizer
import android.view.View
import android.view.ViewGroup
import android.view.WindowInsets
import android.view.WindowManager
import android.view.inputmethod.InputMethodManager
import android.webkit.WebView
import android.widget.BaseAdapter
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ListView
import android.widget.ProgressBar
import android.widget.TextView
import app.gamedeck.Images
import app.gamedeck.Library
import app.gamedeck.R
import app.gamedeck.Rows
import app.gamedeck.SteamWeb
import app.gamedeck.px
import app.gamedeck.showFullscreen
import app.gamedeck.steam.ChatHost
import app.gamedeck.steam.Conversation
import app.gamedeck.steam.Friend
import app.gamedeck.steam.Group
import app.gamedeck.steam.Panel
import app.gamedeck.steam.Peer
import app.gamedeck.steam.Roster
import app.gamedeck.steam.SteamPage
import app.gamedeck.steam.Talks
import app.gamedeck.steam.showPicture
import app.gamedeck.steam.steamError
import app.gamedeck.themed
import app.gamedeck.toast
import java.io.File

/**
 * The side of the screen that has friends, conversations and the game's guides while the game goes on
 * beside it. [chat] is null where nobody is signed in. All it holds goes when it is closed.
 */
class GamePanel(
    private val game: GameActivity,
    private val root: FrameLayout,
    private val social: GameChat,
    private val chat: Talks?,
    private val steamId: String,
) {
    val view: View = game.layoutInflater.inflate(R.layout.game_panel, root, false)
    private val bar: View = view.findViewById(R.id.panel_bar)
    private val body: FrameLayout = view.findViewById(R.id.panel_body)
    private val quick: View = view.findViewById(R.id.panel_quick)
    private val images = Images(File(game.cacheDir, "art"))

    private var talk: Conversation? = null
    private var peer: Peer? = null
    private var name = ""

    /** A page of Steam that is on view: the guides, or what was linked to. */
    private var web: WebView? = null
    private var guides = false
    private var roster = Roster(emptyList(), emptyList(), 0)
    private var asking = false
    private var again = false
    private val later = Runnable { load() }
    private var listening: SpeechRecognizer? = null

    /** A keyboard on a low screen leaves room only for what is written and what was said. */
    private var tight = false

    private val list = ListView(game).apply { divider = null }
    private val friends = Panel(game, list, false, { !list.canScrollList(-1) }, ::load)

    private val entries = ArrayList<Any>()
    private val adapter = object : BaseAdapter() {
        override fun getCount() = entries.size
        override fun getItem(position: Int) = entries[position]
        override fun getItemId(position: Int) = position.toLong()

        override fun getView(position: Int, recycled: View?, parent: ViewGroup): View {
            val row = recycled ?: game.layoutInflater.inflate(R.layout.item_friend, parent, false)
            when (val entry = entries[position]) {
                is Friend -> show(row, entry)
                is Group -> show(row, entry)
            }
            return row
        }
    }

    init {
        val panel = view.findViewById<View>(R.id.panel)
        // Sideways the game stays in sight beside it.
        if (root.width > root.height) panel.layoutParams.width = minOf(root.px(420), root.width * 2 / 3)
        view.setOnClickListener { social.closePanel() }
        view.setOnGenericMotionListener { _, _ -> true }
        view.setOnApplyWindowInsetsListener { v, insets ->
            val cut = insets.getInsets(WindowInsets.Type.displayCutout())
            val keyboard = insets.getInsets(WindowInsets.Type.ime()).bottom
            v.setPadding(cut.left, cut.top, cut.right, keyboard)
            tight = keyboard > 0 && root.height - keyboard < root.px(360)
            chrome()
            insets
        }
        // The window stays as large as it is, and the panel is told how high the keyboard stands.
        game.window.setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE)
        view.findViewById<View>(R.id.panel_back).setOnClickListener { back() }
        view.findViewById<View>(R.id.panel_close).setOnClickListener { social.closePanel() }
        view.findViewById<View>(R.id.panel_call).setOnClickListener { peer?.let { social.call(it.id, name) } }
        view.findViewById<View>(R.id.panel_friends).setOnClickListener { showFriends() }
        view.findViewById<View>(R.id.panel_guides).apply {
            visibility = if (game.appId > 0) View.VISIBLE else View.GONE
            setOnClickListener { showGuides() }
        }
        val header = LinearLayout(game).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(px(12), px(4), px(12), px(4))
        }
        Rows(header, compact = true).apply {
            group()
            toggle(R.drawable.ic_bell, R.string.chat_popups, on = { social.popups }) { social.popups = it }
        }
        list.addHeaderView(header, null, false)
        list.adapter = adapter
        list.setOnItemClickListener { _, _, position, _ ->
            when (val entry = entries.getOrNull(position - list.headerViewsCount)) {
                is Friend -> showTalk(Peer(entry.id), entry.name)
                is Group -> open(entry)
            }
        }
        chips()
        chat?.start()
    }

    /** The one row on top: what can be gone to, or else where one is. */
    private fun chrome() {
        val talking = talk != null && web == null
        val deeper = talk != null || web != null && !guides
        bar.visibility = if (tight) View.GONE else View.VISIBLE
        view.findViewById<View>(R.id.panel_back).visibility = if (deeper) View.VISIBLE else View.GONE
        view.findViewById<View>(R.id.panel_tabs).visibility = if (deeper) View.GONE else View.VISIBLE
        view.findViewById<TextView>(R.id.panel_title).apply {
            visibility = if (deeper) View.VISIBLE else View.GONE
            text = if (talking) name else "Steam"
        }
        view.findViewById<View>(R.id.panel_call).visibility = if (talking && peer?.group == false) View.VISIBLE else View.GONE
        view.findViewById<View>(R.id.panel_friends).isSelected = !guides
        view.findViewById<View>(R.id.panel_guides).isSelected = guides
        quick.visibility = if (talking && !tight) View.VISIBLE else View.GONE
        talk?.compact(tight)
    }

    private fun put(shown: View) {
        body.removeAllViews()
        body.addView(shown, -1, -1)
        chrome()
    }

    private fun hideKeyboard() {
        game.getSystemService(InputMethodManager::class.java).hideSoftInputFromWindow(view.windowToken, 0)
    }

    fun showFriends() {
        leaveTalk()
        closeWeb()
        guides = false
        hideKeyboard()
        put(friends.view)
        if (chat == null) friends.empty(R.string.chat_empty, R.drawable.ic_people) else load()
        view.findViewById<View>(R.id.panel_friends).requestFocus()
    }

    fun showTalk(peer: Peer, name: String) {
        val chat = chat ?: return
        leaveTalk()
        closeWeb()
        guides = false
        this.peer = peer
        this.name = name
        val opened = Conversation(host, chat, peer, name)
        talk = opened
        put(opened.view)
        opened.shown()
    }

    fun showGuides() {
        leaveTalk()
        closeWeb()
        guides = true
        hideKeyboard()
        page("${SteamPage.COMMUNITY}/app/${game.appId}/guides/")
    }

    private fun leaveTalk() {
        stopListening()
        talk?.hidden()
        talk = null
        peer = null
    }

    /** The game is out of sight: what comes now has not been read. */
    fun hidden() {
        stopListening()
        chat?.reading = null
    }

    fun shown() {
        if (web == null) talk?.shown()
    }

    /** One of Steam's pages in the panel; the conversation it was linked from waits underneath. */
    private fun page(address: String) {
        closeWeb()
        apart()
        if (talk != null) chat?.reading = null
        val frame = FrameLayout(game)
        val busy = ProgressBar(game, null, android.R.attr.progressBarStyleHorizontal).apply { isIndeterminate = true }
        // After the engine has gone there is nothing to reload: the page is made anew.
        val panel = Panel(game, frame, false, { false }) { web?.reload() ?: page(address) }
        // The page that says it could not be fetched is not shown in the fetched one's place.
        var broken = false
        val shown = SteamWeb.create(
            game,
            onLoading = { _, loading ->
                if (loading) broken = false
                busy.visibility = if (loading) View.VISIBLE else View.GONE
                if (!loading) panel.done()
            },
            onGone = {
                closeWeb()
                panel.reset()
                panel.failed(R.string.error_steam)
            },
            onShown = { if (!broken) panel.ready() },
            onError = { _, _ ->
                broken = true
                panel.reset()
                panel.failed(R.string.error_network)
            },
        )
        web = shown
        frame.addView(shown, -1, -1)
        frame.addView(busy, FrameLayout.LayoutParams(-1, frame.px(4)))
        put(panel.view)
        shown.loadUrl(address)
    }

    private fun closeWeb() {
        web?.let {
            (it.parent as? ViewGroup)?.removeView(it)
            it.destroy()
        }
        web = null
    }

    /** Out of what is open, one step, and at the end out of the panel. */
    fun back() {
        val shown = web
        val open = talk
        when {
            shown?.canGoBack() == true -> shown.goBack()
            shown != null && open != null -> {
                closeWeb()
                put(open.view)
                open.shown()
            }
            shown != null && !guides -> showFriends()
            open != null -> showFriends()
            else -> social.closePanel()
        }
    }

    fun changed() {
        talk?.changed()
        if (talk == null && !guides) {
            view.removeCallbacks(later)
            view.postDelayed(later, 600)
        }
    }

    private fun load() {
        val chat = chat ?: return
        if (asking) {
            again = true
            return
        }
        asking = true
        if (!friends.filled) friends.busy()
        chat.friends { result ->
            asking = false
            result.onSuccess {
                roster = it
                friends.ready()
                entries.clear()
                // Who wrote comes first, then who is about.
                entries.addAll(it.friends.sortedWith(compareByDescending<Friend> { friend -> friend.unread > 0 }.thenByDescending { friend -> friend.online }))
                entries.addAll(it.groups)
                adapter.notifyDataSetChanged()
            }.onFailure { error -> friends.failed(steamError(error)) }
            if (again) {
                again = false
                changed()
            }
        }
    }

    private fun show(row: View, friend: Friend) {
        val doing = friend.game?.let { game.getString(R.string.chat_playing, it) }
        val state = when {
            friend.away -> R.string.chat_away
            friend.online -> R.string.chat_online
            else -> R.string.chat_offline
        }
        line(row, friend.name, doing ?: friend.last?.ifEmpty { null } ?: game.getString(state), friend.unread, doing != null)
        val avatar = row.findViewById<ImageView>(R.id.friend_avatar)
        avatar.imageTintList = null
        avatar.scaleType = ImageView.ScaleType.FIT_CENTER
        showPicture(avatar, friend.avatar, images, row.px(44))
    }

    private fun show(row: View, group: Group) {
        line(row, group.name, group.last, group.unread, false)
        val avatar = row.findViewById<ImageView>(R.id.friend_avatar)
        if (group.avatar == null) {
            avatar.tag = null
            avatar.scaleType = ImageView.ScaleType.CENTER
            avatar.imageTintList = ColorStateList.valueOf(row.context.themed(R.attr.textMuted))
            avatar.setImageResource(R.drawable.ic_people)
        } else {
            avatar.imageTintList = null
            avatar.scaleType = ImageView.ScaleType.FIT_CENTER
            showPicture(avatar, group.avatar, images, row.px(44))
        }
    }

    private fun line(row: View, name: String, said: String?, unread: Int, playing: Boolean) {
        row.findViewById<TextView>(R.id.friend_name).text = name
        row.findViewById<TextView>(R.id.friend_status).apply {
            text = said
            visibility = if (said == null) View.GONE else View.VISIBLE
            setTextColor(context.themed(if (playing) R.attr.accent else R.attr.textMuted))
        }
        row.findViewById<View>(R.id.friend_time).visibility = View.GONE
        row.findViewById<TextView>(R.id.friend_unread).apply {
            text = unread.toString()
            visibility = if (unread > 0) View.VISIBLE else View.GONE
        }
    }

    private fun open(group: Group) {
        val rooms = group.rooms
        fun enter(index: Int) {
            val room = rooms[index]
            showTalk(Peer(group.id, room.id), if (room.name.isEmpty()) group.name else "${group.name} · ${room.name}")
        }
        if (rooms.size == 1) return enter(0)
        if (rooms.isEmpty()) return
        AlertDialog.Builder(game)
            .setTitle(group.name)
            .setItems(rooms.map { it.name.ifEmpty { group.name } }.toTypedArray()) { _, which -> enter(which) }
            .setNegativeButton(android.R.string.cancel, null)
            .showFullscreen()
    }

    private val host = object : ChatHost {
        override val activity: Activity get() = game
        override val images: Images get() = this@GamePanel.images

        /** Choosing a photo would take the player out of the game, which then stops. */
        override val photos = false
        override fun open(address: String) = page(address)
        override fun product(appId: Int) = page("${SteamPage.STORE}/app/$appId/")
        override fun pickPhoto(done: (Uri) -> Unit) {}
        override fun gameName(appId: Int) = Library.cached(game, steamId).firstOrNull { it.appId == appId }?.name

        /** One game at a time. */
        override fun join(appId: Int, connect: String) {
            game.toast(R.string.chat_game_running)
        }

        override fun games() = Library.cached(game, steamId)
            .filter { it.lastPlayed > 0 }.sortedByDescending { it.lastPlayed }.take(20).map { it.appId to it.name }

        override fun describe(error: Throwable) = steamError(error)
    }

    private lateinit var dictate: TextView

    private fun chips() {
        val row: LinearLayout = view.findViewById(R.id.panel_quick_row)
        fun chip(words: String, done: () -> Unit) = TextView(game, null, 0, R.style.Chip).also {
            it.text = words
            it.setOnClickListener { done() }
            row.addView(it, LinearLayout.LayoutParams(-2, row.px(36)).apply { marginEnd = row.px(8) })
        }
        dictate = chip(game.getString(R.string.chat_voice_input)) {
            if (listening == null) social.withMicrophone(::listen) else stopListening()
        }
        dictate.setCompoundDrawablesRelativeWithIntrinsicBounds(R.drawable.ic_mic, 0, 0, 0)
        for (words in game.resources.getStringArray(R.array.chat_quick)) {
            chip(words) { peer?.let { chat?.send(it, words) } }
        }
    }

    /** Writes down what is said, into the line, without leaving the game. */
    private fun listen() {
        if (talk == null) return
        if (!SpeechRecognizer.isRecognitionAvailable(game)) {
            game.toast(R.string.chat_no_speech)
            return
        }
        stopListening()
        val recognizer = SpeechRecognizer.createSpeechRecognizer(game)
        recognizer.setRecognitionListener(object : RecognitionListener {
            override fun onResults(results: Bundle?) {
                results?.getStringArrayList(SpeechRecognizer.RESULTS_RECOGNITION)?.firstOrNull()?.let { talk?.say(it) }
                stopListening()
            }

            override fun onError(error: Int) {
                stopListening()
                game.toast(R.string.chat_no_speech)
            }

            override fun onReadyForSpeech(params: Bundle?) {}
            override fun onBeginningOfSpeech() {}
            override fun onRmsChanged(rmsdB: Float) {}
            override fun onBufferReceived(buffer: ByteArray?) {}
            override fun onEndOfSpeech() {}
            override fun onPartialResults(partialResults: Bundle?) {}
            override fun onEvent(eventType: Int, params: Bundle?) {}
        })
        listening = recognizer
        dictate.setText(R.string.chat_listening)
        dictate.isSelected = true
        recognizer.startListening(
            Intent(RecognizerIntent.ACTION_RECOGNIZE_SPEECH)
                .putExtra(RecognizerIntent.EXTRA_LANGUAGE_MODEL, RecognizerIntent.LANGUAGE_MODEL_FREE_FORM)
                .putExtra(RecognizerIntent.EXTRA_LANGUAGE, game.resources.configuration.locales[0].toLanguageTag()),
        )
    }

    fun stopListening() {
        listening?.destroy()
        listening = null
        dictate.setText(R.string.chat_voice_input)
        dictate.isSelected = false
    }

    private companion object {
        private var apartDone = false

        /**
         * Android lets only one process of an app keep a web engine's files in the usual place, and
         * the app's own may be open: the game's process keeps its own. Said before the first page.
         */
        fun apart() {
            if (apartDone) return
            apartDone = true
            runCatching { WebView.setDataDirectorySuffix("game") }
        }
    }

    fun close() {
        view.removeCallbacks(later)
        leaveTalk()
        closeWeb()
        hideKeyboard()
        game.window.setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_ADJUST_NOTHING)
        chat?.close()
        images.close()
    }
}
