package app.gamedeck.steam

import android.app.Activity
import android.app.Dialog
import android.graphics.Color
import android.net.Uri
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.widget.FrameLayout
import android.widget.ImageButton
import android.widget.ImageView
import android.widget.ProgressBar
import android.widget.TextView
import android.widget.VideoView
import app.gamedeck.Images
import app.gamedeck.R
import app.gamedeck.px
import app.gamedeck.toast
import kotlin.math.abs

/** A game's pictures and videos over the whole screen. */
object Media {
    private fun show(activity: Activity, content: View): Dialog {
        val dialog = Dialog(activity, android.R.style.Theme_Material_NoActionBar_Fullscreen)
        dialog.setContentView(content)
        dialog.show()
        dialog.window?.insetsController?.apply {
            systemBarsBehavior = WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            hide(WindowInsets.Type.systemBars())
        }
        return dialog
    }

    /** The screenshots from [first] on: a swipe goes through them, a touch closes. */
    fun gallery(activity: Activity, images: Images, pictures: List<String>, first: Int) {
        val picture = ImageView(activity)
        val count = TextView(activity).apply {
            setTextColor(Color.WHITE)
            textSize = 13f
            setShadowLayer(4f, 0f, 0f, Color.BLACK)
        }
        val frame = FrameLayout(activity).apply {
            setBackgroundColor(Color.BLACK)
            addView(picture, -1, -1)
            addView(count, FrameLayout.LayoutParams(-2, -2, Gravity.BOTTOM or Gravity.CENTER_HORIZONTAL).apply { bottomMargin = px(12) })
        }
        val dialog = show(activity, frame)
        var at = first
        fun turn(to: Int) {
            at = to.coerceIn(pictures.indices)
            images.picture(picture, pictures[at])
            count.text = "${at + 1} / ${pictures.size}"
        }
        turn(first)
        var from = 0f
        frame.setOnTouchListener { view, event ->
            when (event.actionMasked) {
                MotionEvent.ACTION_DOWN -> from = event.x
                MotionEvent.ACTION_UP -> {
                    val across = event.x - from
                    if (abs(across) > view.px(48)) turn(if (across < 0) at + 1 else at - 1) else dialog.dismiss()
                }
            }
            true
        }
    }

    /** A trailer: a touch holds it and lets it go on. */
    fun play(activity: Activity, trailer: Trailer) {
        val video = VideoView(activity)
        val wait = ProgressBar(activity)
        val paused = ImageView(activity).apply {
            setImageResource(R.drawable.ic_play)
            setBackgroundResource(R.drawable.bg_circle)
            setPadding(px(14), px(14), px(14), px(14))
            visibility = View.GONE
        }
        val close = ImageButton(activity, null, 0, R.style.Round).apply { setImageResource(R.drawable.ic_back) }
        close.contentDescription = activity.getString(R.string.back)
        val frame = FrameLayout(activity).apply {
            setBackgroundColor(Color.BLACK)
            addView(video, FrameLayout.LayoutParams(-1, -1, Gravity.CENTER))
            addView(wait, FrameLayout.LayoutParams(-2, -2, Gravity.CENTER))
            addView(paused, FrameLayout.LayoutParams(px(64), px(64), Gravity.CENTER))
            addView(close, FrameLayout.LayoutParams(px(40), px(40), Gravity.TOP or Gravity.START).apply { setMargins(px(12), px(12), 0, 0) })
        }
        val dialog = show(activity, frame)
        close.setOnClickListener { dialog.dismiss() }
        dialog.setOnDismissListener { video.stopPlayback() }
        frame.setOnClickListener {
            if (video.isPlaying) video.pause() else video.start()
            paused.visibility = if (paused.visibility == View.VISIBLE) View.GONE else View.VISIBLE
        }
        video.setOnPreparedListener {
            wait.visibility = View.GONE
            video.start()
        }
        video.setOnCompletionListener { dialog.dismiss() }
        video.setOnErrorListener { _, _, _ ->
            dialog.dismiss()
            activity.toast(R.string.video_failed)
            true
        }
        video.setVideoURI(Uri.parse(trailer.stream))
    }
}
