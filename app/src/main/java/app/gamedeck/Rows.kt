package app.gamedeck

import android.content.res.ColorStateList
import android.view.LayoutInflater
import android.view.View
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.Switch
import android.widget.TextView

/**
 * Fills a column with titled groups of rows. The settings, a game's page and the menu inside a game
 * are all made of these, so they look and behave alike. What a row shows is asked for again by
 * [refresh], which leaves the rows, the place on the page and a gamepad's focus where they are.
 * [compact] rows are lower, for a menu that has to fit on a phone held sideways.
 */
class Rows(private val column: LinearLayout, private val compact: Boolean = false) {
    private val context = column.context
    private val inflater = LayoutInflater.from(context)
    private val updates = ArrayList<() -> Unit>()
    private lateinit var group: LinearLayout

    fun refresh() = updates.forEach { it() }

    fun group(title: Int? = null, note: Int? = null) {
        if (title != null) {
            val heading = inflater.inflate(R.layout.row_title, column, false) as TextView
            heading.setText(title)
            heading.isAccessibilityHeading = true
            column.addView(heading)
        }
        if (note != null) {
            // Said once over all of the group, in line with its title.
            val said = inflater.inflate(R.layout.row_title, column, false) as TextView
            said.setText(note)
            said.setTextAppearance(R.style.Note)
            (said.layoutParams as LinearLayout.LayoutParams).topMargin = 0
            column.addView(said)
        }
        group = inflater.inflate(R.layout.row_group, column, false) as LinearLayout
        group.clipToOutline = true
        if (title == null && column.childCount > 0) {
            (group.layoutParams as LinearLayout.LayoutParams).topMargin = column.px(if (compact) 8 else 12)
        }
        column.addView(group)
    }

    /** A row that does something or opens something; [value] is what is chosen now. */
    fun action(
        icon: Int,
        name: Int,
        note: Int? = null,
        detail: () -> String? = { note?.let(context::getString) },
        danger: Boolean = false,
        opens: Boolean = true,
        shown: () -> Boolean = { true },
        value: () -> String? = { null },
        done: () -> Unit,
    ): View = row(icon, context.getString(name), detail, value, shown).apply {
        if (danger) {
            val color = context.getColor(R.color.danger)
            findViewById<TextView>(R.id.row_name).setTextColor(color)
            findViewById<ImageView>(R.id.row_icon).imageTintList = ColorStateList.valueOf(color)
        }
        findViewById<View>(R.id.row_more).visibility = if (opens && !danger) View.VISIBLE else View.GONE
        setOnClickListener { done() }
    }

    fun toggle(
        icon: Int,
        name: Int,
        note: Int? = null,
        on: () -> Boolean,
        shown: () -> Boolean = { true },
        change: (Boolean) -> Unit,
    ): View {
        val row = row(icon, context.getString(name), { note?.let(context::getString) }, { null }, shown)
        val switch = row.findViewById<Switch>(R.id.row_switch)
        switch.visibility = View.VISIBLE
        update {
            switch.isChecked = on()
            row.stateDescription = context.getString(if (on()) R.string.on else R.string.off)
        }
        row.setOnClickListener {
            change(!on())
            refresh()
        }
        return row
    }

    private fun row(
        icon: Int,
        name: String,
        note: () -> String?,
        value: () -> String?,
        shown: () -> Boolean = { true },
    ): View {
        val row = inflater.inflate(R.layout.row, group, false)
        row.findViewById<TextView>(R.id.row_name).text = name
        row.findViewById<ImageView>(R.id.row_icon).setImageResource(icon)
        row.findViewById<Switch>(R.id.row_switch).apply {
            visibility = View.GONE
            // All rows' switches share one identifier, the unseen ones too: kept by it while the
            // screen is made anew, the last one's state would be put into all of them.
            isSaveEnabled = false
        }
        row.findViewById<View>(R.id.row_more).visibility = View.GONE
        update {
            row.findViewById<TextView>(R.id.row_note).put(note())
            row.findViewById<TextView>(R.id.row_value).put(value())
            row.visibility = if (shown()) View.VISIBLE else View.GONE
        }
        if (compact) {
            row.minimumHeight = row.px(42)
            row.setPadding(row.paddingLeft, row.px(4), row.paddingRight, row.px(4))
            (row.findViewById<View>(R.id.row_value).layoutParams as LinearLayout.LayoutParams).topMargin = 0
        }
        group.addView(row)
        return row
    }

    private fun update(work: () -> Unit) {
        updates += work
        work()
    }

    private fun TextView.put(words: String?) {
        text = words
        visibility = if (words.isNullOrEmpty()) View.GONE else View.VISIBLE
    }
}
