package app.gamedeck.steam

import android.app.Activity
import android.app.AlertDialog
import android.content.ClipData
import android.content.ClipboardManager
import android.net.Uri
import android.text.Editable
import android.text.SpannableString
import android.text.Spanned
import android.text.TextWatcher
import android.text.format.DateUtils
import android.text.method.LinkMovementMethod
import android.text.style.ClickableSpan
import android.text.style.URLSpan
import android.text.util.Linkify
import android.view.Gravity
import android.view.View
import android.view.inputmethod.EditorInfo
import android.view.inputmethod.InputMethodManager
import android.widget.AbsListView
import android.widget.EditText
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ListView
import android.widget.TextView
import app.gamedeck.Images
import app.gamedeck.R
import app.gamedeck.SteamWeb
import app.gamedeck.ask
import app.gamedeck.px
import app.gamedeck.showFullscreen
import app.gamedeck.toast

/** What a conversation needs of whoever shows it: the app, or a game. */
interface ChatHost {
    val activity: Activity
    val images: Images

    /** One of Steam's web pages. */
    fun open(address: String)

    /** A game's page in the store. */
    fun product(appId: Int)

    /** False where choosing a photo would take the player out of what they are doing. */
    val photos: Boolean get() = true

    /** Lets the player choose a photo. */
    fun pickPhoto(done: (Uri) -> Unit)

    /** The name of a game of the account's. */
    fun gameName(appId: Int): String?

    /** Starts a game so that it joins the one it was told of. */
    fun join(appId: Int, connect: String)

    /** The games lately played, to invite a friend to one of them. */
    fun games(): List<Pair<Int, String>>
    fun describe(error: Throwable): Int
}

/** What was written with one friend or in one group, and the line to write in. */
class Conversation(private val host: ChatHost, private val talks: Talks, val peer: Peer, private val name: String) {
    private val activity = host.activity
    private val content = activity.layoutInflater.inflate(R.layout.page_talk, null)
    private val list: ListView = content.findViewById(R.id.talk_messages)
    private val line: EditText = content.findViewById(R.id.talk_line)
    private val rows = Listed<Message>(R.layout.item_message, ::row)
    private val panel = Panel(activity, content, false, { !list.canScrollVertically(-1) && !talks.hasOlder(peer) }, ::load)
    val view get() = panel.view
    private var fetching = false
    private var tight = false

    init {
        list.adapter = rows
        list.setOnScrollListener(object : AbsListView.OnScrollListener {
            override fun onScrollStateChanged(view: AbsListView, state: Int) {}

            override fun onScroll(view: AbsListView, first: Int, visible: Int, total: Int) {
                if (first == 0 && total > 0) view.post(::earlier)
            }
        })
        content.findViewById<View>(R.id.talk_attach).setOnClickListener { attach() }
        content.findViewById<View>(R.id.talk_send).setOnClickListener { write() }
        content.findViewById<View>(R.id.talk_invite).setOnClickListener { invite() }
        line.setOnEditorActionListener { _, action, _ -> (action == EditorInfo.IME_ACTION_SEND).also { if (it) write() } }
        line.addTextChangedListener(object : TextWatcher {
            override fun beforeTextChanged(text: CharSequence, start: Int, count: Int, after: Int) {}
            override fun onTextChanged(text: CharSequence, start: Int, before: Int, count: Int) {
                if (text.isNotBlank()) talks.typing(peer)
            }

            override fun afterTextChanged(text: Editable) {}
        })
    }

    fun shown() {
        talks.reading = peer
        talks.read(peer)
        load()
    }

    fun hidden() {
        talks.reading = null
        activity.getSystemService(InputMethodManager::class.java).hideSoftInputFromWindow(line.windowToken, 0)
    }

    fun changed() {
        if (panel.filled) show()
    }

    /** With a keyboard on a low screen, only what was said and the line are kept. */
    fun compact(on: Boolean) {
        if (tight == on) return
        tight = on
        if (panel.filled) strip()
    }

    /** Words that were spoken, for the player to look over and send. */
    fun say(words: String) {
        if (line.text.isNotEmpty() && !line.text.endsWith(" ")) line.append(" ")
        line.append(words)
        line.setSelection(line.length())
    }

    private fun load() {
        if (!panel.filled) panel.busy()
        talks.history(peer) { result ->
            result.onSuccess {
                panel.ready()
                show()
            }.onFailure { panel.failed(host.describe(it)) }
        }
    }

