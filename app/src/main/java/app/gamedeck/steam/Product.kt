package app.gamedeck.steam

import android.os.Bundle
import android.text.Html
import android.text.TextUtils
import android.view.View
import android.widget.Button
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import app.gamedeck.Downloads
import app.gamedeck.Game
import app.gamedeck.Games
import app.gamedeck.R
import app.gamedeck.playTime
import app.gamedeck.px
import app.gamedeck.themed
import app.gamedeck.toast

/** A game in the store. */
class ProductPage(page: SteamPage, private val appId: Int) : Screen(page) {
    private val content = page.activity.layoutInflater.inflate(R.layout.page_product, null) as ScrollView
    private val panel = Panel(page.activity, content, false, { !content.canScrollVertically(-1) }, ::load)
    override val view get() = panel.view
    override var title: String = ""
        private set
    private var asked = false
    private var wished: Boolean? = null
    private var product: Product? = null
    private var verdict: Verdict? = null

    private fun <T : View> part(id: Int): T = content.findViewById(id)

    override fun shown() {
        if (!asked) load() else buttons()
    }

    override fun top() = content.smoothScrollTo(0, 0)

    override fun keep() = Bundle().apply { putInt(SteamPage.APP, appId) }

    private fun load() {
        asked = true
        panel.busy()
        val activity = page.activity
        page.ask({
            val game = page.api.product(appId)
            // The page is worth having without the verdict.
            game to if (game.item.device) null else runCatching { Verdict.of(activity, appId, game.needs) }.getOrNull()
        }) { result ->
            result.onSuccess { (game, fit) ->
                verdict = fit
                show(game)
            }.onFailure {
                asked = false
                panel.failed(page.describe(it))
            }
        }
        page.ask({ appId in page.api.wishlistIds() }) { result ->
            wished = result.getOrNull()
            buttons()
        }
        // None to show is better than a word about why.
        page.ask({ page.api.reviews(appId) }) { result -> result.onSuccess(::reviews) }
    }

    private fun show(game: Product) {
        product = game
        val item = game.item
        title = item.name
        page.retitled(this)
        showPicture(part(R.id.product_art), item.image, page.images, Int.MAX_VALUE)
        part<TextView>(R.id.product_name).text = item.name
        part<TextView>(R.id.product_review).apply {
            text = item.review
            visibility = if (item.review == null) View.GONE else View.VISIBLE
        }
        showPrice(part(R.id.price), item)
        fit(item)
        media(game)
        part<TextView>(R.id.product_about).text = Html.fromHtml(game.about, Html.FROM_HTML_MODE_COMPACT)
        facts(game)
        requirements(game)
        links()
        buttons()
        panel.ready()
    }

    private fun fit(item: Item) {
        val fit = verdict
        part<View>(R.id.product_fit).visibility = if (fit == null && !item.device) View.GONE else View.VISIBLE
        part<TextView>(R.id.product_fit_words).apply {
            setText(fit?.words ?: R.string.store_device)
            setTextColor(fit?.colour ?: page.activity.getColor(R.color.caution))
        }
        part<TextView>(R.id.product_fit_why).apply {
            text = fit?.reasons?.joinToString("\n")
            visibility = if (fit == null || fit.reasons.isEmpty()) View.GONE else View.VISIBLE
        }
    }

    private fun requirements(game: Product) {
        val needs = Html.fromHtml(game.requirements, Html.FROM_HTML_MODE_COMPACT).toString().trim()
        val words = part<TextView>(R.id.product_requirements)
        words.text = needs
        part<Button>(R.id.product_requirements_title).apply {
            visibility = if (needs.isEmpty()) View.GONE else View.VISIBLE
            fun arrow() = setCompoundDrawablesRelativeWithIntrinsicBounds(
                0, 0, if (words.visibility == View.VISIBLE) R.drawable.ic_up else R.drawable.ic_expand, 0,
            )
            arrow()
            setOnClickListener {
                words.visibility = if (words.visibility == View.VISIBLE) View.GONE else View.VISIBLE
                arrow()
            }
        }
    }

