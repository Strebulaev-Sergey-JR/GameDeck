package app.gamedeck

import android.annotation.SuppressLint
import android.app.Activity
import android.content.ActivityNotFoundException
import android.content.ContentValues
import android.content.Context
import android.content.Intent
import android.graphics.Bitmap
import android.graphics.Color
import android.net.Uri
import android.os.Handler
import android.os.Looper
import android.provider.MediaStore
import android.webkit.CookieManager
import android.webkit.RenderProcessGoneDetail
import android.webkit.URLUtil
import android.webkit.WebResourceError
import android.webkit.WebResourceRequest
import android.webkit.WebStorage
import android.webkit.WebView
import android.webkit.WebViewClient
import android.widget.Toast
import androidx.webkit.WebViewCompat
import androidx.webkit.WebViewFeature
import org.json.JSONObject
import java.io.IOException
import java.net.HttpURLConnection
import java.net.URL
import java.util.Locale

/** Steam's own pages. Only Steam addresses stay inside; everything else goes to the browser. */
object SteamWeb {
    private val domains = listOf("steampowered.com", "steamcommunity.com", "steam-chat.com")

    fun applyCookies(web: WebSession) {
        val manager = CookieManager.getInstance()
        for ((site, cookie) in web.cookies) manager.setCookie(site, cookie)
        manager.flush()
    }

    fun clear() {
        CookieManager.getInstance().removeAllCookies(null)
        CookieManager.getInstance().flush()
        WebStorage.getInstance().deleteAllData()
    }

    /** What Steam calls the app's language. */
    fun language(locale: Locale): String = when (locale.language) {
        "ru" -> "russian"
        "uk" -> "ukrainian"
        "de" -> "german"
        "es" -> "spanish"
        "fr" -> "french"
        "pl" -> "polish"
        "pt" -> "brazilian"
        "tr" -> "turkish"
        "zh" -> "schinese"
        "ja" -> "japanese"
        "ko" -> "koreana"
        else -> "english"
    }

    /** Steam's websites say which language they are shown in by a cookie of their own. */
    fun applyLanguage(context: Context) {
        val language = language(context.resources.configuration.locales[0])
        val manager = CookieManager.getInstance()
        for (host in PAGES) manager.setCookie("https://$host", "Steam_Language=$language; Path=/; Secure; SameSite=None")
    }

    private val PAGES = listOf(
        "store.steampowered.com", "steamcommunity.com", "help.steampowered.com", "checkout.steampowered.com",
        "login.steampowered.com", "steam-chat.com",
    )

    /** A link that leaves Steam is opened only with leave from the player, who sees where it goes. */
    fun leave(context: Context, to: Uri) {
        fun open() = try {
            context.startActivity(Intent(Intent.ACTION_VIEW, to))
        } catch (e: ActivityNotFoundException) {
            Toast.makeText(context, R.string.web_no_app, Toast.LENGTH_LONG).show()
        }
        val screen = context as? Activity ?: return open()
        screen.ask(screen.getString(R.string.web_leave, to.toString().take(LONGEST)), R.string.web_open) { open() }
    }

    /**
     * Saves a file a page offers to the phone's downloads. The cookies sent are those of the address
     * being asked, at every step, so that a redirect elsewhere gets none of Steam's.
     */
    private fun save(context: Context, address: String, agent: String, disposition: String?, type: String?) {
        val name = URLUtil.guessFileName(address, disposition, type)
        val screen = context as? Activity ?: return
        screen.ask(screen.getString(R.string.web_download, name), R.string.download) {
            val app = screen.applicationContext
            val main = Handler(Looper.getMainLooper())
            fun say(words: String) = main.post { Toast.makeText(app, words, Toast.LENGTH_LONG).show() }
            val saved = screen.getString(R.string.web_downloaded, name)
            val failed = screen.getString(R.string.web_download_failed)
            Thread {
                val done = runCatching { fetch(app, address, agent, name, type) }.isSuccess
                say(if (done) saved else failed)
            }.start()
        }
    }

