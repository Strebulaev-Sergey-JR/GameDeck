package app.gamedeck.steam

import android.app.ActivityManager
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Person
import android.app.RemoteInput
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.SharedPreferences
import android.content.pm.ServiceInfo
import android.os.Build
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import app.gamedeck.Language
import app.gamedeck.R
import app.gamedeck.SessionStore
import app.gamedeck.ShellActivity

/** The notifications of friends' messages, with a reply written right in them. */
object ChatAlerts {
    private const val CHANNEL = "messages"
    private const val ID = 30
    private const val KEPT = 6

    /** Said of each friend and not yet read: who wrote it (null for the player), the words and when. */
    private val said = HashMap<Long, MutableList<Triple<String?, String, Long>>>()

    private fun manager(context: Context) = context.getSystemService(NotificationManager::class.java)

    fun allowed(context: Context) = manager(context).areNotificationsEnabled()

    /** The chat's own settings. The old mode is the one that reads again what another process wrote. */
    @Suppress("DEPRECATION")
    fun settings(context: Context): SharedPreferences = context.getSharedPreferences("chat", Context.MODE_MULTI_PROCESS)

    fun enabled(context: Context) = settings(context).getBoolean("notify", true)

    fun enable(context: Context, on: Boolean) {
        settings(context).edit().putBoolean("notify", on).commit()
    }

    /** Words for a message that is not words. */
    fun words(context: Context, message: Message): String {
        if (message.invite != null) return context.getString(R.string.chat_invitation)
        val shown = Rich.of(message.text)
        return shown.text.ifEmpty { context.getString(if (shown.name == null) R.string.chat_photo else R.string.chat_sticker) }
    }

    @Synchronized
    fun post(context: Context, friend: Long, name: String, message: Message) {
        val lines = said.getOrPut(friend) { mutableListOf() }
        lines += Triple(name, words(Language.wrap(context), message), message.time * 1000)
        while (lines.size > KEPT) lines.removeAt(0)
        show(context, friend, quiet = false)
    }

    /** The player answered from the notification: it shows that. */
    @Synchronized
    fun replied(context: Context, friend: Long, text: String) {
        val lines = said.getOrPut(friend) { mutableListOf() }
        lines += Triple(null, text, System.currentTimeMillis())
        while (lines.size > KEPT) lines.removeAt(0)
        show(context, friend, quiet = true)
    }

    /** The account is signed out. */
    @Synchronized
    fun clearAll(context: Context) = said.keys.toList().forEach { clear(context, it) }

    @Synchronized
    fun clear(context: Context, friend: Long) {
        said.remove(friend)
        manager(context).cancel(friend.toString(), ID)
    }

    private fun show(context: Context, friend: Long, quiet: Boolean) {
        val lines = said[friend] ?: return
        val words = Language.wrap(context)
        manager(context).createNotificationChannel(
            NotificationChannel(CHANNEL, words.getString(R.string.chat_channel), NotificationManager.IMPORTANCE_HIGH),
        )
        val other = lines.firstNotNullOfOrNull { it.first } ?: words.getString(R.string.steam_chat)
        val person = Person.Builder().setName(other).build()
        val style = Notification.MessagingStyle(Person.Builder().setName(words.getString(R.string.chat_you)).build())
        for ((from, text, time) in lines) style.addMessage(text, time, if (from == null) null else person)
        val open = PendingIntent.getActivity(
            context, friend.hashCode(),
            Intent(context, ShellActivity::class.java)
                .putExtra(ShellActivity.EXTRA_CHAT, friend)
                // Brought up over a game that is put away, which clearing what is above the app would end.
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_REORDER_TO_FRONT or Intent.FLAG_ACTIVITY_SINGLE_TOP),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT,
        )
        // Android writes the reply into the intent, so this one has to be open to that.
        val answer = PendingIntent.getService(
            context, friend.hashCode(),
            Intent(context, ChatWatch::class.java).setAction(ChatWatch.REPLY).putExtra(ChatWatch.EXTRA_FRIEND, friend),
            PendingIntent.FLAG_UPDATE_CURRENT or if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) PendingIntent.FLAG_MUTABLE else 0,
        )
        val reply = Notification.Action.Builder(null, words.getString(R.string.chat_reply), answer)
            .addRemoteInput(RemoteInput.Builder(ChatWatch.EXTRA_TEXT).setLabel(words.getString(R.string.chat_hint)).build())
            .build()
        val notification = Notification.Builder(context, CHANNEL)
            .setSmallIcon(android.R.drawable.stat_notify_chat)
            .setStyle(style)
            .setCategory(Notification.CATEGORY_MESSAGE)
            .setContentIntent(open)
            .addAction(reply)
            .setAutoCancel(true)
            .setOnlyAlertOnce(quiet)
            .build()
        manager(context).notify(friend.toString(), ID, notification)
    }
}

