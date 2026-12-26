package app.gamedeck

import android.content.Context
import com.google.protobuf.GeneratedMessage
import `in`.dragonbra.javasteam.enums.EResult
import `in`.dragonbra.javasteam.steam.handlers.steamapps.SteamApps
import `in`.dragonbra.javasteam.steam.handlers.steamcontent.SteamContent
import `in`.dragonbra.javasteam.steam.handlers.steamunifiedmessages.UnifiedService
import `in`.dragonbra.javasteam.steam.handlers.steamuser.ChatMode
import `in`.dragonbra.javasteam.steam.handlers.steamuser.LogOnDetails
import `in`.dragonbra.javasteam.steam.handlers.steamuser.SteamUser
import `in`.dragonbra.javasteam.steam.handlers.steamuser.callback.LoggedOnCallback
import `in`.dragonbra.javasteam.steam.steamclient.SteamClient
import `in`.dragonbra.javasteam.steam.steamclient.callbackmgr.CallbackManager
import `in`.dragonbra.javasteam.steam.steamclient.callbackmgr.CallbackMsg
import `in`.dragonbra.javasteam.steam.steamclient.callbacks.ConnectedCallback
import `in`.dragonbra.javasteam.steam.steamclient.callbacks.DisconnectedCallback
import org.bouncycastle.jce.provider.BouncyCastleProvider
import java.io.Closeable
import java.io.IOException
import java.security.Security
import java.util.concurrent.CompletableFuture
import java.util.concurrent.ExecutionException
import java.util.concurrent.TimeUnit
import java.util.concurrent.TimeoutException
import kotlin.concurrent.thread
import kotlin.random.Random

/**
 * A signed-on connection to Steam's servers, for what the web API cannot do. Steam says some things
 * once and at the very start: [before] is there to get ready for them.
 */
class SteamLink(
    session: Session,
    loginId: Int,
    /** The chat asks for Steam's newer way of passing messages on. */
    chatMode: ChatMode = ChatMode.DEFAULT,
    before: SteamLink.() -> Unit = {},
) : Closeable {
    private val client: SteamClient
    private val callbacks: CallbackManager

    @Volatile
    private var open = true

    val apps: SteamApps
    val content: SteamContent
    val cellId: Int? get() = client.cellID
    val steam: SteamClient get() = client

    init {
        useFullCrypto()
        client = SteamClient()
        callbacks = CallbackManager(client)
        apps = client.getHandler(SteamApps::class.java)!!
        content = client.getHandler(SteamContent::class.java)!!
        val user = client.getHandler(SteamUser::class.java)!!
        val signedOn = CompletableFuture<Unit>()

        callbacks.subscribe(ConnectedCallback::class.java) {
            // Without an account there is still what Steam gives to anybody.
            if (session.account.isEmpty()) user.logOnAnonymous() else user.logOn(
                LogOnDetails(
                    username = session.account,
                    accessToken = session.refreshToken,
                    shouldRememberPassword = true,
                    // Its own id, so this sign-on does not push out another one of the account, and the
                    // same every time, as one device's is: a new one per connection looks like many.
                    loginID = loginId,
                    chatMode = chatMode,
                ),
            )
        }
        callbacks.subscribe(LoggedOnCallback::class.java) {
            if (it.result == EResult.OK) signedOn.complete(Unit)
            else signedOn.completeExceptionally(SteamException(it.result.code()))
        }
        callbacks.subscribe(DisconnectedCallback::class.java) {
            signedOn.completeExceptionally(IOException("Steam closed the connection"))
        }

        before()
        thread(name = "steam-callbacks", isDaemon = true) {
            while (open) callbacks.runWaitCallbacks(500L)
        }
        client.connect()

        try {
            signedOn.get(60, TimeUnit.SECONDS)
        } catch (e: ExecutionException) {
            close()
            throw e.cause ?: e
        } catch (e: TimeoutException) {
            close()
            throw IOException("Steam did not answer")
        } catch (e: InterruptedException) {
            close()
            throw e
        }
    }

    /** Hears of everything of one kind that Steam sends from here on. */
    fun <T : CallbackMsg> subscribe(kind: Class<T>, heard: (T) -> Unit) {
        callbacks.subscribe(kind) { heard(it) }
    }

    /** Hears of what one of Steam's services says unasked. */
    fun <S : UnifiedService, N : GeneratedMessage.Builder<N>> notified(service: Class<S>, kind: Class<N>, heard: (N) -> Unit) {
        callbacks.subscribeServiceNotification(service, kind) { heard(it.body) }
    }

    override fun close() {
        if (!open) return
        open = false
        client.disconnect()
    }

    companion object {
        /** Chosen once for this install. */
        fun loginId(context: Context): Int {
            val prefs = context.getSharedPreferences("device", Context.MODE_PRIVATE)
            prefs.getInt("login_id", 0).takeIf { it != 0 }?.let { return it }
            return Random.nextInt(1, Int.MAX_VALUE).also { prefs.edit().putInt("login_id", it).apply() }
        }

        /** Android ships a cut-down provider under the same name, without the AES modes Steam uses. */
        private fun useFullCrypto() {
            if (Security.getProvider("BC")?.javaClass == BouncyCastleProvider::class.java) return
            Security.removeProvider("BC")
            Security.addProvider(BouncyCastleProvider())
        }
    }
}
