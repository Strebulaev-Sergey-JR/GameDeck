package app.gamedeck.steam

import android.content.Context
import android.webkit.CookieManager
import app.gamedeck.Session
import app.gamedeck.SteamWeb
import app.gamedeck.WebSession
import org.json.JSONArray
import org.json.JSONObject
import java.io.IOException
import java.net.HttpURLConnection
import java.net.URL
import java.net.URLEncoder
import java.text.NumberFormat
import java.util.Currency
import java.util.Locale

/** A game as a list shows it. Prices are written the way they are read; null where Steam names none. */
data class Item(
    val appId: Int,
    val name: String,
    val image: String?,
    val price: String? = null,
    val original: String? = null,
    val discount: Int = 0,
    val free: Boolean = false,
    val review: String? = null,
    /** The price as a number, to put lists in order by; 0 for what is free or has no price. */
    val cents: Long = 0,
    /** Steam sells its own machines among the games. */
    val device: Boolean = false,
    /** What goes into the cart; 0 where Steam names nothing to buy. */
    val packageId: Int = 0,
)

/** A shelf of the front page; [all] is the list of the store it is the top of. */
class Shelf(val name: String, val items: List<Item>, val all: Filter)

/** What narrows a list of the store's games, in the words of the store's own search. */
data class Filter(
    val genre: Int = 0,
    /** One of the store's own price stops, or null for any price. */
    val price: String? = null,
    val sale: Boolean = false,
    /** A list the store keeps itself, such as its best sellers. */
    val list: String? = null,
    val order: String? = null,
) {
    val none get() = this == Filter()
}

/** A choice the store offers: what it is called and what is sent for it. */
class Choice<T>(val words: String, val value: T)

class Trailer(val name: String, val picture: String, val stream: String)

class Review(val words: String, val up: Boolean, val minutes: Int)

/** What the store knows that says whether a phone can run a game. */
class Needs(
    val windows: Boolean,
    val virtualReality: Boolean,
    /** The anti-cheat the store names. */
    val guard: String?,
    /** The least memory asked for, in gigabytes; null where the store's words have none. */
    val memory: Double?,
    /** The version of Direct3D asked for. */
    val directX: Int?,
)

class Product(
    val item: Item,
    val about: String,
    val screenshots: List<Pair<String, String>>,
    val developers: String,
    val publishers: String,
    val released: String,
    val genres: String,
    val requirements: String,
    val languages: String,
    val trailers: List<Trailer>,
    val needs: Needs,
)

/**
 * The store's data, for screens of the app's own. What anybody can see is asked without an account;
 * the wishlist is the account's. Not for the main thread.
 */
class StoreApi(private val context: Context, private val session: Session) {
    private val locale: Locale get() = context.resources.configuration.locales[0]

    private val language: String get() = SteamWeb.language(locale)

    /** The country whose prices the account sees; the phone's, while Steam has not said. */
    private fun country(): String {
        val prefs = context.getSharedPreferences("store", Context.MODE_PRIVATE)
        prefs.getString("country.${session.steamId}", null)?.let { return it }
        val asked = runCatching {
            val token = encode(WebSession.get(context, session).accessToken)
            val input = encode(JSONObject().put("steamid", session.steamId).toString())
            JSONObject(read("$API/IUserAccountService/GetUserCountry/v1/?access_token=$token", "input_json=$input"))
                .getJSONObject("response").getString("country")
        }.getOrNull()?.takeIf { it.length == 2 }
        if (asked != null) prefs.edit().putString("country.${session.steamId}", asked).apply()
        return asked ?: locale.country.takeIf { it.length == 2 } ?: "US"
    }

