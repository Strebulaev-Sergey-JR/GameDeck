package app.gamedeck.play

import android.app.Activity
import android.app.AlertDialog
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.content.Context
import android.content.Intent
import app.gamedeck.Games
import app.gamedeck.Language
import app.gamedeck.Library
import app.gamedeck.R
import app.gamedeck.SessionStore
import app.gamedeck.ShellActivity
import app.gamedeck.light.Clash
import app.gamedeck.showFullscreen
import java.io.IOException
import java.text.DateFormat
import java.util.Calendar
import java.util.Date
import java.util.concurrent.CountDownLatch

/** What a player sees and decides of a game's saves in Steam's cloud. */
object Saves {
    /**
     * [sent] is when Steam last said that it has what was sent, or 0; [waiting]: there are saves it has
     * not been given; [previous]: when the choice was made whose losing side can be brought back.
     */
    class State(val sent: Long, val waiting: Boolean, val clash: Clash?, val previous: Long?)

    /** Null where nothing can be told: Valve's client brings the saves itself. Not for the main thread. */
    fun look(context: Context, user: Long, appId: Int): State? {
        val account = SteamAccount(context, user, appId)
        // Of a deleted game only what was noted down is left to go by.
        if (!Games.installed(context, appId)) return State(account.lastSent, account.together && account.waiting, null, null)
        if (!SteamChoice.light(context, appId)) return null
        val clash = account.clash
        val unsent = SteamFacts.load(context, appId)?.let(account::look)?.unsent().orEmpty()
        val previous = account.previous.takeIf { clash == null && !GameActivity.running(context) }
        return State(account.lastSent, unsent.isNotEmpty(), clash, previous)
    }

    /** The player keeps the phone's saves with [mine], the cloud's without. Not for the main thread. */
    fun choose(context: Context, user: Long, appId: Int, mine: Boolean) {
        val account = SteamAccount(context, user, appId)
        account.choose(mine)
        // Should it not get through now, this has it done later.
        account.begin()
        if (!SteamLater.now(context, appId)) SteamLater.plan(context)
    }

    /** Puts back the saves that gave way to the last choice. Not for the main thread. */
    fun bringBack(context: Context, user: Long, appId: Int) {
        val facts = SteamFacts.load(context, appId) ?: throw IOException("Nothing is known of the game")
        val lock = SteamAccount.lock(context) ?: throw IOException("The game has the saves")
        try {
            val account = SteamAccount(context, user, appId)
            val saves = account.cloud(facts) ?: return
            account.begin()
            saves.putBack()
        } finally {
            lock.channel().close()
        }
        if (!SteamLater.now(context, appId)) SteamLater.plan(context)
    }

    /** Says outside the app that a game's saves wait for the player. */
    fun tell(context: Context, appId: Int) {
        val words = Language.wrap(context)
        val manager = context.getSystemService(NotificationManager::class.java)
        manager.createNotificationChannel(NotificationChannel(CHANNEL, words.getString(R.string.saves_channel), NotificationManager.IMPORTANCE_DEFAULT))
        val name = SessionStore(context).load()?.let { Library.owned(context, it.steamId, appId) }?.name ?: words.getString(R.string.app_name)
        val open = PendingIntent.getActivity(
            context, appId,
            Intent(context, ShellActivity::class.java).setAction(ShellActivity.SHOW).putExtra(ShellActivity.EXTRA_GAME, appId)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_REORDER_TO_FRONT or Intent.FLAG_ACTIVITY_SINGLE_TOP),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT,
        )
        val said = words.getString(R.string.saves_notice)
        manager.notify(
            CHANNEL, appId,
            Notification.Builder(context, CHANNEL)
                .setSmallIcon(android.R.drawable.stat_sys_warning)
                .setContentTitle(name)
                .setContentText(said)
                .setStyle(Notification.BigTextStyle().bigText(said))
                .setContentIntent(open)
                .setOnlyAlertOnce(true)
                .setAutoCancel(true)
                .build(),
        )
    }

    /** There is nothing left to ask of the game. */
    fun quiet(context: Context, appId: Int) = context.getSystemService(NotificationManager::class.java).cancel(CHANNEL, appId)

    private const val CHANNEL = "saves"
}

/** A moment as it is said: the time alone for today, else with the day. */
fun Context.moment(seconds: Long): String {
    val locale = resources.configuration.locales[0]
    val then = Calendar.getInstance().apply { timeInMillis = seconds * 1000 }
    val now = Calendar.getInstance()
    val today = then.get(Calendar.YEAR) == now.get(Calendar.YEAR) && then.get(Calendar.DAY_OF_YEAR) == now.get(Calendar.DAY_OF_YEAR)
    val format = if (today) DateFormat.getTimeInstance(DateFormat.SHORT, locale) else DateFormat.getDateTimeInstance(DateFormat.MEDIUM, DateFormat.SHORT, locale)
    return format.format(Date(seconds * 1000))
}

/** Asks which saves stay. [later] is told when the player would rather not say now. */
fun Activity.chooseSaves(game: String, clash: Clash, later: () -> Unit = {}, chosen: (mine: Boolean) -> Unit) {
    AlertDialog.Builder(this)
        .setTitle(game)
        .setMessage(getString(R.string.saves_question, moment(clash.mineTime), moment(clash.theirTime)))
        .setPositiveButton(R.string.saves_phone) { _, _ -> chosen(true) }
        .setNegativeButton(R.string.saves_cloud) { _, _ -> chosen(false) }
        .setNeutralButton(R.string.saves_later) { _, _ -> later() }
        // A stray touch or swipe is no answer.
        .setCancelable(false)
        .showFullscreen()
}

/**
 * The same before a game starts, which waits for the answer: true for the phone's saves, false for
 * the cloud's, null to leave both as they are for now. Not for the main thread.
 */
fun GameActivity.askWhichSaves(clash: Clash): Boolean? {
    val answered = CountDownLatch(1)
    var mine: Boolean? = null
    runOnUiThread {
        if (isFinishing || isDestroyed) return@runOnUiThread answered.countDown()
        chooseSaves(title(), clash, later = { answered.countDown() }) {
            mine = it
            answered.countDown()
        }
    }
    answered.await()
    return mine
}
