package app.gamedeck

import android.Manifest
import android.app.Activity
import android.content.ActivityNotFoundException
import android.content.Intent
import android.content.pm.PackageManager
import android.net.Uri
import android.os.Build
import android.webkit.PermissionRequest
import android.webkit.ValueCallback
import android.webkit.WebChromeClient
import android.webkit.WebView

/**
 * What Steam's pages ask the phone for: a file to send, and the microphone to talk into. The answers
 * come back to the activity, which passes them on here.
 */
class WebAsks(private val activity: Activity, private val heard: () -> Unit) {
    private var file: ValueCallback<Array<Uri>>? = null
    private var microphone: PermissionRequest? = null

    fun chrome() = object : WebChromeClient() {
        override fun onShowFileChooser(view: WebView, answer: ValueCallback<Array<Uri>>, params: FileChooserParams): Boolean {
            file?.onReceiveValue(null)
            file = answer
            try {
                activity.startActivityForResult(params.createIntent(), FILE)
            } catch (e: ActivityNotFoundException) {
                file = null
                return false
            }
            return true
        }

        override fun onPermissionRequest(request: PermissionRequest) {
            // The microphone, for Steam and nobody else; never the camera.
            if (!SteamWeb.isSteam(request.origin) || PermissionRequest.RESOURCE_AUDIO_CAPTURE !in request.resources) {
                return request.deny()
            }
            if (activity.checkSelfPermission(Manifest.permission.RECORD_AUDIO) == PackageManager.PERMISSION_GRANTED) {
                give(request)
            } else {
                microphone?.deny()
                microphone = request
                // With it, leave to say in a notification that a talk goes on.
                val wanted = mutableListOf(Manifest.permission.RECORD_AUDIO)
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) wanted += Manifest.permission.POST_NOTIFICATIONS
                activity.requestPermissions(wanted.toTypedArray(), MICROPHONE)
            }
        }
    }

    private fun give(request: PermissionRequest) {
        request.grant(arrayOf(PermissionRequest.RESOURCE_AUDIO_CAPTURE))
        heard()
    }

    private var photo: ((Uri) -> Unit)? = null

    /** Lets the player choose a picture, for the app's own screens. */
    fun pick(done: (Uri) -> Unit) {
        photo = done
        try {
            activity.startActivityForResult(Intent(Intent.ACTION_GET_CONTENT).setType("image/*"), PHOTO)
        } catch (e: ActivityNotFoundException) {
            photo = null
            activity.toast(R.string.error_steam)
        }
    }

    fun chosen(code: Int, result: Int, data: Intent?) {
        if (code == PHOTO) {
            val picked = data?.data.takeIf { result == Activity.RESULT_OK }
            picked?.let { photo?.invoke(it) }
            photo = null
        }
        if (code != FILE) return
        file?.onReceiveValue(WebChromeClient.FileChooserParams.parseResult(result, data))
        file = null
    }

    fun permitted(code: Int, results: IntArray) {
        if (code != MICROPHONE) return
        val request = microphone ?: return
        microphone = null
        if (results.firstOrNull() == PackageManager.PERMISSION_GRANTED) {
            give(request)
        } else {
            request.deny()
            activity.toast(R.string.steam_no_microphone)
        }
    }

    private companion object {
        const val FILE = 41
        const val MICROPHONE = 42
        const val PHOTO = 43
    }
}