    /** The shelves of the store's front page, named by Steam. */
    fun front(): List<Shelf> {
        val reply = JSONObject(read("$STORE/api/featuredcategories?l=$language&cc=${country()}"))
        val shelves = listOf(
            "specials" to Filter(sale = true),
            "top_sellers" to Filter(list = "topsellers"),
            "new_releases" to Filter(order = "Released_DESC"),
            "coming_soon" to Filter(list = "comingsoon"),
        )
        val known = about(shelves.flatMap { reply.optJSONObject(it.first)?.optJSONArray("items").objects() }.map { it.optInt("id") })
        // 3 is for adults only, 4 is frequent nudity or sex; 1, some nudity, is in many a great game.
        // Nobody asked to see such on the front page.
        val adult = known.filter { game ->
            val marks = game.optJSONArray("content_descriptorids")
            marks != null && (0 until marks.length()).any { marks.optInt(it) == 3 || marks.optInt(it) == 4 }
        }.map { it.optInt("appid") }.toSet()
        val devices = known.filter(::hardware).map { it.optInt("appid") }.toSet()
        return shelves.mapNotNull { (key, all) ->
            val shelf = reply.optJSONObject(key) ?: return@mapNotNull null
            val items = shelf.optJSONArray("items").objects().mapNotNull(::featured).distinctBy { it.appId }
                .filterNot { it.appId in adult }
                .map { if (it.appId in devices) it.copy(device = true) else it }
            if (items.isEmpty()) null else Shelf(shelf.optString("name"), items, all)
        }
    }

    private fun about(appIds: List<Int>): List<JSONObject> = appIds.filter { it != 0 }.distinct().chunked(50).flatMap { batch ->
        val input = JSONObject()
            .put("ids", JSONArray(batch.map { JSONObject().put("appid", it) }))
            .put("context", query())
        val reply = JSONObject(read("$API/IStoreBrowseService/GetItems/v1/?input_json=${encode(input.toString())}"))
        reply.getJSONObject("response").optJSONArray("store_items").objects()
    }

    /** 10 is what Steam files hardware under; its two computers are named too, should that change. */
    private fun hardware(game: JSONObject) = game.optInt("type") == 10 || game.optInt("appid") in MACHINES

    private fun featured(game: JSONObject): Item? {
        val id = game.optInt("id")
        // Hardware and packages are sold on the shelves too, and have no page of a game.
        if (id == 0 || game.optInt("type") != 0) return null
        val currency = game.optString("currency")
        val final = game.optLong("final_price", -1)
        val discount = game.optInt("discount_percent")
        return Item(
            id,
            game.optString("name"),
            game.optString("header_image").ifEmpty { null },
            price = if (final > 0) money(final, currency) else null,
            original = if (discount > 0) money(game.optLong("original_price"), currency) else null,
            discount = discount,
            cents = final.coerceAtLeast(0),
            device = id in MACHINES,
        )
    }

    private fun money(cents: Long, currency: String): String = try {
        NumberFormat.getCurrencyInstance(locale).apply { this.currency = Currency.getInstance(currency) }.format(cents / 100.0)
    } catch (e: IllegalArgumentException) {
        "${cents / 100.0} $currency"
    }

    private fun query() = JSONObject().put("language", language).put("country_code", country())

    private fun wanted() = JSONObject().put("include_assets", true).put("include_reviews", true)

    fun search(term: String): List<Item> {
        val input = JSONObject()
            .put("context", query())
            .put("search_term", term)
            .put("max_results", 40)
            .put("data_request", wanted())
        val reply = JSONObject(read("$API/IStoreQueryService/SearchSuggestions/v1/?input_json=${encode(input.toString())}"))
        return reply.getJSONObject("response").optJSONArray("store_items").objects().mapNotNull(::listed)
    }

    /** What the store says about each of [appIds], in their order; a delisted one is left out. */
    fun items(appIds: List<Int>): List<Item> {
        val found = HashMap<Int, Item>()
        for (batch in appIds.chunked(50)) {
            val input = JSONObject()
                .put("ids", JSONArray(batch.map { JSONObject().put("appid", it) }))
                .put("context", query())
                .put("data_request", wanted())
            val reply = JSONObject(read("$API/IStoreBrowseService/GetItems/v1/?input_json=${encode(input.toString())}"))
            reply.getJSONObject("response").optJSONArray("store_items").objects().mapNotNull(::listed)
                .forEach { found[it.appId] = it }
        }
        return appIds.mapNotNull(found::get)
    }

