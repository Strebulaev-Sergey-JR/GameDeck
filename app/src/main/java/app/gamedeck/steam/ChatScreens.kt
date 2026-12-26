package app.gamedeck.steam

import android.Manifest
import android.app.Activity
import android.app.AlertDialog
import android.net.Uri
import android.os.Build
import android.text.Editable
import android.text.TextWatcher
import android.text.format.DateUtils
import android.view.View
import android.view.ViewGroup
import android.widget.BaseAdapter
import android.widget.EditText
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ListView
import android.widget.TextView
import app.gamedeck.Images
import app.gamedeck.Library
import app.gamedeck.Profile
import app.gamedeck.R
import app.gamedeck.Rows
import app.gamedeck.ask
import app.gamedeck.choose
import app.gamedeck.px
import app.gamedeck.showFullscreen
import app.gamedeck.themed
import app.gamedeck.toast

/**
 * The chat's front: the friends by what they are doing and the groups, with a search, friend requests
 * and what concerns the whole chat.
 */
class Friends(page: SteamPage) : Screen(page) {
    /** A line of the list: the name of a part of it, a friend or a group. */
    private class Entry(val part: Int = 0, val friend: Friend? = null, val group: Group? = null)

    private val activity = page.activity
    private val list = ListView(activity).apply { divider = null }
    private val search = EditText(activity).apply {
        setHint(R.string.chat_search)
        setSingleLine()
        setBackgroundResource(R.drawable.bg_field)
        setPadding(px(16), 0, px(16), 0)
        setTextColor(context.themed(R.attr.text))
        setHintTextColor(context.themed(R.attr.textMuted))
        textSize = 15f
        importantForAutofill = View.IMPORTANT_FOR_AUTOFILL_NO
    }
    private val content = LinearLayout(activity).apply {
        orientation = LinearLayout.VERTICAL
        addView(
            search,
            LinearLayout.LayoutParams(-1, px(44)).apply { setMargins(px(12), px(8), px(12), px(4)) },
        )
        addView(list, -1, -1)
    }
    private val panel = Panel(activity, content, false, { !list.canScrollList(-1) }, ::load)
    override val view get() = panel.view
    private var roster = Roster(emptyList(), emptyList(), 0)
    private var entries = emptyList<Entry>()
    private val header = column()
    private val footer = column()
    private val rows = Rows(header)
    private var asking = false
    private var again = false
    private val later = Runnable { load() }

    private val adapter = object : BaseAdapter() {
        override fun getCount() = entries.size
        override fun getItem(position: Int) = entries[position]
        override fun getItemId(position: Int) = position.toLong()
        override fun getViewTypeCount() = 2
        override fun getItemViewType(position: Int) = if (entries[position].part != 0) 0 else 1
        override fun areAllItemsEnabled() = false
        override fun isEnabled(position: Int) = entries[position].part == 0

        override fun getView(position: Int, recycled: View?, parent: ViewGroup): View {
            val entry = entries[position]
            if (entry.part != 0) {
                val title = recycled as TextView? ?: TextView(activity, null, 0, R.style.Note).apply {
                    setPadding(px(16), px(14), px(16), px(4))
                    isAccessibilityHeading = true
                }
                title.setText(entry.part)
                return title
            }
            val row = recycled ?: activity.layoutInflater.inflate(R.layout.item_friend, parent, false)
            entry.friend?.let { show(row, it) }
            entry.group?.let { show(row, it) }
            return row
        }
    }

    init {
        rows.group()
        rows.action(R.drawable.ic_tune, R.string.chat_status, value = { activity.getString(name(page.chat.status)) }) { chooseStatus() }
        rows.action(
            R.drawable.ic_people, R.string.steam_requests,
            shown = { roster.requests > 0 },
            value = { roster.requests.toString() },
        ) { page.site("${SteamPage.COMMUNITY}/my/friends/pending", activity.getString(R.string.steam_requests)) }
        rows.toggle(R.drawable.ic_text, R.string.chat_notify, R.string.chat_notify_note, on = { ChatAlerts.enabled(activity) }) {
            ChatAlerts.enable(activity, it)
            if (it) {
                permit()
                if (!page.signedOut) ChatWatch.start(activity)
            } else {
                ChatWatch.stop(activity)
            }
        }

        // What Steam's chat does and the screens here do not.
        Rows(footer).apply {
            group()
            action(R.drawable.ic_people, R.string.steam_add_friend) {
                page.site("${SteamPage.COMMUNITY}/my/friends/add", activity.getString(R.string.steam_add_friend))
            }
            action(R.drawable.ic_call, R.string.steam_voice) { page.chatPage() }
        }

        list.addHeaderView(header, null, false)
        list.addFooterView(footer, null, false)
        list.adapter = adapter
        list.setOnItemClickListener { _, _, position, _ ->
            val entry = entries.getOrNull(position - list.headerViewsCount) ?: return@setOnItemClickListener
            entry.friend?.let { page.talk(Peer(it.id), it.name) }
            entry.group?.let(::open)
        }
        list.setOnItemLongClickListener { _, _, position, _ ->
            val friend = entries.getOrNull(position - list.headerViewsCount)?.friend
            friend?.let(::menu)
            friend != null
        }
        search.addTextChangedListener(object : TextWatcher {
            override fun beforeTextChanged(text: CharSequence, start: Int, count: Int, after: Int) {}
            override fun onTextChanged(text: CharSequence, start: Int, before: Int, count: Int) = arrange()
            override fun afterTextChanged(text: Editable) {}
        })
    }

