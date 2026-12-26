package app.gamedeck

import android.content.Context
import android.os.StatFs
import android.provider.Settings
import android.system.ErrnoException
import android.system.Os
import android.system.OsConstants
import app.gamedeck.light.SaveSync
import app.gamedeck.play.Parts
import app.gamedeck.play.SteamAccount
import app.gamedeck.play.SteamChoice
import java.io.File
import java.io.FileDescriptor
import java.io.IOException
import java.io.RandomAccessFile
import java.nio.ByteBuffer
import java.util.BitSet
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.atomic.AtomicLong
import kotlin.random.Random

class NoSpaceException(val missing: Long) : IOException("Not enough space")

/** Where games live: internal storage, the fastest the phone has for a game to read from. */
object Games {
    fun folder(context: Context, appId: Int) = File(context.filesDir, "games/$appId")

    /** The list of its files as they were last downloaded. */
    fun list(context: Context, appId: Int) = File(context.filesDir, "games/$appId.files")

    private fun marker(context: Context, appId: Int) = File(context.filesDir, "games/$appId.done")

    fun installed(context: Context, appId: Int) = marker(context, appId).exists()

    /** The games that can be played right now, and those whose download was started and not finished. */
    data class OnPhone(val complete: Set<Int>, val partial: Set<Int>)

    /** All of them, in one look at the disk. */
    fun onPhone(context: Context): OnPhone {
        val names = File(context.filesDir, "games").list().orEmpty()
        val complete = names.filter { it.endsWith(".done") }.mapNotNull { it.removeSuffix(".done").toIntOrNull() }.toSet()
        return OnPhone(complete, names.mapNotNull { it.toIntOrNull() }.toSet() - complete)
    }

    /** True when a download was started and not finished. */
    fun partial(context: Context, appId: Int) = !installed(context, appId) && folder(context, appId).exists()

    fun complete(context: Context, appId: Int) = marker(context, appId).writeText("")

    /** Installers that came with a game from versions of the app that still downloaded them. */
    fun dropInstallers(context: Context, appId: Int) {
        folder(context, appId).listFiles().orEmpty()
            .filter { "${it.name}/".equals(GameContent.INSTALLERS, ignoreCase = true) }.forEach { it.deleteRecursively() }
    }

    /** When its files were last complete, or 0 if they are not. */
    fun completed(context: Context, appId: Int) = marker(context, appId).lastModified()

    /** Forgets that a game is complete, so the next download compares its files with Steam's current ones. */
    fun recheck(context: Context, appId: Int) {
        marker(context, appId).delete()
    }

    /** Where what a deleted game had saved in its own folder waits for the game to come back. */
    private fun kept(context: Context, appId: Int) = File(context.filesDir, "kept/$appId")

    /** What deleting a game frees, and how much it has saved or changed in its folder, which can be kept. */
    class Removal(val freed: Long, val own: Long)

    /** Not for the main thread. */
    fun weigh(context: Context, appId: Int): Removal {
        val all = listOf(folder(context, appId), File(context.filesDir, "shaders/$appId"))
            .sumOf { top -> top.walkTopDown().filter { it.isFile }.sumOf { it.length() } }
        val own = own(context, appId).sumOf { it.file.length() }
        return Removal(all - own, own)
    }

    /** A file the game has made, or changed since it was downloaded: then [was] tells what it was. */
    private class Own(val path: String, val file: File, val was: String)

    private fun own(context: Context, appId: Int): List<Own> {
        val folder = folder(context, appId)
        val list = list(context, appId)
        val done = Listing.read(list)?.files
        val next = Listing.read(File(list.path + ".next"))?.files
        // Without a list there is no telling the game's saves from what was downloaded.
        if (done == null && next == null) return emptyList()
        val listed = (done.orEmpty() + next.orEmpty()).mapTo(HashSet()) { it.path.lowercase() }
        val finished = done.orEmpty().associateBy { it.path.lowercase() }
        return folder.walkTopDown().filter { it.isFile }.mapNotNull { file ->
            val path = file.relativeTo(folder).invariantSeparatorsPath
            val name = path.lowercase()
            // Programs and their libraries are never a save.
            if (NOT_SAVES.any(name::endsWith) || name.startsWith(GameContent.INSTALLERS)) return@mapNotNull null
            if (name !in listed) return@mapNotNull Own(path, file, "")
            // While an update is half done, a changed file may be the update's doing.
            val was = finished[name]?.takeIf { next == null && (it.size != file.length() || it.changed != file.lastModified()) }
            was?.let { Own(path, file, digest(it.pieces)) }
        }.toList()
    }

    /** One name for what a file is made of. */
    private fun digest(pieces: List<Piece>): String {
        val all = ByteArray(pieces.size * Listing.ID)
        pieces.forEachIndexed { i, piece -> piece.id.copyInto(all, i * Listing.ID) }
        return SaveSync.sha(all)
    }

