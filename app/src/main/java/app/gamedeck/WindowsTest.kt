package app.gamedeck

import android.content.Context
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import app.gamedeck.play.GameActivity
import app.gamedeck.play.Parts
import java.util.concurrent.Executors

/** A first check that Windows programs run on this phone, with a report that can be sent on. */
object WindowsTest {
    private val worker = Executors.newSingleThreadExecutor()
    private val main = Handler(Looper.getMainLooper())

    /** Read and observed on the main thread. */
    var report = ""
        private set
    var running = false
        private set

    /** Whether the last run found everything in order, or null while none has ended. */
    var passed: Boolean? = null
        private set

    /** What the run is busy with, in the player's words, where there are any. */
    var step = ""
        private set
    var listener: (() -> Unit)? = null

    /** Whether the player has the page with the report before him. */
    @Volatile var watched = false

    fun start(context: Context) {
        if (running) return
        running = true
        passed = null
        step = ""
        report = "${Phone.chip}, Android API ${android.os.Build.VERSION.SDK_INT}"
        listener?.invoke()
        val app = Language.wrap(context.applicationContext)
        worker.execute {
            val wine = Wine(app)
            // One that waits in the background shares Windows with this, and must not end with it.
            val playing = GameActivity.running(app)
            var last = ""
            val lines = mutableListOf(report)

            // A step that repeats, such as download progress, replaces its own line.
            fun show(line: String) {
                val kind = line.substringBefore(':')
                if (kind == last) lines[lines.lastIndex] = line else lines += line
                last = kind
                val text = lines.joinToString("\n")
                main.post {
                    report = text
                    listener?.invoke()
                }
            }

            fun say(words: String) {
                main.post {
                    step = words
                    listener?.invoke()
                }
            }

            // A line in the player's language is shown to him as well.
            fun tell(line: String) {
                show(line)
                say(line)
            }

            var good = false
            try {
                // By what the last game has left in Wine's log, which begins anew here.
                if (!playing) Parts.judge(app, wine.log)
                Ready.alone(app, ::tell) {
                    WindowsRuntime.install(app, ::tell)
                    tell(app.getString(R.string.preparing_windows))
                    timed(::show, "Windows is set up") { wine.prepare() }
                }
                say("")
                timed(::show, "A 64-bit program ran") { show(wine.run(120, "cmd.exe", "/c", "ver")) }
                // This one is made for a PC processor, so it only runs if translation works.
                timed(::show, "A 32-bit PC program ran") {
                    show(wine.run(120, "C:\\windows\\syswow64\\cmd.exe", "/c", "ver"))
                }
                if (!playing) {
                    Drivers.time(app, ::show)
                    CSharp.check(app, { watched }, ::tell)
                }
                show("Everything works")
                good = true
            } catch (e: Exception) {
                show("Failed: ${e.message}")
                if (wine.log.isFile) show(wine.log.readText().takeLast(4000))
            } finally {
                try {
                    end(app, wine)
                } finally {
                    main.post {
                        passed = good
                        step = ""
                        running = false
                        listener?.invoke()
                    }
                }
            }
        }
    }

    /** Ends what is left of Windows, but not under a game: one may have been started meanwhile. */
    private fun end(context: Context, wine: Wine) {
        if (!GameActivity.running(context)) Ready.alone(context, {}) { if (!GameActivity.running(context)) wine.stop() }
    }

    private fun timed(show: (String) -> Unit, done: String, work: () -> Unit) {
        val start = SystemClock.elapsedRealtime()
        work()
        show("$done in ${(SystemClock.elapsedRealtime() - start) / 100 / 10.0} s")
    }
}