    private fun column() = LinearLayout(activity).apply {
        orientation = LinearLayout.VERTICAL
        setPadding(px(12), px(4), px(12), px(4))
    }

    override fun shown() {
        rows.refresh()
        if (ChatAlerts.enabled(activity)) permit()
        load()
    }

    override fun hidden() {
        view.removeCallbacks(later)
    }

    override fun top() = list.smoothScrollToPosition(0)

    /** Android 13 asks before it lets anything be shown; once, unless the switch is turned again. */
    private fun permit() {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.TIRAMISU || ChatAlerts.allowed(activity) || page.signedOut) return
        activity.requestPermissions(arrayOf(Manifest.permission.POST_NOTIFICATIONS), ChatWatch.ASKED)
    }

    /** Steam tells of one friend at a time, so what has changed is gathered for a moment. */
    fun changed() {
        view.removeCallbacks(later)
        view.postDelayed(later, 600)
    }

    private fun load() {
        if (asking) {
            again = true
            return
        }
        asking = true
        if (!panel.filled) panel.busy()
        page.chat.friends { result ->
            asking = false
            result.onSuccess {
                roster = it
                panel.ready()
                rows.refresh()
                arrange()
            }.onFailure { panel.failed(page.describe(it)) }
            if (again) {
                again = false
                changed()
            }
        }
    }

    /** Sorts the friends into those who play, are about and are away, leaving what is searched for. */
    private fun arrange() {
        val sought = search.text.toString().trim()
        fun wanted(name: String) = sought.isEmpty() || name.contains(sought, ignoreCase = true)
        val friends = roster.friends.filter { wanted(it.name) }
        val next = mutableListOf<Entry>()
        fun part(title: Int, lines: List<Entry>) {
            if (lines.isEmpty()) return
            next += Entry(title)
            next += lines
        }
        part(R.string.chat_section_playing, friends.filter { it.game != null }.map { Entry(friend = it) })
        part(R.string.chat_online, friends.filter { it.game == null && it.online }.map { Entry(friend = it) })
        part(R.string.chat_section_groups, roster.groups.filter { wanted(it.name) }.map { Entry(group = it) })
        part(R.string.chat_offline, friends.filter { it.game == null && !it.online }.map { Entry(friend = it) })
        if (next.isEmpty()) next += Entry(if (sought.isEmpty()) R.string.chat_empty else R.string.chat_not_found)
        entries = next
        adapter.notifyDataSetChanged()
    }

    private fun name(status: Status) = when (status) {
        Status.ONLINE -> R.string.chat_online
        Status.AWAY -> R.string.chat_away
        Status.INVISIBLE -> R.string.chat_invisible
    }

    private fun chooseStatus() {
        val all = Status.entries
        activity.choose(activity.getString(R.string.chat_status), all.map { activity.getString(name(it)) }, all.indexOf(page.chat.status)) {
            page.chat.status = all[it]
            rows.refresh()
        }
    }

    private fun open(group: Group) {
        fun enter(room: Room) = page.talk(
            Peer(group.id, room.id),
            if (room.name.isEmpty()) group.name else "${group.name} · ${room.name}",
        )
        when (group.rooms.size) {
            0 -> page.chatPage()
            1 -> enter(group.rooms[0])
            else -> AlertDialog.Builder(activity)
                .setTitle(group.name)
                .setItems(group.rooms.map { it.name.ifEmpty { group.name } }.toTypedArray()) { _, which -> enter(group.rooms[which]) }
                .setNegativeButton(android.R.string.cancel, null)
                .showFullscreen()
        }
    }

    private fun menu(friend: Friend) {
        val muted = page.chat.muted(friend.id)
        val choices = listOf<Pair<Int, () -> Unit>>(
            R.string.steam_profile to { page.site(Profile.address(friend.id.toString()), friend.name) },
            R.string.steam_call to { page.call(friend.id, friend.name) },
            (if (muted) R.string.chat_unmute else R.string.chat_mute) to { page.chat.mute(friend.id, !muted) },
            R.string.chat_remove to { remove(friend) },
        )
        AlertDialog.Builder(activity)
            .setTitle(friend.name)
            .setItems(choices.map { activity.getString(it.first) }.toTypedArray()) { _, which -> choices[which].second() }
            .showFullscreen()
    }

    private fun remove(friend: Friend) = activity.ask(activity.getString(R.string.chat_remove_ask, friend.name), R.string.chat_remove) {
        page.chat.remove(friend.id) { result ->
            result.onSuccess { load() }.onFailure { activity.toast(page.describe(it)) }
        }
    }

    private fun time(time: Long) = if (time <= 0) "" else DateUtils.formatDateTime(
        activity, time * 1000,
        if (DateUtils.isToday(time * 1000)) DateUtils.FORMAT_SHOW_TIME else DateUtils.FORMAT_SHOW_DATE or DateUtils.FORMAT_ABBREV_ALL,
    )

    private fun show(row: View, friend: Friend) {
        val context = row.context
        row.findViewById<TextView>(R.id.friend_name).text = friend.name
        val said = friend.last?.ifEmpty { null }
        val doing = when {
            friend.game != null -> context.getString(R.string.chat_playing, friend.game)
            friend.away -> context.getString(R.string.chat_away)
            else -> null
        }
        row.findViewById<TextView>(R.id.friend_status).apply {
            visibility = View.VISIBLE
            text = doing ?: said ?: context.getString(if (friend.online) R.string.chat_online else R.string.chat_offline)
            setTextColor(context.themed(if (doing != null) R.attr.accent else R.attr.textMuted))
        }
        line(row, R.id.friend_last, said.takeIf { doing != null })
        row.findViewById<TextView>(R.id.friend_time).text = time(friend.lastTime)
        unread(row, friend.unread)
        row.alpha = if (friend.online || friend.unread > 0) 1f else 0.7f
        val avatar = row.findViewById<ImageView>(R.id.friend_avatar)
        avatar.scaleType = ImageView.ScaleType.FIT_CENTER
        avatar.imageTintList = null
        showPicture(avatar, friend.avatar, page.images, row.px(44))
    }

    private fun show(row: View, group: Group) {
        row.findViewById<TextView>(R.id.friend_name).text = group.name
        line(row, R.id.friend_status, group.last)
        row.findViewById<TextView>(R.id.friend_status).setTextColor(row.context.themed(R.attr.textMuted))
        line(row, R.id.friend_last, null)
        row.findViewById<TextView>(R.id.friend_time).text = time(group.lastTime)
        unread(row, group.unread)
        row.alpha = 1f
        val avatar = row.findViewById<ImageView>(R.id.friend_avatar)
        if (group.avatar == null) {
            avatar.tag = null
            avatar.scaleType = ImageView.ScaleType.CENTER
            avatar.imageTintList = android.content.res.ColorStateList.valueOf(row.context.themed(R.attr.textMuted))
            avatar.setImageResource(R.drawable.ic_people)
        } else {
            avatar.scaleType = ImageView.ScaleType.FIT_CENTER
            avatar.imageTintList = null
            showPicture(avatar, group.avatar, page.images, row.px(44))
        }
    }

    private fun line(row: View, id: Int, words: String?) = row.findViewById<TextView>(id).run {
        text = words
        visibility = if (words == null) View.GONE else View.VISIBLE
    }

    private fun unread(row: View, count: Int) = row.findViewById<TextView>(R.id.friend_unread).run {
        text = count.toString()
        visibility = if (count > 0) View.VISIBLE else View.GONE
    }
}

