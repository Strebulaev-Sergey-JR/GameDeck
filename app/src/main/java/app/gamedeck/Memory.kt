package app.gamedeck

import android.app.ActivityManager
import android.content.Context

/** How much memory the phone has, for what gives way on a small one and stays on a large one. */
object Memory {
    /** A phone sold with 4 GB reports somewhat less, one with 6 GB well over this. */
    private const val LITTLE = 5L shl 30

    private fun info(context: Context) = ActivityManager.MemoryInfo().also {
        context.getSystemService(ActivityManager::class.java).getMemoryInfo(it)
    }

    fun little(context: Context): Boolean = info(context).totalMem < LITTLE

    /** What the phone was sold with, in gigabytes: Android keeps a part to itself and reports the rest. */
    fun gigabytes(context: Context): Int = ((info(context).totalMem + (1L shl 30) - 1) shr 30).toInt()

    /** Whether Android is about to end apps for want of memory: twice the mark at which it does. */
    fun runningOut(context: Context): Boolean = info(context).let { it.lowMemory || it.availMem < it.threshold * 2 }
}
