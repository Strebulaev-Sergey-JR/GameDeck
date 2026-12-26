package app.gamedeck.steam

import android.content.Context
import android.media.AudioManager
import android.text.format.DateUtils
import android.view.LayoutInflater
import android.view.View
import android.view.ViewGroup
import android.widget.SeekBar
import android.widget.TextView
import app.gamedeck.R

/**
 * The app's own screen of a talk: who with and for how long, the microphone, the speaker, the end,
 * and how loud the friend and the game are, each by Android's own volume for it. [page] shows
 * Steam's page of the talk where there is one; [over] is told once the talk has ended.
 */
class CallView(parent: ViewGroup, page: (() -> Unit)? = null, private val over: () -> Unit) {
    private val context: Context = parent.context
    val view: View = LayoutInflater.from(context).inflate(R.layout.view_call, parent, false)
    private val audio = context.getSystemService(AudioManager::class.java)
    private val name: TextView = view.findViewById(R.id.call_name)
    private val time: TextView = view.findViewById(R.id.call_time)
    private val microphone: TextView = view.findViewById(R.id.call_microphone)
    private val speaker: TextView = view.findViewById(R.id.call_speaker)
    private val voice: SeekBar = view.findViewById(R.id.call_voice_volume)
    private val game: SeekBar = view.findViewById(R.id.call_game_volume)

    /** Whether the talk has been seen going on, and how long it has been waited for. */
    private var seen = false
    private var waited = 0

    private val tick = object : Runnable {
        override fun run() {
            show()
            view.postDelayed(this, EVERY)
        }
    }

    init {
        microphone.setOnClickListener { Voice.toggleMicrophone(context) }
        speaker.setOnClickListener { Voice.toggleSpeaker(context) }
        view.findViewById<View>(R.id.call_end).setOnClickListener { Voice.leave(context) }
        view.findViewById<View>(R.id.call_page).apply {
            visibility = if (page == null) View.GONE else View.VISIBLE
            setOnClickListener { page?.invoke() }
        }
        slider(voice, AudioManager.STREAM_VOICE_CALL)
        slider(game, AudioManager.STREAM_MUSIC)
        view.addOnAttachStateChangeListener(object : View.OnAttachStateChangeListener {
            override fun onViewAttachedToWindow(v: View) {
                tick.run()
            }

            override fun onViewDetachedFromWindow(v: View) {
                view.removeCallbacks(tick)
            }
        })
    }

    private fun slider(bar: SeekBar, stream: Int) {
        bar.min = audio.getStreamMinVolume(stream)
        bar.max = audio.getStreamMaxVolume(stream)
        bar.progress = audio.getStreamVolume(stream)
        bar.setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
            override fun onProgressChanged(seekBar: SeekBar, progress: Int, fromUser: Boolean) {
                if (fromUser) audio.setStreamVolume(stream, progress, 0)
            }

            override fun onStartTrackingTouch(seekBar: SeekBar) {}

            override fun onStopTrackingTouch(seekBar: SeekBar) {}
        })
    }

    private fun show() {
        // The phone's own volume keys move these too.
        if (!voice.isPressed) voice.progress = audio.getStreamVolume(AudioManager.STREAM_VOICE_CALL)
        if (!game.isPressed) game.progress = audio.getStreamVolume(AudioManager.STREAM_MUSIC)
        val talk = Voice.current(context)
        if (talk == null) {
            // A call just made takes a moment to be there.
            if (seen || ++waited > PATIENCE) {
                view.removeCallbacks(tick)
                over()
            }
            return
        }
        seen = true
        name.text = talk.name ?: context.getString(R.string.steam_voice_title)
        time.text = if (talk.since == 0L) {
            context.getString(R.string.call_calling)
        } else {
            DateUtils.formatElapsedTime((System.currentTimeMillis() - talk.since) / 1000)
        }
        microphone.isSelected = !talk.muted
        microphone.setText(if (talk.muted) R.string.call_mic_off else R.string.call_mic)
        speaker.isSelected = Voice.speaker(context)
    }

    private companion object {
        const val EVERY = 500L
        const val PATIENCE = 20
    }
}