    private fun notes(context: Context, appId: Int) = kept(context, appId).let { File(it, "files") to File(it, "from") }

    private fun from(notes: File): Map<String, String> =
        if (!notes.isFile) emptyMap() else notes.readLines().associate { it.substringAfter('\t') to it.substringBefore('\t') }

    private fun putBy(context: Context, appId: Int) {
        val own = own(context, appId)
        if (own.isEmpty()) return
        val (files, notes) = notes(context, appId)
        val from = HashMap(from(notes))
        for (one in own) {
            val target = File(files, one.path)
            target.parentFile?.mkdirs()
            if (!one.file.renameTo(target)) one.file.copyTo(target, overwrite = true)
            from[one.path] = one.was
        }
        notes.writeText(from.entries.joinToString("") { "${it.value}\t${it.key}\n" })
    }

    /**
     * Puts back what was kept when the game was deleted, once its download is complete. A file that
     * Steam has changed in the meantime stays as Steam has it now.
     */
    fun restore(context: Context, appId: Int) {
        val (files, notes) = notes(context, appId)
        if (!files.isDirectory) return
        val folder = folder(context, appId)
        val listed = Listing.read(list(context, appId))?.files.orEmpty().associateBy { it.path.lowercase() }
        val from = from(notes)
        for (file in files.walkTopDown().filter { it.isFile }) {
            val path = file.relativeTo(files).invariantSeparatorsPath
            val now = listed[path.lowercase()]
            val target = File(folder, now?.path ?: path)
            val was = from[path].orEmpty()
            val right = if (was.isEmpty()) now == null && !target.exists() else now != null && digest(now.pieces) == was
            if (!right) continue
            target.parentFile?.mkdirs()
            if (!file.renameTo(target)) file.copyTo(target, overwrite = true)
        }
        kept(context, appId).deleteRecursively()
    }

    /** With [keep], what the game saved in its own folder stays on the phone and comes back with the next download. */
    fun delete(context: Context, appId: Int, keep: Boolean = true) {
        if (keep) putBy(context, appId) else kept(context, appId).deleteRecursively()
        // Saves that Steam brought to its cloud from the game's folder must not count as removed by the game.
        SteamAccount.root(context).listFiles().orEmpty().forEach { SaveSync.forget(File(it, "$appId/saves"), "%gameinstall%") }
        marker(context, appId).delete()
        // The list of its files, what is known of them, and how they are started.
        File(context.filesDir, "games").listFiles().orEmpty().filter { it.isFile && it.name.startsWith("$appId.") }.forEach { it.delete() }
        Parts.forget(context, appId)
        SteamChoice.forget(context, appId)
        Wine.forget(context, appId)
        CSharp.forget(context, appId)
        folder(context, appId).deleteRecursively()
    }

    private val NOT_SAVES = listOf(".exe", ".dll", Installer.FRESH)
}

/**
 * Writes the files of a game. It can be stopped at any point: what is there is written down piece by
 * piece, and the next run goes on from that. An update compares the new list of files with the
 * one of what is there, fetches only pieces that are new and removes files that are gone. The game
 * itself is read only where nothing is written down, or where a file has changed since.
 */
