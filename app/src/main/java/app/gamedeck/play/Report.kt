package app.gamedeck.play

import android.app.Activity
import android.app.ActivityManager
import android.app.GameManager
import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.os.Build
import app.gamedeck.Games
import app.gamedeck.R
import app.gamedeck.Phone
import app.gamedeck.Savings
import app.gamedeck.SessionStore
import java.io.File
import java.io.IOException
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

/** What a player sends when something does not work: enough to tell why without seeing the phone. */
object Report {
    // Short, with what tells most first, and a limit well above what it comes to, so that nothing is cut off.
    private const val ERROR_LINES = 4
    private const val CRASH_LINES = 12
    private const val OWN_LINES = 6
    /** Of lines that differ only in their numbers these many of the last are told. */
    private const val ALIKE = 1
    private const val CHIP_LINES = 1
    private const val LOG_LINES = 6
    private const val LOGCAT_LINES = 4
    private const val STEAM_LINES = 4
    private const val FILES = 15
    private const val ENGINE_LINES = 8
    private const val DRIVER_LINES = 3
    private const val TRANSLATOR_LINES = 4
    private const val LIMIT = 20_000
    private const val SAMPLES = 12
    private const val EXITS = 2
    private const val PROGRAMS = 4
    private const val PACE_LINES = 2
    private const val PRESS_LINES = 2
    private const val MEMORY_LINES = 1
    private val SIZES = setOf("taken", "saved", "disk", "textures", "targets", "buffers", "staging", "loose")
    private val SIGN_INS = Regex("eyJ[A-Za-z0-9_-]+\\.[A-Za-z0-9_.-]+")
    private val STEAM_IDS = Regex("\\b7656119\\d{10}\\b|U:1:\\d+")
    private val TELLING = Regex("MESA|TU:|kgsl|[Vv]ulkan|Fatal signal|libc +:|GameDeck|Deviant")
    private val DRIVERS = Regex("TU_AUTOTUNE: Algorithm|^gamedeck: video/.* is decoded by ")
    private val CHIP = Regex("^gamedeck: graphics chip: ")
    private val NUMBERS = Regex("\\d+")
    /** Programs that are there with every game. */
    private val SYSTEM = setOf(
        "explorer.exe", "services.exe", "winedevice.exe", "plugplay.exe", "svchost.exe", "rpcss.exe",
        "conhost.exe", "steam.exe", "steamservice.exe", "steamwebhelper.exe", "gamedeck-wait.exe",
    )
    /** What our parts say of themselves that has not yet helped anybody to find a fault. */
    private val DULL = Regex("put to rest|textures are kept|order of memory|pipelines were asked")
    private val ERRORS = Regex(":err:|^err: |^wine: |Unhandled|Assertion")

    /** Lines that every start has by the hundred. */
    private val NOISE = listOf(
        "init_physical_device", "vulkan_init_once", "vkGetInstanceProcAddr", "vkGetDeviceProcAddr",
        "lsteamclient disabled", "winebth", "tabtip", "kerberos", "com_get_class_object", "create_server class",
        "create_placeholder_file", "overriding CPU configuration",
    )

    /** Noted when the game's desktop starts, for a report made later or from the library. */
    fun started(context: Context, appId: Int, command: List<String>, settings: GameSettings, parts: Parts.Choice) {
        val direct3d = if (parts.direct3d) "Deviant's own Direct3D" else "DXVK"
        val translator = if (parts.translator) "Deviant's own translator" else "FEX"
        val without = if (parts.without.isEmpty()) "" else "; does not get on with our ${parts.without.joinToString()}"
        // What the player typed stays with the player.
        // Of the settings only those are told that are not as they come.
        val usual = fields(GameSettings()).toSet()
        val chosen = fields(settings.copy(program = null, arguments = "")).filterNot(usual::contains)
            .joinToString().ifEmpty { "as they come" }
        file(context).writeText("$appId\n${command.joinToString(" ")}\nWith: $direct3d, $translator$without\nSettings: $chosen\n${free(context)} MB of memory were free before it")
        samples(context).delete()
        presses(context).delete()
        Pace.started(context)
    }

