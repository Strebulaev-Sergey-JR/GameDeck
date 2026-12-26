package app.gamedeck.steam

import android.graphics.Paint
import android.view.View
import android.view.ViewGroup
import android.widget.BaseAdapter
import android.widget.ImageView
import android.widget.TextView
import app.gamedeck.Images
import app.gamedeck.R
import app.gamedeck.px

/* A game as the lists of the store show it. */

fun showPrice(view: View, item: Item) {
    fun words(id: Int, text: String?) = view.findViewById<TextView>(id).apply {
        this.text = text
        visibility = if (text == null) View.GONE else View.VISIBLE
    }
    val free = view.context.getString(R.string.store_free).takeIf { item.free }
    words(R.id.price_discount, if (item.discount > 0) "−${item.discount} %" else null)
    words(R.id.price_original, item.original.takeIf { item.discount > 0 })
        .run { paintFlags = paintFlags or Paint.STRIKE_THRU_TEXT_FLAG }
    words(R.id.price_final, free ?: item.price)
}

fun showItem(view: View, item: Item, images: Images) {
    view.findViewById<TextView>(R.id.item_name).text = item.name
    view.findViewById<TextView>(R.id.item_review)?.apply {
        text = item.review
        visibility = if (item.review == null) View.GONE else View.VISIBLE
    }
    view.findViewById<TextView>(R.id.item_device)?.visibility = if (item.device) View.VISIBLE else View.GONE
    showPicture(view.findViewById(R.id.item_art), item.image, images, view.px(230))
    showPrice(view.findViewById(R.id.price), item)
}

fun showPicture(view: ImageView, address: String?, images: Images, width: Int) {
    if (address.isNullOrEmpty()) {
        view.tag = null
        view.setImageDrawable(null)
    } else {
        images.picture(view, address, width)
    }
}

/** The rows of a list: [show] fills the view made of [layout] with one of [items]. */
class Listed<T>(private val layout: Int, private val show: (View, T) -> Unit) : BaseAdapter() {
    var items: List<T> = emptyList()
        set(value) {
            field = value
            notifyDataSetChanged()
        }

    override fun getCount() = items.size

    override fun getItem(position: Int) = items[position]

    override fun getItemId(position: Int) = position.toLong()

    override fun getView(position: Int, recycled: View?, parent: ViewGroup): View {
        val view = recycled ?: android.view.LayoutInflater.from(parent.context).inflate(layout, parent, false)
        show(view, items[position])
        return view
    }
}
