package app.gamedeck.play

import android.app.Activity
import android.app.AlertDialog
import android.view.Gravity
import android.widget.LinearLayout
import android.widget.SeekBar
import android.widget.TextView
import app.gamedeck.R
import app.gamedeck.px
import app.gamedeck.showFullscreen

/** How slow and how fast sticks, camera and mouse may be made, in percent of the usual, and in what steps. */
private const val SLOWEST = 50
private const val FASTEST = 300
private const val STEP = 5

/** A speed set with a slider; a gamepad moves it too. */
fun chooseSpeed(activity: Activity, title: String, now: Int, done: (Int) -> Unit) {
    val said = TextView(activity).apply {
        setTextAppearance(R.style.Body)
        gravity = Gravity.CENTER
    }
    val bar = SeekBar(activity).apply {
        max = (FASTEST - SLOWEST) / STEP
        progress = (now.coerceIn(SLOWEST, FASTEST) - SLOWEST) / STEP
        contentDescription = title
    }
    fun chosen() = SLOWEST + bar.progress * STEP
    fun say() {
        said.text = activity.getString(R.string.percent, chosen())
    }
    bar.setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
        override fun onProgressChanged(seek: SeekBar, progress: Int, byHand: Boolean) = say()
        override fun onStartTrackingTouch(seek: SeekBar) = Unit
        override fun onStopTrackingTouch(seek: SeekBar) = Unit
    })
    say()
    val frame = LinearLayout(activity).apply {
        orientation = LinearLayout.VERTICAL
        setPadding(px(20), px(12), px(20), 0)
        addView(said, LinearLayout.LayoutParams(-1, -2))
        addView(bar, LinearLayout.LayoutParams(-1, px(40)))
    }
    AlertDialog.Builder(activity)
        .setTitle(title)
        .setView(frame)
        .setPositiveButton(R.string.confirm) { _, _ -> done(chosen()) }
        .setNegativeButton(android.R.string.cancel, null)
        .showFullscreen()
}
