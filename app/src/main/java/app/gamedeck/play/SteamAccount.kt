package app.gamedeck.play

import android.content.Context
import app.gamedeck.Games
import app.gamedeck.Wine
import app.gamedeck.light.SavePlaces
import app.gamedeck.light.SaveSync
import app.gamedeck.light.StatsBook
import `in`.dragonbra.javasteam.enums.EResult
import `in`.dragonbra.javasteam.steam.handlers.steamuserstats.SteamUserStats
import `in`.dragonbra.javasteam.steam.handlers.steamuserstats.callback.UserStatsCallback
import `in`.dragonbra.javasteam.types.SteamID
import java.io.File
import java.io.IOException
import java.io.RandomAccessFile
import java.nio.channels.FileLock
import java.nio.channels.OverlappingFileLockException

/** What one account has in one game: its stats and saves on the phone, and how they come to Steam. */
class SteamAccount(private val context: Context, val user: Long, val appId: Int) {
    private val number = user and 0xffffffffL
    private val place = File(root(context), "$user/$appId")
    private val prefix = Wine(context).prefix

    /** Where the game's libraries find what it gives to Steam's cloud, and what else it has. */
    private val own = File(prefix, "drive_c/$FOLDER/$number/$appId/remote")
    val data = File(prefix, "drive_c/$FOLDER/$number/$appId/local")

    val stats = StatsBook(File(place, "stats"), appId)

    /** There from the start of a game until Steam has everything of it. */
    private val open = File(place, "open")

    /** The game is about to change something. */
    fun begin() {
        place.mkdirs()
        open.writeText("")
    }

    fun done() {
        open.delete()
    }

    /** The folder for the saves, with those that Valve's client keeps for the game, if it ever ran here. */
    fun saves(): File {
        if (own.isDirectory) return own
        data.mkdirs()
        val before = File(prefix, "drive_c/Program Files (x86)/Steam/userdata/$number/$appId/remote")
        if (before.isDirectory) before.copyRecursively(own, overwrite = true) else own.mkdirs()
        return own
    }

    fun cloud(facts: SteamFacts): SaveSync? {
        // A game without room there has no saves in Steam's cloud.
        if (facts.room <= 0) return null
        val anew = !own.isDirectory
        return sync(facts, saves()).apply { if (anew) begin() }
    }

    /** The same for looking only, which changes nothing: null also before the game has had a folder here. */
    fun look(facts: SteamFacts): SaveSync? = if (facts.room <= 0 || !own.isDirectory) null else sync(facts, own)

    private fun sync(facts: SteamFacts, folder: File): SaveSync {
        val places = SavePlaces(File(prefix, "drive_c"), Games.folder(context, appId), folder, facts.rules, user)
        return SaveSync(places, facts.room, facts.mostSaves, notes, kept)
    }

    private val notes get() = File(place, "saves")
    private val kept get() = File(place, "kept")

    /** The saves that wait for the player's word, when Steam last got some, and what a choice has put aside. */
    val clash get() = SaveSync.clash(notes)
    val lastSent get() = SaveSync.lastSent(notes)
    /** When the choice was made whose losing side can be brought back, in Unix seconds. */
    val previous get() = SaveSync.previous(kept)?.name?.substringAfter('-')?.toLongOrNull()

    fun choose(mine: Boolean) = SaveSync.choose(notes, kept, mine)

    /** Whether something of the game has still to reach Steam, or the game is running. */
    val waiting get() = open.isFile

    /** Whether the saves have ever been brought together with the cloud here. */
    val together get() = notes.isFile

    /** Takes what Steam knows of the stats. False when there are none in this game. */
    fun fetchStats(joined: SteamLine.Joined): Boolean {
        val said = askStats(joined, user)
        if (said.result != EResult.OK) return false
        stats.take(said.schema.toByteArray(), said.crcStats, said.stats.associate { it.statId to it.statValue }, said.times())
        return true
    }

    /** Sends the changed stats, which build on what Steam knows by now. */
    fun sendStats(joined: SteamLine.Joined) {
        if (!stats.unsent || !fetchStats(joined)) return
        val letter = stats.letter() ?: return
        val said = joined.letters.store(appId, user, letter)
        if (said.stale || said.outcome != EResult.OK.code()) throw IOException("Steam result ${said.outcome}")
        stats.stored(letter, said.checksum, said.refused)
    }

    fun askStats(joined: SteamLine.Joined, whose: Long): UserStatsCallback =
        joined.link.steam.getHandler(SteamUserStats::class.java)!!.getUserStats(appId, SteamID(whose)).toFuture().answer()

    companion object {
        const val FOLDER = "gamedeck-steam"

        fun root(context: Context) = File(context.filesDir, "steam")

        /** The games of [user] that Steam does not have everything of. */
        fun open(context: Context, user: Long): List<Int> =
            File(root(context), "$user").listFiles().orEmpty().filter { File(it, "open").isFile }.mapNotNull { it.name.toIntOrNull() }

        /**
         * Held by whoever works on the stats and saves, a game or what is sent after it, so that they
         * never do so at once. Android lets go of it when a process ends in any way.
         */
        fun lock(context: Context): FileLock? = try {
            root(context).mkdirs()
            val channel = RandomAccessFile(File(root(context), "lock"), "rw").channel
            channel.tryLock().also { if (it == null) channel.close() }
        } catch (e: OverlappingFileLockException) {
            null
        }
    }
}

/** When each achievement was reached, by its number and bit. */
internal fun UserStatsCallback.times(): Map<Int, List<Int>> = achievementBlocks.associate { it.achievementId to it.unlockTime }
