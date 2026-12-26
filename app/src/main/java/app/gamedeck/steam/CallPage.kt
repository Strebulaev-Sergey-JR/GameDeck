package app.gamedeck.steam

import android.Manifest
import android.content.Context
import android.content.pm.PackageManager
import android.os.Handler
import android.os.Looper
import android.view.View
import android.webkit.PermissionRequest
import android.webkit.WebChromeClient
import android.webkit.WebView
import app.gamedeck.SessionStore
import app.gamedeck.SteamWeb
import app.gamedeck.WebSession
import app.gamedeck.px
import kotlin.concurrent.thread

/**
 * Steam's chat page with no screen, for a call made in a game: the page rings the friend and holds
 * the microphone, and only the app's own buttons are seen of it. [heard] is told when the talk has
 * the microphone, and [ended] when it is over, with whether it ever had it.
 */
class CallPage(
    private val context: Context,
    private val friend: Long,
    private val heard: () -> Unit,
    private val ended: (Boolean) -> Unit,
) : Voice.Line {
    private val main = Handler(Looper.getMainLooper())
    private var web: WebView? = null
    private var gone = false
    private var rung = false
    private var talking = false
    private var silent = 0
    private var waited = 0
    private var muted = false

    init {
        val app = context.applicationContext
        thread(name = "call") {
            val session = runCatching { SessionStore(app).load()?.let { WebSession.get(app, it) } }.getOrNull()
            main.post {
                if (gone) return@post
                if (session == null) finish() else open(session)
            }
        }
    }

    private fun open(session: WebSession) {
        SteamWeb.applyCookies(session)
        val page = SteamWeb.create(
            context,
            onLoading = { view, busy -> if (!busy) ring(view) },
            onGone = { finish() },
            voice = true,
            onError = { _, _ -> finish() },
        )
        page.webChromeClient = object : WebChromeClient() {
            override fun onPermissionRequest(request: PermissionRequest) {
                val allowed = SteamWeb.isSteam(request.origin) && PermissionRequest.RESOURCE_AUDIO_CAPTURE in request.resources &&
                    context.checkSelfPermission(Manifest.permission.RECORD_AUDIO) == PackageManager.PERMISSION_GRANTED
                if (allowed) request.grant(arrayOf(PermissionRequest.RESOURCE_AUDIO_CAPTURE)) else request.deny()
            }
        }
        // It is on no screen, and still has to be laid out as one that is.
        val width = page.px(WIDTH)
        val height = page.px(HEIGHT)
        page.measure(
            View.MeasureSpec.makeMeasureSpec(width, View.MeasureSpec.EXACTLY),
            View.MeasureSpec.makeMeasureSpec(height, View.MeasureSpec.EXACTLY),
        )
        page.layout(0, 0, width, height)
        web = page
        page.loadUrl("${SteamPage.COMMUNITY}/chat/")
        main.postDelayed(::listen, EVERY)
    }

    private fun ring(view: WebView) {
        if (rung || view.url?.contains("/chat") != true) return
        rung = true
        view.evaluateJavascript("${SteamWeb.asset(context, "ring.js")}(${friend - FIRST_ACCOUNT}, true)", null)
    }

    private fun listen() {
        val page = web ?: return
        page.evaluateJavascript("!!(window.__dvTalking && window.__dvTalking())") { answer ->
            if (gone) return@evaluateJavascript
            if (answer == "true") {
                silent = 0
                if (!talking) {
                    talking = true
                    if (muted) mute(true)
                    heard()
                }
            } else if (talking) {
                silent++
            } else {
                waited++
            }
            // A moment of quiet is the microphone being changed, not the talk ending.
            if (silent >= 4 || waited >= PATIENCE) finish() else main.postDelayed(::listen, EVERY)
        }
    }

    private fun finish() {
        if (gone) return
        leave()
        ended(talking)
    }

    override fun mute(on: Boolean) {
        muted = on
        web?.evaluateJavascript("window.__dvMute && window.__dvMute($on)", null)
    }

    override fun leave() {
        gone = true
        web?.destroy()
        web = null
    }

    private companion object {
        const val WIDTH = 480
        const val HEIGHT = 800
        const val EVERY = 2000L

        /** How many looks a call may take to get going. */
        const val PATIENCE = 45

        /** What Steam adds to an account's number to make its identifier. */
        const val FIRST_ACCOUNT = 76561197960265728L
    }
}
