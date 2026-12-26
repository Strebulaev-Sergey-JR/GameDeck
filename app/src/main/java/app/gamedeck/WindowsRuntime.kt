package app.gamedeck

import android.content.Context
import android.os.StatFs
import com.github.luben.zstd.ZstdInputStream
import java.io.BufferedInputStream
import java.io.File
import java.io.IOException
import java.net.URL
import java.security.DigestInputStream
import java.security.MessageDigest
import java.util.concurrent.ExecutionException
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit
import java.util.concurrent.TimeoutException

/**
 * What runs Windows programs: Wine, FEX and the graphics translators, built from source by this
 * repository's "runtime" workflow. It is too big for the APK, so the app downloads the archives named
 * here and accepts them only with these checksums.
 */
object WindowsRuntime {
    private const val NAME = "amphora-wine-11.0-ef4ea8d32f17-fex-89de358-gfx-b1d8030d-armv8-opt-legacy-506d8de6-driver"
    private const val FROM = "https://github.com/Strebulaev-Sergey-JR/Deviant/releases/download/$NAME"

    /** One archive of the runtime. Some hold what is [needed] only on some phones. */
    private class Part(val file: String, val sha256: String, val size: Long, val needed: () -> Boolean = { true })

    private val PARTS = listOf(
        Part("$NAME.tar.zst", "0db457104c20d1c276324d85b0f678f06c0f1beb3c12760332094efc5d075887", 65_022_665L),
        Part("$NAME-adreno.tar.zst", "beba1d12b04d2be70833a49f7a89d8d4f2dcc98b5632112d8162f7feddaecbb2", 2_039_433L, { Phone.adreno }),
        Part("$NAME-older.tar.zst", "3211c48e8b181f7cd45d710b29c064f0d10cd7936126f12b68b91619efe7c336", 3_931_760L, { Phone.mayNeedOlder }),
        Part("$NAME-newer.tar.zst", "bd4fb6770f8ea53b8d0362b373cab6807df03560d8a18d2d7291b61903d26802", 7_434_955L, { Phone.mayNeedNewer }),
        Part("$NAME-asian.tar.zst", "c0d841af3beaa2a26d7b7fb539d59eb6aa3176e3b29919f572c1a61106fe3166", 9_307_954L, { asianFont == null }),
    )

    /** The most that all of it takes, without what lies in it as zeros. */
    private const val UNPACKED = 540_000_000L

    /** The phone's own copy of the largest font in the runtime. */
    val asianFont: File? by lazy { File("/system/fonts/NotoSansCJK-Regular.ttc").takeIf { it.canRead() } }

    fun folder(context: Context) = File(context.filesDir, "runtime/$NAME")

    fun installed(context: Context) = folder(context).isDirectory

    private fun archive(context: Context, part: Part) = File(context.cacheDir, part.file)

    private fun percent(context: Context, parts: List<Part>) =
        (parts.sumOf { minOf(archive(context, it).length(), it.size) } * 100 / parts.sumOf { it.size }).toInt()

    /** How much of the download is here, in percent, or null when there is nothing left of it to wait for. */
    fun arrived(context: Context): Int? =
        if (installed(context)) null else percent(context, PARTS.filter { it.needed() }).takeIf { it < 100 }

    /** How much of it is still to be fetched from the net. */
    fun toDownload(context: Context): Long =
        if (installed(context)) 0L
        else PARTS.filter { it.needed() }.sumOf { it.size - minOf(archive(context, it).length(), it.size) }

    /** The room on the disk that it still has to take. */
    fun missing(context: Context): Long =
        if (installed(context)) 0L
        else UNPACKED + toDownload(context)

    /**
     * Downloads and unpacks unless that is already done. An archive is unpacked and its checksum
     * taken while it still arrives, so little is left to do once it has. Nothing in it is used before
     * the checksum is found right. An interrupted download continues.
     */
    fun install(context: Context, step: (String) -> Unit) {
        val target = folder(context)
        if (target.isDirectory) return
        val parts = PARTS.filter { it.needed() }
        val missing = missing(context)
        if (StatFs(context.filesDir.path).availableBytes < missing) {
            throw Explained(context.getString(R.string.error_space, context.size(missing)))
        }

        // Older versions and half-unpacked folders go first.
        val parent = target.parentFile!!
        parent.deleteRecursively()
        val staging = File(parent, "staging")
        if (!staging.mkdirs()) throw IOException("Cannot create the runtime folder")

        val workers = Executors.newFixedThreadPool(parts.size)
        try {
            val works = parts.map { part ->
                workers.submit { unpack(context, part, archive(context, part), staging) }
            }
            var said = -1
            for (work in works) {
                while (true) {
                    try {
                        work.get(300, TimeUnit.MILLISECONDS)
                        break
                    } catch (e: TimeoutException) {
                        val now = percent(context, parts)
                        if (now != said) step(context.getString(if (now < 100) R.string.step_download else R.string.step_unpack, now))
                        said = now
                    }
                }
            }
        } catch (e: ExecutionException) {
            throw e.cause ?: e
        } finally {
            workers.shutdownNow()
        }
        if (!staging.renameTo(target)) throw IOException("Cannot move the runtime into place")
        for (part in parts) archive(context, part).delete()
    }

    private fun unpack(context: Context, part: Part, archive: File, into: File) {
        val digest = MessageDigest.getInstance("SHA-256")
        Arrival(URL("$FROM/${part.file}"), archive, part.size).use { arrival ->
            val packed = BufferedInputStream(DigestInputStream(arrival, digest), 1 shl 18)
            val buffer = ByteArray(1 shl 16)
            try {
                ZstdInputStream(packed).use { files ->
                    untar(files, into)
                    // What follows the last file belongs to the checksum as well.
                    while (files.read(buffer) >= 0) Unit
                    while (packed.read(buffer) >= 0) Unit
                }
            } catch (e: IOException) {
                // Nothing wrong with the archive if it did not come through at all.
                arrival.failure?.let { throw it }
                archive.delete()
                throw Explained(context.getString(R.string.error_download), e)
            }
        }
        if (digest.digest().joinToString("") { "%02x".format(it) } != part.sha256) {
            archive.delete()
            throw Explained(context.getString(R.string.error_download))
        }
    }
}
