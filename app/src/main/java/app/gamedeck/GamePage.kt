package app.gamedeck

import android.app.Activity
import android.app.AlertDialog
import android.content.Context
import android.os.StatFs
import android.view.View
import android.widget.Button
import android.widget.ImageView
import android.widget.ProgressBar
import android.widget.TextView
import app.gamedeck.play.Achievements
import app.gamedeck.play.Saves
import app.gamedeck.play.chooseSaves
import app.gamedeck.play.moment
import app.gamedeck.play.showAchievements
import java.util.concurrent.Executor
import kotlin.concurrent.thread

/** One game: its picture, what it is doing on this phone, and everything that can be done with it. */
class GamePage(
    private val activity: Activity,
    private val images: Images,
    private val worker: Executor,
    private val session: Session,
    private val play: (Game) -> Unit,
    private val options: (Game) -> Unit,
    private val browse: (String) -> Unit,
) {
    private var game: Game? = null
    private val rows = Rows(view(R.id.game_rows))

    /** The game whose update is being looked for, or 0. */
    private var checking = 0

    /** The game being deleted, and the one whose saves are being moved, or 0. */
    private var deleting = 0
    private var moving = 0

    /** What the phone knows of the game's saves and achievements, once it has been looked up. */
    private var saves: Saves.State? = null
    private var awards: String? = null
    private val user = session.steamId.toLongOrNull() ?: 0L

    init {
        view<View>(R.id.game_action).setOnClickListener { game?.let(::act) }
        view<View>(R.id.game_clash).setOnClickListener { game?.let(::settle) }
        val installed = { game?.let { onPhone(it) } == true }
        rows.group()
        rows.action(R.drawable.ic_tune, R.string.launch_settings, shown = installed) { game?.let(options) }
        rows.toggle(R.drawable.ic_star, R.string.favorite, R.string.favorite_note, on = { game?.let { it.appId in Favorites.all(activity) } == true }) { on ->
            game?.let { Favorites.set(activity, it.appId, on) }
        }
        rows.action(
            R.drawable.ic_refresh,
            R.string.option_update,
            detail = { if (checking == game?.appId) activity.getString(R.string.update_checking) else null },
            opens = false,
            shown = installed,
        ) { game?.let(::lookForUpdate) }
        rows.action(R.drawable.ic_badge, R.string.achievements, value = { awards }) {
            game?.let { activity.showAchievements(it.appId, it.name, ::look) }
        }
        rows.action(
            R.drawable.ic_refresh,
            R.string.saves_previous,
            detail = { saves?.previous?.let { activity.getString(R.string.saves_previous_note, activity.moment(it)) } },
            opens = false,
            shown = { saves?.previous != null },
        ) { game?.let(::askToBringBack) }
        rows.action(R.drawable.ic_store, R.string.store_page) { game?.let { browse("$STORE/app/${it.appId}") } }
        rows.action(R.drawable.ic_people, R.string.community_hub) { game?.let { browse("$COMMUNITY/app/${it.appId}") } }
        rows.action(R.drawable.ic_delete, R.string.delete_game, danger = true, shown = ::canDelete) { game?.let(::askToDelete) }
    }

    private fun <T : View> view(id: Int): T = activity.findViewById(id)

    private fun mine(game: Game) = Downloads.current?.takeIf { it.appId == game.appId }

    private fun onPhone(game: Game) = mine(game)?.running != true && Games.installed(activity, game.appId)

    private fun canDelete(): Boolean {
        val game = game ?: return false
        // Nor may the files go of a game that only waits behind the app.
        return activity.playingGame() != game.appId && mine(game)?.running != true && (Games.installed(activity, game.appId) || Games.partial(activity, game.appId))
    }

    /** Another download goes on, or waits for Wi-Fi, so this one would have to wait for it. */
    private fun otherBusy(game: Game) = Downloads.current?.takeIf { it.appId != game.appId && it.busy }

    private fun queued(game: Game) = otherBusy(game) != null && DownloadQueue.has(activity, game.appId)

    fun show(next: Game) {
        if (game?.appId != next.appId) {
            saves = null
            awards = null
        }
        game = next
        view<TextView>(R.id.game_name).text = next.name
        view<TextView>(R.id.game_time).text = activity.playTime(next.minutes)
        view<TextView>(R.id.game_last).text =
            if (next.lastPlayed > 0) activity.day(next.lastPlayed) else activity.getString(R.string.never)
        images.header(view(R.id.game_art), next)
        view<View>(R.id.game_scroll).scrollTo(0, 0)
        if (!Games.installed(activity, next.appId)) Outlook.ask(activity, session, next.appId, ::refresh)
        refresh()
        look()
        view<View>(R.id.game_action).requestFocus()
    }

    /** Reads anew what the phone knows of the saves and achievements: after a game, and after a change. */
    fun look() {
        val appId = game?.appId ?: return
        val app = activity.applicationContext
        thread(name = "game-look") {
            val found = runCatching { Saves.look(app, user, appId) }.getOrNull()
            val got = runCatching { Achievements.count(app, user, appId) }.getOrNull()
            activity.runOnUiThread {
                if (activity.isDestroyed || game?.appId != appId) return@runOnUiThread
                saves = found
                awards = got
                refresh()
            }
        }
    }

    private fun settle(game: Game) {
        val clash = saves?.clash ?: return
        activity.chooseSaves(game.name, clash) { mine -> move(game) { Saves.choose(it, user, game.appId, mine) } }
    }

    private fun askToBringBack(game: Game) {
        val time = saves?.previous ?: return
        activity.ask(activity.getString(R.string.saves_previous_question, activity.moment(time)), R.string.saves_previous_do, game.name) {
            move(game) { Saves.bringBack(it, user, game.appId) }
        }
    }

    /** Changes which saves are the game's. The game cannot be started while that goes on. */
    private fun move(game: Game, work: (Context) -> Unit) {
        if (moving != 0) return
        moving = game.appId
        refresh()
        val app = activity.applicationContext
        thread(name = "game-saves") {
            val done = runCatching { work(app) }
            activity.runOnUiThread {
                moving = 0
                if (activity.isDestroyed) return@runOnUiThread
                done.onFailure { activity.toast(R.string.saves_not_moved) }
                refresh()
                look()
            }
        }
    }

    private fun act(game: Game) {
        when {
            onPhone(game) -> play(game)
            mine(game)?.running == true -> DownloadService.pause(activity)
            queued(game) -> {
                DownloadQueue.remove(activity, game.appId)
                Downloads.listener?.invoke()
            }
            else -> {
                val mine = mine(game)
                val size = Outlook.of(game.appId)?.download ?: 0
                // Of a download that goes on only the rest is still to come.
                val rest = if (mine != null && mine.total > 0) size * (mine.total - mine.done) / mine.total else size
                activity.download(game.appId, game.name, rest)
            }
        }
    }

    fun refresh() {
        val game = game ?: return
        val mine = mine(game)
        val other = otherBusy(game)
        val queued = queued(game)
        val installed = onPhone(game)
        val partial = !installed && Games.partial(activity, game.appId)
        val outlook = Outlook.of(game.appId)
        view<View>(R.id.game_action).apply {
            val (icon, words) = when {
                installed -> R.drawable.ic_play to R.string.play
                mine?.running == true -> R.drawable.ic_pause to R.string.pause
                queued -> R.drawable.ic_delete to R.string.queue_remove
                other != null -> R.drawable.ic_timer to R.string.queue_add
                partial || mine?.waiting == true -> R.drawable.ic_download to R.string.resume
                else -> R.drawable.ic_download to R.string.download
            }
            val label = activity.getString(words).let {
                // How much it is, where it is still a question whether to get it.
                if (words == R.string.download && outlook != null) "$it · ${activity.size(outlook.download)}" else it
            }
            view<ImageView>(R.id.game_action_icon).setImageResource(icon)
            view<TextView>(R.id.game_action_words).text = label
            contentDescription = label
            isEnabled = moving == 0 && deleting != game.appId
        }
        view<TextView>(R.id.game_cloud).apply {
            val sent = saves?.sent ?: 0L
            text = when {
                saves?.waiting == true -> activity.getString(R.string.cloud_waiting)
                sent > 0 -> activity.getString(R.string.cloud_sent, activity.moment(sent))
                else -> null
            }
            visibility = if (text.isNullOrEmpty() || saves?.clash != null) View.GONE else View.VISIBLE
        }
        view<Button>(R.id.game_clash).apply {
            val clash = saves?.clash
            visibility = if (clash != null && installed) View.VISIBLE else View.GONE
            setText(
                when {
                    moving == game.appId -> R.string.saves_applying
                    clash != null && clash.chosen != 0L -> R.string.saves_pending
                    else -> R.string.saves_differ
                },
            )
            isEnabled = moving == 0
        }
        view<ProgressBar>(R.id.game_progress).apply {
            visibility = if (mine != null && mine.total > 0) View.VISIBLE else View.GONE
            progress = mine?.permille ?: 0
        }
        val status = when {
            queued -> activity.getString(R.string.queued)
            mine?.error == R.string.error_space -> activity.getString(R.string.error_space, activity.size(mine.missingSpace))
            mine?.error != null -> activity.getString(mine.error)
            mine != null && mine.total > 0 -> {
                val text = "${activity.progressWords(mine)} · ${activity.percent(mine)}"
                when {
                    mine.running -> text
                    mine.waiting -> "${activity.getString(R.string.download_waiting)} · $text"
                    else -> "${activity.getString(R.string.download_paused)} · $text"
                }
            }
            mine?.running == true -> activity.getString(R.string.download_preparing)
            mine?.waiting == true -> activity.getString(R.string.download_waiting)
            other != null && !installed -> activity.getString(R.string.download_busy, other.name)
            installed -> null
            partial -> activity.getString(R.string.download_paused)
            Outlook.asking(game.appId) -> activity.getString(R.string.size_checking)
            outlook != null -> {
                val free = StatFs(activity.filesDir.path).availableBytes
                val room = activity.getString(R.string.size_note, activity.size(outlook.size), activity.size(free))
                if (outlook.size + Installer.SPARE > free) "$room\n${activity.getString(R.string.warn_room)}" else room
            }
            else -> null
        }
        view<TextView>(R.id.game_status).apply {
            text = status
            visibility = if (status == null) View.GONE else View.VISIBLE
        }
        val warnings = if (installed || outlook == null) emptyList() else warnings(game, outlook)
        view<TextView>(R.id.game_warning).apply {
            text = warnings.joinToString("\n\n")
            visibility = if (warnings.isEmpty()) View.GONE else View.VISIBLE
        }
        rows.refresh()
    }

    /** What may keep the game from running here, said before gigabytes are fetched. */
    private fun warnings(game: Game, outlook: Outlook): List<String> {
        val memory = Memory.gigabytes(activity)
        return listOfNotNull(
            outlook.antiCheat?.let { activity.getString(R.string.anti_cheat_warning, game.name, it) },
            if (outlook.memory >= memory) activity.getString(R.string.warn_memory, outlook.memory, memory) else null,
            if (outlook.direct3D12) activity.getString(R.string.warn_direct3d12) else null,
        )
    }

    /** Asks Steam whether there is something newer, and says what it answers before anything is fetched. */
    private fun lookForUpdate(game: Game) {
        if (checking != 0 || mine(game)?.busy == true || queued(game)) return
        checking = game.appId
        rows.refresh()
        val app = activity.applicationContext
        worker.execute {
            val found = runCatching { Outlook.update(app, session, game.appId) }
            activity.runOnUiThread {
                checking = 0
                if (activity.isDestroyed) return@runOnUiThread
                refresh()
                found.onFailure { activity.toast(R.string.error_network) }.onSuccess { bytes -> answer(game, bytes) }
            }
        }
    }

    private fun answer(game: Game, bytes: Long?) {
        val fetch = { activity.download(game.appId, game.name, bytes?.coerceAtLeast(0) ?: 0) }
        when (bytes) {
            // Looking through the files again also repairs what has been damaged.
            null -> AlertDialog.Builder(activity)
                .setTitle(game.name)
                .setMessage(R.string.update_none)
                .setPositiveButton(R.string.close, null)
                .setNeutralButton(R.string.update_repair) { _, _ -> fetch() }
                .showFullscreen()
            // Nothing to compare with: only fetching tells.
            Outlook.UNKNOWN -> fetch()
            else -> activity.ask(activity.getString(R.string.update_size, activity.size(bytes)), R.string.download, game.name) { fetch() }
        }
    }

    private fun askToDelete(game: Game) {
        val app = activity.applicationContext
        worker.execute {
            val removal = Games.weigh(app, game.appId)
            activity.runOnUiThread {
                if (activity.isDestroyed) return@runOnUiThread
                var words = activity.getString(R.string.delete_game_question, game.name) + "\n\n" +
                    activity.getString(R.string.delete_frees, activity.size(removal.freed))
                if (removal.own > 0) words += "\n\n" + activity.getString(R.string.delete_keeps, activity.size(removal.own))
                val dialog = AlertDialog.Builder(activity)
                    .setMessage(words)
                    .setPositiveButton(R.string.delete) { _, _ -> delete(game, keep = true) }
                    .setNegativeButton(android.R.string.cancel, null)
                if (removal.own > 0) dialog.setNeutralButton(R.string.delete_all) { _, _ -> delete(game, keep = false) }
                dialog.showFullscreen()
            }
        }
    }

    private fun delete(game: Game, keep: Boolean) {
        deleting = game.appId
        view<View>(R.id.game_action).isEnabled = false
        DownloadQueue.remove(activity, game.appId)
        // One that waits for Wi-Fi must not come back by itself.
        if (mine(game)?.busy == true) DownloadService.pause(activity)
        val app = activity.applicationContext
        worker.execute {
            Games.delete(app, game.appId, keep)
            activity.runOnUiThread {
                deleting = 0
                view<View>(R.id.game_action).isEnabled = moving == 0
                if (this.game?.appId == game.appId) look()
                // It can be downloaded again, so how large it is matters again.
                if (this.game?.appId == game.appId) Outlook.ask(activity, session, game.appId, ::refresh)
                if (Downloads.current?.appId == game.appId) Downloads.publish(null) else Downloads.listener?.invoke()
            }
        }
    }

    companion object {
        const val STORE = "https://store.steampowered.com"
        const val COMMUNITY = "https://steamcommunity.com"
    }
}