    private fun fetch(context: Context, address: String, agent: String, name: String, type: String?) {
        var next = URL(address)
        var connection: HttpURLConnection
        var steps = 0
        while (true) {
            require(next.protocol == "https")
            connection = next.openConnection() as HttpURLConnection
            connection.instanceFollowRedirects = false
            connection.connectTimeout = 15_000
            connection.readTimeout = 30_000
            connection.setRequestProperty("User-Agent", agent)
            CookieManager.getInstance().getCookie(next.toString())?.let { connection.setRequestProperty("Cookie", it) }
            if (connection.responseCode !in 300..399) break
            next = URL(next, connection.getHeaderField("Location") ?: throw IOException("No address"))
            connection.disconnect()
            if (++steps > 5) throw IOException("Too many redirects")
        }
        try {
            if (connection.responseCode != 200) throw IOException("HTTP ${connection.responseCode}")
            val about = ContentValues().apply {
                put(MediaStore.Downloads.DISPLAY_NAME, name)
                if (!type.isNullOrEmpty()) put(MediaStore.Downloads.MIME_TYPE, type)
                put(MediaStore.Downloads.IS_PENDING, 1)
            }
            val files = context.contentResolver
            val file = files.insert(MediaStore.Downloads.EXTERNAL_CONTENT_URI, about) ?: throw IOException("No room for the file")
            try {
                files.openOutputStream(file).use { out -> connection.inputStream.use { it.copyTo(out ?: throw IOException("Cannot write")) } }
                files.update(file, ContentValues().apply { put(MediaStore.Downloads.IS_PENDING, 0) }, null, null)
            } catch (e: Exception) {
                files.delete(file, null, null)
                throw e
            }
        } finally {
            connection.disconnect()
        }
    }

    private const val LONGEST = 300

    fun isSteam(url: Uri): Boolean {
        val host = url.host ?: return false
        return url.scheme == "https" && domains.any { host == it || host.endsWith(".$it") }
    }

    /** The app's look for Steam's pages, in the colours of the chosen theme: one script for every page. */
    private fun skin(context: Context): String {
        fun colour(attribute: Int): String {
            val value = context.themed(attribute)
            return "rgba(${Color.red(value)},${Color.green(value)},${Color.blue(value)},${Color.alpha(value) / 255f})"
        }
        val colors = JSONObject()
        for ((name, attribute) in COLOURS) colors.put(name, colour(attribute))
        val config = JSONObject()
            .put("colors", colors)
            .put("css", asset(context, "skin.css"))
            .put("back", context.getString(R.string.back))
            // The app has a bar and tabs of its own, so Steam's header goes.
            .put("shell", true)
        return "${asset(context, "skin.js")}($config);"
    }

    private val COLOURS = listOf(
        "bg" to R.attr.bgBottom,
        "card" to R.attr.card,
        "high" to R.attr.cardHigh,
        "edge" to R.attr.cardEdge,
        "text" to R.attr.text,
        "muted" to R.attr.textMuted,
        "accent" to R.attr.accent,
        "on-accent" to R.attr.onAccent,
        "soft" to R.attr.accentSoft,
    )

    fun asset(context: Context, name: String) = context.assets.open("steam/$name").bufferedReader().use { it.readText() }

    /** Keeps the page inside the screen; see fit.js. */
    private fun fit(view: WebView) {
        val width = (view.width / view.resources.displayMetrics.density).toInt()
        // Steam's own chat shows two panes, so as Steam sends it, it gets room for both.
        val chat = if (Look.steamOriginal(view.context)) 480 else 0
        if (width > 0) view.evaluateJavascript("${asset(view.context, "fit.js")}($width, $chat)", null)
    }

    /**
     * Steam's chat lets one talk only in the browsers it names, and this phone's web view is not one
     * of them by name, though it is that very engine: for the chat it goes by the browser's name.
     */
    private fun asChrome(agent: String): String {
        val version = Regex("Chrome/(\\d+)").find(agent)?.groupValues?.get(1) ?: return agent
        return "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/$version.0.0.0 Safari/537.36"
    }

