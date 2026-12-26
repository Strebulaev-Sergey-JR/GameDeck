package app.gamedeck.steam

import android.app.Activity
import android.app.AlertDialog
import android.app.Dialog
import android.content.ContentValues
import android.os.Environment
import android.provider.MediaStore
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.BaseAdapter
import android.widget.Button
import android.widget.FrameLayout
import android.widget.GridView
import android.widget.ImageView
import app.gamedeck.Images
import app.gamedeck.R
import app.gamedeck.px
import app.gamedeck.showFullscreen
import app.gamedeck.toast
import java.net.HttpURLConnection
import java.net.URL
import kotlin.concurrent.thread

/** A picture of a conversation over the whole screen; a tap closes it. */
fun showLarge(activity: Activity, images: Images, address: String) {
    val dialog = Dialog(activity, android.R.style.Theme_Black_NoTitleBar_Fullscreen)
    val picture = ImageView(activity).apply {
        scaleType = ImageView.ScaleType.FIT_CENTER
        contentDescription = activity.getString(R.string.close)
        setOnClickListener { dialog.dismiss() }
    }
    images.plain(picture, address, LARGEST)
    val save = Button(activity, null, 0, R.style.Secondary).apply {
        setText(R.string.chat_save)
        setOnClickListener { save(activity, address) }
    }
    dialog.setContentView(
        FrameLayout(activity).apply {
            addView(picture, -1, -1)
            addView(
                save,
                FrameLayout.LayoutParams(-2, px(48), Gravity.BOTTOM or Gravity.CENTER_HORIZONTAL).apply { bottomMargin = px(24) },
            )
        },
    )
    dialog.show()
}

/** Puts a picture among the phone's own. */
private fun save(activity: Activity, address: String) {
    val app = activity.applicationContext
    thread {
        val saved = runCatching {
            val connection = URL(address).openConnection() as HttpURLConnection
            connection.connectTimeout = 15_000
            connection.readTimeout = 20_000
            check(connection.responseCode == 200)
            val type = connection.contentType?.takeIf { it.startsWith("image/") } ?: "image/jpeg"
            val values = ContentValues().apply {
                put(MediaStore.Images.Media.DISPLAY_NAME, "deviant-${System.currentTimeMillis()}.${type.substringAfter('/')}")
                put(MediaStore.Images.Media.MIME_TYPE, type)
                put(MediaStore.Images.Media.RELATIVE_PATH, "${Environment.DIRECTORY_PICTURES}/Deviant")
            }
            val into = app.contentResolver.insert(MediaStore.Images.Media.EXTERNAL_CONTENT_URI, values)!!
            try {
                app.contentResolver.openOutputStream(into)!!.use { out -> connection.inputStream.use { it.copyTo(out) } }
            } catch (e: Exception) {
                app.contentResolver.delete(into, null, null)
                throw e
            }
        }
        activity.runOnUiThread { activity.toast(if (saved.isSuccess) R.string.chat_saved else R.string.chat_not_saved) }
    }
}

/** The account's stickers, to choose one from. */
fun pickSticker(activity: Activity, images: Images, names: List<String>, chosen: (String) -> Unit) {
    val grid = GridView(activity).apply {
        numColumns = GridView.AUTO_FIT
        columnWidth = px(88)
        stretchMode = GridView.STRETCH_COLUMN_WIDTH
        verticalSpacing = px(8)
        setPadding(px(12), px(12), px(12), px(12))
    }
    grid.adapter = object : BaseAdapter() {
        override fun getCount() = names.size
        override fun getItem(position: Int) = names[position]
        override fun getItemId(position: Int) = position.toLong()
        override fun getView(position: Int, recycled: View?, parent: ViewGroup): View {
            val view = recycled as ImageView? ?: ImageView(activity).apply {
                scaleType = ImageView.ScaleType.FIT_CENTER
                layoutParams = android.widget.AbsListView.LayoutParams(-1, px(88))
            }
            view.contentDescription = names[position]
            Rich.of(stickerMessage(names[position])).picture?.let { images.plain(view, it, view.px(88)) }
            return view
        }
    }
    val dialog = AlertDialog.Builder(activity).setView(grid).setNegativeButton(android.R.string.cancel, null).showFullscreen()
    grid.setOnItemClickListener { _, _, position, _ ->
        dialog.dismiss()
        chosen(names[position])
    }
}

private const val LARGEST = 2048