    /** The videos first, then the pictures, all in one line. */
    private fun media(game: Product) {
        val row = part<LinearLayout>(R.id.product_shots)
        row.removeAllViews()
        fun tile(picture: String, open: () -> Unit): FrameLayout {
            val shot = ImageView(page.activity)
            val tile = FrameLayout(page.activity).apply {
                setBackgroundResource(R.drawable.bg_panel)
                clipToOutline = true
                isFocusable = true
                setOnClickListener { open() }
                addView(shot, -1, -1)
            }
            row.addView(tile, LinearLayout.LayoutParams(row.px(220), row.px(124)).apply { marginEnd = row.px(10) })
            page.images.picture(shot, picture, row.px(220))
            return tile
        }
        for (trailer in game.trailers.take(TRAILERS)) {
            val tile = tile(trailer.picture) { Media.play(page.activity, trailer) }
            tile.contentDescription = trailer.name
            val mark = ImageView(page.activity).apply {
                setImageResource(R.drawable.ic_play)
                setBackgroundResource(R.drawable.bg_circle)
                setPadding(px(10), px(10), px(10), px(10))
            }
            tile.addView(mark, FrameLayout.LayoutParams(row.px(48), row.px(48), android.view.Gravity.CENTER))
        }
        val large = game.screenshots.map { it.second }
        game.screenshots.forEachIndexed { index, (small, _) -> tile(small) { Media.gallery(page.activity, page.images, large, index) } }
    }

    private fun reviews(reviews: List<Review>) {
        val activity = page.activity
        part<View>(R.id.product_reviews_title).visibility = if (reviews.isEmpty()) View.GONE else View.VISIBLE
        val group = part<LinearLayout>(R.id.product_reviews)
        group.removeAllViews()
        if (reviews.isEmpty()) return
        for (review in reviews) {
            val mark = TextView(activity, null, 0, R.style.Note).apply {
                val said = activity.getString(if (review.up) R.string.review_up else R.string.review_down)
                text = if (review.minutes > 0) "$said · ${activity.playTime(review.minutes)}" else said
                setTextColor(if (review.up) activity.themed(R.attr.accent) else activity.getColor(R.color.danger))
            }
            val words = TextView(activity, null, 0, R.style.Body).apply {
                text = review.words
                maxLines = SHORT
                ellipsize = TextUtils.TruncateAt.END
            }
            val block = LinearLayout(activity).apply {
                orientation = LinearLayout.VERTICAL
                setBackgroundResource(R.drawable.bg_panel)
                setPadding(px(14), px(10), px(14), px(10))
                isFocusable = true
                addView(mark)
                addView(words)
                setOnClickListener { words.maxLines = if (words.maxLines == SHORT) Int.MAX_VALUE else SHORT }
            }
            group.addView(block, LinearLayout.LayoutParams(-1, -2).apply { bottomMargin = group.px(8) })
        }
        val all = Button(activity, null, 0, R.style.Secondary).apply {
            setText(R.string.game_all_reviews)
            setOnClickListener { page.site("${SteamPage.COMMUNITY}/app/$appId/reviews/") }
        }
        group.addView(all, LinearLayout.LayoutParams(-1, group.px(48)))
    }

    private fun facts(game: Product) {
        val group = part<LinearLayout>(R.id.product_facts)
        group.removeAllViews()
        val facts = listOf<Pair<Int, CharSequence>>(
            // The store marks which of them are spoken, and says so under the list, in the language asked in.
            R.string.game_languages to Html.fromHtml(game.languages, Html.FROM_HTML_MODE_COMPACT).trim(),
            R.string.game_developer to game.developers,
            R.string.game_publisher to game.publishers,
            R.string.game_released to game.released,
            R.string.game_genres to game.genres,
        )
        for ((name, value) in facts) {
            if (value.isEmpty()) continue
            val row = page.activity.layoutInflater.inflate(R.layout.item_fact, group, false)
            row.findViewById<TextView>(R.id.fact_name).setText(name)
            row.findViewById<TextView>(R.id.fact_value).text = value
            group.addView(row)
        }
    }

