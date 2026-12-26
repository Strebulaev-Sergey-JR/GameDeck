package app.gamedeck

import android.content.Context
import android.text.format.Formatter
import java.text.DateFormat
import java.util.Date

/* How numbers and days are said, in the language of the app. */

fun Context.playTime(minutes: Int): String =
    if (minutes < 60) getString(R.string.minutes_short, minutes) else getString(R.string.hours_short, minutes / 60)

fun Context.day(seconds: Long): String =
    DateFormat.getDateInstance(DateFormat.MEDIUM, resources.configuration.locales[0]).format(Date(seconds * 1000))

fun Context.playedAndWhen(game: Game): String =
    if (game.lastPlayed > 0) "${playTime(game.minutes)} · ${day(game.lastPlayed)}" else playTime(game.minutes)

fun Context.size(bytes: Long): String = Formatter.formatShortFileSize(this, bytes)

/** How long something still takes, or null while that cannot be told. */
fun Context.timeLeft(seconds: Long): String? {
    if (seconds <= 0) return null
    val minutes = ((seconds + 59) / 60).toInt()
    // Hours are said whole, so the nearest one.
    return getString(R.string.time_left, playTime(if (minutes < 60) minutes else minutes + 30))
}

/** How far a download is, in bytes and in time. */
fun Context.progressWords(download: Download): String =
    listOfNotNull(
        getString(R.string.download_progress, size(download.done), size(download.total)),
        timeLeft(download.left).takeIf { download.running },
    ).joinToString(" · ")

val Download.permille get() = if (total > 0) (done * 1000 / total).toInt() else 0

fun Context.percent(download: Download): String =
    if (download.total > 0) getString(R.string.percent, download.permille / 10) else ""