    private fun listed(game: JSONObject): Item? {
        val id = game.optInt("appid")
        val name = game.optString("name")
        if (id == 0 || name.isEmpty()) return null
        val assets = game.optJSONObject("assets")
        val header = assets?.optString("header").orEmpty()
        val format = assets?.optString("asset_url_format").orEmpty()
        val buy = game.optJSONObject("best_purchase_option")
        return Item(
            id,
            name,
            if (header.isEmpty() || format.isEmpty()) null else ART + format.replace("\${FILENAME}", header),
            price = buy?.optString("formatted_final_price")?.ifEmpty { null },
            original = buy?.optString("formatted_original_price")?.ifEmpty { null },
            discount = buy?.optInt("discount_pct") ?: 0,
            free = game.optBoolean("is_free"),
            review = game.optJSONObject("reviews")?.optJSONObject("summary_filtered")?.let {
                val label = it.optString("review_score_label")
                if (label.isEmpty()) null else "$label · ${it.optInt("percent_positive")} %"
            },
            cents = buy?.optLong("final_price_in_cents") ?: 0,
            device = hardware(game),
            packageId = buy?.optInt("packageid") ?: 0,
        )
    }

    /**
     * A page of the store's own search, which narrows by genre and price as the website does. It
     * answers with a piece of a web page, out of which only the games' numbers are taken. The second
     * of the pair says whether there is more.
     */
    fun browse(term: String, filter: Filter, start: Int): Pair<List<Item>, Boolean> {
        val address = StringBuilder("$STORE/search/results/?query&infinite=1&category1=998&start=$start&count=$PAGE")
            .append("&l=$language&cc=${country()}")
        if (term.isNotEmpty()) address.append("&term=${encode(term)}")
        if (filter.genre != 0) address.append("&tags=${filter.genre}")
        filter.price?.let { address.append("&maxprice=${encode(it)}") }
        if (filter.sale) address.append("&specials=1")
        filter.list?.let { address.append("&filter=$it") }
        filter.order?.let { address.append("&sort_by=$it") }
        val reply = JSONObject(read(address.toString()))
        // Packages of several games list them with commas, and are left out: they have no page of a game.
        val ids = Regex("data-ds-appid=\"(\\d+)\"").findAll(reply.optString("results_html"))
            .map { it.groupValues[1].toInt() }.toList().distinct()
        return items(ids) to (start + PAGE < reply.optInt("total_count"))
    }

    private var prices: List<Choice<String?>> = emptyList()

    /** The prices the store's search offers in the account's money, in the store's own words. */
    fun prices(): List<Choice<String?>> {
        if (prices.isNotEmpty()) return prices
        val page = read("$STORE/search/?l=$language&cc=${country()}")
        val stops = Regex("rgPriceStopData = (\\[.*?\\]);").find(page)?.groupValues?.get(1)
            ?: throw IOException("The store names no prices")
        return JSONArray(stops).objects().map {
            Choice(it.optString("label"), if (it.isNull("price")) null else it.optString("price"))
        }.also { prices = it }
    }

    private var genres: List<Choice<Int>> = emptyList()

    /** The kinds of games, named by Steam. */
    fun genres(): List<Choice<Int>> {
        if (genres.isNotEmpty()) return genres
        val names = JSONArray(read("$STORE/tagdata/populartags/$language")).objects()
            .associate { it.optInt("tagid") to it.optString("name") }
        return GENRES.mapNotNull { id -> names[id]?.let { Choice(it, id) } }.also { genres = it }
    }

    /** A few reviews, the ones others found most helpful: in the app's language, or else in English. */
    fun reviews(appId: Int): List<Review> {
        fun ask(language: String): List<Review> {
            val query = "$appId?json=1&filter=summary&language=$language&purchase_type=all&review_type=all&num_per_page=$REVIEWS"
            // The documented address, and the one the store's own page reads when that one sends elsewhere.
            val text = runCatching { read("$STORE/appreviews/$query") }.getOrElse { read("$STORE/ajaxappreviews/$query") }
            return JSONObject(text).optJSONArray("reviews").objects().mapNotNull {
                val words = it.optString("review").replace(MARKUP, "").trim()
                if (words.isEmpty()) null else Review(
                    words, it.optBoolean("voted_up"), it.optJSONObject("author")?.optInt("playtime_forever") ?: 0,
                )
            }.take(REVIEWS)
        }
        return ask(language).ifEmpty { if (language == "english") emptyList() else ask("english") }
    }

    /** What is in the account's cart: the numbers of the packages and bundles, one for each thing in it. */
    fun cart(): List<Int> = lines(JSONObject(read(cartAddress("GetCart") + "&input_json=${encode(wantedCart().toString())}")))