    private fun links() {
        val links = part<LinearLayout>(R.id.product_links)
        links.removeAllViews()
        val discuss = Button(page.activity, null, 0, R.style.Secondary).apply {
            setText(R.string.game_discuss)
            setOnClickListener { page.site("${SteamPage.COMMUNITY}/app/$appId/", product?.item?.name) }
        }
        links.addView(discuss, LinearLayout.LayoutParams(-1, links.px(48)).apply { topMargin = links.px(10) })
        // All of the above is the page already, so the website's is a small link at the very end.
        val site = TextView(page.activity, null, 0, R.style.Note).apply {
            setText(R.string.game_full_page)
            setTextColor(page.activity.themed(R.attr.accent))
            setBackgroundResource(R.drawable.bg_row)
            gravity = android.view.Gravity.CENTER
            isFocusable = true
            setOnClickListener { page.site("${SteamPage.STORE}/app/$appId/", product?.item?.name) }
        }
        links.addView(site, LinearLayout.LayoutParams(-1, links.px(44)).apply { topMargin = links.px(6) })
    }

    private fun buttons() {
        val item = product?.item ?: return
        val owned = page.owned(appId)
        part<Button>(R.id.product_library).apply {
            visibility = if (owned == null) View.GONE else View.VISIBLE
            setOnClickListener { owned?.let(page.openGame) }
        }
        part<Button>(R.id.product_buy).apply {
            isEnabled = true
            visibility = if (owned == null && item.free) View.GONE else View.VISIBLE
            if (owned != null) install(this, owned) else buy(this, item)
        }
        part<Button>(R.id.product_wish).apply {
            val on = wished
            visibility = if (owned != null || on == null) View.GONE else View.VISIBLE
            setText(if (on == true) R.string.wish_remove else R.string.wish_add)
            setOnClickListener {
                val next = wished != true
                isEnabled = false
                page.ask({ page.api.wish(appId, next) }) { result ->
                    isEnabled = true
                    result.onSuccess {
                        wished = next
                        page.wishes++
                        buttons()
                    }.onFailure { page.activity.toast(page.describe(it)) }
                }
            }
        }
    }

    /** A game of one's own is played or fetched from here. */
    private fun install(button: Button, game: Game) {
        val going = Downloads.current?.takeIf { it.appId == appId }
        val (words, act) = when {
            going?.running == true -> R.string.product_downloading to page.openGame
            going == null && Games.installed(page.activity, appId) -> R.string.play to page.play
            Games.partial(page.activity, appId) -> R.string.resume to page.download
            else -> R.string.download to page.download
        }
        button.setText(words)
        button.setOnClickListener { act(game) }
    }

    /** Buying starts here: one press puts it in the cart. Paying is Steam's own page. */
    private fun buy(button: Button, item: Item) {
        val site = { page.site("${SteamPage.STORE}/app/$appId/#game_area_purchase", item.name) }
        when {
            // Nothing the store names to put in the cart, as before a game is out.
            item.packageId == 0 -> {
                button.setText(R.string.store_buy)
                button.setOnClickListener { site() }
            }
            item.packageId in page.cart -> {
                button.setText(R.string.cart_open)
                button.setOnClickListener { page.cartPage() }
            }
            else -> {
                button.setText(R.string.cart_add)
                button.setOnClickListener {
                    button.isEnabled = false
                    page.ask({ page.api.addToCart(item.packageId) }) { result ->
                        button.isEnabled = true
                        result.onSuccess {
                            page.cart = it
                            buttons()
                        }.onFailure {
                            // The store's own page can still do it.
                            page.activity.toast(R.string.cart_failed)
                            site()
                        }
                    }
                }
            }
        }
    }

    private companion object {
        const val TRAILERS = 2
        const val SHORT = 6
    }
}
