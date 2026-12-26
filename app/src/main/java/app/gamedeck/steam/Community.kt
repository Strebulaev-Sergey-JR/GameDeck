package app.gamedeck.steam

import app.gamedeck.Library
import app.gamedeck.R

/** The community: what is the player's own first, and Steam's feed for everybody under it. */
class CommunityHome(page: SteamPage) : WebScreen(page, "${SteamPage.COMMUNITY}/", null) {
    private val chips = Chips(page.activity)

    init {
        above(chips.view)
        for ((words, path) in listOf(R.string.steam_activity to "my/home/", R.string.steam_groups to "my/groups")) {
            val name = page.activity.getString(words)
            chips.add(name) { page.site("${SteamPage.COMMUNITY}/$path", name) }
        }
        // Then the hubs of the games played lately.
        page.ask({ Library.cached(page.activity, page.session.steamId).filter { it.lastPlayed > 0 } }) { result ->
            result.getOrNull().orEmpty().sortedByDescending { it.lastPlayed }.take(GAMES).forEach { game ->
                chips.add(game.name) { page.site("${SteamPage.COMMUNITY}/app/${game.appId}", game.name) }
            }
        }
    }

    private companion object {
        const val GAMES = 8
    }
}
