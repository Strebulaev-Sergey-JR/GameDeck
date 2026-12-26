package app.gamedeck.play

import app.gamedeck.Look
import android.app.Activity
import android.app.ActivityManager
import android.content.Context
import android.content.Intent
import android.content.pm.ApplicationInfo
import android.content.res.ColorStateList
import android.graphics.Color
import android.media.AudioAttributes
import android.media.AudioFocusRequest
import android.media.AudioManager
import android.net.ConnectivityManager
import android.os.Build
import android.os.Bundle
import android.os.Process
import android.os.SystemClock
import android.system.Os
import android.system.OsConstants
import android.util.Log
import android.view.Display
import android.view.Gravity
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
import android.view.WindowManager
import android.view.inputmethod.InputMethodManager
import android.widget.FrameLayout
import android.widget.ImageButton
import android.widget.ImageView
import android.widget.ProgressBar
import android.widget.TextView
import android.widget.Toast
import android.window.OnBackInvokedDispatcher
import app.amphora.sdk.internal.driver.WineDriver
import app.gamedeck.DownloadService
import app.gamedeck.Explained
import app.gamedeck.Game
import app.gamedeck.Games
import app.gamedeck.Images
import app.gamedeck.Language
import app.gamedeck.Memory
import app.gamedeck.R
import app.gamedeck.Ready
import app.gamedeck.Savings
import app.gamedeck.Session
import app.gamedeck.ShellActivity
import app.gamedeck.WindowsRuntime
import app.gamedeck.Wine
import app.gamedeck.ask
import app.gamedeck.goFullscreen
import app.gamedeck.px
import app.gamedeck.steam.Voice
import java.io.File
import java.io.IOException
import java.net.SocketException
import java.net.SocketTimeoutException
import java.net.UnknownHostException
import javax.net.ssl.SSLException
import kotlin.concurrent.thread
import kotlin.math.roundToInt

/**
 * A running game. It has a process of its own (see the manifest): Wine's display driver can start
 * only once in a process and ends the process when the game's desktop closes.
 */
class GameActivity : Activity(), Desktop.Events {
    private lateinit var root: FrameLayout
    private lateinit var status: View
    private var images: Images? = null
    private lateinit var wine: Wine
    lateinit var settings: GameSettings
        private set
    var appId = 0
        private set
    private var social: GameChat? = null
    private lateinit var parts: Parts.Choice
    @Volatile private var trial: Trial? = null
    private var putAway: PutAway? = null
    private var desktop: Desktop? = null
    private var pointer: Pointer? = null
    private var screenPad: ScreenPad? = null
    private val presses = Presses(Press.all.map { it.name.removePrefix("KEYCODE_") })
    private var gamepads: Gamepads? = null
    private var tilt: Tilt? = null
    private var menu: GameMenu? = null
    private var editor: PadEditor? = null
    private var shown = false
    @Volatile private var paused = false
    @Volatile private var rested = false
    private var visible = false
    private var audio: AudioFocusRequest? = null

