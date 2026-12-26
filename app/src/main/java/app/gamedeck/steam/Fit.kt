package app.gamedeck.steam

import android.app.ActivityManager
import android.content.Context
import app.gamedeck.Games
import app.gamedeck.Phone
import app.gamedeck.R
import app.gamedeck.play.AntiCheat
import app.gamedeck.play.Parts
import app.gamedeck.themed
import kotlin.math.ceil

/**
 * Whether a game of the store is likely to run on this phone, from what is really known: what the
 * store says it needs, what the phone has, and whether it has run here. Where none of that decides,
 * the answer is that nobody has checked.
 */
class Verdict(val words: Int, val colour: Int, val reasons: List<String>) {
    companion object {
        /** Not for the main thread. [context] is the screen's, for the app's language and theme. */
        fun of(context: Context, appId: Int, needs: Needs): Verdict {
            val never = mutableListOf<String>()
            val slow = mutableListOf<String>()
            val info = ActivityManager.MemoryInfo()
            context.getSystemService(ActivityManager::class.java).getMemoryInfo(info)
            // A phone sold with 6 GB reports somewhat less.
            val phone = ceil(info.totalMem / 1e9).toInt()
            if (!Phone.canPlay) never += context.getString(R.string.phone_needs_arm64)
            if (!needs.windows) never += context.getString(R.string.fit_windows)
            if (needs.virtualReality) never += context.getString(R.string.fit_vr)
            needs.memory?.let {
                val asked = ceil(it).toInt()
                val words = context.getString(R.string.fit_memory, asked, phone)
                // Android takes a good part of the phone's memory for itself.
                if (asked > phone) never += words else if (asked >= 8 || asked >= phone - 2) slow += words
            }
            val directX = needs.directX ?: 0
            if (directX >= 12 && Phone.olderTranslator(context)) slow += context.getString(R.string.fit_twelve)
            else if (directX >= 11 && Phone.olderTranslator(context)) slow += context.getString(R.string.fit_weak_graphics, directX)
            // The files say more than the store does, once they are here.
            val guard = (if (Games.installed(context, appId)) AntiCheat.found(context, appId) else null) ?: needs.guard
            val warnings = listOfNotNull(guard?.let { context.getString(R.string.fit_guard, it) })
            val ran = Parts.ran(context, appId)
            return when {
                never.isNotEmpty() && !ran -> Verdict(R.string.fit_no, context.getColor(R.color.danger), never + warnings)
                ran -> Verdict(R.string.fit_yes, context.themed(R.attr.accent), listOf(context.getString(R.string.fit_ran)) + warnings)
                slow.isNotEmpty() -> Verdict(R.string.fit_slow, context.getColor(R.color.caution), slow + warnings)
                else -> Verdict(R.string.fit_unknown, context.themed(R.attr.textMuted), warnings.ifEmpty { listOf(context.getString(R.string.fit_never)) })
            }
        }
    }
}
