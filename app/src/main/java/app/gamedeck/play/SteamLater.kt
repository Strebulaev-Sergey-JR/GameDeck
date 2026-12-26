package app.gamedeck.play

import android.app.job.JobInfo
import android.app.job.JobParameters
import android.app.job.JobScheduler
import android.app.job.JobService
import android.content.ComponentName
import android.content.Context
import android.util.Log
import app.gamedeck.Session
import app.gamedeck.SessionStore
import app.gamedeck.SteamException
import app.gamedeck.SteamLink
import kotlin.concurrent.thread

/**
 * Brings to Steam what a game could not bring itself: it was played without a network, or Android
 * ended it. A running game keeps putting this off, so it begins once no game does that any more.
 */
class SteamLater : JobService() {
    @Volatile private var stopped = false

    override fun onStartJob(parameters: JobParameters): Boolean {
        thread(name = "steam-later") {
            val whole = try {
                bring()
            } catch (e: SteamException) {
                Log.w(TAG, "Steam refused", e)
                // Asking again does not help where Steam means it. The next game does so.
                !SteamLine.passes(e.result)
            } catch (e: Exception) {
                Log.w(TAG, "could not reach Steam", e)
                false
            }
            jobFinished(parameters, !whole)
        }
        return true
    }

    override fun onStopJob(parameters: JobParameters): Boolean {
        stopped = true
        return true
    }

    private fun bring(): Boolean {
        val session = SessionStore(this).load() ?: return true
        val user = session.steamId.toLongOrNull() ?: return true
        val games = SteamAccount.open(this, user)
        if (games.isEmpty()) return true
        // A game is running and does it itself.
        val lock = SteamAccount.lock(this) ?: return false
        try {
            return joined(this, session) { joined -> games.all { game -> !stopped && bring(this, joined, user, game) { !stopped } } }
        } finally {
            lock.channel().close()
        }
    }

    companion object {
        private const val TAG = "SteamLater"
        private const val ID = 7

        /** In milliseconds: when it begins, and how long it waits after a failure, longer each time. */
        private const val SOON = 90_000L
        private const val AGAIN = 60_000L

        /** Sets it for a while from now, in place of any earlier time. */
        fun plan(context: Context) {
            val job = JobInfo.Builder(ID, ComponentName(context, SteamLater::class.java))
                .setRequiredNetworkType(JobInfo.NETWORK_TYPE_ANY)
                .setMinimumLatency(SOON)
                .setBackoffCriteria(AGAIN, JobInfo.BACKOFF_POLICY_EXPONENTIAL)
            context.getSystemService(JobScheduler::class.java).schedule(job.build())
        }

        fun stop(context: Context) = context.getSystemService(JobScheduler::class.java).cancel(ID)

        private fun <T> joined(context: Context, session: Session, work: (SteamLine.Joined) -> T): T {
            val letters = SteamLetters()
            return SteamLink(session, SteamLine.id(context)) { steam.addHandler(letters) }.use { work(SteamLine.Joined(it, letters)) }
        }

        private fun bring(context: Context, joined: SteamLine.Joined, user: Long, game: Int, free: () -> Boolean): Boolean {
            // The game was removed: what it left waits until it is back.
            val facts = SteamFacts.load(context, game) ?: return true
            val account = SteamAccount(context, user, game)
            account.sendStats(joined)
            if (account.cloud(facts)?.sync(SteamCloud(joined, game, facts.build), free) == false) {
                // Asking Steam again changes nothing: it is the player who is asked.
                Saves.tell(context, game)
                return true
            }
            Saves.quiet(context, game)
            account.done()
            return true
        }

        /**
         * Brings one game's things to Steam at once, for a player who waits for it. False when that
         * could not be done now, and is left to the job. Not for the main thread.
         */
        fun now(context: Context, appId: Int): Boolean {
            val session = SessionStore(context).load() ?: return false
            val user = session.steamId.toLongOrNull() ?: return false
            val lock = SteamAccount.lock(context) ?: return false
            return try {
                joined(context, session) { bring(context, it, user, appId) { true } }
            } catch (e: Exception) {
                Log.w(TAG, "could not reach Steam", e)
                false
            } finally {
                lock.channel().close()
            }
        }
    }
}
