package app.gamedeck

import android.content.Context
import android.os.Handler
import android.os.Looper
import app.gamedeck.play.AntiCheat
import kotlinx.coroutines.runBlocking
import org.json.JSONObject
import java.io.IOException
import java.net.HttpURLConnection
import java.net.URL
import java.nio.ByteBuffer
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.Executors

/**
 * What can be told of a game before it is downloaded: how large it is, and what may keep it from
 * running. [memory] is what its makers ask of a PC, in gigabytes, or 0.
 */
class Outlook(val size: Long, val download: Long, val antiCheat: String?, val direct3D12: Boolean, val memory: Int) {
    companion object {
        /** Added to the app's own sign-on number, so that asking does not end a download that goes on. */
        private const val APART = 0x2b2b2b2b
        private val MEMORY = Regex("""Memory:\s*(?:</strong>)?\s*(\d+)\s*GB""", RegexOption.IGNORE_CASE)
        private val TWELVE = Regex("""DirectX:\s*(?:</strong>)?\s*(?:Version\s*)?12""", RegexOption.IGNORE_CASE)

        private val known = ConcurrentHashMap<Int, Outlook>()

        /** Those that are being asked about, and who waits to hear. Main thread only. */
        private val asked = HashMap<Int, MutableList<() -> Unit>>()
        private val worker = Executors.newSingleThreadExecutor()
        private val main = Handler(Looper.getMainLooper())

        fun of(appId: Int): Outlook? = known[appId]

        fun asking(appId: Int) = appId in asked

        /** Forgets all of it: another account may own other parts of the same game. */
        fun clear() = known.clear()

        /** Finds it out, if it is not known yet, and calls [done] on the main thread, also when Steam did not say. */
        fun ask(context: Context, session: Session, appId: Int, done: () -> Unit) {
            if (known.containsKey(appId)) return
            asked[appId]?.let {
                it += done
                return
            }
            asked[appId] = mutableListOf(done)
            val app = context.applicationContext
            worker.execute {
                val found = runCatching { look(app, session, appId) }.getOrNull()
                main.post {
                    found?.let { known[appId] = it }
                    asked.remove(appId)?.forEach { it() }
                }
            }
        }

        private fun look(context: Context, session: Session, appId: Int): Outlook {
            val (files, valve) = contents(context, session, appId)
            // The store's page is in the player's language or not at all, so it is asked in one that can be read here.
            val asks = runCatching { requirements(appId) }.getOrDefault("")
            return Outlook(
                files.sumOf { it.size },
                files.sumOf { file -> file.pieces.sumOf { it.packed.toLong() } },
                if (valve) "Valve Anti-Cheat" else files.firstNotNullOfOrNull { it.path.split('/').firstNotNullOfOrNull { part -> AntiCheat.named(part) } },
                TWELVE.containsMatchIn(asks) || files.any { it.path.endsWith("d3d12core.dll", ignoreCase = true) },
                MEMORY.find(asks)?.groupValues?.get(1)?.toIntOrNull() ?: 0,
            )
        }

        /** The files Steam has of the game now, and whether Valve's anti-cheat guards it. Not for the main thread. */
        private fun contents(context: Context, session: Session, appId: Int): Pair<List<ContentFile>, Boolean> =
            SteamLink(session, SteamLink.loginId(context) xor APART).use { link ->
                runBlocking {
                    GameContent(link, this).use { content -> content.files(appId) to content.valveAntiCheat(appId) }
                }
            }

        /** The least that the game's makers ask of a PC, as the store writes it. */
        private fun requirements(appId: Int): String {
            val connection = URL("https://store.steampowered.com/api/appdetails?appids=$appId&filters=basic&l=english")
                .openConnection() as HttpURLConnection
            var done = false
            try {
                connection.connectTimeout = 10_000
                connection.readTimeout = 15_000
                if (connection.responseCode != 200) throw IOException("HTTP ${connection.responseCode}")
                val text = connection.inputStream.bufferedReader().use { it.readText() }
                done = true
                return JSONObject(text).optJSONObject(appId.toString())?.optJSONObject("data")
                    ?.optJSONObject("pc_requirements")?.optString("minimum").orEmpty()
            } finally {
                if (!done) connection.disconnect()
            }
        }

        /** What [update] gives for a game of which there is no list to compare with. */
        const val UNKNOWN = -1L

        /**
         * How many bytes an update of a downloaded game would fetch, or null when it is up to date.
         * Not for the main thread; it fails when Steam cannot be asked.
         */
        fun update(context: Context, session: Session, appId: Int): Long? {
            val have = Listing.read(Games.list(context, appId)) ?: return UNKNOWN
            val files = contents(context, session, appId).first
            val old = have.files.associateBy { it.path.lowercase() }
            var changed = files.size != old.size
            var bytes = 0L
            for (file in files) {
                val before = old[file.path.lowercase()]
                if (before != null && before.size == file.size && before.pieces.size == file.pieces.size &&
                    before.pieces.indices.all { before.pieces[it].same(file.pieces[it]) }
                ) continue
                changed = true
                val there = before?.pieces.orEmpty().mapTo(HashSet()) { ByteBuffer.wrap(it.id) }
                bytes += file.pieces.filter { ByteBuffer.wrap(it.id) !in there }.sumOf { it.packed.toLong() }
            }
            return if (changed) bytes else null
        }
    }
}
