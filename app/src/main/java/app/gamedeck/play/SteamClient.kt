package app.gamedeck.play

import android.content.Context
import android.os.Process
import app.gamedeck.Games
import app.gamedeck.R
import app.gamedeck.Wine
import java.io.File
import java.io.FileOutputStream
import java.io.IOException
import java.io.InputStream
import java.net.HttpURLConnection
import java.net.URL
import java.security.MessageDigest
import java.util.zip.ZipInputStream
import kotlin.concurrent.thread

/**
 * Valve's own Steam client for Windows, installed from Valve's servers into the same Windows folder
 * as the games. Games that talk to Steam get the real one, signed in by the player.
 */
object SteamClient {
    private const val SERVER = "https://client-update.steamstatic.com"
    private const val FOLDER = "drive_c/Program Files (x86)/Steam"
    private const val PATH = "C:\\Program Files (x86)\\Steam\\steam.exe"

    /**
     * Steam's built-in browser draws nothing under Wine in its usual form: it has to stay in one
     * process, without its sandbox and without the graphics card.
     */
    private val OPTIONS = listOf(
        "-no-cef-sandbox", "-cef-disable-sandbox", "-cef-single-process", "-cef-in-process-gpu",
        "-cef-disable-gpu", "-cef-disable-breakpad", "-no-shared-textures", "-noshaders",
        "-nocrashmonitor", "-disable-winh264", "-vrdisable",
    )

    fun installed(wine: Wine) = File(wine.prefix, FOLDER).list().orEmpty().any { it.equals("steam.exe", ignoreCase = true) }

    /**
     * Puts the first piece of the 64-bit client in place; started, it downloads the rest itself.
     * Valve's installer would give the 32-bit one here, because Wine on a phone reports an ARM
     * processor, and Valve no longer updates that one.
     */
    fun install(context: Context, wine: Wine, step: (String) -> Unit) {
        val archive = File(context.cacheDir, "steam.zip")
        // The archive goes only once all of it is unpacked: one still there means that was cut off.
        if (installed(wine) && !archive.exists()) return
        step(context.getString(R.string.step_steam_download))
        val manifest = read("$SERVER/steam_client_win64")
        // The package's own name and checksum are the last ones in its block, after those of its variants.
        val block = manifest.substringAfter("\"steam_win64\"", "")
        fun last(key: String) = Regex("\"$key\"\\s+\"([^\"]+)\"").findAll(block).lastOrNull()?.groupValues?.get(1)
            ?: throw IOException("Valve's list of Steam files has changed")
        download("$SERVER/${last("file")}", archive)
        if (sha256(archive) != last("sha2")) throw IOException("The Steam download is damaged")
        step(context.getString(R.string.step_steam_install))
        unpack(archive, File(wine.prefix, FOLDER))
        archive.delete()
        if (!installed(wine)) throw IOException("Steam did not install")
    }

    /**
     * Removes the archives that the client has already unpacked, as large as a quarter of itself, and
     * its own program from before the last update. It looks for them again only when it brings itself
     * up to date. To be called while it does not run.
     */
    fun tidy(wine: Wine) {
        val folder = File(wine.prefix, FOLDER)
        val packages = File(folder, "package").listFiles().orEmpty()
        // An update that is not finished still needs them.
        if (packages.none { it.name.endsWith(".installed") } || packages.any { it.name.endsWith("(1)") }) return
        packages.filter { ".zip." in it.name }.forEach { it.delete() }
        File(folder, "steam.exe.old").delete()
    }

