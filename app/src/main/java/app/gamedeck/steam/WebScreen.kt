package app.gamedeck.steam

import android.content.Context
import android.net.Uri
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.text.TextUtils
import android.view.View
import android.webkit.WebView
import android.webkit.WebViewClient
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.ProgressBar
import android.widget.TextView
import app.gamedeck.R
import app.gamedeck.SteamWeb
import app.gamedeck.WebSession
import app.gamedeck.px
import app.gamedeck.toast
import org.json.JSONObject

/**
 * What stays Steam's own website: signing in, paying, the market, discussions, the inventory, and
 * ([voice]) Steam's chat, which is where talking by voice is. A screen opened without a name
 * [learns] it from its page.
 */
open class WebScreen(
    page: SteamPage,
    private var address: String,
    title: String?,
    private val voice: Boolean = false,
    private val learns: Boolean = false,
) : Screen(page) {
    private var name = title
    override val title: String? get() = name
    private val frame = FrameLayout(page.activity)
    protected var web: WebView? = null
        private set
    private val panel = Panel(page.activity, frame, false, { !voice && (web?.scrollY ?: 0) == 0 }, ::reload)
    private val progress = ProgressBar(page.activity, null, android.R.attr.progressBarStyleHorizontal).apply {
        isIndeterminate = true
        visibility = View.GONE
    }

    /** Whose page this is, under the app's bar: signing in and paying are not done blind. */
    private val host = TextView(page.activity, null, 0, R.style.Note).apply {
        textSize = 12f
        maxLines = 1
        ellipsize = TextUtils.TruncateAt.START
        setPadding(px(16), px(2), px(16), px(4))
        setCompoundDrawablesRelativeWithIntrinsicBounds(R.drawable.ic_lock, 0, 0, 0)
        compoundDrawablePadding = px(4)
        visibility = View.GONE
    }
    private val body = FrameLayout(page.activity)
    override val view = LinearLayout(page.activity).apply {
        orientation = LinearLayout.VERTICAL
        addView(host, -1, -2)
        body.addView(panel.view, -1, -1)
        body.addView(progress, FrameLayout.LayoutParams(-1, px(4)))
        addView(body, LinearLayout.LayoutParams(-1, 0, 1f))
    }

    /** Puts [header] over the page. */
    protected fun above(header: View) = view.addView(header, 0, LinearLayout.LayoutParams(-1, -2))

    /** Puts [cover] in the page's place, or over it. */
    protected fun overlay(cover: View) = body.addView(cover, -1, -1)

    /** The page could not be fetched, and the app's own words stand in its place. */
    private var broken = false

    /** The page was given up and is to come back where it was left. */
    private var returning = false

    private val places get() = page.activity.getSharedPreferences(PLACES, Context.MODE_PRIVATE)

    override fun shown() {
        web?.onResume() ?: open()
    }

    override fun hidden() {
        remember()
        // A talk goes on while other things are looked at.
        if (!busy) web?.onPause()
    }

    override fun back(): Boolean {
        val shown = web?.takeIf { it.canGoBack() } ?: return false
        shown.goBack()
        return true
    }

    override fun top() {
        web?.scrollTo(0, 0)
    }

    override fun keep(): Bundle? = if (voice) null else Bundle().apply {
        putString(SteamPage.ADDRESS, web?.url?.takeIf { it.startsWith("https://") } ?: address)
        putString(SteamPage.TITLE, name)
    }

    /** As after the app was closed to make room: [at] is where it was. */
    fun returnTo(at: String) {
        address = at
        returning = true
    }

    fun go(next: String) {
        address = next
        web?.let { load(it) } ?: open()
    }

    private fun reload() {
        web?.takeIf { panel.filled }?.reload() ?: open()
    }

    private fun open() {
        web?.let { load(it); return }
        val next = SteamWeb.create(
            page.activity,
            onLoading = { view, busy ->
                progress.visibility = if (busy) View.VISIBLE else View.GONE
                if (busy) broken = false
                whose(view)
                if (!busy && !broken) {
                    show(view)
                    restore(view)
                    learn(view)
                    page.visited(view.url)
                    loaded(view)
                }
            },
            // The engine under the page died: said, with a way to try again.
            onGone = {
                destroy()
                panel.failed(R.string.error_steam)
            },
            onShown = ::show,
            onLink = ::link,
            asks = page.asks,
            voice = voice,
            onError = { view, code ->
                if (view === web) {
                    broken = true
                    view.url?.takeIf { it.startsWith("https://") }?.let { address = it }
                    panel.reset()
                    panel.failed(if (code in OFFLINE) R.string.error_network else R.string.error_steam)
                }
            },
            onSteam = ::command,
        )
        web = next
        frame.addView(next, -1, -1)
        load(next)
    }

    /** The page has finished loading. */
    protected open fun loaded(view: WebView) {}

    private fun show(view: WebView) {
        whose(view)
        if (view === web && view.url != null && !broken) panel.ready()
    }

    private fun whose(view: WebView) {
        // The chat is never where a password is typed, and it needs the room.
        val at = view.url?.takeIf { it.startsWith("https://") && !voice }?.let { Uri.parse(it).host }
        if (at != null) host.text = at
        host.visibility = if (at == null) View.GONE else View.VISIBLE
    }

    private fun learn(view: WebView) {
        if (!learns || view !== web) return
        val said = view.title?.replace(SITE_NAMES, "")?.trim()
        if (said.isNullOrEmpty() || said.startsWith("http") || said.contains(".com/")) return
        name = said
        page.retitled(this)
    }

    /** Keeps how far down the page was read and what was written in it, should it have to be given up. */
    private fun remember() {
        if (voice || broken) return
        val shown = web ?: return
        val at = shown.url?.takeIf { it.startsWith("https://") } ?: return
        val kept = places
        shown.evaluateJavascript("${SteamWeb.asset(shown.context, PLACE)}(null)") { place ->
            if (place != "null") kept.edit().putString(at, place).apply()
        }
    }

    private fun restore(view: WebView) {
        if (!returning || view !== web) return
        returning = false
        val at = view.url ?: return
        val place = places.getString(at, null) ?: return
        if (runCatching { JSONObject(place) }.isFailure) return
        view.evaluateJavascript("${SteamWeb.asset(view.context, PLACE)}($place)", null)
        places.edit().remove(at).apply()
    }

    /** Some of what Steam links to, the app has a screen of its own for. */
    private fun link(to: Uri): Boolean {
        if (to.path.orEmpty().startsWith("/chat")) {
            if (voice) return false
            page.chatPage()
            return true
        }
        val app = SteamPage.appOf(to) ?: return false
        val from = web?.url?.let(Uri::parse)
        // The age check sends on to the game it was asked about.
        if (from != null && (SteamPage.appOf(from) == app || from.path.orEmpty().contains("agecheck"))) return false
        page.product(app)
        return true
    }

    /** A button for the Steam program on a computer: what it would do there is done here, where it can be. */
    private fun command(to: Uri) {
        val words = to.toString().substringAfter("steam://").split('/')
        val app = words.drop(1).firstNotNullOfOrNull { it.toIntOrNull() }
        when (words.first().lowercase()) {
            "openurl", "openurl_external" -> {
                val inner = Uri.parse(to.toString().substringAfter("steam://").substringAfter('/'))
                if (SteamWeb.isSteam(inner)) page.site(inner.toString()) else SteamWeb.leave(page.activity, inner)
            }
            "friends", "chat", "joinchat" -> page.chatPage()
            "store", "advertise", "url" -> if (app != null) page.product(app) else page.activity.toast(R.string.steam_needs_pc)
            "run", "rungameid", "launch", "install" -> {
                val owned = app?.let(page.owned)
                when {
                    owned != null -> page.openGame(owned)
                    app != null -> page.product(app)
                    else -> page.activity.toast(R.string.steam_needs_pc)
                }
            }
            else -> page.activity.toast(R.string.steam_needs_pc)
        }
    }

    private fun load(into: WebView) {
        broken = false
        panel.busy()
        into.stopLoading()
        page.ask({ if (page.signedOut) null else WebSession.get(page.activity, page.session) }) { result ->
            if (into !== web) return@ask
            result.onSuccess {
                if (it != null) SteamWeb.applyCookies(it)
                SteamWeb.applyLanguage(page.activity)
                into.loadUrl(address)
            }.onFailure {
                destroy()
                panel.failed(page.describe(it))
            }
        }
    }

    override fun destroy() {
        val gone = web ?: return
        // Where it was is where it comes back to.
        gone.url?.takeIf { it.startsWith("https://") }?.let { address = it }
        returning = true
        web = null
        frame.removeView(gone)
        // Not at once: the page may still be telling where it was left.
        gone.webViewClient = WebViewClient()
        Handler(Looper.getMainLooper()).postDelayed({ gone.destroy() }, LAST_WORD)
        panel.reset()
        progress.visibility = View.GONE
    }

    companion object {
        const val PLACES = "places"
        private const val PLACE = "place.js"
        private const val LAST_WORD = 500L

        /** What Steam's websites add to the name of a page. */
        private val SITE_NAMES = Regex("^Steam Community :: |^Steam :: | on Steam$| :: Steam Community$")

        private val OFFLINE = setOf(
            WebViewClient.ERROR_HOST_LOOKUP, WebViewClient.ERROR_CONNECT, WebViewClient.ERROR_TIMEOUT,
            WebViewClient.ERROR_IO, WebViewClient.ERROR_PROXY_AUTHENTICATION,
        )
    }
}