class Installer(
    private val context: Context,
    private val content: GameContent,
    private val appId: Int,
    private val progress: (done: Long, total: Long) -> Unit,
) {
    private val folder = Games.folder(context, appId)
    private val list = Games.list(context, appId)
    private val nextList = File(list.path + ".next")
    private val journalFile = File(list.path + ".journal")
    private val boot = Settings.Global.getInt(context.contentResolver, Settings.Global.BOOT_COUNT, 0)

    private val done = AtomicLong()

    /** How much of [done] has come over the net in this run, unpacked: what the time left is told by. */
    val arrived = AtomicLong()
    private var total = 0L
    private var free = 0L

    /** How much the last [install] took from the net. */
    var fetched = 0L
        private set

    /** What an earlier run that did not finish knew of a file. [here] is null if it has to be read to know. */
    private class Begun(val pieces: List<Piece>, val here: BitSet?)

    /** A file on its way to what [file] says. Its pieces are numbers [first] and following of the whole list. */
    private inner class Work(val number: Int, val first: Int, val file: ContentFile) {
        val target = File(folder, file.path)

        /** Where a file is put together whose old pieces have moved. It then takes the old one's place. */
        val fresh = File(target.path + FRESH)
        var place = target

        /** The pieces that are there. */
        val here = BitSet(file.pieces.size)

        /** Those that may be, which only reading tells. */
        var perhaps = BitSet()

        /** Those that lie somewhere in the old file, and where. */
        var old: Map<Int, Long> = emptyMap()

        private val left = AtomicInteger()
        private lateinit var opened: RandomAccessFile
        val descriptor: FileDescriptor get() = opened.fd

        val finished get() = here.cardinality() == file.pieces.size && place == target && target.isFile && target.length() == file.size

        /** Takes over what is known of the [pieces] that lay at the same places. */
        fun take(pieces: List<Piece>, known: BitSet?) {
            val at = HashMap<Long, Int>(pieces.size * 2)
            pieces.forEachIndexed { i, piece -> at[piece.offset] = i }
            file.pieces.forEachIndexed { i, piece ->
                val before = at[piece.offset]
                when {
                    before == null || !pieces[before].same(piece) -> Unit
                    known == null -> perhaps.set(i)
                    known[before] -> here.set(i)
                }
            }
        }

        /** Finds the pieces that are not at their place, but elsewhere in the old file. */
        fun find(pieces: List<Piece>) {
            val at = HashMap<ByteBuffer, Piece>(pieces.size * 2)
            for (piece in pieces) at[ByteBuffer.wrap(piece.id)] = piece
            old = file.pieces.withIndex().filter { !here[it.index] }.mapNotNull { (i, piece) ->
                at[ByteBuffer.wrap(piece.id)]?.takeIf { it.size == piece.size }?.let { i to it.offset }
            }.toMap()
        }

        fun open() {
            place.parentFile?.mkdirs()
            opened = RandomAccessFile(place, "rw")
            opened.setLength(file.size)
        }

        fun expect(count: Int) {
            left.set(count)
        }

        fun arrived() {
            if (left.decrementAndGet() == 0) close()
        }

        /** Everything is in it. */
        fun close() {
            opened.close()
            if (place != target && !place.renameTo(target)) throw IOException("Cannot replace ${file.path}")
        }
    }

    /** Slow, and stops when its thread is interrupted. */
    fun install(files: List<ContentFile>) {
        total = files.sumOf { it.size }
        folder.mkdirs()
        // What runs the game may be on its way to the same disk.
        free = StatFs(folder.path).availableBytes - WindowsRuntime.missing(context)
        val installed = Listing.read(list)?.files.orEmpty()
        val before = Listing.read(nextList)
        val works = plan(files, installed.associateBy { it.path.lowercase() }, before?.let(::begun).orEmpty())
        checkSpace(works)
        removeDropped(installed.map { it.path } + before?.files.orEmpty().map { it.path }, files)

        val stamp = Random.nextLong()
        Listing(stamp, files.map { Listed(it.path, it.size, 0, it.pieces) }).write(nextList)
        journal(stamp, works).use { journal ->
            Fetcher(content.sources, content::pass).use { fetcher ->
                for (work in works) bring(work, journal, fetcher)
                fetcher.finish()
                fetched = fetcher.fetched.get()
            }
        }
        Listing(stamp, files.map { Listed(it.path, it.size, File(folder, it.path).lastModified(), it.pieces) }).write(list)
        nextList.delete()
        journalFile.delete()
    }

    /** Sorts what the journal says by the files of its list. */
    private fun begun(before: Listing): Map<String, Begun> {
        val said = Journal.read(journalFile, before.stamp, boot)
        val known = HashMap<String, Begun>()
        var first = 0
        before.files.forEachIndexed { number, file ->
            val here = said?.takeIf { !it.look[number] }?.pieces?.get(first, first + file.pieces.size)
            known[file.path.lowercase()] = Begun(file.pieces, here)
            first += file.pieces.size
        }
        return known
    }

    private fun plan(files: List<ContentFile>, installed: Map<String, Listed>, begun: Map<String, Begun>): List<Work> {
        var first = 0
        return files.mapIndexed { number, file ->
            val work = Work(number, first, file)
            first += file.pieces.size
            val name = file.path.lowercase()
            // As it was when it was finished, or nothing to go by.
            val whole = installed[name]?.takeIf { it.size == work.target.length() && it.changed == work.target.lastModified() }
            val mine = begun[name]
            when {
                mine != null && (whole == null || work.fresh.isFile) -> {
                    if (work.fresh.isFile) work.place = work.fresh
                    if (work.place.isFile) work.take(mine.pieces, mine.here)
                    if (whole != null) work.find(whole.pieces)
                }
                whole != null -> {
                    work.take(whole.pieces, BitSet().apply { set(0, whole.pieces.size) })
                    if (work.here.cardinality() < file.pieces.size) anew(work, whole)
                }
                // Nothing is written down, of a version before this one or for a file that has changed.
                work.target.isFile -> work.perhaps.set(0, file.pieces.size)
            }
            work
        }
    }

    /** A file is put together anew if much of what it needs has only moved, and there is room for both. */
    private fun anew(work: Work, whole: Listed) {
        val size = work.file.size
        if (size > free / 2 - SPARE) return
        work.find(whole.pieces)
        val moved = work.old.keys.sumOf { work.file.pieces[it].size.toLong() }
        if (moved * WORTH < size) {
            work.old = emptyMap()
            return
        }
        work.here.clear()
        work.place = work.fresh
        work.find(whole.pieces)
    }

    private fun checkSpace(works: List<Work>) {
        // Blocks really used: a file can have its full length before its data is there.
        val missing = works.sumOf { work ->
            val present = try {
                Os.stat(work.place.path).st_blocks * 512
            } catch (e: ErrnoException) {
                0L
            }
            maxOf(work.file.size - present, 0L)
        } + SPARE - free
        if (missing > 0) throw NoSpaceException(missing)
    }

    /** Files that the game had and has no more. */
    private fun removeDropped(paths: List<String>, files: List<ContentFile>) {
        val kept = files.mapTo(HashSet()) { it.path.lowercase() }
        for (path in paths) {
            if (path.lowercase() in kept) continue
            val file = File(folder, path)
            File(file.path + FRESH).delete()
            file.delete()
            // And the folders that are left empty: any other is not deleted by this.
            var above = file.parentFile
            while (above != null && above != folder && above.delete()) above = above.parentFile
        }
    }

    /** Begins with all that is certain already. */
    private fun journal(stamp: Long, works: List<Work>): Journal {
        val next = File(journalFile.path + ".new")
        val journal = Journal(next, stamp, boot)
        for (work in works) {
            if (!work.perhaps.isEmpty) journal.look(work.number)
            var i = work.here.nextSetBit(0)
            while (i >= 0) {
                journal.here(work.first + i)
                i = work.here.nextSetBit(i + 1)
            }
        }
        journal.begin()
        if (!next.renameTo(journalFile)) throw IOException("Cannot write the journal")
        return journal
    }

    /** Has everything done that a file still needs. */
    private fun bring(work: Work, journal: Journal, fetcher: Fetcher) {
        if (Thread.interrupted()) throw InterruptedException()
        if (work.perhaps.isEmpty && work.finished) return advance(work.file.size)
        work.open()
        val pieces = work.file.pieces
        var i = work.perhaps.nextSetBit(0)
        while (i >= 0) {
            if (load(work.descriptor, pieces[i], pieces[i].offset)) {
                work.here.set(i)
                journal.here(work.first + i)
            }
            i = work.perhaps.nextSetBit(i + 1)
        }
        if (!work.perhaps.isEmpty) journal.look(work.number)
        if (work.old.isNotEmpty()) RandomAccessFile(work.target, "r").use { from ->
            for ((number, offset) in work.old) {
                if (work.here[number] || !load(from.fd, pieces[number], offset)) continue
                write(work.descriptor, buffer, pieces[number])
                work.here.set(number)
                journal.here(work.first + number)
            }
        }
        advance(pieces.indices.sumOf { if (work.here[it]) pieces[it].size.toLong() else 0L })
        val missing = pieces.indices.filter { !work.here[it] }
        if (missing.isEmpty()) return work.close()
        work.expect(missing.size)
        for (number in missing) {
            val piece = pieces[number]
            fetcher.want(
                Wanted(piece, work.file.depot) { data ->
                    write(work.descriptor, data, piece)
                    journal.here(work.first + number)
                    arrived.addAndGet(piece.size.toLong())
                    advance(piece.size.toLong())
                    work.arrived()
                },
            )
        }
    }

    private var buffer = ByteArray(Unpacker.USUAL)

    /** Reads what lies at [offset] into [buffer] and tells whether that is [piece]. */
    private fun load(from: FileDescriptor, piece: Piece, offset: Long): Boolean {
        if (Thread.interrupted()) throw InterruptedException()
        if (buffer.size < piece.size) buffer = ByteArray(piece.size)
        var done = 0
        try {
            while (done < piece.size) {
                val count = Os.pread(from, buffer, done, piece.size - done, offset + done)
                if (count <= 0) return false
                done += count
            }
        } catch (e: ErrnoException) {
            throw IOException(e)
        }
        return Unpacker.checksum(buffer, piece.size) == piece.checksum
    }

    /** At its place in the file, which several threads can do at once. */
    private fun write(to: FileDescriptor, data: ByteArray, piece: Piece) {
        var done = 0
        try {
            while (done < piece.size) done += Os.pwrite(to, data, done, piece.size - done, piece.offset + done)
        } catch (e: ErrnoException) {
            if (e.errno == OsConstants.ENOSPC) throw NoSpaceException(SPARE)
            throw IOException(e)
        }
    }

    private fun advance(bytes: Long) = progress(done.addAndGet(bytes), total)

    companion object {
        /** What is left free on the disk beside a game. */
        const val SPARE = 500L * 1024 * 1024
        const val FRESH = ".deviant-new"

        /** The disk is about this many times as fast as the net. */
        private const val WORTH = 10
    }
}