    /**
     * Gives back the room of a client that no game on the phone needs any more, all but what it keeps
     * for the player. It has a week for that: a game may show only while it is played that the light
     * Steam does not do for it. To be called while the client does not run.
     */
    fun leave(context: Context, wine: Wine) {
        val folder = File(wine.prefix, FOLDER)
        val gone = File(wine.prefix, "drive_c/gamedeck-gone")
        val parts = folder.listFiles().orEmpty().filter { it.name.lowercase() !in PLAYERS }
        if (parts.isNotEmpty() && System.currentTimeMillis() - lastRun(folder) > WEEK && !SteamChoice.needsClient(context)) {
            val to = File(gone, System.nanoTime().toString()).apply { mkdirs() }
            // Its program goes first, as the client counts as installed for as long as that is there.
            for (part in parts.sortedBy { !it.name.equals("steam.exe", ignoreCase = true) }) if (!part.renameTo(File(to, part.name))) break
            // A client that comes back later knows nothing of the player.
            SteamSignIn.handAgain(wine)
        }
        if (gone.exists()) thread(name = "leave", isDaemon = true) {
            Process.setThreadPriority(Process.THREAD_PRIORITY_BACKGROUND)
            gone.deleteRecursively()
        }
    }

    /** When the client in [folder] last wrote into its logs, or came here. */
    private fun lastRun(folder: File) =
        (File(folder, "logs").listFiles().orEmpty().asList() + File(folder, "steam.exe")).maxOf { it.lastModified() }

    /** Saves that may not be in the cloud yet, and what the player has got from the Workshop. */
    private val PLAYERS = setOf("userdata", "steamapps")
    private const val WEEK = 7 * 24 * 3_600_000L

    /**
     * Whether a [file] says that its game has anything to say to Steam: it is Valve's library for
     * that, or a program wrapped in Valve's lock, which only a running Steam opens. Others start at once.
     */
    fun wants(file: File): Boolean {
        val name = file.name.lowercase()
        return name in LIBRARIES || (name.endsWith(".exe") && locked(file))
    }

    /** Whether the game brings what only Valve's client goes with: its lock, or a client of its own. */
    fun lockedOrOwn(game: File): Boolean = game.walkTopDown().filter { it.isFile }.any { file ->
        val name = file.name.lowercase()
        name.startsWith("steamclient") || (name.endsWith(".exe") && locked(file))
    }

    private val LIBRARIES = setOf("steam_api.dll", "steam_api64.dll", "steamclient.dll", "steamclient64.dll")

    /**
     * Starts a game beside Deviant's own light Steam: the waiter tells Windows where the libraries in
     * [libraries] are and that [account] is signed in, starts the game and is gone.
     */
    fun playLight(context: Context, wine: Wine, program: File, arguments: String, folder: File, libraries: String, account: Long): List<String> {
        state(wine).writeText("own")
        return wait(
            context, wine,
            listOf(
                "own=$libraries",
                "user=$account",
                "folder=${Wine.windowsPath(folder)}",
                "program=\"${Wine.windowsPath(program)}\" ${arguments.replace('\n', ' ')}",
            ),
        )
    }

    /** Puts the waiter in place with what it has to do. */
    private fun wait(context: Context, wine: Wine, plan: List<String>): List<String> {
        val drive = File(wine.prefix, "drive_c")
        context.assets.open(WAITER).use { from -> File(drive, WAITER).outputStream().use(from::copyTo) }
        File(drive, PLAN).writeText(plan.joinToString("\n", postfix = "\n"))
        // Of versions before this one.
        for (old in listOf("gamedeck-play.bat", "gamedeck-signin.exe", "gamedeck-signin.reg")) File(drive, old).delete()
        return listOf("C:\\$WAITER")
    }

    /** The lock keeps itself in a part of the program named ".bind", listed in its first bytes. */
    private fun locked(program: File): Boolean = try {
        program.inputStream().use { input ->
            val head = ByteArray(4096)
            val count = input.read(head)
            count > 0 && ".bind" in String(head, 0, count, Charsets.ISO_8859_1)
        }
    } catch (e: IOException) {
        false
    }

    /** The client with its own window, for signing in and for the store. */
    fun open(context: Context, wine: Wine, signIn: List<String>): List<String> =
        wait(context, wine, signIn + "folder=${PATH.substringBeforeLast('\\')}" + "program=\"$PATH\" ${OPTIONS.joinToString(" ")}")