    private fun fields(settings: GameSettings) = settings.toString().substringAfter('(').removeSuffix(")").split(", ")

    /** Notes how the buttons on the screen were pressed in this run, see [Presses]. */
    fun pressed(context: Context, lines: List<String>) = presses(context).writeText(lines.joinToString("\n") { "  $it" })

    private fun presses(context: Context) = File(context.filesDir, "presses")

    private fun samples(context: Context) = File(context.filesDir, "memory")

    private fun free(context: Context) = ActivityManager.MemoryInfo().also {
        context.getSystemService(ActivityManager::class.java).getMemoryInfo(it)
    }.availMem shr 20

    /** Kilobytes that a file of the kernel about a process counts under [name]. */
    private fun count(text: String, name: String) = text.lineSequence().firstOrNull { it.startsWith("$name:") }
        ?.filter(Char::isDigit)?.toLongOrNull() ?: 0L

    /**
     * Notes what memory is free and what the Windows programs hold. When Android ends a game for
     * want of memory, nothing else says so, and it can only be seen beforehand.
     */
    fun sample(context: Context, seconds: Long, running: List<WineProgram>) {
        val memory = ActivityManager.MemoryInfo()
        context.getSystemService(ActivityManager::class.java).getMemoryInfo(memory)
        var compressed = 0L
        var disk = 0L
        val programs = running.map { program ->
            val status = read(File("/proc/${program.pid}/status"))
            compressed += count(status, "VmSwap")
            disk += Savings.of(context, program.pid)["disk"] ?: 0L
            program.name to count(status, "VmRSS")
        }
        val held = programs.sumOf { it.second }
        val largest = programs.sortedByDescending { it.second }.take(4)
            .joinToString { "${it.first} ${it.second shr 10}" }
        val line = "  ${seconds}s: ${memory.availMem shr 20} MB free of ${memory.totalMem shr 20}, " +
            "Windows programs hold ${held shr 10} MB ($largest), " +
            "${compressed shr 10} compressed, ${disk shr 10} on the disk"
        val file = samples(context)
        val before = if (file.isFile) file.readLines() else emptyList()
        file.writeText((before + line).takeLast(SAMPLES).joinToString("\n"))
    }

