package app.gamedeck

import android.app.Activity
import android.app.AlertDialog
import android.graphics.drawable.GradientDrawable
import android.view.View
import android.view.ViewGroup
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.widget.ArrayAdapter
import android.widget.RadioButton
import android.widget.TextView
import android.widget.Toast

/** A window of its own would bring the system bars back over the full-screen app. */
fun AlertDialog.Builder.showFullscreen(): AlertDialog {
    val dialog = create()
    dialog.show()
    dialog.window?.insetsController?.apply {
        systemBarsBehavior = WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
        hide(WindowInsets.Type.systemBars())
    }
    return dialog
}

/**
 * Lets the player pick one of [words]; [done] is told only about a change. [notes] say under each
 * word what it does, and [swatches] show the colour it stands for. [again] is one that is told about
 * even when it is chosen already, as it opens something.
 */
fun Activity.choose(
    title: String,
    words: List<String>,
    now: Int,
    notes: List<String>? = null,
    swatches: List<Int>? = null,
    again: Int? = null,
    done: (Int) -> Unit,
) {
    val items = object : ArrayAdapter<String>(this, R.layout.choice, R.id.choice_name, words) {
        override fun getView(position: Int, recycled: View?, parent: ViewGroup): View =
            super.getView(position, recycled, parent).apply {
                findViewById<RadioButton>(R.id.choice_mark).isChecked = position == now
                findViewById<TextView>(R.id.choice_note).run {
                    text = notes?.getOrNull(position)
                    visibility = if (text.isNullOrEmpty()) View.GONE else View.VISIBLE
                }
                findViewById<View>(R.id.choice_swatch).run {
                    val colour = swatches?.getOrNull(position)
                    visibility = if (colour == null) View.GONE else View.VISIBLE
                    // Ringed, or a dark colour is lost in the dark window.
                    if (colour != null) background = GradientDrawable().apply {
                        shape = GradientDrawable.OVAL
                        setColor(colour)
                        setStroke(px(2), themed(R.attr.textMuted))
                    }
                }
            }
    }
    AlertDialog.Builder(this)
        .setTitle(title)
        .setAdapter(items) { _, which -> if (which != now || which == again) done(which) }
        .setNegativeButton(android.R.string.cancel, null)
        .showFullscreen()
        .listView.run {
            // A list longer than the window shows that it is.
            isScrollbarFadingEnabled = false
            isVerticalFadingEdgeEnabled = true
            setFadingEdgeLength(px(32))
            setSelection(now.coerceAtLeast(0))
        }
}

/** Asks before doing what cannot be taken back, or costs something. */
fun Activity.ask(question: String, yes: Int, title: String? = null, done: () -> Unit) {
    AlertDialog.Builder(this)
        .setTitle(title)
        .setMessage(question)
        .setPositiveButton(yes) { _, _ -> done() }
        .setNegativeButton(android.R.string.cancel, null)
        .showFullscreen()
}

fun Activity.toast(words: Int) = Toast.makeText(this, words, Toast.LENGTH_LONG).show()
