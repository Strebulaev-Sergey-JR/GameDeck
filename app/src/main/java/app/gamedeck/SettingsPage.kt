package app.gamedeck

import android.app.Activity
import android.app.ActivityManager
import android.app.AlertDialog
import android.content.Intent
import android.os.Build
import android.provider.Settings
import android.system.ErrnoException
import android.system.Os
import android.content.ClipData
import android.content.ClipboardManager
import android.content.res.ColorStateList
import android.graphics.Rect
import android.view.View
import android.view.ViewGroup
import android.widget.ArrayAdapter
import android.widget.Button
import android.widget.ImageView
import android.widget.TextView
import android.widget.Toast
import java.io.File
import java.util.concurrent.Executor

/** The account, how the app looks, and the phone it runs on. */
class SettingsPage(
    private val activity: Activity,
    private val session: Session,
    images: Images,
    private val worker: Executor,
    openSteam: () -> Unit,
    private val openGame: (Game) -> Unit,
    browse: (String) -> Unit,
    signOut: () -> Unit,
) {
    private val rows = Rows(view(R.id.settings_rows))

    /** Whether the games' sizes are being added up, or the report of the launch test is open. */
    private var counting = false
    private var detailsShown = false

    init {
        fun showAccount() {
            val name = Profile.name(activity, session.steamId) ?: session.account
            view<TextView>(R.id.account_name_label).text = name
            view<TextView>(R.id.avatar).text = name.take(1).uppercase()
            Profile.picture(activity, session.steamId)?.let {
                val picture = view<ImageView>(R.id.avatar_picture)
                picture.clipToOutline = true
                images.picture(picture, it)
            }
        }
        showAccount()
        val app = activity.applicationContext
        worker.execute {
            runCatching { Profile.fetch(app, session.steamId) }
            activity.runOnUiThread { if (!activity.isDestroyed) showAccount() }
        }
        view<View>(R.id.account).setOnClickListener { browse(Profile.address(session.steamId)) }

        rows.group(R.string.settings_look)
        theme()
        rows.toggle(R.drawable.ic_store, R.string.steam_original, R.string.steam_original_note, on = { Look.steamOriginal(activity) }) {
            Look.setSteamOriginal(activity, it)
            // The pages already open are made anew.
            activity.recreate()
        }

        rows.group(R.string.settings_app)
        rows.action(R.drawable.ic_language, R.string.language, value = { Language.current(activity) }) { Language.choose(activity) }
        val version = activity.packageManager.getPackageInfo(activity.packageName, 0).versionName
        rows.action(R.drawable.ic_update, R.string.version_label, R.string.version_note, value = { version }) {
            activity.toast(R.string.checking_updates)
            Updater.check(activity)
        }

        rows.group(R.string.settings_phone)
        val verdict = rows.action(
            R.drawable.ic_phone, R.string.phone_details, detail = { activity.getString(Phone.estimate) }, value = { Phone.processor },
        ) { showPhone() }
        verdict.findViewById<ImageView>(R.id.row_icon).imageTintList = ColorStateList.valueOf(
            when (Phone.verdict) {
                R.string.phone_ready -> activity.themed(R.attr.accent)
                R.string.phone_needs_arm64 -> activity.getColor(R.color.danger)
                else -> activity.getColor(R.color.caution)
            },
        )
        rows.action(R.drawable.ic_storage, R.string.free_space, R.string.free_space_note, value = { freeSpace() }) { countGames() }

        // Last, as they are of use only when something is wrong. The report of the test follows them.
        rows.group(R.string.settings_diagnostics)
        rows.action(R.drawable.ic_window, R.string.steam_client, R.string.steam_client_note, done = openSteam)
        rows.action(R.drawable.ic_test, R.string.windows_test, R.string.windows_test_note) { askTest() }

        val account = Rows(view(R.id.settings_account))
        account.group()
        account.action(R.drawable.ic_exit, R.string.sign_out, danger = true) {
            activity.ask(activity.getString(R.string.sign_out_question), R.string.sign_out, done = signOut)
        }

        view<View>(R.id.windows_details).setOnClickListener {
            detailsShown = !detailsShown
            showWindowsTest()
        }
        view<View>(R.id.windows_copy).setOnClickListener {
            activity.getSystemService(ClipboardManager::class.java)
                .setPrimaryClip(ClipData.newPlainText(activity.getString(R.string.windows_test), WindowsTest.report))
        }
    }

    private fun theme() {
        rows.action(R.drawable.ic_picture, R.string.theme, value = {
            activity.getString(Look.theme(activity)?.name ?: R.string.theme_own)
        }) {
            val themes = Look.themes
            // After the ready ones comes the player's own mix, which opens also when it is on already.
            val own = themes.size
            activity.choose(
                activity.getString(R.string.theme),
                themes.map { activity.getString(it.name) } + activity.getString(R.string.theme_own),
                Look.theme(activity)?.let(themes::indexOf) ?: own,
                swatches = themes.map { theme -> Look.accents.first { it.key == theme.accent }.swatch } +
                    Look.accent(activity).swatch,
                again = own,
            ) { if (it == own) ownTheme() else wear(themes[it].back, themes[it].accent) }
        }
    }

    /** The background and the accent colour, each chosen by itself. */
    private fun ownTheme() {
        fun part(name: Int, colours: List<Look.Colour>, now: Look.Colour, set: (String) -> Unit) {
            activity.choose(
                activity.getString(name), colours.map { activity.getString(it.name) }, colours.indexOf(now),
                swatches = colours.map { it.swatch },
            ) { set(colours[it].key) }
        }
        val parts = listOf(
            R.string.theme_background to Look.back(activity).name,
            R.string.theme_accent to Look.accent(activity).name,
        ).map { (part, colour) -> "${activity.getString(part)} · ${activity.getString(colour)}" }
        AlertDialog.Builder(activity)
            .setTitle(R.string.theme_own)
            .setItems(parts.toTypedArray()) { _, which ->
                if (which == 0) {
                    part(R.string.theme_background, Look.backs, Look.back(activity)) { wear(back = it) }
                } else {
                    part(R.string.theme_accent, Look.accents, Look.accent(activity)) { wear(accent = it) }
                }
            }
            .setNegativeButton(android.R.string.cancel, null)
            .showFullscreen()
    }

    private fun wear(back: String = Look.back(activity).key, accent: String = Look.accent(activity).key) {
        Look.set(activity, back, accent)
        activity.recreate()
    }

    private fun freeSpace() =
        activity.getString(R.string.free_of, activity.size(activity.filesDir.usableSpace), activity.size(activity.filesDir.totalSpace))

    /** A game on the phone and the room it takes; [game] is null if the account no longer lists it. */
    private class Stored(val appId: Int, val game: Game?, val bytes: Long, val partly: Boolean)

    /** Every file of a large game is looked at, which is not for the main thread. */
    private fun countGames() {
        if (counting) return
        counting = true
        val app = activity.applicationContext
        worker.execute {
            val onPhone = Games.onPhone(app)
            val games = (onPhone.complete + onPhone.partial).map { appId ->
                // With what was made for it here, which goes when the game is deleted.
                val folders = listOf(Games.folder(app, appId), File(app.filesDir, "shaders/$appId"), File(app.filesDir, "csharp/$appId"))
                Stored(appId, Library.owned(app, session.steamId, appId), folders.sumOf(::room), appId in onPhone.partial)
            }.sortedByDescending { it.bytes }
            activity.runOnUiThread {
                counting = false
                if (!activity.isDestroyed) showStorage(games)
            }
        }
    }

    /** By the blocks in use: a file that is still downloading has its full length before its data. */
    private fun room(folder: File): Long = folder.walkTopDown().filter { it.isFile }.sumOf {
        try {
            Os.stat(it.path).st_blocks * 512
        } catch (e: ErrnoException) {
            0L
        }
    }

    private fun showStorage(games: List<Stored>) {
        val dialog = AlertDialog.Builder(activity)
            .setTitle(freeSpace())
            .setPositiveButton(R.string.close, null)
            .setNeutralButton(R.string.storage_android) { _, _ ->
                runCatching { activity.startActivity(Intent(Settings.ACTION_INTERNAL_STORAGE_SETTINGS)) }
            }
        if (games.isEmpty()) {
            dialog.setMessage(R.string.none_on_phone)
        } else {
            val names = games.map { it.game?.name ?: it.appId.toString() }
            val list = object : ArrayAdapter<String>(activity, R.layout.choice, R.id.choice_name, names) {
                // One the account does not list has no page to open.
                override fun areAllItemsEnabled() = false
                override fun isEnabled(position: Int) = games[position].game != null

                override fun getView(position: Int, recycled: View?, parent: ViewGroup): View =
                    super.getView(position, recycled, parent).apply {
                        findViewById<View>(R.id.choice_mark).visibility = View.GONE
                        findViewById<View>(R.id.choice_swatch).visibility = View.GONE
                        val stored = games[position]
                        val size = activity.size(stored.bytes)
                        findViewById<TextView>(R.id.choice_note).text =
                            if (stored.partly) "$size · ${activity.getString(R.string.filter_unfinished)}" else size
                    }
            }
            dialog.setAdapter(list) { _, which -> games[which].game?.let(openGame) }
        }
        dialog.showFullscreen()
    }

    /** The first run downloads what runs Windows, which is asked about before it starts. */
    private fun askTest() {
        if (!Phone.canPlay) return activity.toast(Phone.verdict)
        val download = if (WindowsTest.running) 0L else WindowsRuntime.toDownload(activity)
        if (download == 0L) return startTest()
        // Said here, as the report that would say it is closed.
        val missing = WindowsRuntime.missing(activity)
        if (activity.filesDir.usableSpace < missing) {
            val words = activity.getString(R.string.error_space, activity.size(missing))
            return Toast.makeText(activity, words, Toast.LENGTH_LONG).show()
        }
        activity.ask(
            activity.getString(R.string.windows_test_question, activity.size(download)),
            R.string.download, activity.getString(R.string.windows_test), ::startTest,
        )
    }

    private fun startTest() {
        WindowsTest.start(activity)
        val result = view<View>(R.id.windows_result)
        // At once, or the next line would come while the page still moves, and not be followed.
        result.post { result.requestRectangleOnScreen(Rect(0, 0, result.width, result.height), true) }
    }

    private fun showPhone() {
        val memory = ActivityManager.MemoryInfo()
        activity.getSystemService(ActivityManager::class.java).getMemoryInfo(memory)
        val words = activity.getString(
            R.string.phone_facts,
            Phone.title(activity), Phone.processor, activity.size(memory.totalMem), Build.VERSION.RELEASE,
            activity.getString(Phone.estimate),
        )
        AlertDialog.Builder(activity)
            .setTitle(R.string.phone_details)
            .setMessage(words)
            .setPositiveButton(R.string.close, null)
            .showFullscreen()
    }

    private fun <T : View> view(id: Int): T = activity.findViewById(id)

    fun refresh() = rows.refresh()

    /** The player is told whether it works; what the programs said stays closed until he asks. */
    fun showWindowsTest() {
        val begun = WindowsTest.report.isNotEmpty()
        val result = view<View>(R.id.windows_result)
        result.visibility = if (begun) View.VISIBLE else View.GONE
        // The first run is long, and the screen going off would freeze it half way.
        result.keepScreenOn = WindowsTest.running
        val state = view<TextView>(R.id.windows_state)
        state.setText(
            when {
                WindowsTest.running -> R.string.windows_test_running
                WindowsTest.passed == true -> R.string.windows_test_ok
                else -> R.string.windows_test_failed
            },
        )
        state.setTextColor(
            when {
                WindowsTest.running -> activity.themed(R.attr.textMuted)
                WindowsTest.passed == true -> activity.themed(R.attr.accent)
                else -> activity.getColor(R.color.danger)
            },
        )
        val step = view<TextView>(R.id.windows_step)
        step.text = WindowsTest.step
        step.visibility = if (WindowsTest.step.isEmpty()) View.GONE else View.VISIBLE

        val details = view<Button>(R.id.windows_details)
        details.visibility = if (begun) View.VISIBLE else View.GONE
        details.setText(if (detailsShown) R.string.hide_details else R.string.details)
        val report = view<TextView>(R.id.windows_report)
        // Whoever has its last line in view gets the next one there as well.
        val seen = Rect()
        val follows = report.visibility == View.VISIBLE && report.getLocalVisibleRect(seen) && seen.bottom == report.height
        report.text = WindowsTest.report
        report.visibility = if (begun && detailsShown) View.VISIBLE else View.GONE
        if (follows) report.post { report.requestRectangleOnScreen(Rect(0, report.height - 1, report.width, report.height), true) }
        view<View>(R.id.windows_copy).visibility = if (begun && !WindowsTest.running) View.VISIBLE else View.GONE
    }
}