    /** Puts a package into the cart, and returns what is in it then. */
    fun addToCart(packageId: Int): List<Int> {
        val input = wantedCart().put("items", JSONArray().put(JSONObject().put("packageid", packageId)))
        val reply = JSONObject(read(cartAddress("AddItemsToCart"), "input_json=${encode(input.toString())}"))
        return lines(reply).also { if (packageId !in it) throw IOException("The store did not take it") }
    }

    private fun wantedCart() = JSONObject().put("user_country", country())

    private fun cartAddress(method: String) =
        "$API/IAccountCartService/$method/v1/?access_token=" + encode(WebSession.get(context, session).accessToken)

    private fun lines(reply: JSONObject): List<Int> =
        reply.getJSONObject("response").optJSONObject("cart")?.optJSONArray("line_items").objects()
            .map { it.optInt("packageid").takeIf { id -> id != 0 } ?: it.optInt("bundleid") }

    fun product(appId: Int): Product {
        val reply = JSONObject(read("$STORE/api/appdetails?appids=$appId&l=$language&cc=${country()}"))
        val data = reply.optJSONObject(appId.toString())?.optJSONObject("data")
            ?: throw IOException("The store has no page for this game")
        val price = data.optJSONObject("price_overview")
        val discount = price?.optInt("discount_percent") ?: 0
        val brief = runCatching { items(listOf(appId)).firstOrNull() }.getOrNull()
        val item = Item(
            appId,
            data.optString("name"),
            data.optString("header_image").ifEmpty { brief?.image },
            price = price?.optString("final_formatted")?.ifEmpty { null },
            original = if (discount > 0) price?.optString("initial_formatted")?.ifEmpty { null } else null,
            discount = discount,
            free = data.optBoolean("is_free"),
            review = brief?.review,
            device = data.optString("type") == "hardware",
            // What the store's page offers first, and what its list of games says where the page is silent.
            packageId = data.optJSONArray("package_groups").objects().firstOrNull { it.optString("name") == "default" }
                ?.optJSONArray("subs").objects().firstOrNull()?.optInt("packageid") ?: brief?.packageId ?: 0,
        )
        fun words(key: String) = data.optJSONArray(key).let { list ->
            if (list == null) "" else (0 until list.length()).joinToString(", ") { list.optString(it) }
        }
        return Product(
            item,
            about = data.optString("short_description"),
            screenshots = data.optJSONArray("screenshots").objects()
                .map { it.optString("path_thumbnail") to it.optString("path_full") },
            developers = words("developers"),
            publishers = words("publishers"),
            released = data.optJSONObject("release_date")?.optString("date").orEmpty(),
            genres = data.optJSONArray("genres").objects().joinToString(", ") { it.optString("description") },
            requirements = data.optJSONObject("pc_requirements")?.let {
                it.optString("minimum") + it.optString("recommended")
            }.orEmpty(),
            languages = data.optString("supported_languages"),
            trailers = data.optJSONArray("movies").objects().mapNotNull {
                val stream = it.optString("hls_h264").ifEmpty { it.optJSONObject("mp4")?.optString("max").orEmpty() }
                if (stream.isEmpty()) null else Trailer(
                    it.optString("name"), it.optString("thumbnail"), stream.replaceFirst("http://", "https://"),
                )
            },
            needs = needs(appId, data),
        )
    }

    /** Read from the store's English words, whose shape is known; [shown] is the game in the app's language. */
    private fun needs(appId: Int, shown: JSONObject): Needs {
        val data = if (language == "english") shown else runCatching {
            JSONObject(read("$STORE/api/appdetails?appids=$appId&l=english&filters=basic,platforms,categories"))
                .getJSONObject(appId.toString()).getJSONObject("data")
        }.getOrDefault(JSONObject())
        val marks = shown.optJSONArray("categories").objects().map { it.optInt("id") }
        val notices = shown.optString("drm_notice") + " " + shown.optString("ext_user_account_notice")
        val least = data.optJSONObject("pc_requirements")?.optString("minimum").orEmpty().replace(Regex("<[^>]+>"), " ")
        val memory = Regex("Memory:\\s*(\\d+(?:\\.\\d+)?)\\s*(GB|MB)").find(least)?.destructured?.let { (number, unit) ->
            if (unit == "GB") number.toDouble() else number.toDouble() / 1024
        }
        return Needs(
            windows = shown.optJSONObject("platforms")?.optBoolean("windows", true) ?: true,
            virtualReality = VR_ONLY in marks,
            guard = GUARDS.firstOrNull { notices.contains(it, ignoreCase = true) } ?: "Valve Anti-Cheat".takeIf { VAC in marks },
            memory = memory,
            directX = Regex("DirectX:\\s*Version\\s*(\\d+)").find(least)?.groupValues?.get(1)?.toInt(),
        )
    }

