package app.gamedeck.play

import android.content.Context
import android.os.PowerManager
import android.os.SystemClock
import android.view.MotionEvent
import app.gamedeck.Wine
import java.io.File
import java.io.IOException

/**
 * What a game's frames are waiting for. Deviant's own Direct3D writes down every few seconds where
 * the time went, see native/d3d/src/meter.h, and the kernel tells how busy each thread was. Together
 * they say whether the processor or the graphics chip is too slow for the game, or something of ours.
 */
object Pace {
    private const val LINES = 48
    private const val WITHOUT_FRAMES = 15L
    private const val THREADS = 5
    private const val MEASURED = 1
    /** Two lines a time, and more than one time: the last may be a menu, while it is the game that is slow. */
    private const val DEAREST = 2
    /** Draws of a pass that are told of, the dearest first. */
    private const val DRAWS = 3
    /** What the kernel tells of a Qualcomm chip, where an app may read it. */
    private const val CHIP = "/sys/class/kgsl/kgsl-3d0"
    /** The kernel counts the time of threads in hundredths of a second. */
    private const val TICKS = 100
    private val STEAM = setOf("steam.exe", "steamwebhelper.exe", "explorer.exe", "services.exe")

    private class Thread(val name: String, val ticks: Long, val core: String)

    private var seen = 0L
    private var lookedAt = 0L
    private var before = emptyMap<String, Long>()

    private fun folder(context: Context) = File(context.filesDir, "pace")
    private fun lines(context: Context) = File(folder(context), "lines")
    private fun passes(context: Context) = File(folder(context), "passes")
    private fun draws(context: Context) = File(folder(context), "draws")

    fun variables(context: Context): Map<String, String> =
        mapOf("GAMEDECK_PACE" to Wine.windowsPath(folder(context).apply { mkdirs() }))

    fun started(context: Context) = folder(context).listFiles().orEmpty().forEach { it.delete() }

    private var touches = 0
    private var touchDelay = 0L
    private var longestTouch = 0L

    /** How long Android took to hand over a touch. */
    @Synchronized
    fun touched(event: MotionEvent) {
        val delay = SystemClock.uptimeMillis() - event.eventTime
        touches++
        touchDelay += delay
        longestTouch = maxOf(longestTouch, delay)
    }

    @Synchronized
    private fun touches(): String {
        if (touches == 0) return ""
        val said = ", touch ${touchDelay / touches}/$longestTouch"
        touches = 0
        touchDelay = 0
        longestTouch = 0
        return said
    }

    /** The last [count] times the figures were looked at, a line each, and what was measured closely. */
    fun told(context: Context, count: Int): List<String> =
        read(lines(context)).lines().filter { it.isNotBlank() }.takeLast(count) +
            listOf(passes(context), draws(context)).flatMap { file -> read(file).lines().filter { it.isNotBlank() } }

    /** Called every few seconds while a game runs. */
    fun sample(context: Context, seconds: Long) {
        val state = folder(context).listFiles().orEmpty().filter { it.name.toIntOrNull() != null && it.lastModified() > seen }
            .map { it to read(it).trim().split(' ').chunked(2).filter { pair -> pair.size == 2 }.associate { (name, value) -> name to value } }
            .filter { (_, values) -> values["program"] !in STEAM }
            .maxByOrNull { (_, values) -> values["frames"]?.toLongOrNull() ?: 0L }
        // Another translator of graphics says nothing, and the threads are worth knowing all the same.
        val now = System.nanoTime() / 1_000_000
        if (state == null && now - lookedAt < WITHOUT_FRAMES * 1000) return
        val threads = threads(state?.second?.get("program"))
        val passed = now - lookedAt
        val busy = threads.mapNotNull { (id, thread) -> before[id]?.let { thread to (thread.ticks - it) * 1000 * 100 / TICKS / passed } }
            .filter { it.second > 0 }.sortedByDescending { it.second }.take(THREADS)
            .joinToString(" ") { (thread, share) -> "${thread.name} $share%@${thread.core}" }
        before = threads.mapValues { it.value.ticks }
        lookedAt = now
        val frames = state?.let { (file, values) ->
            seen = file.lastModified()
            values["sampled"]?.let { keep(passes(context), "  ${seconds}s passes (size draws(instr+tex) ms): ${measured(it)}", MEASURED) }
            values["dearest"]?.let { keep(draws(context), "  ${seconds}s, ${dearest(it)}${outline(values["outline"])}", DEAREST) }
            frames(values)
        }
        if (frames == null && busy.isEmpty()) return
        val line = "  ${seconds}s: ${frames ?: "no frames"} | $busy; cpu ${speed()}${chip(state?.second.orEmpty())}${heat(context)}${touches()}"
        keep(lines(context), line, LINES)
    }