/** The conversation as a screen of Steam's tab. */
class Talk(page: SteamPage, val peer: Peer, override val title: String) : Screen(page) {
    private val conversation = Conversation(
        object : ChatHost {
            override val activity: Activity get() = page.activity
            override val images: Images get() = page.images
            override fun open(address: String) = page.site(address)
            override fun product(appId: Int) = page.product(appId)
            override fun pickPhoto(done: (Uri) -> Unit) = page.asks.pick(done)
            override fun gameName(appId: Int) = page.owned(appId)?.name
            override fun join(appId: Int, connect: String) = page.join(appId, connect)
            override fun games() = Library.cached(page.activity, page.session.steamId)
                .filter { it.lastPlayed > 0 }.sortedByDescending { it.lastPlayed }.take(20).map { it.appId to it.name }
            override fun describe(error: Throwable) = page.describe(error)
        },
        page.chat, peer, title,
    )
    override val view get() = conversation.view

    init {
        // With a keyboard on a phone held sideways, what stands over the words would push the line off.
        conversation.view.addOnLayoutChangeListener { view, _, top, _, bottom, _, _, _, _ ->
            val low = bottom - top < view.px(260)
            view.post { conversation.compact(low) }
        }
    }

    override fun shown() = conversation.shown()

    override fun hidden() = conversation.hidden()

    fun changed() = conversation.changed()
}
