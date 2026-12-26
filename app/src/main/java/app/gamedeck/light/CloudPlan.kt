package app.gamedeck.light

/** A save as it is on the phone or in Steam's cloud. [time] is in Unix seconds. */
class Save(val sha: String, val size: Long, val time: Long)

/**
 * What to do with one save. [keep]: both have changed, so the player says which gives way, and that one
 * is put aside first.
 */
class Step(val name: String, val act: Act, val keep: Boolean = false) {
    enum class Act { FETCH, DROP_HERE, SEND, DROP_THERE }
}

/**
 * Brings the saves on the phone and in Steam's cloud together. [before] is what both had after the
 * last time, so it is plain which side has changed. Where both have, the step is marked with [Step.keep]
 * and names the newer one, which [SaveSync] does not do before the player has chosen.
 */
fun planSaves(here: Map<String, Save>, there: Map<String, Save>, before: Map<String, String>): List<Step> {
    val steps = ArrayList<Step>()
    for (name in (here.keys + there.keys).sorted()) {
        val mine = here[name]
        val theirs = there[name]
        val old = before[name]
        if (mine?.sha == theirs?.sha) continue
        val changedHere = mine?.sha != old
        val changedThere = theirs?.sha != old
        steps += when {
            !changedHere -> Step(name, if (theirs != null) Step.Act.FETCH else Step.Act.DROP_HERE)
            !changedThere -> Step(name, if (mine != null) Step.Act.SEND else Step.Act.DROP_THERE)
            // A save that is there says more than one that is gone.
            mine == null -> Step(name, Step.Act.FETCH)
            theirs == null -> Step(name, Step.Act.SEND)
            theirs.time > mine.time -> Step(name, Step.Act.FETCH, keep = true)
            else -> Step(name, Step.Act.SEND, keep = true)
        }
    }
    return steps
}
