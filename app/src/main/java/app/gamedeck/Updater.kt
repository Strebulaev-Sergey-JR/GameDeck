package app.gamedeck

import android.app.Activity
import android.content.Context
import android.content.Intent
import android.net.ConnectivityManager
import android.net.Uri
import android.os.Handler
import android.os.Looper
import android.provider.Settings
import android.view.View
import android.widget.Button
import java.io.File
import java.io.IOException
import java.net.HttpURLConnection
import java.net.URL
import java.util.concurrent.Executors
import org.tukaani.xz.XZInputStream

/**
 * Offers the newest CI build. Where data costs nothing the APK is downloaded as soon as it appears,
 * and otherwise when the player asks for it; the button opens it in Android's own installer: some
 * phones refuse an install started by the app itself. Android accepts it only when it is signed with
 * the same key. This channel follows unreviewed builds and must change before a public release.
 */
object Updater {
    private const val BASE = "https://github.com/Strebulaev-Sergey-JR/Deviant/releases/download/dev/"

    /** Characters, as many as a window shows without much scrolling. */
    private const val MOST_NOTES = 600

    private val worker = Executors.newSingleThreadExecutor()
    private val main = Handler(Looper.getMainLooper())

    // Main thread only.
    private var button: Button? = null
    private var newer: Update? = null
    private var fetching = false

    /**
     * A build newer than this one; [apk] is null until it has been downloaded. [size] is that of the
     * download, and [notes] is what the release says is new, or nothing if it does not say.
     */
    private class Update(val apk: File?, val version: String, val size: Long, val notes: String)

    /** Shows [view] once there is a newer build, until [unbind]. */
    fun bind(activity: Activity, view: Button) {
        button = view
        view.setOnClickListener { offer(activity) }
        show()
        val app = activity.applicationContext
        worker.execute {
            val metered = app.getSystemService(ConnectivityManager::class.java).isActiveNetworkMetered
            val found = runCatching { look(app, bring = !metered) }
            main.post {
                found.onSuccess {
                    newer = it
                    show()
                }
            }
        }
    }

    /** Looks for a newer build when asked to, and shows it or says what came of it. */
    fun check(activity: Activity) {
        val app = activity.applicationContext
        worker.execute {
            val found = runCatching { look(app, bring = true) }
            main.post {
                found.onSuccess {
                    newer = it
                    show()
                }
                if (activity.isDestroyed) return@post
                when {
                    found.isFailure -> activity.toast(R.string.error_network)
                    found.getOrNull() == null -> activity.toast(R.string.up_to_date)
                    else -> offer(activity)
                }
            }
        }
    }

    fun unbind(view: Button) {
        if (button === view) button = null
    }

    private fun show() {
        button?.visibility = if (newer == null) View.GONE else View.VISIBLE
    }

    private fun look(app: Context, bring: Boolean): Update? {
        val own = app.packageManager.getPackageInfo(app.packageName, 0)
        val installed = own.longVersionCode
        val latest = download("version.txt") { it.bufferedReader().readText().trim().toLong() }
        val apk = File(app.cacheDir, "update-$latest.apk")
        app.cacheDir.listFiles { file -> file.name.startsWith("update-") && file != apk }?.forEach { it.delete() }
        if (latest <= installed) {
            apk.delete()
            return null
        }
        // The same numbering as the installed one has, see app/build.gradle.kts.
        val version = "${own.versionName.orEmpty().substringBeforeLast('.')}.$latest"
        // Neither is worth losing the update over.
        val packed = runCatching { length("Deviant.apk.xz") }.getOrDefault(0L)
        val notes = runCatching { download("notes.txt") { it.bufferedReader().readText().trim().take(MOST_NOTES) } }.getOrDefault("")
        fun update(ready: File?) = Update(ready, version, packed.takeIf { it > 0 } ?: ready?.length() ?: 0L, notes)
        if (!apk.exists()) {
            if (!bring) return update(null)
            val part = File(app.cacheDir, "update-$latest.part")
            // Packed it is half as large. It carries a sum of its own, so one that was cut short is noticed.
            download("Deviant.apk.xz") { input -> part.outputStream().use { XZInputStream(input.buffered(1 shl 16)).copyTo(it, 1 shl 16) } }
            if (!part.renameTo(apk)) throw IOException("No room for the update")
        }
        return update(apk)
    }

    /** What the newer build is, before anything is done about it. */
    private fun offer(activity: Activity) {
        val update = newer ?: return
        val size = if (update.size > 0) activity.size(update.size) else "?"
        var words = activity.getString(R.string.update_facts, update.version, size)
        if (update.notes.isNotEmpty()) words += "\n\n${activity.getString(R.string.update_new)}\n${update.notes}"
        activity.ask(words, if (update.apk == null) R.string.download else R.string.install, activity.getString(R.string.update)) {
            install(activity)
        }
    }

    /** Downloads what the player asked for, and goes on to install it. */
    private fun fetch(activity: Activity) {
        if (fetching) return
        fetching = true
        activity.toast(R.string.update_downloading)
        val app = activity.applicationContext
        worker.execute {
            val found = runCatching { look(app, bring = true) }
            main.post {
                fetching = false
                found.onSuccess {
                    newer = it
                    show()
                }
                if (activity.isDestroyed) return@post
                if (found.isFailure) activity.toast(R.string.error_network) else install(activity)
            }
        }
    }

    private fun install(activity: Activity) {
        val update = newer ?: return
        val apk = update.apk ?: return fetch(activity)
        if (!activity.packageManager.canRequestPackageInstalls()) {
            // Android's own page of this comes with no word of why it was opened.
            activity.ask(activity.getString(R.string.install_permission), R.string.open_settings, activity.getString(R.string.update)) {
                val own = Uri.parse("package:${activity.packageName}")
                activity.startActivity(Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES, own))
            }
            return
        }
        val open = Intent(Intent.ACTION_VIEW)
            .setDataAndType(UpdateProvider.address(activity, apk), UpdateProvider.TYPE)
            .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        activity.startActivity(open)
    }

    /** How large a file of the release is, without fetching it. */
    private fun length(name: String): Long {
        val connection = URL(BASE + name).openConnection() as HttpURLConnection
        connection.connectTimeout = 15_000
        connection.readTimeout = 30_000
        connection.useCaches = false
        connection.requestMethod = "HEAD"
        // Or the answer could be of a packed copy, whose length is not the file's.
        connection.setRequestProperty("Accept-Encoding", "identity")
        try {
            if (connection.responseCode != 200) throw IOException("HTTP ${connection.responseCode}")
            return connection.contentLengthLong
        } finally {
            connection.disconnect()
        }
    }

    private fun <T> download(name: String, read: (java.io.InputStream) -> T): T {
        val connection = URL(BASE + name).openConnection() as HttpURLConnection
        connection.connectTimeout = 15_000
        connection.readTimeout = 30_000
        connection.useCaches = false
        var done = false
        try {
            if (connection.responseCode != 200) throw IOException("HTTP ${connection.responseCode}")
            return connection.inputStream.use(read).also { done = true }
        } finally {
            if (!done) connection.disconnect()
        }
    }
}