    private fun keep(file: File, text: String, most: Int) =
        file.writeText((read(file).lines().filter { it.isNotBlank() } + text.lines()).takeLast(most).joinToString("\n"))

    private fun millis(micros: Long) = "%.1f".format(java.util.Locale.US, micros / 1000.0)

    /**
     * The passes as native/d3d/src/renderer.cpp tells them: size, colours, depth, draws with what each of a few does,
     * microseconds. A picture that was made larger says why in the place of the depth. Alike ones in a row are counted.
     */
    private fun measured(passes: String): String {
        val told = passes.split(',').map { pass ->
            val parts = pass.split(':')
            if (parts.size < 5) return@map "out ${millis(parts.last().toLongOrNull() ?: 0L)}"
            val (size, colours, depth, draws, time) = parts
            val does = draws.substringAfter('{', "").removeSuffix("}").let { if (it.isEmpty()) "" else "($it)" }
            val what = if (colours == "larger") "grow:$depth" else "${draws.substringBefore('{')}d$does"
            "$size $what ${millis(time.toLongOrNull() ?: 0L)}"
        }
        val counted = ArrayList<Pair<String, Int>>()
        for (one in told) {
            val last = counted.lastOrNull()
            if (last?.first == one) counted[counted.lastIndex] = one to last.second + 1 else counted += one to 1
        }
        return counted.joinToString("; ") { (one, times) -> if (times > 1) "$one x$times" else one }
    }

    /** The draws that took most in the two passes that did, as the renderer tells them. */
    private fun dearest(passes: String): String =
        "dearest (pixels instr+tex blend shaders): " +
            passes.split(';').joinToString("; ") { pass ->
                val draws = pass.split(',').map { it.split(':') }
                "${draws[0][0]} ${draws[0].getOrNull(1)}d: " + draws.drop(1).filter { it.size >= 9 }.take(DRAWS).joinToString { draw ->
                    "${(draw[2].toLongOrNull() ?: 0L) / 1000}k ${draw[3]}+${draw[4]} ${draw[5]} ${draw.last().substringAfter('/')}"
                }
            }

    /** What the dearest draw of all does, as native/d3d/src/cost.h and Renderer::foundNow tell it. */
    private fun outline(text: String?): String {
        val (shader, kinds, looks, numbers, textures) = text?.split('|')?.takeIf { it.size == 5 } ?: return ""
        val (all, nothing, one, unknown) = numbers.split('+').takeIf { it.size == 4 } ?: return ""
        fun list(items: String) = items.split('+').joinToString(" ").ifEmpty { "none" }
        return "\n    $shader: ${list(kinds)}; tex ${list(looks)}; numbers $all/$nothing/$one/$unknown; ${list(textures)}"
    }

    /** The longest frames, each with what was waited for in it. */
    private fun worst(values: Map<String, String>): String {
        val frames = values["worst"]?.split(',').orEmpty().map { it.split(':') }
        if (frames.isEmpty()) return ""
        return " worst " + frames.joinToString { frame ->
            val waits = frame.drop(1).joinToString(" ") { part ->
                val name = part.substringBefore('=')
                val value = part.substringAfter('=').toLongOrNull() ?: 0L
                if (name == "pipelines") "newpipe$value" else "$name${value / 1000}"
            }
            "${(frame[0].toLongOrNull() ?: 0L) / 1000}" + if (waits.isEmpty()) "" else "($waits)"
        }
    }

    /** The frame that took the chip longest: its milliseconds, draws, passes and the chip's speed. */
    private fun hardest(values: Map<String, String>): String {
        val (time, draws, passes, speed) = values["hardest"]?.split(':')?.takeIf { it.size == 4 } ?: return ""
        return " hard ${(time.toLongOrNull() ?: 0L) / 1000}/${draws}d/${passes}p/$speed%"
    }

    /** When the size of scenes last changed, and why, in the words of native/d3d/src/level.h. */
    private fun sized(values: Map<String, String>): String {
        val (step, why, seconds) = values["sized"]?.split(':')?.takeIf { it.size == 3 } ?: return ""
        return "($step% ${seconds}s ago: $why)"
    }

