package app.gamedeck.steam

import android.app.ActivityManager
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.media.AudioDeviceInfo
import android.media.AudioManager
import android.os.Build
import android.os.IBinder
import android.widget.Toast
import app.gamedeck.Language
import app.gamedeck.R
import app.gamedeck.SignInActivity
import app.gamedeck.play.GameActivity
import java.io.File

/**
 * Keeps a conversation by voice going while the player is elsewhere, in a game most of all, and is
 * what the microphone, the speaker and the end of the talk are asked of from anywhere. The talk
 * itself is Steam's chat page: one on a screen of the app, or [CallPage] for a call made in a game.
 * What goes on is kept in a file, as the game's process has to know it too.
 */
class Voice : Service() {
    /** What holds the microphone. */
    interface Line {
        fun mute(on: Boolean)
        fun leave()
    }

    /** A talk as the screens show it; [since] is 0 while the friend is still being called. */
    data class Talking(val name: String?, val since: Long, val muted: Boolean)

    /** The page without a screen, where the talk is its. */
    private var dialled: CallPage? = null

    override fun attachBaseContext(base: Context) = super.attachBaseContext(Language.wrap(base))

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        when (intent?.action) {
            MUTE -> line?.let {
                val next = muted.not()
                muted = next
                it.mute(next)
                tell()
            } ?: stopSelf()
            SPEAKER -> if (line == null) {
                stopSelf()
            } else {
                route(!speaker(this))
                tell()
            }
            LEAVE -> {
                drop()
                stopSelf()
            }
            DIAL -> dial(intent.getLongExtra(EXTRA_FRIEND, 0), intent.getStringExtra(EXTRA_NAME))
            else -> {
                // A page on a screen has the microphone.
                dialled?.leave()
                dialled = null
                begin(intent?.getStringExtra(EXTRA_NAME), System.currentTimeMillis())
                foreground()
            }
        }
        return START_NOT_STICKY
    }

    private fun begin(who: String?, at: Long) {
        name = who
        since = at
        muted = false
    }

    /** Calls a friend with no screen of Steam's on view, over a game that goes on. */
    private fun dial(friend: Long, who: String?) {
        drop()
        begin(who, 0)
        if (!foreground()) return toast(R.string.call_failed)
        val page = CallPage(
            this, friend,
            heard = {
                since = System.currentTimeMillis()
                tell()
            },
            ended = { reached ->
                if (!reached) toast(R.string.call_failed)
                drop()
                stopSelf()
            },
        )
        dialled = page
        line = page
    }

    private fun toast(words: Int) = Toast.makeText(this, words, Toast.LENGTH_LONG).show()

    /** Ends whatever talk there is. */
    private fun drop() {
        // Let go of first, so that a screen that is left does not stop this service on its way.
        val old = line
        line = null
        dialled = null
        old?.leave()
    }

    private fun notification(): Notification {
        getSystemService(NotificationManager::class.java).createNotificationChannel(
            NotificationChannel(CHANNEL, getString(R.string.steam_voice_on), NotificationManager.IMPORTANCE_LOW),
        )
        // To the game where one runs, or else to the app.
        val back = if (GameActivity.running(this)) {
            Intent(this, GameActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_REORDER_TO_FRONT)
        } else {
            Intent(this, SignInActivity::class.java)
        }
        fun action(words: Int, what: String) = Notification.Action.Builder(
            null, getString(words),
            PendingIntent.getService(this, 0, Intent(this, Voice::class.java).setAction(what), PendingIntent.FLAG_IMMUTABLE),
        ).build()
        return Notification.Builder(this, CHANNEL)
            .setSmallIcon(R.drawable.ic_call)
            .setContentTitle(name ?: getString(R.string.steam_voice_on))
            .setContentText(getString(if (since == 0L) R.string.call_calling else R.string.steam_voice_on))
            // Android counts how long the talk has been going on.
            .setWhen(since)
            .setShowWhen(since != 0L)
            .setUsesChronometer(since != 0L)
            .setOngoing(true)
            .setOnlyAlertOnce(true)
            .setContentIntent(PendingIntent.getActivity(this, 0, back, PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT))
            .addAction(action(if (muted) R.string.call_unmute else R.string.call_mute, MUTE))
            .addAction(action(if (speaker(this)) R.string.call_speaker_off else R.string.call_speaker, SPEAKER))
            .addAction(action(R.string.call_end, LEAVE))
            .build()
    }

    /** False where Android refused, which it does to what is asked from the background. */
    private fun foreground(): Boolean {
        write()
        return try {
            startForeground(ID, notification(), ServiceInfo.FOREGROUND_SERVICE_TYPE_MICROPHONE)
            true
        } catch (e: Exception) {
            // A talk on a screen goes on for as long as the app is left alone.
            stopSelf()
            false
        }
    }

    private fun tell() {
        write()
        getSystemService(NotificationManager::class.java).notify(ID, notification())
    }

    private fun write() {
        File(filesDir, FILE).writeText("$since\n$muted\n${name.orEmpty()}")
    }

    /** The speaker, or else the headphones where there are some and the earpiece where not. */
    private fun route(loud: Boolean) {
        val audio = getSystemService(AudioManager::class.java)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            val wanted = if (loud) listOf(AudioDeviceInfo.TYPE_BUILTIN_SPEAKER) else QUIET
            val devices = audio.availableCommunicationDevices
            val device = wanted.firstNotNullOfOrNull { type -> devices.firstOrNull { it.type == type } }
            if (device == null) audio.clearCommunicationDevice() else audio.setCommunicationDevice(device)
        } else {
            @Suppress("DEPRECATION")
            audio.isSpeakerphoneOn = loud
        }
    }

    /** The app was swiped away, and the talk with it. */
    override fun onTaskRemoved(rootIntent: Intent?) {
        drop()
        stopSelf()
    }

    override fun onDestroy() {
        // A page of this service's own has nothing to live for without it.
        dialled?.let {
            if (line === it) line = null
            it.leave()
        }
        dialled = null
        File(filesDir, FILE).delete()
    }

    companion object {
        private const val CHANNEL = "voice"
        private const val ID = 3
        private const val FILE = "talk"
        private const val MUTE = "mute"
        private const val SPEAKER = "speaker"
        private const val LEAVE = "leave"
        private const val DIAL = "dial"
        private const val EXTRA_FRIEND = "friend"
        private const val EXTRA_NAME = "name"
        private val QUIET = listOf(
            AudioDeviceInfo.TYPE_BLUETOOTH_SCO, AudioDeviceInfo.TYPE_WIRED_HEADSET, AudioDeviceInfo.TYPE_USB_HEADSET,
            AudioDeviceInfo.TYPE_BUILTIN_EARPIECE,
        )

        /** What holds the microphone now, in the app's process. */
        var line: Line? = null

        private var name: String? = null
        private var since = 0L
        private var muted = false

        /** A page on a screen of the app has the microphone. */
        fun start(context: Context, who: String?) {
            context.startForegroundService(Intent(context, Voice::class.java).putExtra(EXTRA_NAME, who))
        }

        fun stop(context: Context) {
            context.stopService(Intent(context, Voice::class.java))
        }

        /** Calls a friend from where there is no screen of Steam's. The microphone has to be allowed already. */
        fun dial(context: Context, friend: Long, who: String) {
            context.startForegroundService(
                Intent(context, Voice::class.java).setAction(DIAL).putExtra(EXTRA_FRIEND, friend).putExtra(EXTRA_NAME, who),
            )
        }

        private fun ask(context: Context, what: String) {
            context.startService(Intent(context, Voice::class.java).setAction(what))
        }

        fun toggleMicrophone(context: Context) = ask(context, MUTE)

        fun toggleSpeaker(context: Context) = ask(context, SPEAKER)

        fun leave(context: Context) {
            if (current(context) != null) ask(context, LEAVE)
        }

        fun speaker(context: Context): Boolean {
            val audio = context.getSystemService(AudioManager::class.java)
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
                return audio.communicationDevice?.type == AudioDeviceInfo.TYPE_BUILTIN_SPEAKER
            }
            @Suppress("DEPRECATION")
            return audio.isSpeakerphoneOn
        }

        /** The talk that goes on, or null. Asked from either process of the app. */
        fun current(context: Context): Talking? {
            // The file outlives a process that was killed, so the service is asked after too.
            @Suppress("DEPRECATION")
            val running = context.getSystemService(ActivityManager::class.java).getRunningServices(Int.MAX_VALUE)
                .any { it.service.className == Voice::class.java.name }
            if (!running) return null
            val lines = runCatching { File(context.filesDir, FILE).readLines() }.getOrNull() ?: return null
            if (lines.size < 2) return null
            return Talking(lines.getOrNull(2)?.ifEmpty { null }, lines[0].toLongOrNull() ?: 0, lines[1] == "true")
        }
    }
}
