package app.gamedeck

import android.net.Uri
import app.gamedeck.steam.Delivery
import app.gamedeck.steam.Friend
import app.gamedeck.steam.Group
import app.gamedeck.steam.Message
import app.gamedeck.steam.Peer
import app.gamedeck.steam.Room
import app.gamedeck.steam.Roster
import app.gamedeck.steam.Status
import app.gamedeck.steam.Talks

/** Test builds only: friends and a conversation that are nobody's, to take pictures of the chat. */
class DemoTalks : Talks {
    override var reading: Peer? = null
    override var changed: () -> Unit = {}
    override var status = Status.ONLINE

    private var unread = 2
    private val now = System.currentTimeMillis() / 1000
    private val messages = mutableListOf(
        Message(false, "Are you playing tonight?", now - 90_000),
        Message(true, "Yes, after nine", now - 89_000),
        Message(false, "Then Portal 2, the second chapter. I have a long message here to see how it wraps on a narrow screen.", now - 120),
        Message(false, "[sticker type=\"Happy Painter\" limit=\"0\"][/sticker]", now - 100),
        Message(false, "Look: https://store.steampowered.com/app/620/", now - 90),
        Message(false, "[lobbyinvite appid=\"620\" lobbyid=\"1\"][/lobbyinvite]", now - 80, invite = app.gamedeck.steam.Invite(620, null)),
        Message(true, "This one did not leave", now - 10, delivery = Delivery.FAILED),
    )

    override fun start() {}

    override fun friends(done: (Result<Roster>) -> Unit) = done(
        Result.success(
            Roster(
                listOf(
                    Friend(1, "Alex", null, online = true, away = false, game = null, unread = unread, last = "Look", lastTime = now - 90),
                    Friend(2, "Mira", null, online = true, away = false, game = "Hollow Knight", unread = 0),
                    Friend(3, "A friend with a very long name that does not fit", null, online = true, away = true, game = null, unread = 0),
                    Friend(4, "Sam", null, online = false, away = false, game = null, unread = 0),
                ),
                listOf(Group(5, "Weekend players", null, listOf(Room(1, "")), last = "Who is in?", lastTime = now - 3_600)),
                requests = 1,
            ),
        ),
    )

    override fun friend(id: Long): Friend? = null

    override fun history(peer: Peer, done: (Result<Unit>) -> Unit) = done(Result.success(Unit))

    override fun older(peer: Peer, done: (Result<Unit>) -> Unit) = done(Result.success(Unit))

    override fun hasOlder(peer: Peer) = false

    override fun talk(peer: Peer): List<Message> = messages.toList()

    override fun read(peer: Peer) {
        unread = 0
    }

    override fun unread() = unread

    override fun send(peer: Peer, text: String) {
        messages += Message(true, text, now)
        changed()
    }

    override fun photo(peer: Peer, picture: Uri) {}

    override fun retry(peer: Peer, message: Message) {}

    override fun typing(peer: Peer) {}

    override fun writing(peer: Peer) = false

    override fun invite(friend: Long, done: (Result<Boolean>) -> Unit) = done(Result.success(false))

    override fun remove(friend: Long, done: (Result<Unit>) -> Unit) = done(Result.success(Unit))

    override fun stickers(done: (Result<List<String>>) -> Unit) = done(Result.success(emptyList()))

    override fun muted(friend: Long) = false

    override fun mute(friend: Long, on: Boolean) {}

    override fun close() {}
}
