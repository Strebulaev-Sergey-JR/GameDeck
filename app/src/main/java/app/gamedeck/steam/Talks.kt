package app.gamedeck.steam

import android.net.Uri

/** One conversation: with a friend, or in one channel ([room]) of the group [id]. */
data class Peer(val id: Long, val room: Long = 0) {
    val group get() = room != 0L
}

/** An invitation into a game: which one, and what it is started with to get there. */
data class Invite(val appId: Int, val connect: String?)

/** How one of the player's own messages is doing on its way out. */
enum class Delivery { SENT, SENDING, FAILED }

/** What the others see the player as, while the chat is connected. */
enum class Status { ONLINE, AWAY, INVISIBLE }

data class Message(
    val mine: Boolean,
    val text: String,
    val time: Long,
    /** Tells apart messages of one second. */
    val ordinal: Int = 0,
    /** Who wrote it, in a group. */
    val from: String? = null,
    val delivery: Delivery = Delivery.SENT,
    val invite: Invite? = null,
    /** A picture of the player's that is on its way. */
    val photo: Uri? = null,
)

data class Friend(
    val id: Long,
    val name: String,
    val avatar: String?,
    val online: Boolean,
    val away: Boolean,
    val game: String?,
    val unread: Int,
    val appId: Int = 0,
    /** What their game is started with to be in it with them, where they let others in. */
    val join: String? = null,
    val last: String? = null,
    val lastTime: Long = 0,
)

class Room(val id: Long, val name: String)

data class Group(
    val id: Long,
    val name: String,
    val avatar: String?,
    val rooms: List<Room>,
    val unread: Int = 0,
    val last: String? = null,
    val lastTime: Long = 0,
)

class Roster(val friends: List<Friend>, val groups: List<Group>, val requests: Int)

/** What the chat's screens need. Answers come on the main thread. */
interface Talks {
    /** The conversation on screen. */
    var reading: Peer?
    var changed: () -> Unit
    var status: Status

    /** Connects and learns what is unread, so that it can be shown before the chat is opened. */
    fun start()
    fun close()

    fun friends(done: (Result<Roster>) -> Unit)

    /** What is known of a friend since [friends] last answered. */
    fun friend(id: Long): Friend?
    fun history(peer: Peer, done: (Result<Unit>) -> Unit)

    /** Fetches what was written before what is there, while [hasOlder] says there is more. */
    fun older(peer: Peer, done: (Result<Unit>) -> Unit)
    fun hasOlder(peer: Peer): Boolean
    fun talk(peer: Peer): List<Message>
    fun read(peer: Peer)
    fun unread(): Int
    fun send(peer: Peer, text: String)
    fun photo(peer: Peer, picture: Uri)

    /** Sends again what failed. */
    fun retry(peer: Peer, message: Message)

    /** The player is writing: the friend is told. */
    fun typing(peer: Peer)

    /** Whether the friend is writing. */
    fun writing(peer: Peer): Boolean

    /** Asks a friend into the game the account is in; false if it is in none that can be joined. */
    fun invite(friend: Long, done: (Result<Boolean>) -> Unit)
    fun remove(friend: Long, done: (Result<Unit>) -> Unit)

    /** The names of the account's stickers. */
    fun stickers(done: (Result<List<String>>) -> Unit)
    fun muted(friend: Long): Boolean
    fun mute(friend: Long, on: Boolean)
}

/** A sticker as Steam's own chat sends it. */
fun stickerMessage(name: String) = "[sticker type=\"$name\" limit=\"0\"][/sticker]"