    /** The games the account wishes for, the most wished first. */
    fun wishlistIds(): List<Int> {
        val token = runCatching { "&access_token=" + encode(WebSession.get(context, session).accessToken) }.getOrDefault("")
        val reply = JSONObject(read("$API/IWishlistService/GetWishlist/v1/?steamid=${session.steamId}$token"))
        return reply.getJSONObject("response").optJSONArray("items").objects()
            .sortedBy { it.optInt("priority").takeIf { p -> p > 0 } ?: Int.MAX_VALUE }
            .map { it.optInt("appid") }
    }

    /** Puts a game on the wishlist or takes it off, as the button on the store's page does. */
    fun wish(appId: Int, on: Boolean) {
        SteamWeb.applyCookies(WebSession.get(context, session))
        val cookies = CookieManager.getInstance().getCookie(STORE).orEmpty()
        val id = cookies.split("; ").firstOrNull { it.startsWith("sessionid=") }?.substringAfter('=')
            ?: throw IOException("No session with the store")
        val address = "$STORE/api/${if (on) "addtowishlist" else "removefromwishlist"}"
        val reply = JSONObject(read(address, "sessionid=${encode(id)}&appid=$appId", cookies))
        if (!reply.optBoolean("success")) throw IOException("The store refused")
    }

    /** The address may carry a token, so it is in no error. */
    private fun read(address: String, form: String? = null, cookies: String? = null): String {
        val connection = URL(address).openConnection() as HttpURLConnection
        var done = false
        try {
            connection.connectTimeout = 15_000
            connection.readTimeout = 20_000
            connection.instanceFollowRedirects = false
            cookies?.let { connection.setRequestProperty("Cookie", it) }
            if (form != null) {
                connection.requestMethod = "POST"
                connection.doOutput = true
                connection.setRequestProperty("Content-Type", "application/x-www-form-urlencoded")
                connection.setRequestProperty("Origin", STORE)
                connection.outputStream.use { it.write(form.toByteArray()) }
            }
            if (connection.responseCode != 200) throw IOException("HTTP ${connection.responseCode}")
            val text = connection.inputStream.bufferedReader().use { it.readText() }
            done = true
            return text
        } finally {
            if (!done) connection.disconnect()
        }
    }

    private fun encode(text: String) = URLEncoder.encode(text, "UTF-8")

    private fun JSONArray?.objects(): List<JSONObject> =
        if (this == null) emptyList() else (0 until length()).mapNotNull { optJSONObject(it) }

    companion object {
        /** How many games one page of [browse] has. */
        const val PAGE = 40

        private const val API = "https://api.steampowered.com"
        private const val STORE = "https://store.steampowered.com"
        private const val ART = "https://shared.steamstatic.com/store_item_assets/"
        private const val REVIEWS = 4
        private const val VAC = 8
        private const val VR_ONLY = 54

        /** Steam Deck and Steam Machine. */
        private val MACHINES = setOf(1675200, 4165910)

        /** Action, adventure, role playing, strategy, simulation, sports, racing, shooters, platformers, puzzles, horror, indie, casual. */
        private val GENRES = listOf(19, 21, 122, 9, 599, 701, 699, 1774, 1625, 1664, 1667, 492, 597)

        private val GUARDS = listOf("Easy Anti-Cheat", "EasyAntiCheat", "BattlEye", "EA AntiCheat", "nProtect GameGuard", "XIGNCODE", "RICOCHET")

        /** The marks Steam's reviews are written with. */
        private val MARKUP = Regex("\\[/?(h\\d|b|i|u|strike|spoiler|noparse|url|list|olist|quote|code|hr|table|tr|th|td|\\*)(=[^\\]]*)?\\]")
    }
}