    @SuppressLint("SetJavaScriptEnabled")
    fun create(
        context: Context,
        onLoading: (WebView, Boolean) -> Unit,
        onGone: (WebView) -> Unit,
        /** The page has something to show, though it may still be loading. */
        onShown: (WebView) -> Unit = {},
        /** True for a link the app answers with a screen of its own. */
        onLink: (Uri) -> Boolean = { false },
        /** Who answers when a page wants a file or the microphone. */
        asks: WebAsks? = null,
        /** Steam's chat: it may be talked in. */
        voice: Boolean = false,
        /** The page could not be fetched; the number is the web engine's for why. */
        onError: (WebView, Int) -> Unit = { _, _ -> },
        /** A link only the Steam program on a computer takes, which the app may still act on. */
        onSteam: (Uri) -> Unit = {},
    ) = WebView(context).apply {
        setBackgroundColor(Color.parseColor("#1B2838"))
        settings.javaScriptEnabled = true
        settings.domStorageEnabled = true
        settings.allowFileAccess = false
        settings.allowContentAccess = false
        // Honour the page's own viewport, so Steam lays itself out for the phone's width.
        settings.useWideViewPort = true
        settings.loadWithOverviewMode = true
        // The phone's font size setting would push Steam's fixed layouts off the screen.
        settings.textZoom = 100
        settings.builtInZoomControls = true
        settings.displayZoomControls = false
        if (voice) {
            settings.userAgentString = asChrome(settings.userAgentString)
            // The others' voices start by themselves.
            settings.mediaPlaybackRequiresUserGesture = false
        }
        if (asks != null) webChromeClient = asks.chrome()
        val tap = if (voice) asset(context, "voice.js") else null
        val origins = domains.flatMap { setOf("https://$it", "https://*.$it") }.toSet()
        val tapEarly = tap != null && WebViewFeature.isFeatureSupported(WebViewFeature.DOCUMENT_START_SCRIPT)
        if (tapEarly) WebViewCompat.addDocumentStartJavaScript(this, tap!!, origins)
        val skin = if (Look.steamOriginal(context)) null else skin(context)
        // Before the page's own scripts where the phone's web engine can do that, so that Steam's look never shows.
        val early = skin != null && WebViewFeature.isFeatureSupported(WebViewFeature.DOCUMENT_START_SCRIPT)
        if (early) WebViewCompat.addDocumentStartJavaScript(this, skin!!, origins)
        addOnLayoutChangeListener { view, left, _, right, _, oldLeft, _, oldRight, _ ->
            if (right - left != oldRight - oldLeft) fit(view as WebView)
        }
        applyLanguage(context)
        setDownloadListener { address, agent, disposition, type, _ ->
            if (address.startsWith("https://")) save(context, address, agent, disposition, type)
            else Toast.makeText(context, R.string.web_download_failed, Toast.LENGTH_LONG).show()
        }
        webViewClient = object : WebViewClient() {
            override fun shouldOverrideUrlLoading(view: WebView, request: WebResourceRequest): Boolean {
                val to = request.url
                if (isSteam(to)) return request.isForMainFrame && request.hasGesture() && onLink(to)
                if (to.scheme == "steam") {
                    if (request.hasGesture()) onSteam(to)
                    return true
                }
                if (!request.isForMainFrame) return true
                // Steam still writes some of its own addresses the old way.
                val safe = to.buildUpon().scheme("https").build()
                when {
                    to.scheme == "http" && isSteam(safe) -> view.loadUrl(safe.toString())
                    to.scheme == "http" || to.scheme == "https" || to.scheme == "mailto" -> leave(view.context, to)
                    request.hasGesture() -> Toast.makeText(view.context, R.string.web_no_app, Toast.LENGTH_LONG).show()
                }
                return true
            }

            override fun onReceivedError(view: WebView, request: WebResourceRequest, error: WebResourceError) {
                if (request.isForMainFrame) onError(view, error.errorCode)
            }

            override fun onPageStarted(view: WebView, url: String?, favicon: Bitmap?) {
                onLoading(view, true)
            }

            override fun onPageCommitVisible(view: WebView, url: String?) {
                if (skin != null && !early) view.evaluateJavascript(skin, null)
                if (tap != null && !tapEarly) view.evaluateJavascript(tap, null)
                fit(view)
                onShown(view)
            }

            override fun onPageFinished(view: WebView, url: String?) {
                if (skin != null && !early) view.evaluateJavascript(skin, null)
                fit(view)
                onLoading(view, false)
            }

            override fun onRenderProcessGone(view: WebView, detail: RenderProcessGoneDetail): Boolean {
                onGone(view)
                return true
            }
        }
    }
}
