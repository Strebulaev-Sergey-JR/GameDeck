package app.gamedeck.steam

import android.app.Application
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.media.AudioManager
import android.media.Ringtone
import android.media.RingtoneManager
import android.os.Build
import android.os.Handler
import android.os.Looper
import app.gamedeck.Language
import app.gamedeck.R
import app.gamedeck.ShellActivity
import app.gamedeck.play.GameActivity

/**
 * A friend is calling: the phone rings and a notification offers to take or refuse the call, and so
 * does whatever screen of this process is on view. Rings until answered, refused or given up.
 */
object Ring {
    class Call(val friend: Long, val name: String, private val refuse: () -> Unit) {
        fun decline(context: Context) {
            Ring.stop(context)
            refuse()
        }
    }

    private val main = Handler(Looper.getMainLooper())
    private var tone: Ringtone? = null
    private var receiver: BroadcastReceiver? = null
    private var given: Runnable? = null

    var current: Call? = null
        private set

    /** Shows the call on the screen that is on view, and takes it away when told null. */
    var screen: ((Call?) -> Unit)? = null
        set(value) {
            field = value
            current?.let { value?.invoke(it) }
        }

    /** Main thread only. */
    fun incoming(context: Context, friend: Long, name: String, refuse: () -> Unit) {
        val game = Application.getProcessName().endsWith(":game")
        // A game that is put away leaves it to the app's chat, where that one is waiting.
        if (game && screen == null && ChatWatch.running(context)) return
        stop(context)
        val app = context.applicationContext
        val words = Language.wrap(app)
        val call = Call(friend, name.ifEmpty { words.getString(R.string.steam_call) }, refuse)
        current = call
        if (app.getSystemService(AudioManager::class.java).ringerMode == AudioManager.RINGER_MODE_NORMAL) {
            tone = RingtoneManager.getRingtone(app, RingtoneManager.getDefaultUri(RingtoneManager.TYPE_RINGTONE))?.apply {
                isLooping = true
                play()
            }
        }
        post(app, words, call, game)
        given = Runnable { stop(app) }.also { main.postDelayed(it, PATIENCE) }
        screen?.invoke(call)
    }

    private fun post(context: Context, words: Context, call: Call, game: Boolean) {
        val manager = context.getSystemService(NotificationManager::class.java)
        manager.createNotificationChannel(
            NotificationChannel(CHANNEL, words.getString(R.string.call_channel), NotificationManager.IMPORTANCE_HIGH)
                // It rings by itself, for as long as the call does.
                .apply { setSound(null, null) },
        )
        val declined = object : BroadcastReceiver() {
            override fun onReceive(at: Context, intent: Intent) {
                current?.decline(context)
            }
        }
        receiver = declined
        val filter = IntentFilter(DECLINE)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            context.registerReceiver(declined, filter, Context.RECEIVER_NOT_EXPORTED)
        } else {
            context.registerReceiver(declined, filter)
        }
        // Taking the call needs the app on view: the game where one runs here, the app otherwise.
        val accept = Intent(context, if (game) GameActivity::class.java else ShellActivity::class.java)
            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_REORDER_TO_FRONT or Intent.FLAG_ACTIVITY_SINGLE_TOP)
            .putExtra(EXTRA_FRIEND, call.friend)
            .putExtra(EXTRA_NAME, call.name)
        val answer = PendingIntent.getActivity(context, ID, accept, PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT)
        val refuse = PendingIntent.getBroadcast(
            context, ID, Intent(DECLINE).setPackage(context.packageName), PendingIntent.FLAG_IMMUTABLE,
        )
        val notification = Notification.Builder(context, CHANNEL)
            .setSmallIcon(R.drawable.ic_call)
            .setContentTitle(words.getString(R.string.call_incoming, call.name))
            .setCategory(Notification.CATEGORY_CALL)
            .setContentIntent(answer)
            .setOngoing(true)
            .addAction(Notification.Action.Builder(null, words.getString(R.string.call_accept), answer).build())
            .addAction(Notification.Action.Builder(null, words.getString(R.string.call_decline), refuse).build())
            .build()
        manager.notify(ID, notification)
    }

    /** Silent, and nothing of it left to be seen. */
    fun stop(context: Context) {
        val app = context.applicationContext
        tone?.stop()
        tone = null
        given?.let(main::removeCallbacks)
        given = null
        receiver?.let(app::unregisterReceiver)
        receiver = null
        app.getSystemService(NotificationManager::class.java).cancel(ID)
        if (current == null) return
        current = null
        screen?.invoke(null)
    }

    /** Whose call a notification was pressed to take. */
    const val EXTRA_FRIEND = "call"
    const val EXTRA_NAME = "caller"
    private const val DECLINE = "app.gamedeck.DECLINE_CALL"
    private const val CHANNEL = "calls"
    private const val ID = 32

    /** A call nobody takes is given up. */
    private const val PATIENCE = 45_000L
}
