package app.gamedeck.steam

import android.net.Uri

/**
 * A message as it is shown: Steam writes stickers, pictures and faces into the text as marks. Only
 * Steam's own addresses are fetched by themselves; any other stays a link to press.
 */
class Rich(
    val text: String,
    val picture: String? = null,
    val small: Boolean = false,
    val name: String? = null,
    val invite: Invite? = null,
) {
    companion object {
        private const val ECONOMY = "https://community.akamai.steamstatic.com/economy"

        // Sent live, a sticker comes as a command.
        private val STICKER = Regex("""\[sticker\s+type="([^"]+)"[^\]]*\](?:\[/sticker\])?|^/sticker (.+)$""")
        private val FACE = Regex("""\[emoticon\]([A-Za-z0-9_]+)\[/emoticon\]|\u02D0([A-Za-z0-9_]+)\u02D0""")
        private val IMAGE = Regex("""\[img\s+src=([^\]\s]+)[^\]]*\](?:\[/img\])?|\[img\]([^\[]+)\[/img\]""")
        private val UPLOAD = Regex("""https://(?:images\.steamusercontent\.com|steamuserimages-a\.akamaihd\.net)/ugc/[^\s\[\]]+""")
        private val ADDRESS = Regex("""\[url=([^\]]+)\]([^\[]*)\[/url\]""")
        private val STEAMS = Regex("""https://[^/]*(?:steamusercontent\.com|steamstatic\.com|steamuserimages-a\.akamaihd\.net)/.*""")

        // An invitation into a game, as Steam writes it into a conversation.
        private val INVITE = Regex("""\[(?:lobby|game)invite\b([^\]]*)\](?:\[/(?:lobby|game)invite\])?""")
        private val MARK = Regex("""(\w+)="?([^"\]]*?)"?(?=\s+\w+=|\s*$)""")

        private fun invitation(marks: String): Invite? {
            val told = MARK.findAll(marks.trim()).associate { it.groupValues[1].lowercase() to it.groupValues[2] }
            val appId = told["appid"]?.toIntOrNull() ?: return null
            val lobby = (told["lobbyid"] ?: told["lobbysteamid"])?.toLongOrNull()
            return Invite(appId, told["connect"]?.ifEmpty { null } ?: lobby?.let { "+connect_lobby $it" })
        }

        fun of(message: String): Rich {
            val whole = message.trim()
            INVITE.find(whole)?.let { found ->
                invitation(found.groupValues[1])?.let { return Rich(whole.removeRange(found.range).trim(), invite = it) }
            }
            STICKER.find(whole)?.let {
                val name = it.groupValues[1].ifEmpty { it.groupValues[2] }
                return Rich(whole.removeRange(it.range).trim(), "$ECONOMY/sticker/${Uri.encode(name)}", name = name)
            }
            FACE.matchEntire(whole)?.let {
                val name = it.groupValues[1].ifEmpty { it.groupValues[2] }
                return Rich("", "$ECONOMY/emoticonlarge/$name", small = true, name = name)
            }
            val words = ADDRESS.replace(whole) {
                val (address, label) = it.destructured
                if (label.isBlank() || label == address) address else "$label $address"
            }
            val marked = IMAGE.find(words)
            val address = marked?.let { it.groupValues[1].ifEmpty { it.groupValues[2] } }
                ?: UPLOAD.find(words)?.value
            if (address == null || !STEAMS.matches(address)) return Rich(named(words))
            return Rich(named(words.removeRange((marked?.range ?: UPLOAD.find(words)!!.range)).trim()), address)
        }

        /** A face among words is shown by its name. */
        private fun named(words: String) = FACE.replace(words) { ":${it.groupValues[1].ifEmpty { it.groupValues[2] }}:" }
    }
}