    private fun frames(values: Map<String, String>): String? {
        fun number(name: String) = values[name]?.toLongOrNull() ?: 0L
        val count = number("frames").takeIf { it > 0 } ?: return null
        val time = number("time")
        fun each(micros: Long) = "%.1f".format(java.util.Locale.US, maxOf(micros, 0L) / 1000.0 / count)
        // Only what there was.
        fun some(vararg parts: Pair<String, String>) = parts.filter { number(it.first) / count >= 100 }
            .joinToString(" ") { "${it.second}${each(number(it.first))}" }.let { if (it.isEmpty()) "" else "($it)" }
        val game = time - number("behind") - number("held") - number("asked") - number("paced")
        val ours = time - number("idle") - number("screen") - number("chip") - number("made")
        val aim = if (number("aim") > 1) " aim${number("rate") / number("aim")}" else ""
        val together = if (number("together") > 0) " textInScene" else ""
        val scene = number("scene").let { if (it in 1..99) " scene$it%$together$aim" else "" } + sized(values)
        val partly = number("partly").let { if (it == 0L) "" else " halfTex$it/${number("partlyFor")}ms" }
        return "${count * 1_000_000 / maxOf(time, 1)}fps max${number("longest") / 1000} slow${number("slow")}/$count" +
            " | game${each(game)}${some("behind" to "wait", "held" to "held", "asked" to "data", "paced" to "pace")}" +
            " our${each(ours)}${some("screen" to "scr", "chip" to "gpu", "made" to "pipe")} gpu${each(number("drawn"))} lag${each(number("answer"))}" +
            " | ${values["width"]}x${values["height"]}$scene/${number("rate")}Hz d${number("draws") / count} p${number("passes") / count}" +
            " sub${number("submissions") / count} newpipe${number("pipelines")}$partly${worst(values)}${hardest(values)}"
    }

    /** The threads of the game: of [program], or else of the program that holds most memory. */
    private fun threads(program: String?): Map<String, Thread> {
        val process = File("/proc").listFiles().orEmpty().filter { it.name.toIntOrNull() != null }.mapNotNull { process ->
            val name = read(File(process, "cmdline")).split('\u0000').firstOrNull { it.endsWith(".exe", ignoreCase = true) }
                ?.substringAfterLast('\\')?.substringAfterLast('/')?.replace(' ', '_') ?: return@mapNotNull null
            if (program?.equals(name, ignoreCase = true) == false || name.lowercase() in STEAM) return@mapNotNull null
            process to (read(File(process, "statm")).split(' ').getOrNull(1)?.toLongOrNull() ?: 0L)
        }.maxByOrNull { it.second }?.first ?: return emptyMap()
        return File(process, "task").listFiles().orEmpty().mapNotNull { task ->
            val stat = read(File(task, "stat"))
            // The name is in brackets and may hold anything; what follows is counted from its end.
            val rest = stat.substringAfterLast(") ").split(' ')
            if (rest.size < 37) return@mapNotNull null
            val name = stat.substringAfter('(').substringBeforeLast(')')
            "${process.name}/${task.name}" to Thread(name, (rest[11].toLongOrNull() ?: 0L) + (rest[12].toLongOrNull() ?: 0L), rest[36])
        }.toMap()
    }

    /** Whether the fast cores are allowed to run as fast as they can. */
    private fun speed(): String {
        val cores = File("/sys/devices/system/cpu").listFiles().orEmpty().filter { it.name.matches(Regex("cpu\\d+")) }
        val fastest = cores.mapNotNull { core ->
            fun of(name: String) = read(File(core, "cpufreq/$name")).trim().toLongOrNull()
            of("scaling_cur_freq")?.let { now -> of("cpuinfo_max_freq")?.let { most -> now to most } }
        }.groupBy { it.second }.maxByOrNull { it.key }?.value?.maxByOrNull { it.first } ?: return "?"
        return "${fastest.first / 1000}/${fastest.second / 1000}"
    }

    /** How fast the graphics chip runs just now. Where the phone does not let an app know it is measured, see native/d3d/src/clock.h. */
    private fun chip(values: Map<String, String>): String {
        val now = read(File(CHIP, "gpuclk")).trim().toLongOrNull() ?: run {
            val speed = values["speed"]?.toLongOrNull() ?: 0L
            return if (speed == 0L) "" else " gpu$speed%"
        }
        val most = read(File(CHIP, "max_gpuclk")).trim().toLongOrNull()?.let { " of ${it / 1_000_000}" }.orEmpty()
        val busy = read(File(CHIP, "gpu_busy_percentage")).filter { it.isDigit() }.let { if (it.isEmpty()) "" else ", busy $it%" }
        return " gpu ${now / 1_000_000}$most MHz$busy"
    }

    private fun heat(context: Context) = " heat${context.getSystemService(PowerManager::class.java).currentThermalStatus}"

    private fun read(file: File) = try {
        file.readText()
    } catch (e: IOException) {
        ""
    }
}