    override fun attachBaseContext(base: Context) = super.attachBaseContext(Language.wrap(base))

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        // Touches and controllers come in on this thread, and wait for nothing the game computes.
        Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_DISPLAY)
        Look.apply(this)
        // Android brings this screen back when the game's process ends. That must not start it again.
        val launch = intent.getLongExtra(EXTRA_LAUNCH, 0)
        val marker = File(cacheDir, "last-launch")
        if (savedInstanceState != null || (marker.isFile && marker.readText() == launch.toString())) {
            finish()
            Process.killProcess(Process.myPid())
            return
        }
        // A notification of a talk or a call that outlived its game is no start of one: over to the app.
        if (launch == 0L) {
            startActivity(
                Intent(intent).setClass(this, ShellActivity::class.java)
                    .setFlags(Intent.FLAG_ACTIVITY_REORDER_TO_FRONT or Intent.FLAG_ACTIVITY_SINGLE_TOP),
            )
            finish()
            // Left alive, the process would pass for a running game.
            if (!started) Process.killProcess(Process.myPid())
            return
        }
        started = true
        marker.writeText(launch.toString())
        appId = intent.getIntExtra(EXTRA_APP, 0)
        // Read by the library if this process ends without the player having asked.
        lastRun(this).writeText("$appId\n${title()}")

        settings = GameSettings.load(this, appId)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        root = FrameLayout(this).apply { setBackgroundColor(Color.BLACK) }
        status = layoutInflater.inflate(R.layout.game_status, root, false)
        status.findViewById<TextView>(R.id.start_name).text = title()
        status.findViewById<View>(R.id.start_cancel).setOnClickListener { cancelStart() }
        intent.getStringExtra(EXTRA_ART)?.let { art ->
            images = Images(File(cacheDir, "art")).also { it.header(status.findViewById(R.id.start_art), appId, art) }
        }
        root.addView(status)
        setContentView(root)
        social = GameChat(this, root).also { it.take(intent) }
        goFullscreen(underCamera = true)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            onBackInvokedDispatcher.registerOnBackInvokedCallback(OnBackInvokedDispatcher.PRIORITY_DEFAULT, ::goBack)
        }
        startForegroundService(Intent(this, GameService::class.java).putExtra(GameService.EXTRA_TITLE, title()))
        Thread(::prepare, "prepare").start()
    }

    fun title() = intent.getStringExtra(EXTRA_TITLE) ?: getString(R.string.app_name)

    private fun say(text: String) = runOnUiThread {
        // What is still getting ready has nothing more to say once the player has turned away.
        if (cancelled) return@runOnUiThread
        status.findViewById<TextView>(R.id.start_step).text = text
        Log.i(TAG, text)
    }

    /** The parts of a start, as many of them as this one has. */
    private enum class Stage { SIGN_IN, WINDOWS, CLIENT, GAME }

    @Volatile private var stages = listOf(Stage.WINDOWS, Stage.GAME)

    /** Says how far the start has got. */
    private fun reached(stage: Stage) = runOnUiThread {
        if (cancelled) return@runOnUiThread
        val number = stages.indexOf(stage) + 1
        status.findViewById<TextView>(R.id.start_count).text = getString(R.string.step_of, number, stages.size)
        status.findViewById<ProgressBar>(R.id.start_bar).run {
            max = stages.size
            progress = number
        }
    }

    /** The start screen as it is shown for other waits: nothing to count, and nothing to call off. */
    private fun waiting(words: Int) {
        hideProgress()
        say(getString(words))
        status.visibility = View.VISIBLE
    }

    private fun hideProgress() {
        for (id in listOf(R.id.start_count, R.id.start_bar, R.id.start_cancel)) status.findViewById<View>(id).visibility = View.GONE
    }

    /** The player has called the start off, or the game has not started at all. */
    @Volatile private var cancelled = false
    private var failed = false

    /**
     * Ends a start on its way. What has been downloaded is kept, and whatever was cut off half done is
     * done again at the next start: the game may take this process with it at any time anyway.
     */
    private fun cancelStart() {
        if (cancelled || shown) return
        lastRun(this).delete()
        trial?.left()
        trial = null
        waiting(R.string.closing)
        cancelled = true
        Thread {
            // Before this process has Windows to itself, any that runs is being made ready by the library.
            val ours = ::wine.isInitialized
            resumeGame()
            if (ours) wine.stop()
            light?.finish()
            leave(ours)
        }.start()
    }

    /** Everything slow that has to be there before the game's desktop can start. */
    private fun prepare() {
        // Test builds can show what is over a game without having one, to take pictures of it.
        if (debuggable && intent.getBooleanExtra(EXTRA_LOOK, false)) {
            runOnUiThread {
                showDesktop()
                reveal()
            }
            return
        }
        try {
            say(getString(R.string.starting))
            Parts.judge(this, File(filesDir, "wine/wine.log"))
            parts = Parts.choose(this, appId, settings)
            val signsIn = wantsSteam() && parts.steam
            val opensSteam = intent.getBooleanExtra(EXTRA_STEAM, false)
            fun stagesWith(client: Boolean) = listOfNotNull(
                Stage.SIGN_IN.takeIf { signsIn }, Stage.WINDOWS, Stage.CLIENT.takeIf { client }, Stage.GAME,
            )
            stages = stagesWith(opensSteam || wantsSteam() && !parts.steam)
            if (signsIn) {
                reached(Stage.SIGN_IN)
                say(getString(R.string.signing_in_steam))
                light = LightSteam.begin(applicationContext, appId)
            }
            // Where the light Steam will not do, Valve's client is one stage more.
            stages = stagesWith(opensSteam || besideSteam)
            if (cancelled) return
            reached(Stage.WINDOWS)
            // Perhaps this is all being made ready already, while the game downloads.
            Ready.alone(this, ::say) {
                WindowsRuntime.install(this, ::say)
                wine = Wine(
                    this,
                    variables(),
                    ownDirect3D = parts.direct3d,
                    ownTranslator = parts.translator,
                    store = if (besideSteam || intent.getBooleanExtra(EXTRA_STEAM, false)) Wine.STEAM else appId.toString(),
                    saving = settings.saveMemory,
                )
                // Whatever an earlier game left running would hold on to the old desktop.
                wine.stop()
                Savings.tidy(this)
                if (!settings.saveMemory) Savings.textures(this, appId).deleteRecursively()
                SteamClient.tidy(wine)
                if (!besideSteam && !intent.getBooleanExtra(EXTRA_STEAM, false)) SteamClient.leave(this, wine)
                say(getString(R.string.preparing_windows))
                wine.prepare()
            }
            writeNameServers()
            if (appId > 0) Games.dropInstallers(this, appId)
            if (cancelled) return
            reached(if (opensSteam || besideSteam) Stage.CLIENT else Stage.GAME)
            val command = command()
            runOnUiThread { if (!isDestroyed && !cancelled) start(command.first, command.second) }
        } catch (e: Exception) {
            Log.e(TAG, "could not start", e)
            fail(e)
        }
    }

    private val debuggable get() = applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE != 0

    private fun variables(): Map<String, String> {
        val variables = HashMap<String, String>()
        variables["WINE_ANDROID_SOCKET"] = "gamedeck-${Process.myPid()}"
        variables["WINE_ANDROID_RESOLV_CONF"] = File(filesDir, "wine/resolv.conf").path
        if (!settings.fastSync) variables["WINEFSYNC"] = "0"
        if (settings.fastCores) fastCores()?.let { variables["WINE_CPU_TOPOLOGY"] = it }
        if (settings.avx) variables["GAMEDECK_CPU_AVX"] = "1"
        if (outOfOrder && !besideSteam) variables += FAST_TRANSLATION
        if (settings.shortQueue) {
            val file = File(filesDir, "dxvk.conf")
            file.writeText("dxgi.maxFrameLatency = 1\nd3d9.maxFrameLatency = 1\n")
            variables["DXVK_CONFIG_FILE"] = Wine.windowsPath(file)
            variables["GAMEDECK_SHORT_QUEUE"] = "1"
        }
        if (settings.smallTextures) variables["GAMEDECK_TEXTURE_SMALL"] = "1"
        settings.textures.skipped?.let { variables["GAMEDECK_TEXTURE_SKIP"] = it }
        settings.frameLimit.value?.let { variables["WINE_ANDROID_FRAME_RATE"] = it }
        variables["WINE_ANDROID_SCREEN_RATE"] = rate.forWindows.toString()
        if (settings.showFps) {
            variables["DXVK_HUD"] = "fps,memory"
            variables["GAMEDECK_SHOW_RATE"] = "1"
        }
        if (appId > 0) {
            // What Steam itself sets for a game it starts.
            variables["SteamAppId"] = appId.toString()
            variables["SteamGameId"] = appId.toString()
        }
        light?.let { variables += it.variables }
        if (besideSteam || intent.getBooleanExtra(EXTRA_STEAM, false)) variables["GAMEDECK_PAD"] = SteamSignIn.hex(SteamSignIn.pad)
        // Test builds can be told more from outside, such as which graphics driver to use.
        if (debuggable) {
            intent.getStringExtra(EXTRA_VARIABLES)?.split(';')?.filter { '=' in it }?.forEach {
                variables[it.substringBefore('=')] = it.substringAfter('=')
            }
        }
        return variables
    }

    private val outOfOrder by lazy { settings.fastTranslation && !Facts.of(this, appId).order }

    /** Deviant's own light Steam, for a game that it can answer. */
    private var light: LightSteam? = null

    private fun wantsSteam() = appId > 0 && settings.steam && Facts.of(this, appId).steam

    /** Whether Valve's client runs beside the game. */
    private val besideSteam by lazy { light == null && wantsSteam() }

    /** What to run, and the folder to run it in. */
    private fun command(): Pair<List<String>, File> {
        if (debuggable) {
            intent.getStringExtra(EXTRA_PROGRAM)?.let { return it.split('|') to wine.prefix }
        }
        if (intent.getBooleanExtra(EXTRA_STEAM, false)) {
            SteamClient.install(this, wine, ::say)
            return SteamClient.open(this, wine, signIn()) to wine.prefix
        }
        val start = Programs.choose(this, appId, settings)?.let {
            val fast = fastest()?.size ?: Runtime.getRuntime().availableProcessors()
            val arguments = "${it.arguments} ${intent.getStringExtra(EXTRA_JOIN).orEmpty()}".trim()
            Programs.Start(it.program, Unity.arguments(it.program, arguments, fast, quiet = !parts.cameToNothing), it.folder)
        } ?: throw Explained(getString(R.string.no_program))
        light?.let { return it.start(wine, start.program, start.arguments, start.folder, this::askWhichSaves) to start.folder }
        if (besideSteam) {
            SteamClient.install(this, wine, ::say)
            val signIn = signIn()
            steamStarts = true
            browser = SteamBrowser(applicationContext, start.program.name, appId)
            return SteamClient.play(this, wine, start.program, gameVariables(), start.arguments, start.folder, signIn) to start.folder
        }
        return listOf(Wine.windowsPath(start.program)) + split(start.arguments) to start.folder
    }

    /** Gives the client the sign-in made in the app. Without that it still asks for one itself. */
    private fun signIn(): List<String> {
        say(getString(R.string.signing_in_steam))
        // Test builds can be told whom to sign in, having nobody signed in to the app.
        val given = if (!debuggable) null else intent.getStringExtra(EXTRA_SIGN_IN)?.split(':')
            ?.let { (account, steamId, token) -> Session(account, steamId, token) }
        return try {
            SteamSignIn.hand(this, wine, given)
        } catch (e: Exception) {
            Log.e(TAG, "could not sign Steam in", e)
            emptyList()
        }
    }

    /** Settings for the game's own process only: Steam beside it keeps the careful ones. */
    private fun gameVariables(): Map<String, String> =
        wine.caches(appId.toString()) + if (outOfOrder) FAST_TRANSLATION else emptyMap()

    /** The fastest cores, as Wine wants them listed, or null where all are alike. */
    private fun fastCores(): String? = fastest()?.let { "${it.size}:${it.joinToString(",")}" }

    private fun fastest(): List<Int>? {
        val speeds = (0 until Runtime.getRuntime().availableProcessors()).map { core ->
            try {
                File("/sys/devices/system/cpu/cpu$core/cpufreq/cpuinfo_max_freq").readText().trim().toLong()
            } catch (e: Exception) {
                return null
            }
        }
        val slowest = speeds.minOrNull() ?: return null
        return speeds.indices.filter { speeds[it] > slowest }.takeIf { it.size >= 2 }
    }

    /** Windows programs look up addresses themselves and need to know whom to ask. */
    private fun writeNameServers() {
        val connectivity = getSystemService(ConnectivityManager::class.java)
        val servers = connectivity.getLinkProperties(connectivity.activeNetwork)?.dnsServers.orEmpty()
        val file = File(filesDir, "wine/resolv.conf")
        file.writeText(servers.mapNotNull { it.hostAddress?.substringBefore('%') }.joinToString("") { "nameserver $it\n" })
    }

    private fun screenSize(): Pair<Int, Int> {
        val metrics = android.util.DisplayMetrics()
        @Suppress("DEPRECATION")
        getSystemService(android.hardware.display.DisplayManager::class.java).getDisplay(Display.DEFAULT_DISPLAY)
            .getRealMetrics(metrics)
        return maxOf(metrics.widthPixels, metrics.heightPixels) to minOf(metrics.widthPixels, metrics.heightPixels)
    }

    private fun desktopSize(): Pair<Int, Int> {
        val (width, height) = screenSize()
        val lines = when (settings.screen) {
            Screen.AUTO -> autoLines(this)
            Screen.LOW -> 540
            Screen.HIGH -> 1080
            Screen.NATIVE -> height
            Screen.CLASSIC -> return 800 to 600
        }.coerceAtMost(height)
        // The screen's own shape, in steps that every video mode accepts.
        return (lines.toFloat() * width / height / 8).roundToInt() * 8 to lines
    }

    private val rate by lazy { Rate(this, settings.frameLimit) }

    private fun askForRate() {
        desktop?.frameRate = rate.now
        window.attributes = window.attributes.also { it.preferredDisplayModeId = rate.mode }
    }

    /** The game's desktop on the screen, and what the player controls it with. */
    private fun showDesktop(): Desktop {
        val (width, height) = desktopSize()
        val desktop = Desktop(applicationContext, width, height, rate.now, this)
        this.desktop = desktop
        val pointer = Pointer(this, desktop)
        this.pointer = pointer
        root.addView(desktop.root, 0, FrameLayout.LayoutParams(width, height))
        root.addView(pointer, FrameLayout.LayoutParams(-1, -1))
        root.addOnLayoutChangeListener { _, _, _, _, _, _, _, _, _ -> root.post(::fit) }
        root.post(::fit)
        askForRate()
        showControls()
        // Over the pointer and the drawn buttons, so that it can be pressed; under the way into the menu.
        status.bringToFront()
        addMenuButton()
        return desktop
    }

    private fun start(command: List<String>, folder: File) {
        val desktop = showDesktop()
        try {
            // The driver in this process and the programs find each other by this name.
            Os.setenv("WINE_ANDROID_SOCKET", "gamedeck-${Process.myPid()}", true)
            WineDriver.start(File(WindowsRuntime.folder(this), "lib/wine/aarch64-unix"), desktop)
        } catch (e: UnsatisfiedLinkError) {
            fail(e)
            return
        }
        gamepads = Gamepads(this).also {
            it.set(settings)
            it.start()
        }
        // The controller on the screen is plugged in only now that there is something to plug it into.
        showControls()
        askForSound()

        root.postDelayed(closeLibrary, CLOSE_LIBRARY_AFTER)

        if (!steamStarts) reached(Stage.GAME)

        // The player may have left while everything was getting ready.
        if (!visible) pause()

        Report.started(this, appId, command, settings, parts)
        // Steam's own window and the programs of the tests are no game to judge the parts by.
        if (appId > 0 && !(debuggable && intent.hasExtra(EXTRA_PROGRAM))) {
            trial = Parts.begin(this, appId, settings, parts, light != null, steamStarts)
            if (!visible) trial?.left()
        }
        Thread({
            // Its programs take over how urgent the thread that starts them is, and this screen's own is more so.
            Process.setThreadPriority(Process.THREAD_PRIORITY_DEFAULT)
            val code = try {
                wine.startDesktop(desktop.width, desktop.height, command, folder).waitFor()
            } catch (e: IOException) {
                fail(e)
                return@Thread
            }
            Log.i(TAG, "the desktop ended with $code")
            trial?.ended()
            light?.finish()
            // The driver normally ends this process by itself. If it is still here, finish the job.
            Thread.sleep(EXIT_GRACE)
            if (shown) leave() else fail(getString(R.string.ended_early), "exit code $code")
        }, "wine").start()
        if (steamStarts) Thread(::watchSteam, "steam-start").apply { isDaemon = true }.start()
        Thread(::watch, "watch").apply { isDaemon = true }.start()
    }

    /**
     * The library's process holds its screens and pictures, which the game has better use for. Android
     * starts it again, as it was, when the game is over. A download or a voice call lives in it as
     * well, and while one goes on, or the player looks at the library, it stays until later.
     */
    private val closeLibrary = object : Runnable {
        override fun run() {
            val manager = getSystemService(ActivityManager::class.java)
            @Suppress("DEPRECATION")
            val busy = manager.getRunningServices(Int.MAX_VALUE).any { it.service.className in LIBRARY_SERVICES }
            if (busy || !visible) {
                root.postDelayed(this, CLOSE_LIBRARY_AGAIN)
                return
            }
            manager.runningAppProcesses.orEmpty().filter { it.processName == packageName }.forEach { Process.killProcess(it.pid) }
        }
    }

    private var browser: SteamBrowser? = null

    /** While Steam gets ready there is nothing to see, so the start screen stays. */
    @Volatile private var steamStarts = false

    private fun steamState() = try {
        SteamClient.state(wine).readText().trim()
    } catch (e: IOException) {
        ""
    }

    private fun watchSteam() {
        var said = ""
        while (steamStarts) {
            val state = steamState()
            if (state != said) {
                said = state
                Log.i(TAG, "Steam: $state")
                when (state.substringBefore(' ')) {
                    "starting" -> say(getString(R.string.step_steam_start))
                    "updating" -> say(getString(R.string.step_steam_update, state.substringAfter(' ').toIntOrNull() ?: 0))
                    "signed" -> say(getString(R.string.starting))
                    "asks", "alone" -> {
                        if (state == "asks") SteamSignIn.handAgain(wine)
                        say(getString(R.string.starting))
                        val why = if (state == "asks") R.string.steam_asks else R.string.steam_alone
                        runOnUiThread { Toast.makeText(this, why, Toast.LENGTH_LONG).show() }
                    }
                }
                if (state in setOf("signed", "asks", "alone")) {
                    reached(Stage.GAME)
                    steamStarts = false
                    trial?.begins()
                    // The game's window shows itself; one that does not is not hidden for ever.
                    root.postDelayed(::reveal, REVEAL_AFTER)
                    return
                }
            }
            Thread.sleep(500)
        }
    }

    /**
     * Everything that looks at the running game from time to time does so here: one after another, on
     * the slow cores, and seldom once the game has settled. A game that is put away is left alone.
     */
    private fun watch() {
        Process.setThreadPriority(Process.THREAD_PRIORITY_BACKGROUND)
        val began = SystemClock.elapsedRealtime()
        while (true) {
            val seconds = (SystemClock.elapsedRealtime() - began) / 1000
            if (paused) {
                // Android does not say so to a game that it keeps running in the background.
                if (!rested && Memory.runningOut(this)) runOnUiThread(::rest)
            } else {
                val programs = WinePrograms.alive()
                Report.sample(this, seconds, programs)
                Pace.sample(this, seconds)
                presses.news()?.let { Report.pressed(this, it) }
                if (rate.look()) runOnUiThread(::askForRate)
                browser?.look(programs, steamState() == "signed")
                trial?.look(SystemClock.elapsedRealtime())
                // What a game draws, and not just any window: that may be one that says why it does not start.
                if (trial?.wantsPicture == true) runOnUiThread { desktop?.surface()?.let { trial?.lookAt(it) } }
            }
            val settled = seconds > SETTLED_AFTER && browser?.settled != false
            Thread.sleep(if (settled) SELDOM else OFTEN)
        }
    }

    /** Scales the desktop into the screen and tells the input layer where it went. */
    fun fit() {
        val desktop = desktop ?: return
        if (root.width == 0) return
        var scaleX = root.width.toFloat() / desktop.width
        var scaleY = root.height.toFloat() / desktop.height
        if (!settings.stretch) {
            scaleX = minOf(scaleX, scaleY)
            scaleY = scaleX
        }
        val left = (root.width - desktop.width * scaleX) / 2
        val top = (root.height - desktop.height * scaleY) / 2
        desktop.root.apply {
            if (layoutParams.width != desktop.width || layoutParams.height != desktop.height) {
                layoutParams = FrameLayout.LayoutParams(desktop.width, desktop.height)
            }
            pivotX = 0f
            pivotY = 0f
            this.scaleX = scaleX
            this.scaleY = scaleY
            translationX = left
            translationY = top
        }
        pointer?.setMapping(left, top, scaleX, scaleY)
    }

    override fun desktopReady() {
        WineDriver.wine_config_changed(DPI)
        desktop?.let { WineDriver.wine_desktop_changed(it.width, it.height) }
        // Some programs draw straight on the desktop and never make a window that counts.
        root.postDelayed(::reveal, REVEAL_AFTER)
    }

    override fun desktopResized(width: Int, height: Int) = fit()

    override fun programWindowShown() = reveal()

    private fun reveal() {
        if (shown || steamStarts) return
        shown = true
        status.visibility = View.GONE
        // Once the game is up, so that connecting takes nothing from its start.
        root.postDelayed({ if (!isFinishing) social?.listen() }, LISTEN_AFTER)
        // Later waits of this screen are no start: nothing to count, and nothing to call off.
        hideProgress()
        // The game gets the memory of the picture shown while it was starting.
        status.findViewById<ImageView>(R.id.start_art).setImageDrawable(null)
        images?.close()
        images = null
    }

    override fun cursorChanged(id: Int, width: Int, height: Int, hotspotX: Int, hotspotY: Int, pixels: IntArray?) {
        pointer?.setCursor(id, width, height, hotspotX, hotspotY, pixels)
    }

    override fun pointerCaptureChanged(capture: Boolean) {
        pointer?.captured = capture
    }

    override fun rumble(pad: Int, low: Int, high: Int, milliseconds: Int) {
        gamepads?.rumble(pad, low, high, milliseconds)
    }

    val padShown get() = screenPad != null

    /** Puts what the player has chosen about controls in force. */
    private fun showControls() {
        val desktop = desktop ?: return
        val pointer = pointer ?: return
        screenPad?.let {
            it.release()
            root.removeView(it)
        }
        screenPad = null
        tilt?.stop()
        tilt = null
        pointer.trackpad = settings.touch == Touch.TRACKPAD
        pointer.speed = settings.mouseSpeed / 100f
        pointer.arrowWanted = false
        val gamepads = gamepads
        // A controller in the player's hands makes the drawn one only cover the picture.
        val wanted = settings.controls != Controls.HIDDEN && gamepads?.connected != true
        gamepads?.setScreenPad(wanted && settings.controls == Controls.GAMEPAD)
        if (!wanted) return
        val asKeys = settings.controls == Controls.KEYS
        val out = PadOutput(
            pad = { gamepads?.sendScreenPad(it) },
            key = { action, code -> if (desktop.handle != 0) WineDriver.wine_keyboard_event(desktop.handle, action, code, 0) },
            mouse = pointer,
        )
        val pad = ScreenPad(this, PadLayout.load(this, appId, asKeys), out, pointer, settings.stickSpeed / 100f, settings.cameraSpeed / 100f, presses)
        screenPad = pad
        root.addView(pad, root.indexOfChild(pointer) + 1, FrameLayout.LayoutParams(-1, -1))
        if (settings.tilting != Tilting.OFF) tilt = Tilt(this, settings.tilting, asKeys, settings.cameraSpeed / 100f, out, pointer)
        coverControls()
    }

    /** The drawn buttons would only show from behind the menu, and nothing on them stays held. */
    private fun coverControls() {
        screenPad?.let {
            if (covered) it.release()
            it.visibility = if (covered) View.INVISIBLE else View.VISIBLE
        }
        if (visible && !covered) tilt?.start() else tilt?.stop()
        if (covered) {
            // What was held is let go of, and a mouse the game had taken is the player's again.
            gamepads?.release()
            pointer?.fingersCancelled()
            pointer?.releasePointerCapture()
        } else {
            takeMovesAtOnce()
            takeMouse()
        }
    }

    /** Whether something is over the game that has all that is pressed. */
    private val covered get() = menu != null || editor != null || social?.covering == true

    /** The panel or the call's screen has come or gone. */
    fun cover() = coverControls()

    private fun takeMouse() {
        val pointer = pointer?.takeIf { it.captured } ?: return
        pointer.requestFocus()
        pointer.requestPointerCapture()
    }

    private fun addMenuButton() {
        val button = ImageButton(this).apply {
            setImageResource(R.drawable.ic_menu)
            imageTintList = ColorStateList.valueOf(0xCCFFFFFF.toInt())
            setBackgroundResource(R.drawable.bg_menu_button)
            scaleType = ImageView.ScaleType.FIT_CENTER
            setPadding(px(4), px(4), px(4), px(4))
            // A gamepad's presses belong to the game.
            isFocusable = false
            contentDescription = getString(R.string.game_menu)
            setOnClickListener { openMenu() }
        }
        root.addView(button, FrameLayout.LayoutParams(root.px(52), root.px(30), Gravity.TOP or Gravity.CENTER_HORIZONTAL))
    }

    private fun openMenu() {
        if (desktop == null || covered) return
        val opened = GameMenu(this, root, social ?: return)
        menu = opened
        root.addView(opened.view)
        opened.focus()
        coverControls()
    }

    fun closeMenu() {
        val opened = menu ?: return
        menu = null
        root.removeView(opened.view)
        coverControls()
    }

    /** The button of the phone, or the middle ones of a controller: out of what is open, or into the menu. */
    private fun goBack() {
        val menu = menu
        val editor = editor
        when {
            failed -> leave()
            editor != null -> editor.close()
            menu != null -> menu.back()
            social?.covering == true -> social?.back()
            // Nothing runs yet that a menu could be over. Asked first: a swipe for back comes easily.
            desktop == null && !cancelled -> ask(getString(R.string.cancel_start_question), R.string.cancel_start) { cancelStart() }
            else -> openMenu()
        }
    }

    /** Lets the player move the buttons, over the game as it goes on. */
    fun editControls() {
        closeMenu()
        val opened = PadEditor(this, appId, settings.controls == Controls.KEYS) {
            editor?.let(root::removeView)
            editor = null
            showControls()
        }
        editor = opened
        root.addView(opened, FrameLayout.LayoutParams(-1, -1))
        coverControls()
    }

    fun takeScreenshot() = Screenshot.take(this, title(), desktop?.surface())

    fun sendReport(note: String = "") = Report.send(this, title(), note)

    fun change(next: GameSettings) {
        settings = next
        next.save(this, appId)
        gamepads?.set(next)
        showControls()
    }

    /** Over to the app, with the game waiting where it is, to be come back to. */
    fun minimise() {
        closeMenu()
        startActivity(Intent(this, ShellActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_REORDER_TO_FRONT))
    }

    fun showKeyboard() {
        val pointer = pointer ?: return
        pointer.softKeyboard = true
        pointer.requestFocus()
        val input = getSystemService(InputMethodManager::class.java)
        input.restartInput(pointer)
        input.showSoftInput(pointer, 0)
    }

    fun quit() {
        lastRun(this).delete()
        trial?.left()
        trial = null
        waiting(R.string.closing)
        Thread {
            resumeGame()
            wine.stop()
            light?.finish()
            Thread.sleep(EXIT_GRACE)
            leave()
        }.start()
    }

    /** [programs] is false where the Windows programs running are not this game's. */
    private fun leave(programs: Boolean = true) {
        runOnUiThread {
            stopService(Intent(this, GameService::class.java))
            if (programs) WinePrograms.signal(OsConstants.SIGKILL)
            finish()
            root.postDelayed({ Process.killProcess(Process.myPid()) }, 300)
        }
    }

    /** Says in the player's words what went wrong and what to do; what was thrown is among the details. */
    private fun fail(thrown: Throwable) {
        val causes = generateSequence(thrown) { it.cause }.toList()
        val words = when {
            thrown is Explained -> thrown.message.orEmpty()
            causes.any { "ENOSPC" in it.message.orEmpty() } || filesDir.usableSpace < LEAST_ROOM -> getString(R.string.failed_space)
            causes.any { it is UnknownHostException || it is SocketException || it is SocketTimeoutException || it is SSLException } ->
                getString(R.string.failed_network)
            else -> getString(R.string.failed_other)
        }
        fail(words, causes.joinToString("\ncaused by ") { it.toString() })
    }

    private fun fail(why: String, raw: String) = runOnUiThread {
        // A start that was called off fails as it is torn down, which is nothing to tell.
        if (cancelled) return@runOnUiThread
        failed = true
        val log = if (::wine.isInitialized && wine.log.isFile) wine.log.readText().takeLast(3000) else ""
        Log.e(TAG, "failed: $raw\n$log")
        // This screen says what happened, so the library does not have to.
        lastRun(this).delete()
        tilt?.stop()
        tilt = null
        social?.close()
        social = null
        root.removeAllViews()
        menu = null
        editor = null
        screenPad = null
        desktop = null
        val view = layoutInflater.inflate(R.layout.game_failed, root, false)
        view.findViewById<TextView>(R.id.failed_why).text = why
        view.findViewById<View>(R.id.failed_send).setOnClickListener { sendReport("$why ($raw)") }
        view.findViewById<View>(R.id.failed_close).setOnClickListener { leave() }
        view.findViewById<View>(R.id.failed_details).apply {
            setOnClickListener {
                visibility = View.GONE
                val details = view.findViewById<TextView>(R.id.failed_log)
                details.text = "$raw\n\n$log".trim()
                details.visibility = View.VISIBLE
            }
        }
        root.addView(view)
        view.findViewById<View>(R.id.failed_close).requestFocus()
    }

    override fun dispatchTouchEvent(event: MotionEvent): Boolean {
        Pace.touched(event)
        return super.dispatchTouchEvent(event)
    }

    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        // With the start failed the controller presses the buttons of the screen that says so.
        if (covered || failed) return super.dispatchKeyEvent(event)
        if (gamepads?.key(event) == true) {
            // Both middle buttons together open the menu, for playing without touching the screen.
            if (event.keyCode == KeyEvent.KEYCODE_BUTTON_MODE && event.action == KeyEvent.ACTION_UP) openMenu()
            return true
        }
        val desktop = desktop
        if (desktop == null || desktop.handle == 0 || event.keyCode in SYSTEM_KEYS) return super.dispatchKeyEvent(event)
        return WineDriver.wine_keyboard_event(desktop.handle, event.action, event.keyCode, event.metaState) ||
            super.dispatchKeyEvent(event)
    }

    override fun dispatchGenericMotionEvent(event: MotionEvent): Boolean =
        (!covered && !failed && gamepads?.motion(event) == true) || super.dispatchGenericMotionEvent(event)

    @Deprecated("Only called below Android 13")
    override fun onBackPressed() = goBack()

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) {
            goFullscreen(underCamera = true)
            if (!covered && pointer?.captured == true) pointer?.requestPointerCapture()
            takeMovesAtOnce()
        }
    }

    /**
     * Android keeps moves back until the next picture of the screen, up to 16 ms, to hand them over
     * together. The game draws by a clock of its own and is to have each at once. This is asked for
     * again whenever something else had the focus, which ends it.
     */
    private fun takeMovesAtOnce() = window.decorView.requestUnbufferedDispatch(
        InputDevice.SOURCE_CLASS_POINTER or InputDevice.SOURCE_CLASS_JOYSTICK or
            InputDevice.SOURCE_CLASS_TRACKBALL or InputDevice.SOURCE_CLASS_POSITION,
    )

    override fun onStart() {
        super.onStart()
        visible = true
        trial?.back()
        resumeGame()
        // A controller may have been plugged in or taken away meanwhile.
        showControls()
        social?.shown()
        // The app may have been looked at meanwhile: its memory is taken back for the game.
        if (shown) {
            root.removeCallbacks(closeLibrary)
            root.postDelayed(closeLibrary, CLOSE_LIBRARY_AFTER)
        }
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        social?.take(intent)
        if (visible) social?.shown()
    }

    override fun onRequestPermissionsResult(requestCode: Int, permissions: Array<String>, grantResults: IntArray) {
        social?.permitted(requestCode, grantResults)
    }

    /** A game nobody is looking at is stopped where it is, so it neither plays sound nor drains the battery. */
    override fun onStop() {
        visible = false
        social?.hidden()
        screenPad?.release()
        tilt?.stop()
        gamepads?.quiet()
        editor?.save()
        if (desktop != null && !isFinishing) {
            trial?.left()
            pause()
        }
        super.onStop()
    }

    private fun pause() {
        paused = true
        rested = false
        freeze.run()
    }

    /**
     * Gives up a waiting game's memory. Until Android runs short of it the game keeps everything where
     * it is, and going back to it takes no time at all.
     */
    private fun rest() {
        if (!paused || rested) return
        rested = true
        val stays = browser?.paused.orEmpty()
        thread(name = "rest") {
            val memory = PutAway.of(WinePrograms.alive().map { it.pid } - stays)
            runOnUiThread {
                if (!paused) return@runOnUiThread
                putAway = memory
                putToRest()
            }
        }
    }

    private fun putToRest() {
        // Steam's browser stays stopped and cannot answer.
        val before = Savings.rests(this) - browser?.paused.orEmpty()
        WinePrograms.rest()
        // They have to be running to put their memory away, so they are stopped again only after that.
        WinePrograms.signal(OsConstants.SIGCONT, browser?.paused.orEmpty())
        val latest = SystemClock.elapsedRealtime() + LONGEST_REST
        val whenDone = object : Runnable {
            override fun run() {
                if (!paused) return
                if (Savings.rested(applicationContext, before) || SystemClock.elapsedRealtime() > latest) freeze.run()
                else root.postDelayed(this, 500)
            }
        }
        root.postDelayed(whenDone, REST_TIME)
    }

    override fun onTrimMemory(level: Int) {
        super.onTrimMemory(level)
        // The levels between these two only say that the game is out of sight.
        if (level == TRIM_MEMORY_RUNNING_CRITICAL || level >= TRIM_MEMORY_BACKGROUND) rest()
    }

    private val freeze = Runnable { WinePrograms.signal(OsConstants.SIGSTOP) }

    private fun resumeGame() {
        if (!paused) return
        paused = false
        root.removeCallbacks(freeze)
        val memory = putAway ?: return goOn()
        putAway = null
        say(getString(R.string.step_return))
        status.visibility = View.VISIBLE
        thread(name = "return") {
            val began = SystemClock.elapsedRealtime()
            val bytes = memory.bringBack(LONGEST_RETURN)
            Log.i(TAG, "${bytes shr 20} MB came back in ${SystemClock.elapsedRealtime() - began} ms")
            runOnUiThread {
                if (!paused) goOn()
            }
        }
    }

    private fun goOn() {
        // Steam's browser stays stopped, or it would grow again.
        WinePrograms.signal(OsConstants.SIGCONT, browser?.paused.orEmpty())
        if (shown) status.visibility = View.GONE
    }

    private fun askForSound() {
        val request = AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN)
            .setAudioAttributes(AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_GAME).build())
            .build()
        audio = request
        getSystemService(AudioManager::class.java).requestAudioFocus(request)
    }

    override fun onDestroy() {
        social?.close()
        audio?.let { getSystemService(AudioManager::class.java).abandonAudioFocusRequest(it) }
        super.onDestroy()
    }

    /** Splits a command line at spaces that are not inside quotes. */
    private fun split(line: String): List<String> =
        Regex("\"([^\"]*)\"|(\\S+)").findAll(line).map { it.groups[1]?.value ?: it.value }.toList()

    companion object {
        private const val TAG = "Deviant"

        /** Whether this process has a game. */
        private var started = false
        private const val EXTRA_APP = "app"
        private const val EXTRA_TITLE = "title"
        private const val EXTRA_ART = "art"
        private const val EXTRA_STEAM = "steam"
        private const val EXTRA_SIGN_IN = "signin"
        private const val EXTRA_LAUNCH = "launch"
        private const val EXTRA_PROGRAM = "program"
        private const val EXTRA_VARIABLES = "variables"
        private const val EXTRA_LOOK = "look"
        private const val EXTRA_JOIN = "join"

        /** Memory seen by other threads in any order: for FEX, and for Deviant's own translator. */
        private val FAST_TRANSLATION = mapOf("FEX_TSOENABLED" to "0", "GAMEDECK_CPU_STRICT" to "0")

        private const val DPI = 96
        private const val OFTEN = 3_000L
        private const val SELDOM = 10_000L
        private const val SETTLED_AFTER = 30L
        private const val CLOSE_LIBRARY_AFTER = 10_000L
        private const val CLOSE_LIBRARY_AGAIN = 60_000L
        private const val LISTEN_AFTER = 5_000L
        private val LIBRARY_SERVICES = setOf(DownloadService::class.java.name, Voice::class.java.name)
        private const val REST_TIME = 2_000L
        private const val LONGEST_REST = 20_000L
        private const val LONGEST_RETURN = 4_000L
        private const val REVEAL_AFTER = 20_000L
        private const val EXIT_GRACE = 4_000L
        /** With less than this left on the phone a failed start is put down to that. */
        private const val LEAST_ROOM = 200L shl 20
        private val SYSTEM_KEYS = setOf(
            KeyEvent.KEYCODE_BACK, KeyEvent.KEYCODE_VOLUME_UP, KeyEvent.KEYCODE_VOLUME_DOWN, KeyEvent.KEYCODE_VOLUME_MUTE,
        )

        private fun intent(context: Context, title: String) = Intent(context, GameActivity::class.java)
            .putExtra(EXTRA_TITLE, title)
            .putExtra(EXTRA_LAUNCH, System.currentTimeMillis())

        /** Holds the game's name while a game that has not shown a window is running. */
        fun lastRun(context: Context) = File(context.filesDir, "last-run")

        /** True while the game's process is alive, as when the player has only switched away from it. */
        fun running(context: Context) = context.getSystemService(android.app.ActivityManager::class.java)
            .runningAppProcesses.orEmpty().any { it.processName.endsWith(":game") }

        /** [join] is what the game is also started with to get into a friend's. */
        fun play(context: Context, game: Game, join: String = "") = context.startActivity(
            intent(context, game.name).putExtra(EXTRA_APP, game.appId).putExtra(EXTRA_ART, Images.splashAddress(game))
                .putExtra(EXTRA_JOIN, join),
        )

        fun openSteam(context: Context) =
            context.startActivity(intent(context, "Steam").putExtra(EXTRA_STEAM, true))
    }
}
