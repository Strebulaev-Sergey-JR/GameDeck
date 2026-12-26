package app.gamedeck.steam

import android.app.Activity
import android.view.View
import android.widget.LinearLayout
import android.widget.TextView
import app.gamedeck.R
import app.gamedeck.SidewaysScroll
import app.gamedeck.px

/** Marks a chip as narrowing what is listed. */
var TextView.chosen: Boolean
    get() = isActivated
    set(value) {
        isActivated = value
        isSelected = value
    }

/** A line of chips over a screen of Steam, swiped sideways where it is longer than the screen. */
class Chips(private val activity: Activity) {
    private val row = LinearLayout(activity).apply { setPadding(px(12), px(4), px(4), px(6)) }
    val view: View = SidewaysScroll(activity).apply {
        isHorizontalScrollBarEnabled = false
        addView(row)
    }

    fun add(words: String, icon: Int = 0, open: (TextView) -> Unit): TextView {
        val chip = TextView(activity, null, 0, R.style.Chip)
        chip.text = words
        chip.setCompoundDrawablesRelativeWithIntrinsicBounds(icon, 0, 0, 0)
        chip.setOnClickListener { open(chip) }
        row.addView(chip, LinearLayout.LayoutParams(-2, chip.px(40)).apply { marginEnd = chip.px(8) })
        return chip
    }
}