    /** How long to wait for a client that says nothing before the game starts without one. */
    private const val SIGN_IN_SECONDS = 120
    private const val WAITER = "gamedeck-wait.exe"

    /** What [WAITER] reads: which client to start, which game to run after it, and how. */
    private const val PLAN = "gamedeck-play.txt"

    /**
     * How far [play] is: "starting" and "updating 40" while the client gets ready, then "signed",
     * "asks" for a client with nobody to sign in, or "alone" for one that never answered.
     */
    fun state(wine: Wine) = File(wine.prefix, "drive_c/gamedeck-steam.txt")

    /** Starts Steam, waits until somebody is signed in, runs the game and closes Steam after it. */
    fun play(
        context: Context,
        wine: Wine,
        program: File,
        gameVariables: Map<String, String>,
        arguments: String,
        folder: File,
        signIn: List<String>,
    ): List<String> {
        state(wine).delete()
        return wait(
            context, wine,
            signIn + listOf(
                "logs=${PATH.substringBeforeLast('\\')}\\logs",
                "state=C:\\${state(wine).name}",
                "seconds=$SIGN_IN_SECONDS",
                "steam=\"$PATH\" ${OPTIONS.joinToString(" ")} -silent",
                "close=\"$PATH\" -shutdown",
                "folder=${Wine.windowsPath(folder)}",
                "program=\"${Wine.windowsPath(program)}\" ${arguments.replace('\n', ' ')}",
            ) + gameVariables.map { "set ${it.key}=${it.value}" },
        )
    }

    private fun <T> fetch(address: String, use: (InputStream) -> T): T {
        val connection = URL(address).openConnection() as HttpURLConnection
        try {
            connection.connectTimeout = 15_000
            connection.readTimeout = 30_000
            if (connection.responseCode != 200) throw IOException("HTTP ${connection.responseCode}")
            return connection.inputStream.use(use)
        } finally {
            connection.disconnect()
        }
    }

    private fun read(address: String) = fetch(address) { it.readBytes().decodeToString() }

    private fun download(address: String, target: File) {
        fetch(address) { input -> FileOutputStream(target).use { input.copyTo(it) } }
    }

    private fun sha256(file: File): String {
        val digest = MessageDigest.getInstance("SHA-256")
        file.inputStream().use { input ->
            val buffer = ByteArray(1 shl 16)
            while (true) {
                val read = input.read(buffer)
                if (read < 0) break
                digest.update(buffer, 0, read)
            }
        }
        return digest.digest().joinToString("") { "%02x".format(it) }
    }

    /** Valve puts a signature of its own in front of the zip, which Android's reader will not look past. */
    private fun skipToZip(input: InputStream) {
        input.mark(1024)
        val head = ByteArray(1024)
        val length = input.read(head)
        val start = (0..length - 4).firstOrNull {
            head[it] == 'P'.code.toByte() && head[it + 1] == 'K'.code.toByte() && head[it + 2] == 3.toByte() && head[it + 3] == 4.toByte()
        } ?: throw IOException("The Steam download is not an archive")
        input.reset()
        for (i in 0 until start) input.read()
    }

    private fun unpack(archive: File, folder: File) {
        val input = archive.inputStream().buffered()
        skipToZip(input)
        ZipInputStream(input).use { zip ->
            while (true) {
                val entry = zip.nextEntry ?: break
                val file = File(folder, entry.name.replace('\\', '/'))
                if (!file.canonicalPath.startsWith(folder.canonicalPath + "/")) throw IOException("Bad path ${entry.name}")
                if (entry.isDirectory) {
                    file.mkdirs()
                } else {
                    file.parentFile?.mkdirs()
                    FileOutputStream(file).use { zip.copyTo(it) }
                }
            }
        }
    }
}