/**
 * Keeps the chat connected while the app is out of sight, to tell of new messages. Also sends what
 * is answered from a notification.
 */
class ChatWatch : Service() {
    private val handler = Handler(Looper.getMainLooper())
    private var chat: Chat? = null
    private var watching = false

    private val keep = object : Runnable {
        override fun run() {
            chat?.keep()
            handler.postDelayed(this, EVERY)
        }
    }

    override fun attachBaseContext(base: Context) = super.attachBaseContext(Language.wrap(base))

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        if (intent?.action == REPLY) {
            answer(intent)
            return START_NOT_STICKY
        }
        // Android wants to see this at once from a service started this way.
        getSystemService(NotificationManager::class.java).createNotificationChannel(
            NotificationChannel(CHANNEL, getString(R.string.chat_notify), NotificationManager.IMPORTANCE_MIN),
        )
        val notification = Notification.Builder(this, CHANNEL)
            .setSmallIcon(android.R.drawable.stat_notify_chat)
            .setContentTitle(getString(R.string.chat_waiting))
            .setOngoing(true)
            .setContentIntent(
                PendingIntent.getActivity(
                    this, 0,
                    Intent(this, ShellActivity::class.java)
                        .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_REORDER_TO_FRONT or Intent.FLAG_ACTIVITY_SINGLE_TOP),
                    PendingIntent.FLAG_IMMUTABLE,
                ),
            )
            .build()
        try {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.UPSIDE_DOWN_CAKE) {
                startForeground(ID, notification, ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE)
            } else {
                startForeground(ID, notification)
            }
        } catch (e: Exception) {
            // Refused from the background: tried again when the app is next opened.
            stopSelf()
            return START_NOT_STICKY
        }
        val chat = connect()
        if (chat == null) {
            stopSelf()
            return START_NOT_STICKY
        }
        watching = true
        val app = applicationContext
        chat.alerts = { friend, name, message -> ChatAlerts.post(app, friend, name, message) }
        chat.seen = { ChatAlerts.clear(app, it) }
        chat.watch(true)
        handler.removeCallbacks(keep)
        handler.postDelayed(keep, EVERY)
        return START_NOT_STICKY
    }

    private fun connect(): Chat? = SessionStore(this).load()?.let { Chat.of(this, it) }.also { chat = it }

    private fun answer(intent: Intent) {
        val friend = intent.getLongExtra(EXTRA_FRIEND, 0)
        val text = RemoteInput.getResultsFromIntent(intent)?.getCharSequence(EXTRA_TEXT)?.toString()?.trim()
        val chat = chat ?: connect()
        if (chat != null && friend != 0L && !text.isNullOrEmpty()) {
            chat.send(Peer(friend), text)
            chat.read(Peer(friend))
            ChatAlerts.replied(applicationContext, friend, text)
        }
        // Answered where nothing waits for messages: there is nothing to stay for.
        if (!watching) handler.postDelayed({ if (!watching) stopSelf() }, LINGER)
    }

    override fun onDestroy() {
        handler.removeCallbacksAndMessages(null)
        chat?.let {
            it.alerts = null
            it.watch(false)
        }
    }

    companion object {
        /** The code under which the screens ask to show notifications. */
        const val ASKED = 44
        const val REPLY = "reply"
        const val EXTRA_FRIEND = "friend"
        const val EXTRA_TEXT = "text"
        private const val CHANNEL = "watch"
        private const val ID = 31
        private const val EVERY = 60_000L
        private const val LINGER = 30_000L

        /** Where notifications are wanted and may be shown. */
        fun start(context: Context) {
            if (!ChatAlerts.enabled(context) || !ChatAlerts.allowed(context)) return
            try {
                context.startForegroundService(Intent(context, ChatWatch::class.java))
            } catch (e: IllegalStateException) {
                // The app is no longer in sight; it is started the next time it is.
            }
        }

        /** Whether this waits for messages, in the app's process. Asked from either process of the app. */
        fun running(context: Context): Boolean {
            @Suppress("DEPRECATION")
            return context.getSystemService(ActivityManager::class.java).getRunningServices(Int.MAX_VALUE)
                .any { it.service.className == ChatWatch::class.java.name }
        }

        fun stop(context: Context) {
            context.stopService(Intent(context, ChatWatch::class.java))
        }
    }
}