    /** Scrolled to the top: what was said before is fetched. */
    private fun earlier() {
        if (fetching || !panel.filled || list.firstVisiblePosition != 0 || !talks.hasOlder(peer)) return
        fetching = true
        talks.older(peer) { result ->
            fetching = false
            // After a failure nothing changes, and the next scroll tries again.
            if (result.isSuccess) show()
        }
    }

    private fun show() {
        val before = rows.items
        val messages = talks.talk(peer)
        val atEnd = before.isEmpty() || list.lastVisiblePosition >= before.size - 1
        // Where the player was reading stays put when earlier messages arrive above it.
        val added = before.firstOrNull()?.let { first -> messages.indexOfFirst { it === first } } ?: -1
        val position = list.firstVisiblePosition
        val top = list.getChildAt(0)?.top ?: 0
        rows.items = messages
        val sent = messages.lastOrNull()?.let { it.mine && it.delivery == Delivery.SENDING } == true
        if (atEnd || sent) list.setSelection(messages.lastIndex)
        else if (added > 0) list.setSelectionFromTop(position + added, top - list.paddingTop)
        content.findViewById<View>(R.id.talk_none).visibility = if (messages.isEmpty()) View.VISIBLE else View.GONE
        content.findViewById<TextView>(R.id.talk_writing).apply {
            visibility = if (talks.writing(peer)) View.VISIBLE else View.GONE
            text = activity.getString(R.string.chat_typing, name)
        }
        strip()
    }

    private fun strip() {
        val friend = if (peer.group) null else talks.friend(peer.id)
        val game = friend?.game
        content.findViewById<View>(R.id.talk_strip).visibility = if (game == null || tight) View.GONE else View.VISIBLE
        if (game == null) return
        content.findViewById<TextView>(R.id.talk_playing).text = activity.getString(R.string.chat_playing, game)
        content.findViewById<View>(R.id.talk_join).apply {
            val connect = friend.join
            visibility = if (connect == null || friend.appId == 0) View.GONE else View.VISIBLE
            setOnClickListener { if (connect != null) host.join(friend.appId, connect) }
        }
    }

    private fun write() {
        val text = line.text.toString().trim()
        if (text.isEmpty()) return
        // It stands in the conversation from now on, with how it is doing.
        line.text.clear()
        talks.send(peer, text)
    }

    private fun attach() {
        val choices = mutableListOf(R.string.chat_sticker to ::sticker)
        if (host.photos) choices.add(0, R.string.chat_photo to ::photo)
        if (!peer.group) choices += R.string.chat_invite_play to ::invite
        AlertDialog.Builder(activity)
            .setItems(choices.map { activity.getString(it.first) }.toTypedArray()) { _, which -> choices[which].second() }
            .showFullscreen()
    }

    private fun photo() = host.pickPhoto { talks.photo(peer, it) }

    private fun sticker() = talks.stickers { result ->
        if (activity.isDestroyed) return@stickers
        result.onSuccess { names ->
            if (names.isEmpty()) activity.toast(R.string.chat_no_stickers)
            else pickSticker(activity, host.images, names) { talks.send(peer, stickerMessage(it)) }
        }.onFailure { activity.toast(host.describe(it)) }
    }

    /** Into the game being played, where Steam knows how to join it; to a game of the player's choice otherwise. */
    private fun invite() = talks.invite(peer.id) { result ->
        if (activity.isDestroyed) return@invite
        result.onSuccess { sent ->
            if (sent) return@invite activity.toast(R.string.chat_invited)
            val games = host.games()
            if (games.isEmpty()) return@invite activity.toast(R.string.chat_no_game)
            AlertDialog.Builder(activity)
                .setTitle(R.string.chat_which_game)
                .setItems(games.map { it.second }.toTypedArray()) { _, which ->
                    val (appId, game) = games[which]
                    talks.send(peer, activity.getString(R.string.chat_lets_play, game, "${SteamPage.STORE}/app/$appId/"))
                }
                .setNegativeButton(android.R.string.cancel, null)
                .showFullscreen()
        }.onFailure { activity.toast(host.describe(it)) }
    }

    /** The words with their addresses made pressable: Steam's open here, the rest in the browser. */
    private fun linked(words: String) = SpannableString(words).also { text ->
        Linkify.addLinks(text, Linkify.WEB_URLS)
        for (link in text.getSpans(0, text.length, URLSpan::class.java)) {
            val address = Uri.parse(link.url.replaceFirst("http://", "https://"))
            val open = object : ClickableSpan() {
                override fun onClick(widget: View) {
                    val game = SteamPage.appOf(address)
                    when {
                        game != null -> host.product(game)
                        SteamWeb.isSteam(address) -> host.open(address.toString())
                        else -> SteamWeb.leave(activity, address)
                    }
                }
            }
            text.setSpan(open, text.getSpanStart(link), text.getSpanEnd(link), Spanned.SPAN_EXCLUSIVE_EXCLUSIVE)
            text.removeSpan(link)
        }
    }

