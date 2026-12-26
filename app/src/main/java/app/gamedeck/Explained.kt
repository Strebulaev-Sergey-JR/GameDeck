package app.gamedeck

import java.io.IOException

/** A failure whose words are the player's own language and say what to do, so they are shown as they are. */
open class Explained(message: String, cause: Throwable? = null) : IOException(message, cause)
