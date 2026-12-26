package app.gamedeck.play

import android.content.Context
import android.net.ConnectivityManager
import android.os.Process
import android.os.SystemClock
import android.util.Log
import app.gamedeck.Explained
import app.gamedeck.Games
import app.gamedeck.GameContent
import app.gamedeck.Language
import app.gamedeck.Library
import app.gamedeck.R
import app.gamedeck.Session
import app.gamedeck.SessionStore
import app.gamedeck.SteamLink
import app.gamedeck.Wine
import app.gamedeck.light.Board
import app.gamedeck.light.Clan
import app.gamedeck.light.Clash
import app.gamedeck.light.Desk
import app.gamedeck.light.Entry
import app.gamedeck.light.Glance
import app.gamedeck.light.Licence
import app.gamedeck.light.Needs
import app.gamedeck.light.Outcome
import app.gamedeck.light.People
import app.gamedeck.light.Person
import app.gamedeck.light.Picture
import app.gamedeck.light.PlayedGame
import app.gamedeck.light.Player
import app.gamedeck.light.Records
import app.gamedeck.light.Share
import app.gamedeck.light.Source
import app.gamedeck.light.StatsPost
import app.gamedeck.light.Uploaded
import app.gamedeck.light.WorkshopItem
import `in`.dragonbra.javasteam.enums.EFriendRelationship
import `in`.dragonbra.javasteam.enums.ELeaderboardDisplayType
import `in`.dragonbra.javasteam.enums.ELeaderboardSortMethod
import `in`.dragonbra.javasteam.enums.EPersonaState
import `in`.dragonbra.javasteam.enums.EResult
import `in`.dragonbra.javasteam.protobufs.steamclient.SteammessagesPublishedfileSteamclient.CPublishedFile_GetUserFiles_Request
import `in`.dragonbra.javasteam.rpc.service.PublishedFile
import `in`.dragonbra.javasteam.steam.handlers.steamapps.GamePlayedInfo
import `in`.dragonbra.javasteam.steam.handlers.steamapps.License
import `in`.dragonbra.javasteam.steam.handlers.steamapps.PICSRequest
import `in`.dragonbra.javasteam.steam.handlers.steamapps.callback.LicenseListCallback
import `in`.dragonbra.javasteam.steam.handlers.steamfriends.SteamFriends
import `in`.dragonbra.javasteam.steam.handlers.steamfriends.callback.FriendsListCallback
import `in`.dragonbra.javasteam.steam.handlers.steamfriends.callback.NicknameListCallback
import `in`.dragonbra.javasteam.steam.handlers.steamfriends.callback.PersonaStateCallback
import `in`.dragonbra.javasteam.steam.handlers.steamunifiedmessages.SteamUnifiedMessages
import `in`.dragonbra.javasteam.steam.handlers.steamuser.callback.AccountInfoCallback
import `in`.dragonbra.javasteam.steam.handlers.steamuser.callback.LoggedOnCallback
import `in`.dragonbra.javasteam.steam.handlers.steamuser.callback.PlayingSessionStateCallback
import `in`.dragonbra.javasteam.steam.handlers.steamuserstats.SteamUserStats
import `in`.dragonbra.javasteam.types.SteamID
import `in`.dragonbra.javasteam.util.Utils
import kotlinx.coroutines.runBlocking
import org.json.JSONObject
import java.io.File
import java.io.IOException
import java.net.HttpURLConnection
import java.net.InetAddress
import java.net.NetworkInterface
import java.net.URL
import java.nio.channels.FileLock
import java.util.concurrent.CountDownLatch
import java.util.concurrent.ExecutionException
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.ScheduledThreadPoolExecutor
import java.util.concurrent.ThreadPoolExecutor
import java.util.concurrent.TimeUnit
import java.util.concurrent.TimeoutException
import java.util.concurrent.atomic.AtomicBoolean
import kotlin.concurrent.thread

/** Steam does not let the account play the game now, for the reason in [message]. */
class NotAllowedException(message: String) : Explained(message)

/**
 * Deviant's own light Steam: answers a game in the player's name with what Steam's servers say, in
 * place of Valve's client. It says nothing that Steam did not, and without a network it says what
 * Steam said the last time and keeps the rest for later.
 */
