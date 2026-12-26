package app.gamedeck.steam

import android.view.LayoutInflater
import android.view.View
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import app.gamedeck.Profile
import app.gamedeck.R
import app.gamedeck.px

/** Everything of Steam that no tab leads to: what the website's header and menus offered. */
class Menu(page: SteamPage) : Screen(page) {
    private var group: LinearLayout? = null
    private val rows = LinearLayout(page.activity).apply {
        orientation = LinearLayout.VERTICAL
        setPadding(px(12), 0, px(12), px(16))
    }
    override val view = ScrollView(page.activity).apply { addView(rows) }
    override val title: String = page.activity.getString(R.string.steam_more)

    init {
        val store = SteamPage.STORE
        val community = SteamPage.COMMUNITY
        section(R.string.steam_friends)
        row(R.string.steam_voice, R.drawable.ic_call) { page.chatPage() }
        web(R.string.steam_add_friend, R.drawable.ic_add_person, "$community/my/friends/add")
        web(R.string.steam_requests, R.drawable.ic_people, "$community/my/friends/pending")
        web(R.string.steam_groups, R.drawable.ic_people, "$community/my/groups")
        section(R.string.steam_mine)
        web(R.string.steam_profile, R.drawable.ic_person, Profile.address(page.session.steamId))
        web(R.string.steam_notifications, R.drawable.ic_bell, "$community/my/notifications")
        web(R.string.steam_inventory, R.drawable.ic_cube, "$community/my/inventory/")
        web(R.string.steam_trades, R.drawable.ic_sync, "$community/my/tradeoffers/")
        web(R.string.steam_badges, R.drawable.ic_badge, "$community/my/badges")
        web(R.string.steam_screenshots, R.drawable.ic_picture, "$community/my/screenshots/")
        web(R.string.steam_reviews, R.drawable.ic_text, "$community/my/recommended/")
        web(R.string.steam_activity, R.drawable.ic_bolt, "$community/my/home/")
        section(R.string.steam_community)
        web(R.string.steam_market, R.drawable.ic_cart, "$community/market/")
        web(R.string.steam_discussions, R.drawable.ic_chat, "$community/discussions/")
        web(R.string.steam_workshop, R.drawable.ic_wrench, "$community/workshop/")
        web(R.string.steam_news, R.drawable.ic_news, "$store/news/")
        web(R.string.steam_broadcasts, R.drawable.ic_broadcast, "$community/?subsection=broadcasts")
        section(R.string.steam_store)
        web(R.string.steam_points, R.drawable.ic_star, "$store/points/shop")
        web(R.string.steam_recommended, R.drawable.ic_check, "$store/recommended/")
        web(R.string.steam_queue, R.drawable.ic_layers, "$store/explore/")
        web(R.string.steam_charts, R.drawable.ic_bars, "$store/charts/")
        section(R.string.steam_account)
        web(R.string.steam_account_details, R.drawable.ic_person, "$store/account/")
        web(R.string.steam_wallet, R.drawable.ic_wallet, "$store/steamaccount/addfunds")
        web(R.string.steam_history, R.drawable.ic_timer, "$store/account/history/")
        web(R.string.steam_redeem, R.drawable.ic_key, "$store/account/registerkey")
        web(R.string.steam_preferences, R.drawable.ic_tune, "$store/account/preferences/")
        web(R.string.steam_family, R.drawable.ic_people, "$store/account/familymanagement")
        web(R.string.steam_support, R.drawable.ic_help, "https://help.steampowered.com/")
    }

    override fun top() {
        view.smoothScrollTo(0, 0)
    }

    private fun section(words: Int) {
        group = null
        rows.addView(
            TextView(page.activity, null, 0, R.style.Note).apply {
                setText(words)
                setPadding(px(4), px(16), px(4), px(6))
            },
        )
    }

    private fun web(words: Int, icon: Int, address: String) =
        row(words, icon, web = true) { page.site(address, page.activity.getString(words)) }

    private fun row(words: Int, icon: Int, web: Boolean = false, open: () -> Unit) {
        val into = group ?: menuGroup(rows).also { group = it }
        menuRow(into, words, icon, web, open)
    }
}

/** A card of rows that lead somewhere, like those of the settings. */
internal fun menuGroup(into: LinearLayout): LinearLayout {
    val group = LayoutInflater.from(into.context).inflate(R.layout.row_group, into, false) as LinearLayout
    group.clipToOutline = true
    into.addView(group)
    return group
}

/** A row of such a card: with a picture of what it is, and marked where it leads to Steam's website. */
internal fun menuRow(group: LinearLayout, words: Int, icon: Int = 0, web: Boolean = false, open: () -> Unit) =
    menuRow(group, group.context.getString(words), icon, web, open)

internal fun menuRow(group: LinearLayout, words: CharSequence, icon: Int = 0, web: Boolean = false, open: () -> Unit) {
    val row = LayoutInflater.from(group.context).inflate(R.layout.item_menu, group, false) as TextView
    row.text = words
    row.setCompoundDrawablesRelativeWithIntrinsicBounds(icon, 0, if (web) R.drawable.ic_site else R.drawable.ic_chevron, 0)
    row.setOnClickListener { open() }
    group.addView(row)
}