    /** Why Android says this app's game processes ended, newest first. */
    private fun exits(context: Context): List<String> {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.R) return emptyList()
        return context.getSystemService(ActivityManager::class.java)
            .getHistoricalProcessExitReasons(null, 0, 16)
            .filter { it.processName.endsWith(":game") }
            .take(EXITS)
            .map { exit ->
                val time = SimpleDateFormat("HH:mm:ss", Locale.US).format(Date(exit.timestamp))
                "  $time reason ${exit.reason}, status ${exit.status}, ${exit.rss shr 10} MB, ${exit.description.orEmpty()}"
            }
    }

    /** Asks for the player's own words and sends them with the report. */
    fun send(activity: Activity, title: String, note: String = "") = ReportDialog.show(activity, title, note)

    fun copy(context: Context, title: String, note: String = "") {
        context.getSystemService(ClipboardManager::class.java)
            .setPrimaryClip(ClipData.newPlainText(title, text(context, title, note)))
    }

    /** Not for the main thread where it can be helped: logs are read whole. */
    fun text(context: Context, title: String, note: String) = buildString {
        appendLine(title)
        val version = context.packageManager.getPackageInfo(context.packageName, 0).versionName
        appendLine("Deviant $version, ${Phone.name}, ${Phone.chip}, Android API ${Build.VERSION.SDK_INT}${gameMode(context)}")
        appendLine("Storage: ${context.filesDir.usableSpace shr 20} MB free")
        if (note.isNotEmpty()) appendLine(note)
        val started = file(context).takeIf { it.isFile }?.readText().orEmpty()
        appendLine("Started: ${started.substringAfter('\n')}")
        val log = File(context.filesDir, "wine/wine.log").takeIf { it.isFile }
        fun section(name: String, lines: List<String>) {
            if (lines.isEmpty()) return
            appendLine("$name:")
            lines.forEach(::appendLine)
        }
        // Why it ended and what went wrong come first: the end of a long report may not arrive.
        section("Ended", exits(context))
        section("Crash", log?.let(::crash).orEmpty())
        section("Errors", log?.let { file -> tail(file, ERROR_LINES, 160, ALIKE) { ERRORS.containsMatchIn(it) && wanted(it) } }.orEmpty())
        // Whether the chip runs as fast as it can comes before the figures, which mean little without it.
        section("Chip", log?.let { file -> tail(file, CHIP_LINES) { CHIP.containsMatchIn(it) }.map { "  " + it.replace(CHIP, "") } }.orEmpty())
        section("Speed", Pace.told(context, PACE_LINES))
        // For a game that stands still this tells most, so it comes before all that is long.
        section("Running", running())
        // What Deviant's own parts have to say, first of all what they cannot do.
        section("Own", log?.let { file -> tail(file, OWN_LINES, 220, alike = 2, kind = ::opening) { it.startsWith("gamedeck: ") && !DULL.containsMatchIn(it) && !DRIVERS.containsMatchIn(it) && !CHIP.containsMatchIn(it) } }.orEmpty().map { "  " + it.removePrefix("gamedeck: ") })
        section("Buttons", presses(context).takeIf { it.isFile }?.readLines().orEmpty().take(PRESS_LINES))
        val appId = started.substringBefore('\n').toIntOrNull() ?: 0
        section("Memory", samples(context).takeIf { it.isFile }?.readLines().orEmpty().takeLast(MEMORY_LINES))
        section("Memory exactly", exactly(context, appId))
        section("Steam for this game", steamState(context, appId))
        val system = android()
        val drivers = log?.let { file -> tail(file, DRIVER_LINES) { DRIVERS.containsMatchIn(it) } }.orEmpty() + system.filter(DRIVERS::containsMatchIn)
        section("Drivers", drivers.distinct().takeLast(DRIVER_LINES))
        section("Game's own log", engineLog(context)?.let { file -> tail(file, ENGINE_LINES) { it.isNotBlank() } }.orEmpty())
        val translator = File(context.cacheDir, "wine/dxvk").listFiles().orEmpty().filter { it.extension == "log" }
        section(
            "Translator's logs",
            translator.sortedBy { it.name }.flatMap { file ->
                listOf(file.name + ":") + tail(file, TRANSLATOR_LINES) { it.isNotBlank() }
            },
        )
        fun steamLogs() {
            val steam = File(context.filesDir, "wine/prefix/drive_c/Program Files (x86)/Steam/logs")
            for (name in listOf("console_log.txt", "steamui_html.txt", "webhelper.txt", "bootstrap_log.txt")) {
                val file = File(steam, name)
                if (file.isFile) section("Steam $name", tail(file, STEAM_LINES, 160, ALIKE) { it.isNotBlank() })
            }
        }
        // A run through Steam is about Steam: what it says must not be what the limit cuts off.
        val throughSteam = "gamedeck-wait.exe" in started || "steam.exe" in started
        if (throughSteam) steamLogs()
        section("Android", system.filter(TELLING::containsMatchIn).takeLast(LOGCAT_LINES))
        section("Log", log?.let { file -> tail(file, LOG_LINES, 160, ALIKE) { wanted(it) && !ERRORS.containsMatchIn(it) && !it.startsWith("gamedeck: ") } }.orEmpty())
        if (appId > 0) {
            // The names tell what a game is built with.
            val folder = Games.folder(context, appId)
            val names = folder.listFiles().orEmpty().sorted().take(FILES).joinToString { if (it.isDirectory) "${it.name}/" else it.name }
            if (names.isNotEmpty()) section("Files", listOf("  $names"))
        }
    // A report is sent to others: no sign-in may be in it, whatever printed one.
    }.replace(SIGN_INS, "<sign-in>").replace(STEAM_IDS, "<steam-id>").let { nameless(context, it) }.take(LIMIT)

    /** Neither may it say who the player is: Steam's logs name the account. */
    private fun nameless(context: Context, report: String): String {
        val account = SessionStore(context).load()?.account.orEmpty()
        // A very short name is also part of ordinary words.
        return if (account.length < 3) report else report.replace(Regex("\\b${Regex.escape(account)}\\b", RegexOption.IGNORE_CASE), "<account>")
    }

    /**
     * Unity games keep their own account of how far they got, and why they stopped. After a start that
     * went well they are told not to, see [Unity], and an account from before that would only mislead.
     */
    private fun engineLog(context: Context): File? {
        val started = file(context).lastModified()
        return File(context.filesDir, "wine/prefix/drive_c/users/steamuser/AppData/LocalLow").walkTopDown().maxDepth(3)
            .filter { it.name == "Player.log" && it.lastModified() >= started }.maxByOrNull { it.lastModified() }
    }

    /** Whether the game ran with a signed-in client, and what both sides said of each other. */
    private fun steamState(context: Context, appId: Int): List<String> {
        val prefix = File(context.filesDir, "wine/prefix/drive_c")
        val state = read(File(prefix, "gamedeck-steam.txt")).trim()
        val connection = File(prefix, "Program Files (x86)/Steam/logs/connection_log.txt")
        val logon = if (!connection.isFile) {
            emptyList()
        } else {
            tail(connection, 3) { "Log" in it || "U:1:" in it }.map { it.take(160) }
        }
        val game = if (appId > 0) engineLog(context) else null
        val said = game?.let { log -> tail(log, 3) { "steam" in it.lowercase() && ":" in it && "(" !in it } }.orEmpty()
        val why = SteamChoice.why(context, appId)
        return listOf("  script: ${state.ifEmpty { "nothing yet" }}${if (why.isEmpty()) "" else ", Valve's client for: $why"}") + logon + said.map { "  game: ${it.trim().take(200)}" }
    }

    /**
     * What each program really takes: memory that several share counts by its part. The kernel goes
     * through all of a program's memory for this, so it is done only for a report.
     */
    private fun exactly(context: Context, appId: Int): List<String> {
        val lines = ArrayList<Pair<Long, String>>()
        val all = LongArray(3)
        for (process in File("/proc").listFiles().orEmpty()) {
            val pid = process.name.toIntOrNull() ?: continue
            val name = read(File(process, "cmdline")).split('\u0000').firstOrNull { it.endsWith(".exe", ignoreCase = true) } ?: continue
            val rollup = read(File(process, "smaps_rollup"))
            val state = Savings.of(context, pid)
            val now = longArrayOf(count(rollup, "Pss"), count(rollup, "SwapPss"), state["disk"] ?: 0L)
            for (i in all.indices) all[i] += now[i]
            val way = if (state.isEmpty()) ", not looked after" else ", way ${state["way"]}, ${(state["left"] ?: 0L) shr 10} MB may still be written"
            lines += now.sum() to "  ${name.substringAfterLast('\\').substringAfterLast('/')}: ${now[0] shr 10} MB, " +
                "${now[1] shr 10} compressed, ${now[2] shr 10} on the disk$way"
        }
        if (lines.isEmpty()) return emptyList()
        val textures = Savings.ofTextures(context, appId)
        return listOf(
            "  all: ${all[0] shr 10} MB, ${all[1] shr 10} compressed, ${all[2] shr 10} on the disk; ${all.sum() shr 10} without saving; ${free(context)} free",
        ) + lines.sortedByDescending { it.first }.take(PROGRAMS).map { it.second } +
            if (textures.isEmpty()) emptyList() else listOf("  graphics: " + textures.entries.joinToString { (name, number) ->
                if (name in SIZES) "$name ${number shr 10} MB" else "$name $number"
            })
    }

    /** Windows' own libraries say little, except the ones for graphics. */
    private fun wanted(line: String) = (": builtin" !in line || "vulkan" in line) && NOISE.none { it in line }

    /** The Windows programs alive now, the game's own first, and what each of their threads is waiting in. */
    private fun running(): List<String> = File("/proc").listFiles().orEmpty().mapNotNull { process ->
        val command = read(File(process, "cmdline")).split('\u0000')
        val path = command.firstOrNull { it.endsWith(".exe", ignoreCase = true) }
            ?: command.firstOrNull { ".exe" in it } ?: return@mapNotNull null
        val name = path.substringAfterLast('\\').substringAfterLast('/').take(40)
        val threads = File(process, "task").listFiles().orEmpty().map { thread ->
            // The state is the first letter after the thread's name, which is in brackets.
            val state = read(File(thread, "stat")).substringAfterLast(") ").take(1)
            "$state:${read(File(thread, "wchan")).trim()}"
        }
        val summary = threads.groupingBy { it }.eachCount().entries.sortedByDescending { it.value }
            .joinToString(" ") { "${it.key}x${it.value}" }
        val held = read(File(process, "status")).lineSequence().firstOrNull { it.startsWith("VmRSS:") }
            ?.filter(Char::isDigit)?.toLongOrNull() ?: 0L
        (name.lowercase() in SYSTEM) to "  $name ${held shr 10} MB: ${summary.take(120)}"
    }.sortedBy { it.first }.take(PROGRAMS).map { it.second }

    /** What the system logged about this app: the graphics driver speaks here, and so do crashes. */
    private fun android(): List<String> = try {
        val logcat = Runtime.getRuntime().exec(arrayOf("logcat", "-d", "-v", "brief", "-t", "3000"))
        logcat.inputStream.bufferedReader().useLines { all ->
            all.filter { line -> !line.startsWith("V/") && "avc:" !in line && (TELLING.containsMatchIn(line) || DRIVERS.containsMatchIn(line)) }
                .map { it.take(250) }.toList()
        }
    } catch (e: IOException) {
        listOf(e.toString())
    }

    /** Where the first crash happened: the registers and the calls that led there, as Wine's debugger tells them. */
    private fun crash(log: File): List<String> = log.useLines { all ->
        all.dropWhile { !it.startsWith("Unhandled exception:") }.drop(1)
            .takeWhile { !it.startsWith("Modules:") && !it.startsWith("Threads:") }
            .filter { it.isNotBlank() && !ERRORS.containsMatchIn(it) }.take(CRASH_LINES).map { it.take(160) }.toList()
    }

    private fun read(file: File) = try {
        file.readText()
    } catch (e: IOException) {
        ""
    }

    /** The first words of a line of our own parts, which tell what it is about. */
    private fun opening(line: String) = line.split(' ').take(4).joinToString(" ")

    /**
     * The last [count] lines that are [wanted], and only the last [alike] of those that are of one [kind]
     * and differ in nothing but numbers.
     */
    private fun tail(file: File, count: Int, length: Int = 300, alike: Int = count, kind: (String) -> String = { it }, wanted: (String) -> Boolean): List<String> {
        val lines = ArrayDeque<Pair<String, String>>()
        file.useLines { all ->
            for (line in all) {
                if (!wanted(line)) continue
                val sort = if (alike < count) kind(line).replace(NUMBERS, "0") else ""
                if (alike < count && lines.count { it.first == sort } >= alike) lines.remove(lines.first { it.first == sort })
                if (lines.size == count) lines.removeFirst()
                lines.addLast(sort to line.take(length))
            }
        }
        return lines.map { it.second }
    }

    /** What Android's own game settings are set to: some phones run at full speed only in one of them. */
    private fun gameMode(context: Context): String {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.S) return ""
        return when (context.getSystemService(GameManager::class.java)?.gameMode) {
            GameManager.GAME_MODE_STANDARD -> ", game mode standard"
            GameManager.GAME_MODE_PERFORMANCE -> ", game mode performance"
            GameManager.GAME_MODE_BATTERY -> ", game mode battery"
            else -> ", no game mode"
        }
    }

    private fun file(context: Context) = File(context.filesDir, "last-command")
}
