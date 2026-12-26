package app.gamedeck.steam

import android.app.Activity
import android.content.Context
import android.net.Uri
import android.os.Bundle
import android.view.View
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.TextView
import app.gamedeck.Game
import app.gamedeck.Games
import app.gamedeck.Images
import app.gamedeck.Look
import app.gamedeck.Profile
import app.gamedeck.R
import app.gamedeck.Session
import app.gamedeck.SteamException
import app.gamedeck.WebAsks
import app.gamedeck.ask
import java.net.ConnectException
import java.net.SocketTimeoutException
import java.net.UnknownHostException
import java.util.concurrent.ExecutorService

/**
 * Steam as an app of its own inside this one: its bar, its tabs, and in each tab the screens opened
 * from one another. With Steam's original look asked for, it is the website and nothing else.
 */
class SteamPage(
    val activity: Activity,
    val session: Session,
    val images: Images,
    private val worker: ExecutorService,
    val owned: (Int) -> Game?,
    val openGame: (Game) -> Unit,
    val play: (Game) -> Unit,
    val download: (Game) -> Unit,
    /** A screen that another tab of the app asked for has been left. */
    private val leave: (Int) -> Unit,
    /** Answers Steam's pages when they want a file or the microphone. */
    val asks: WebAsks,
    /** Starts an installed game so that it joins a friend's. */
    private val joinGame: (Game, String) -> Unit,
) {
    private val original = Look.steamOriginal(activity)
    val api = StoreApi(activity.applicationContext, session)

    /** Test builds only: a chat that answers in Steam's place, and pages opened with no account. */
    val chat: Talks = stand?.invoke() ?: Chat.of(activity, session)
    val signedOut = stand != null

    /** Counts what was added to the wishlist or taken off it, so that the list knows to read anew. */
    var wishes = 0

    /** What is in the cart, as far as Steam has said. */
    var cart: List<Int> = emptyList()
        set(value) {
            field = value
            view<TextView>(R.id.steam_cart_count).apply {
                text = value.size.toString()
                visibility = if (value.isEmpty()) View.GONE else View.VISIBLE
            }
        }

    private val stacks = List(3) { mutableListOf<Screen>() }
    private var tab = STORE_TAB
    private var visible = false

    /** Steam's chat page, built when it is first asked for. */
    private var voice: VoiceScreen? = null

    /** Whether a talk by voice goes on. */
    val talking get() = voice?.busy == true

    /** The screen that was told it is on view. */
    private var onView: Screen? = null

    private val root: View = view(R.id.steam_page)
    private val frame: FrameLayout = view(R.id.steam_frame)
    private val bar: LinearLayout = view(R.id.steam_bar)
    private val tabs: LinearLayout = view(R.id.steam_tabs)
    private val segments = listOf(R.id.steam_tab_store, R.id.steam_tab_community, R.id.steam_tab_chat)
        .map { view<TextView>(it) }

    init {
        segments.forEachIndexed { index, segment -> segment.setOnClickListener { select(index) } }
        view<View>(R.id.steam_back).setOnClickListener { back() }
        view<View>(R.id.steam_search).setOnClickListener { search() }
        view<View>(R.id.steam_cart).setOnClickListener { cartPage() }
        view<View>(R.id.steam_more).setOnClickListener { if (stacks[tab].lastOrNull() !is Menu) push(Menu(this)) }
        // A group's channel is talked in from the web chat's own list.
        view<View>(R.id.steam_call).setOnClickListener {
            (stack.last() as? Talk)?.let { if (it.peer.group) chatPage() else call(it.peer.id, it.title) }
        }
        // The friend's name leads to their profile.
        view<View>(R.id.steam_title).setOnClickListener {
            (stack.lastOrNull() as? Talk)?.let { site(Profile.address(it.peer.id.toString()), it.title) }
        }
        chat.changed = {
            when (val top = onView) {
                is Friends -> top.changed()
                is Talk -> top.changed()
            }
            badge()
        }
    }

    private fun <T : View> view(id: Int): T = activity.findViewById(id)

    private val stack get() = stacks[tab]

    private fun start(index: Int): Screen = when {
        original -> WebScreen(this, "$STORE/", null)
        index == COMMUNITY_TAB -> CommunityHome(this)
        index == CHAT -> Friends(this)
        else -> StoreHome(this)
    }

    fun show() {
        visible = true
        root.visibility = View.VISIBLE
        if (stack.isEmpty()) stack.add(start(tab))
        render()
        countCart()
    }

    fun hide() {
        visible = false
        root.visibility = View.GONE
        onView?.hidden()
        onView = null
    }

    /** The app is out of sight, or a game is about to start: nothing keeps running for Steam. */
    fun pause() {
        onView?.hidden()
        onView = null
        chat.close()
    }

    fun resume() {
        if (visible) render()
        // Connected from the start, so that what is unread shows on the app's own tab.
        if (!original) {
            chat.start()
            if (!signedOut) ChatWatch.start(activity)
        }
    }

    private fun render() {
        val top = stack.last()
        if (onView !== top) {
            onView?.hidden()
            onView = null
        }
        if (frame.getChildAt(0) !== top.view) {
            frame.removeAllViews()
            frame.addView(top.view, -1, -1)
        }
        chrome()
        if (onView == null) {
            onView = top
            top.shown()
        }
        badge()
    }

    /** One row: the tabs where a tab starts, and deeper the way back and where one is. */
    private fun chrome() {
        val top = stack.last()
        val deeper = stack.size > 1 || top.cameFrom != 0
        val searching = top is Search
        bar.visibility = if (original) View.GONE else View.VISIBLE
        view<View>(R.id.steam_back).visibility = if (deeper) View.VISIBLE else View.GONE
        view<View>(R.id.steam_query).visibility = if (searching) View.VISIBLE else View.GONE
        // A conversation has the call in the place of what belongs to the store.
        val conversation = top is Talk
        view<View>(R.id.steam_search).visibility = if (searching || conversation) View.GONE else View.VISIBLE
        view<View>(R.id.steam_cart_box).visibility = if (conversation) View.GONE else View.VISIBLE
        view<View>(R.id.steam_call).visibility = if (conversation) View.VISIBLE else View.GONE
        tabs.visibility = if (deeper || searching) View.GONE else View.VISIBLE
        view<TextView>(R.id.steam_title).apply {
            text = top.title ?: activity.getString(TITLES[tab])
            visibility = if (deeper && !searching) View.VISIBLE else View.GONE
            isClickable = top is Talk && !top.peer.group
            isFocusable = isClickable
            setBackgroundResource(if (isClickable) R.drawable.bg_row else 0)
        }
        segments.forEachIndexed { index, segment -> segment.isSelected = index == tab }
    }

    private fun badge() {
        val count = chat.unread()
        fun counted(words: Int) = activity.getString(words).let { if (count > 0) "$it · $count" else it }
        segments[CHAT].text = counted(R.string.steam_chat)
        view<TextView>(R.id.tab_steam).text = counted(R.string.tab_steam)
    }

    /** A screen whose name arrived after it was opened. */
    fun retitled(screen: Screen) {
        if (onView === screen) chrome()
    }

    fun select(index: Int) {
        if (original) return
        if (index == tab && visible) {
            if (stack.size > 1) {
                while (stack.size > 1) close(stack.removeAt(stack.lastIndex))
                render()
            } else {
                stack.last().top()
            }
            return
        }
        tab = index
        if (stack.isEmpty()) stack.add(start(index))
        render()
    }

    /** The button of the whole app, pressed while Steam is already on view. */
    fun again() {
        if (!original) return select(tab)
        while (stack.size > 1) close(stack.removeAt(stack.lastIndex))
        render()
        (stack.last() as WebScreen).go("$STORE/")
    }

    private fun push(screen: Screen) {
        stack.add(screen)
        render()
    }

    /** False when there is nowhere left to go back to inside Steam. */
    fun back(): Boolean {
        val top = stack.lastOrNull() ?: return false
        if (top.back()) return true
        val from = top.cameFrom
        if (stack.size > 1) {
            close(stack.removeAt(stack.lastIndex))
            if (from == 0) render()
        } else if (from == 0) {
            return false
        }
        if (from != 0) {
            top.cameFrom = 0
            leave(from)
        }
        return true
    }

    private fun close(screen: Screen) {
        screen.hidden()
        if (onView === screen) onView = null
        if (!screen.busy) screen.destroy()
    }

    /**
     * Steam's own chat, for what the screens here do not do: talking by voice, group chats, sending
     * pictures. With a [friend], their conversation in it, and a [call] to them if asked for.
     */
    fun chatPage(friend: Long = 0, call: Boolean = false, name: String? = null) {
        val screen = voice ?: VoiceScreen(this).also { voice = it }
        if (friend != 0L) screen.friend(friend, call, name)
        stacks.forEach { it.remove(screen) }
        if (!original) tab = CHAT
        if (stack.isEmpty()) stack.add(start(tab))
        push(screen)
    }

    /** Calls a friend, after asking: a touch by mistake would ring them. */
    fun call(friend: Long, name: String) = activity.ask(activity.getString(R.string.call_ask, name), R.string.steam_call) {
        chatPage(friend, call = true, name = name)
    }

    /** The page was given the microphone. */
    fun heard() {
        voice?.heard()
    }

    /** The talk was ended from outside its screen, which goes with it. */
    fun voiceEnded() {
        val screen = voice ?: return
        stacks.forEach { it.remove(screen) }
        if (onView === screen) onView = null
        if (visible && stack.isNotEmpty()) render()
    }

    private fun search() {
        if (tab != STORE_TAB) {
            tab = STORE_TAB
            if (stack.isEmpty()) stack.add(start(tab))
        }
        val open = stack.indexOfLast { it is Search }
        if (open < 0) return push(Search(this))
        while (stack.lastIndex > open) close(stack.removeAt(stack.lastIndex))
        render()
    }

    fun wishlist() = push(Wishlist(this))

    /** The store's games under [title], narrowed by [filter]. */
    fun browse(title: String, filter: Filter) = push(Browse(this, title, filter))

    fun cartPage() = site("$STORE/cart/", activity.getString(R.string.steam_cart))

    private fun countCart() {
        if (signedOut || original) return
        // A count that cannot be had leaves the one there is.
        ask({ api.cart() }) { result -> result.onSuccess { cart = it } }
    }

    /** A page of Steam has been shown: the cart may have changed on it. */
    fun visited(address: String?) {
        val path = address?.takeIf { it.startsWith(STORE) }?.let { Uri.parse(it).path }.orEmpty()
        if (path.startsWith("/cart") || path.startsWith("/checkout")) countCart()
    }

    fun product(appId: Int, from: Int = 0) {
        if (original) return site("$STORE/app/$appId/", from = from)
        push(ProductPage(this, appId).also { it.cameFrom = from })
    }

    fun talk(peer: Peer, name: String) = push(Talk(this, peer, name))

    /** The conversation with a friend, asked for from outside Steam's screens. */
    fun openChat(friend: Long) {
        if (original) return chatPage(friend)
        tab = CHAT
        if (stack.isEmpty()) stack.add(start(tab))
        while (stack.size > 1) close(stack.removeAt(stack.lastIndex))
        render()
        chat.friends { result ->
            val found = result.getOrNull()?.friends?.firstOrNull { it.id == friend }
            if (found != null && tab == CHAT && stack.size == 1 && !activity.isDestroyed) talk(Peer(friend), found.name)
        }
    }

    /** Into a friend's game: it starts if it is on the phone, and its page is opened to fetch it otherwise. */
    fun join(appId: Int, connect: String) {
        val game = owned(appId)
        when {
            game == null -> product(appId)
            !Games.installed(activity, appId) -> openGame(game)
            else -> joinGame(game, connect)
        }
    }

    /** One of Steam's web pages, on top of the screen it was asked from. */
    fun site(address: String, title: String? = null, from: Int = 0) {
        if (stack.isEmpty()) stack.add(start(tab))
        val top = stack.last()
        if (original) {
            (top as WebScreen).cameFrom = from
            top.go(address)
            return render()
        }
        // A game's own pages are named after it, where the app knows it; others after what they say.
        val name = title ?: Uri.parse(address).pathSegments.let { path ->
            path.getOrNull(1)?.toIntOrNull()?.takeIf { path[0] == "app" }?.let(owned)?.name
        }
        push(WebScreen(this, address, name, learns = name == null).also { it.cameFrom = from })
    }

    /** [address] asked for by another tab of the app, [from]; back returns there. */
    fun open(address: String, from: Int) {
        visible = true
        root.visibility = View.VISIBLE
        val app = appOf(Uri.parse(address))
        if (app != null) {
            tab = STORE_TAB
            if (stack.isEmpty()) stack.add(start(tab))
            product(app, from)
        } else {
            if (address.startsWith(COMMUNITY)) tab = COMMUNITY_TAB
            site(address, from = from)
        }
    }

    /** Runs [work] away from the main thread, and [done] on it if the screen is still there. */
    fun <T> ask(work: () -> T, done: (Result<T>) -> Unit) {
        if (worker.isShutdown) return
        worker.execute {
            val result = runCatching(work)
            activity.runOnUiThread { if (!activity.isDestroyed) done(result) }
        }
    }

    fun describe(error: Throwable): Int = steamError(error)

    /** Where the player is, for the app to come back to after it was closed to make room for a game. */
    fun save() = Bundle().apply {
        putInt(TAB, tab)
        stacks.forEachIndexed { index, screens ->
            val kept = screens.mapIndexedNotNull { depth, screen ->
                screen.keep()?.apply {
                    putBoolean(BASE, depth == 0)
                    putInt(FROM, screen.cameFrom)
                }
            }
            putParcelableArrayList("$SCREENS$index", ArrayList(kept))
        }
    }

    fun restore(state: Bundle) {
        tab = state.getInt(TAB).coerceIn(stacks.indices)
        stacks.forEachIndexed { index, screens ->
            if (screens.isNotEmpty()) return@forEachIndexed
            @Suppress("DEPRECATION")
            val kept = state.getParcelableArrayList<Bundle>("$SCREENS$index").orEmpty()
            for (one in kept) {
                val address = one.getString(ADDRESS)
                if (one.getBoolean(BASE)) {
                    screens.add(start(index).also { if (address != null) (it as? WebScreen)?.returnTo(address) })
                    continue
                }
                if (screens.isEmpty()) screens.add(start(index))
                val title = one.getString(TITLE)
                val screen = if (address == null) ProductPage(this, one.getInt(APP))
                else WebScreen(this, address, title, learns = title == null).also { it.returnTo(address) }
                screens.add(screen.also { it.cameFrom = one.getInt(FROM) })
            }
        }
    }

    /** What is kept of the account that is being signed out. */
    fun forget() {
        for (name in listOf(WebScreen.PLACES, Search.RECENT)) {
            activity.getSharedPreferences(name, Context.MODE_PRIVATE).edit().clear().apply()
        }
    }

    /** Web pages cost far more memory than the rest, so those out of sight give theirs up. */
    fun trim() = stacks.forEach { screens -> screens.filter { it !== onView && !it.busy }.forEach { it.destroy() } }

    /**
     * Gives up what costs memory: a game takes it. A talk by voice goes on through a game, and ends
     * only with [everything], when the app closes or the account is signed out.
     */
    fun drop(everything: Boolean = false) {
        pause()
        // A game is about to take the memory; the app going away leaves notifications as they are.
        if (!everything) ChatWatch.stop(activity)
        stacks.forEach { screens -> screens.filter { everything || !it.busy }.forEach { it.destroy() } }
        if (everything) {
            voice?.destroy()
            // The chat outlives the screens.
            chat.changed = {}
        }
    }

    companion object {
        const val STORE = "https://store.steampowered.com"
        const val COMMUNITY = "https://steamcommunity.com"
        const val STORE_TAB = 0
        const val COMMUNITY_TAB = 1
        const val CHAT = 2
        private val TITLES = listOf(R.string.steam_store, R.string.steam_community, R.string.steam_chat)

        /** What a screen that can be opened again keeps of itself, see [Screen.keep]. */
        const val APP = "app"
        const val ADDRESS = "address"
        const val TITLE = "title"
        private const val TAB = "tab"
        private const val SCREENS = "screens"
        private const val BASE = "base"
        private const val FROM = "from"

        /** Test builds set this; see [chat]. */
        var stand: (() -> Talks)? = null

        /** The game whose store page [address] is, if it is one. */
        fun appOf(address: Uri): Int? {
            if (address.host != "store.steampowered.com") return null
            val path = address.pathSegments
            return if (path.getOrNull(0) == "app") path.getOrNull(1)?.toIntOrNull() else null
        }
    }
}

/** What to say when Steam could not be asked. */
fun steamError(error: Throwable): Int = when (error) {
    is SteamException -> R.string.error_web_session
    is UnknownHostException, is SocketTimeoutException, is ConnectException -> R.string.error_network
    else -> R.string.error_steam
}