    private fun day(time: Long): String {
        val at = time * 1000
        return when {
            DateUtils.isToday(at) -> activity.getString(R.string.chat_today)
            DateUtils.isToday(at + DateUtils.DAY_IN_MILLIS) -> activity.getString(R.string.chat_yesterday)
            else -> DateUtils.formatDateTime(activity, at, DateUtils.FORMAT_SHOW_DATE)
        }
    }

    private fun copy(text: String): Boolean {
        activity.getSystemService(ClipboardManager::class.java).setPrimaryClip(ClipData.newPlainText(name, text))
        activity.toast(R.string.chat_copied)
        return true
    }

    private fun row(view: View, message: Message) {
        val position = rows.items.indexOfFirst { it === message }
        view.findViewById<TextView>(R.id.message_day).apply {
            val day = day(message.time)
            visibility = if (position == 0 || position > 0 && day(rows.items[position - 1].time) != day) View.VISIBLE else View.GONE
            text = day
        }
        val bubble: LinearLayout = view.findViewById(R.id.bubble)
        (bubble.layoutParams as LinearLayout.LayoutParams).gravity = if (message.mine) Gravity.END else Gravity.START
        bubble.setBackgroundResource(if (message.mine) R.drawable.bg_bubble_mine else R.drawable.bg_bubble)
        bubble.requestLayout()
        view.findViewById<TextView>(R.id.message_from).apply {
            visibility = if (message.from.isNullOrEmpty()) View.GONE else View.VISIBLE
            text = message.from
        }
        val shown = Rich.of(message.text)
        val words = if (message.photo != null) activity.getString(R.string.chat_photo) else shown.text
        val failed = message.delivery == Delivery.FAILED
        // A tap sends again what failed; a long press copies.
        fun pressable(part: View) {
            part.setOnClickListener(if (failed) View.OnClickListener { talks.retry(peer, message) } else null)
            part.isClickable = failed
            part.setOnLongClickListener(if (words.isEmpty()) null else View.OnLongClickListener { copy(words) })
            part.isLongClickable = words.isNotEmpty()
        }
        pressable(bubble)
        view.findViewById<ImageView>(R.id.message_picture).apply {
            visibility = if (shown.picture == null) View.GONE else View.VISIBLE
            contentDescription = shown.name
            val side = px(if (shown.small) 48 else 160)
            layoutParams = layoutParams.also { it.width = side; it.height = side }
            if (shown.picture == null) setImageDrawable(null) else host.images.plain(this, shown.picture, side)
            // Faces and stickers are no pictures to look into.
            val large = shown.picture?.takeIf { shown.name == null }
            setOnClickListener(large?.let { address -> View.OnClickListener { showLarge(activity, host.images, address) } })
            isClickable = large != null
        }
        view.findViewById<TextView>(R.id.message_text).apply {
            visibility = if (words.isEmpty()) View.GONE else View.VISIBLE
            text = linked(words)
            movementMethod = LinkMovementMethod.getInstance()
            pressable(this)
        }
        val invite = message.invite
        view.findViewById<View>(R.id.message_invite).visibility = if (invite == null) View.GONE else View.VISIBLE
        if (invite != null) {
            val game = invite.appId.takeIf { it != 0 }?.let(host::gameName)
                ?: talks.friend(peer.id)?.takeIf { it.appId == invite.appId }?.game
            view.findViewById<TextView>(R.id.message_invite_words).text =
                if (game == null) activity.getString(R.string.chat_invitation) else activity.getString(R.string.chat_invitation_to, game)
            view.findViewById<View>(R.id.message_join).apply {
                visibility = if (message.mine || invite.appId == 0) View.GONE else View.VISIBLE
                setOnClickListener {
                    val connect = invite.connect
                    // Without a way in, the game's page is the nearest thing.
                    if (connect == null) host.product(invite.appId)
                    else activity.ask(activity.getString(R.string.chat_join_ask, name), R.string.chat_join, game) { host.join(invite.appId, connect) }
                }
            }
        }
        view.findViewById<TextView>(R.id.message_time).apply {
            text = when (message.delivery) {
                Delivery.SENDING -> activity.getString(R.string.chat_sending)
                Delivery.FAILED -> activity.getString(R.string.chat_retry)
                Delivery.SENT -> DateUtils.formatDateTime(activity, message.time * 1000, DateUtils.FORMAT_SHOW_TIME)
            }
            pressable(this)
        }
    }
}