class LightSteam private constructor(
    private val context: Context,
    private val session: Session,
    private val appId: Int,
    private val lock: FileLock,
) : Source {
    private val me = session.steamId.toLong()
    private val account = SteamAccount(context, me, appId)
    override val stats get() = account.stats

    @Volatile private lateinit var facts: SteamFacts
    @Volatile private lateinit var licence: Licence

    /** Whether the two above are there. */
    @Volatile private var known = false

    /** The connection over which Steam has been told of the game. */
    private var greeted: SteamLine.Joined? = null

    /** Its name and country as Steam gave them last. */
    private val remembered = File(SteamAccount.root(context), "$me/player.json")
    @Volatile private var name = ""
    @Volatile private var country = ""

    /** How far the phone's clock is behind Steam's, in milliseconds. */
    @Volatile private var behind = 0L
    @Volatile private var address: InetAddress? = null
    @Volatile private var licences = emptyList<License>()
    @Volatile private var friends = People(emptyList(), emptyList())
    @Volatile private var nicknames = emptyMap<Long, String>()
    @Volatile private var items = emptyList<WorkshopItem>()
    @Volatile private var freeWeekend = false
    @Volatile private var shown = emptyMap<String, String>()

    /** The account plays on another device, which Steam allows only one of. */
    @Volatile private var elsewhere = false

    /** From here on the saves are the game's alone. */
    @Volatile private var plays = false

    /** Down once Steam has said all that a game asks for at its start, or did not say it in time. */
    private val fresh = CountDownLatch(1)
    private val asked = HashMap<Long, MutableList<(Person?) -> Unit>>()
    private val gathering = AtomicBoolean()
    private val presenting = AtomicBoolean()
    private val finished = AtomicBoolean()

    /** For what has its time and order. Like the next one it takes nothing more once the game is over. */
    private val clock = ScheduledThreadPoolExecutor(1, { thread(start = false, isDaemon = true, name = "steam-clock", block = it::run) }, ThreadPoolExecutor.DiscardPolicy())

    /** For what waits for Steam's servers. */
    private val askers = ThreadPoolExecutor(
        ASKERS, ASKERS, 0, TimeUnit.SECONDS, LinkedBlockingQueue(),
        { thread(start = false, isDaemon = true, name = "steam-ask", block = it::run) }, ThreadPoolExecutor.DiscardPolicy(),
    )
    private val pictures = SteamPictures(File(context.cacheDir, "steam"))
    private val line = SteamLine(context, session, { listen() }, ::joined, ::lost)
    private val desk: Desk = Desk(this) { soon(LEFT) { if (!desk.busy) ask { bring() } } }
    private val post = StatsPost(
        stats, clock,
        send = { letter, done ->
            ask {
                val joined = line.now
                done(
                    if (joined == null) StatsPost.Answer(Outcome.NO_CONNECTION) else try {
                        joined.letters.store(appId, me, letter)
                    } catch (e: IOException) {
                        StatsPost.Answer(Outcome.NO_CONNECTION)
                    },
                )
            }
        },
        refresh = { done -> ask { done(fetchStats()) } },
        stored = { outcome, unlocked -> desk.stored(outcome, unlocked) },
    )

    /** What the game's programs find Steam by. */
    val variables get() = mapOf("GAMEDECK_STEAM" to desk.address)

    /** Whether everything is known without which nothing can be said. Asks Steam for what is not. */
    private fun known(): Boolean {
        try {
            JSONObject(remembered.readText()).let {
                name = it.getString("name")
                country = it.getString("country")
            }
        } catch (e: Exception) {
            // The first start: Steam says it in a moment.
        }
        var facts = SteamFacts.load(context, appId)
        var licence = SteamFacts.licence(context, appId, me)
        if (facts?.withOthers == true) return false
        if (facts != null && licence != null) begin(facts, licence)
        line.start()
        if (facts == null || licence == null || name.isEmpty()) {
            val link = (if (online()) line.wait(FIRST) else null)?.link ?: return false
            if (facts == null) facts = runBlocking { GameContent(link, this).use { SteamFacts.learn(context, link, it, appId, null) } }
            if (facts.withOthers) return false
            licence = licence ?: SteamFacts.askLicence(context, link, appId, me) ?: throw NotAllowedException(Language.wrap(context).getString(R.string.not_owned))
        }
        if (!known) begin(facts, licence)
        greet()
        return true
    }

    private fun begin(facts: SteamFacts, licence: Licence) {
        this.facts = facts
        this.licence = licence
        known = true
    }

    private fun online() = context.getSystemService(ConnectivityManager::class.java).activeNetwork != null

    /**
     * Gets the saves from Steam's cloud and puts the libraries in place. The game is started by what
     * this returns. [settle] asks the player which saves stay where both have changed: true for the
     * phone's, false for the cloud's, null to decide later.
     */
    fun start(wine: Wine, program: File, arguments: String, folder: File, settle: (Clash) -> Boolean?): List<String> {
        val libraries = File(wine.prefix, "drive_c/${SteamAccount.FOLDER}")
        for (library in LIBRARIES) {
            val target = File(libraries.apply { mkdirs() }, library)
            val data = context.assets.open("steam/$library").use { it.readBytes() }
            if (!target.isFile || !target.readBytes().contentEquals(data)) target.writeBytes(data)
        }
        account.saves()
        account.cloud(facts)?.begin()
        account.begin()
        SteamLater.plan(context)
        if (online() && bringSaves(SAVES) == false) {
            val mine = account.clash?.let(settle)
            if (mine != null) {
                account.choose(mine)
                // The player waits for the cloud's saves, and must not be given the phone's in their place.
                if (bringSaves(CHOSEN_SAVES) != true && !mine) {
                    throw NotAllowedException(Language.wrap(context).getString(R.string.saves_not_fetched))
                }
            }
        }
        plays = true
        // Steam lets an account play on one device at a time. What was played here before may still count for a moment.
        for (n in 1..ELSEWHERE) if (elsewhere) Thread.sleep(500)
        if (elsewhere) throw NotAllowedException(Language.wrap(context).getString(R.string.plays_elsewhere))
        // While this goes on, what is left is not to be sent by anybody else.
        clock.scheduleWithFixedDelay({ if (SteamAccount.open(context, me).isNotEmpty()) SteamLater.plan(context) }, LATER, LATER, TimeUnit.SECONDS)
        return SteamClient.playLight(context, wine, program, arguments, folder, "C:\\${SteamAccount.FOLDER}", me and 0xffffffffL)
    }

    /** Null when that did not come to an end in [seconds], false when the player has to choose first. */
    private fun bringSaves(seconds: Long): Boolean? {
        val saved = askers.submit<Boolean?> { if (line.wait(SAVES) != null) sync() else null }
        return try {
            saved.get(seconds, TimeUnit.SECONDS)
        } catch (e: TimeoutException) {
            Log.i(TAG, "the saves are not here in time")
            null
        } catch (e: ExecutionException) {
            Log.w(TAG, "the saves could not be fetched", e.cause)
            null
        }
    }

    @Synchronized
    private fun sync(): Boolean {
        val joined = line.now ?: throw IOException("No connection")
        return account.cloud(facts)?.sync(SteamCloud(joined, appId, facts.build)) { !plays } ?: true
    }

    // --- The connection

    /** Steam says most of this by itself, once, right after the sign-on. */
    private fun SteamLink.listen() {
        subscribe(LoggedOnCallback::class.java) {
            it.serverTime?.let { time -> behind = time.time - System.currentTimeMillis() }
            address = it.publicIP
            it.ipCountryCode?.let { code -> country = code }
        }
        subscribe(AccountInfoCallback::class.java) {
            name = it.personaName
            remember()
            desk.playerChanged()
        }
        subscribe(LicenseListCallback::class.java) { if (it.result == EResult.OK) licences = it.licenseList }
        subscribe(PlayingSessionStateCallback::class.java) {
            val before = elsewhere
            elsewhere = it.isPlayingBlocked
            if (before && !elsewhere) announce()
        }
        subscribe(NicknameListCallback::class.java) {
            nicknames = it.nicknames.associate { one -> one.steamID.convertToUInt64() to one.nickname }
            gather()
        }
        subscribe(FriendsListCallback::class.java) { gather() }
        subscribe(PersonaStateCallback::class.java) {
            val id = it.friendId.convertToUInt64()
            synchronized(asked) { asked.remove(id) }?.let { all ->
                val found = person(it.friendId)
                all.forEach { done -> done(found) }
            }
            gather()
        }
    }

    private fun remember() = try {
        remembered.apply { parentFile?.mkdirs() }.writeText(JSONObject().put("name", name).put("country", country).toString())
    } catch (e: IOException) {
        // It is said again at the next sign-on.
    }

    private fun joined() {
        handler()?.setPersonaState(EPersonaState.Online)
        desk.playerChanged()
        desk.tell(Records.connected())
        greet()
    }

    /** Once for each connection, as soon as it is there and the game is known. */
    @Synchronized
    private fun greet() {
        val joined = line.now ?: return
        if (!known || greeted === joined) return
        greeted = joined
        announce()
        if (shown.isNotEmpty()) presence(shown)
        ask {
            try {
                if (facts.workshop) fetchItems()
                if (fetchStats()) {
                    desk.statsChanged()
                    clock.execute(post::flush)
                }
                freeWeekend = onlyForWeekend()
            } finally {
                fresh.countDown()
            }
            renewLicence()
        }
    }

    private fun lost() {
        desk.playerChanged()
        desk.tell(Records.disconnected(Outcome.NO_CONNECTION))
    }

    /** Friends see what is being played, and Steam counts the time. Not while another device plays. */
    private fun announce() {
        val link = line.now?.link ?: return
        if (!known || elsewhere || finished.get()) return
        val one = GamePlayedInfo(gameId = appId.toLong(), processId = Process.myPid(), ownerId = owner().toInt(), gameBuildId = facts.build)
        link.apps.notifyGamesPlayed(listOf(one), Utils.getOSType())
    }

    private fun fetchStats(): Boolean = try {
        line.now?.let(account::fetchStats) ?: false
    } catch (e: IOException) {
        false
    }

    /** The paper lasts for weeks, but the account may lose the game or buy something for it. */
    private fun renewLicence() {
        if (System.currentTimeMillis() / 1000 - licence.made < DAY) return
        try {
            SteamFacts.askLicence(context, line.now?.link ?: return, appId, me)?.let { licence = it }
        } catch (e: IOException) {
            // The one that is there still counts.
        }
    }

    /** Whether everything that lets the account play the game ends with a free weekend. */
    private fun onlyForWeekend(): Boolean = try {
        val asked = licences.filter { it.packageID in licence.packages }.map { PICSRequest(it.packageID, it.accessToken) }
        val said = if (asked.isEmpty()) emptyList() else line.now?.link?.apps?.picsGetProductInfo(emptyList(), asked)?.toFuture()?.answer()?.results.orEmpty()
        val packages = said.flatMap { it.packages.values }
        packages.isNotEmpty() && packages.all { it.keyValues["extended"]["freeweekend"].value == "1" }
    } catch (e: IOException) {
        false
    }

    private fun fetchItems() {
        val joined = line.now ?: return
        try {
            val chosen = CPublishedFile_GetUserFiles_Request.newBuilder().setSteamid(me).setAppid(appId).setType("mysubscriptions").setPage(1).setNumperpage(MOST_ITEMS)
            val said = joined.link.steam.getHandler(SteamUnifiedMessages::class.java)!!.createService(PublishedFile::class.java)
                .getUserFiles(chosen.build()).toFuture().answer()
            if (said.result != EResult.OK) return
            items = said.body.publishedfiledetailsList.map { WorkshopItem(it.publishedfileid, CHOSEN, it.fileSize, "", it.timeUpdated) }
            // Their files are fetched by Valve's client, from the next start on.
            if (items.isNotEmpty()) SteamChoice.missed(context, appId, "Workshop items")
        } catch (e: IOException) {
            // As if there were none; it is asked again at the next start.
        }
    }

    // --- What a game asks

    override fun ready() {
        account.begin()
        plays = true
        if (online()) fresh.await(if (stats.known) KNOWN else UNKNOWN, TimeUnit.SECONDS)
    }

    override fun player(): Player {
        val joined = line.now != null
        return Player(
            id = me, online = joined, name = name, country = country, time = (System.currentTimeMillis() + behind) / 1000,
            state = (if (joined) EPersonaState.Online else EPersonaState.Offline).code(), behindNat = behindNat(), cloud = facts.room > 0,
        )
    }

    /** The phone is seen under another address than its own ones. */
    private fun behindNat(): Boolean {
        val seen = address ?: return true
        return NetworkInterface.getNetworkInterfaces()?.asSequence().orEmpty().none { one -> one.inetAddresses.asSequence().any { it == seen } }
    }

    /** Which purchase the game is from: the oldest of those that Steam's paper names. */
    private fun bought() = licences.filter { it.packageID in licence.packages }.minByOrNull { it.timeCreated }

    /** Somebody in the family may have bought it. */
    private fun owner(): Long = bought()?.let { (me ushr 32 shl 32) or (it.ownerAccountID.toLong() and 0xffffffffL) } ?: me

    override fun game() = PlayedGame(
        id = appId, build = facts.build, language = LANGUAGE, languages = facts.languages, shown = LANGUAGE,
        folder = Wine.windowsPath(Games.folder(context, appId)),
        saves = Wine.windowsPath(account.saves()), data = Wine.windowsPath(account.data),
        room = facts.room, unsent = account.cloud(facts)?.unsent().orEmpty(), owner = owner(),
        bought = bought()?.let { (it.timeCreated.time / 1000).toInt() } ?: licence.made.toInt(),
        owned = true, freeWeekend = freeWeekend, additions = facts.additions(licence.additions), depots = facts.parts,
        others = Library.cached(context, session.steamId).map { it.appId },
    )

    override fun people() = friends
    override fun workshop() = items

    private fun handler() = line.now?.link?.steam?.getHandler(SteamFriends::class.java)

    /** Hundreds of friends are told one by one; the game hears of them together. */
    private fun gather() {
        if (!gathering.compareAndSet(false, true)) return
        soon(GATHER) {
            gathering.set(false)
            val all = handler() ?: return@soon
            friends = People(
                (0 until all.getFriendCount()).map(all::getFriendByIndex).filter { it.isIndividualAccount }.map(::person),
                (0 until all.getClanCount()).map(all::getClanByIndex).map { Clan(it.convertToUInt64(), all.getClanName(it).orEmpty(), "") },
            )
            desk.peopleChanged()
        }
    }

    private fun person(id: SteamID): Person {
        val all = handler()
        val number = id.convertToUInt64()
        return Person(
            number, all?.getFriendPersonaName(id).orEmpty(), nicknames[number].orEmpty(),
            (all?.getFriendRelationship(id) ?: EFriendRelationship.None).code(),
            (all?.getFriendPersonaState(id) ?: EPersonaState.Offline).code(), all?.getFriendGamePlayed(id)?.convertToUInt64() ?: 0,
        )
    }

    override fun person(user: Long, done: (Person?) -> Unit) {
        val all = handler() ?: return done(null)
        val id = SteamID(user)
        person(id).takeIf { it.name.isNotEmpty() }?.let { return done(it) }
        synchronized(asked) { asked.getOrPut(user) { ArrayList() } += done }
        all.requestFriendInfo(id)
        soon(STRANGER) { synchronized(asked) { asked.remove(user) }?.forEach { it(null) } }
    }

    override fun avatar(user: Long, size: Char, done: (Picture?) -> Unit) =
        person(user) { ask(done) { handler()?.getFriendAvatar(SteamID(user))?.let { face -> pictures.avatar(face, size) } } }

    override fun icon(name: String, done: (Picture?) -> Unit) = ask(done) {
        val one = stats.achievements.firstOrNull { it.name == name.substringAfter(' ') }
        one?.let { pictures.icon(appId, if (name.startsWith("grey ")) it.grey.ifEmpty { it.icon } else it.icon) }
    }

    override fun sessionTicket(ticket: Int, done: (Int, ByteArray?) -> Unit) = ticket(ticket, null, done)
    override fun webTicket(ticket: Int, service: String, done: (Int, ByteArray?) -> Unit) = ticket(ticket, service, done)

    private fun ticket(number: Int, service: String?, done: (Int, ByteArray?) -> Unit) = ask {
        val data = try {
            line.now?.letters?.ticket(number, appId, service)
        } catch (e: IOException) {
            null
        }
        done(if (data != null) Outcome.OK else Outcome.NO_CONNECTION, data)
    }

    override fun cancelTicket(ticket: Int) = ask { line.now?.letters?.cancel(ticket) }

    override fun encryptedTicket(data: ByteArray, done: (Int, ByteArray?) -> Unit) = ask {
        try {
            val said = line.now?.link?.apps?.requestEncryptedAppTicket(appId, data)?.toFuture()?.answer()
            done(said?.result?.code() ?: Outcome.NO_CONNECTION, said?.encryptedAppTicket?.toByteArray())
        } catch (e: IOException) {
            done(Outcome.NO_CONNECTION, null)
        }
    }

    private fun numbers() = line.now?.link?.steam?.getHandler(SteamUserStats::class.java)

    override fun playersNow(done: (Int?) -> Unit) = ask(done) {
        numbers()?.getNumberOfCurrentPlayers(appId)?.toFuture()?.answer()?.takeIf { it.result == EResult.OK }?.numPlayers
    }

    override fun board(name: String, create: Boolean, order: Int, kind: Int, done: (Int, Board?) -> Unit) = ask {
        try {
            val all = numbers()
            val said = when {
                all == null -> null
                create -> all.createLeaderboard(appId, name, ELeaderboardSortMethod.from(order), ELeaderboardDisplayType.from(kind))
                else -> all.findLeaderBoard(appId, name)
            }?.toFuture()?.answer()
            val found = said?.takeIf { it.result == EResult.OK && it.id != 0 }
                ?.let { Board(it.id.toLong(), name, it.entryCount, it.sortMethod?.code() ?: 0, it.displayType?.code() ?: 0) }
            done(said?.result?.code() ?: Outcome.NO_CONNECTION, found)
        } catch (e: IOException) {
            done(Outcome.NO_CONNECTION, null)
        }
    }

    override fun entries(board: Long, which: Int, first: Int, last: Int, users: List<Long>, done: (List<Entry>?) -> Unit) =
        ask(done) { line.now?.letters?.entries(appId, board.toInt(), which, first, last, users) }

    override fun upload(board: Long, method: Int, score: Int, details: List<Int>, done: (Uploaded?) -> Unit) =
        ask(done) { line.now?.letters?.upload(appId, board.toInt(), method, score, details) }

    override fun shares(done: (List<Share>?) -> Unit) = ask(done) {
        val connection = URL("https://api.steampowered.com/ISteamUserStats/GetGlobalAchievementPercentagesForApp/v2/?gameid=$appId").openConnection() as HttpURLConnection
        try {
            connection.connectTimeout = 15_000
            connection.readTimeout = 15_000
            if (connection.responseCode != 200) throw IOException("HTTP ${connection.responseCode}")
            val all = JSONObject(connection.inputStream.bufferedReader().use { it.readText() }).getJSONObject("achievementpercentages").getJSONArray("achievements")
            (0 until all.length()).map(all::getJSONObject).map { Share(it.getString("name"), it.getDouble("percent").toFloat()) }
        } catch (e: org.json.JSONException) {
            null
        } finally {
            connection.disconnect()
        }
    }

    override fun statsOf(user: Long, done: (Glance?) -> Unit) = ask(done) {
        val said = line.now?.let { account.askStats(it, user) }?.takeIf { it.result == EResult.OK }
        said?.let { stats.glance(it.stats.associate { one -> one.statId to one.statValue }, it.times()) }
    }

    override fun statsChanged() = clock.execute(post::changed)

    /** A game may say it anew every picture; friends need not see that. */
    override fun presence(all: Map<String, String>) {
        shown = all
        if (!presenting.compareAndSet(false, true)) return
        soon(PRESENT) {
            presenting.set(false)
            line.now?.letters?.presence(appId, shown)
        }
    }

    override fun missed(what: String) {
        if (Needs.quiet(what)) return
        Log.i(TAG, "the game asked for $what")
        SteamChoice.missed(context, appId, what)
    }

    /** Null is said for whatever could not be had. */
    private fun <T> ask(done: (T?) -> Unit, what: () -> T?) = ask {
        done(
            try {
                what()
            } catch (e: Exception) {
                Log.i(TAG, "no answer", e)
                null
            },
        )
    }

    private fun ask(what: () -> Unit) = askers.execute {
        try {
            what()
        } catch (e: Exception) {
            // Whatever goes wrong here must not end the game, which runs in the same process.
            Log.w(TAG, "could not ask Steam", e)
        }
    }

    private fun soon(wait: Long, what: () -> Unit) {
        clock.schedule(what, wait, TimeUnit.MILLISECONDS)
    }

    // --- The end

    /** Not when one program of the game has only made way for the next. */
    private fun over() = finished.get() || !desk.busy

    /** The game is over, or one of its programs is: Steam gets what it does not have yet. */
    @Synchronized
    private fun bring() {
        val joined = line.now ?: return
        plays = false
        try {
            account.sendStats(joined)
            val whole = account.cloud(facts)?.sync(SteamCloud(joined, appId, facts.build)) { over() } ?: true
            if (!over()) return
            // The saves wait for the player's word, on the game's page.
            if (!whole) return Saves.tell(context, appId)
            Saves.quiet(context, appId)
            account.done()
            if (SteamAccount.open(context, me).isEmpty()) SteamLater.stop(context)
        } catch (e: IOException) {
            Log.w(TAG, "Steam gets the rest later", e)
        }
    }

    /**
     * The game is over. What does not go to Steam now goes later by itself. The player ending the game
     * and the game's end both come here: the second waits for the first, as the app's process ends
     * after it.
     */
    fun finish() {
        synchronized(finished) {
            if (!finished.compareAndSet(false, true)) return
            desk.close()
            val whole = askers.submit {
                bring()
                line.now?.link?.apps?.notifyGamesPlayed(emptyList(), Utils.getOSType())
            }
            try {
                whole.get(FINISH, TimeUnit.SECONDS)
            } catch (e: TimeoutException) {
                Log.i(TAG, "Steam gets the rest later")
            } catch (e: ExecutionException) {
                Log.w(TAG, "could not finish", e.cause)
            }
            stop()
        }
    }

    private fun stop() {
        desk.close()
        line.close()
        clock.shutdownNow()
        askers.shutdownNow()
        lock.channel().close()
    }

    companion object {
        private const val TAG = "LightSteam"

        private const val ASKERS = 4
        private const val LANGUAGE = "english"
        private const val CHOSEN = 1
        private const val MOST_ITEMS = 100
        private const val DAY = 24 * 60 * 60L

        /**
         * Seconds to wait for a first sign-on, for saves, for those the player has chosen, for stats
         * known from before and not known, and at the end.
         */
        private const val FIRST = 30L
        private const val SAVES = 15L
        private const val CHOSEN_SAVES = 120L
        private const val KNOWN = 5L
        private const val UNKNOWN = 20L
        private const val FINISH = 8L

        /** Half seconds. */
        private const val ELSEWHERE = 10

        /** Seconds between two promises to send later what is left. */
        private const val LATER = 60L

        /** In milliseconds. */
        private const val LEFT = 1_500L
        private const val GATHER = 1_000L
        private const val STRANGER = 10_000L
        private const val PRESENT = 5_000L

        private val LIBRARIES = listOf("steamclient64.dll", "steamclient.dll")

        /** Whether the light one does for this game and this player, who may have it from somebody else. */
        fun fits(context: Context, session: Session, appId: Int) = session.steamId.toLongOrNull() != null &&
            SteamChoice.light(context, appId) && Library.cached(context, session.steamId).any { it.appId == appId }

        /** The light Steam for a game, or null for one that has to have Valve's client. Not for the main thread. */
        fun begin(context: Context, appId: Int): LightSteam? {
            val session = SessionStore(context).load() ?: return null
            if (!fits(context, session, appId)) return null
            // What is being sent from an earlier game gives way.
            SteamLater.stop(context)
            val until = SystemClock.elapsedRealtime() + 10_000
            var lock = SteamAccount.lock(context)
            while (lock == null && SystemClock.elapsedRealtime() < until) {
                Thread.sleep(200)
                lock = SteamAccount.lock(context)
            }
            val light = LightSteam(context, session, appId, lock ?: return null)
            var good = false
            try {
                good = light.known()
                return light.takeIf { good }
            } catch (e: NotAllowedException) {
                throw e
            } catch (e: Exception) {
                Log.w(TAG, "Steam did not say enough", e)
                return null
            } finally {
                if (!good) light.stop()
            }
        }
    }
}
