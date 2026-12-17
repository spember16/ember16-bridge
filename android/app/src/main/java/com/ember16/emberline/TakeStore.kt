// EMBERLINE on a phone: TAKES. Finds this app's recordings in the phone's media library (Music/EMBERLINE/<take>/*.wav,
// Movies/EMBERLINE/EMBERLINE <take>.mp4), one entry per take, to play, share or delete them without a file manager.
// The app owns these files, so reading and deleting them needs no storage permission.
// Licence: AGPL-3.0, as EMBER16.
package com.ember16.emberline

import android.content.ContentUris
import android.content.Context
import android.net.Uri
import android.provider.MediaStore
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

class TakeInfo(val name: String) {
    val wavs = ArrayList<Pair<String, Uri>>()       // file name -> uri
    var video: Uri? = null
    var bytes = 0L
    var mainBytes = 0L                               // the Master / Main WAV (for the length)
    var haveMain = false
    var videoMs = 0L
    val date: Date? get() = try { SimpleDateFormat("yyyy-MM-dd HH-mm-ss", Locale.US).parse(name) } catch (_: Exception) { null }
    val seconds: Long get() = if (mainBytes > 44) (mainBytes - 44) / (44100L * 6) else videoMs / 1000
    val stems: Boolean get() = wavs.size > 1
    fun kind(): String = when {
        video != null && stems -> "Video + all tracks"
        video != null -> "Video + main mix"
        stems -> "All tracks · ${wavs.size} files"
        else -> "Main mix"
    }
    fun playUri(): Pair<Uri, String>? = video?.let { it to "video/mp4" }
        ?: (wavs.firstOrNull { it.first == "Master.wav" || it.first == "Main.wav" } ?: wavs.firstOrNull())?.let { it.second to "audio/x-wav" }
    fun all(): List<Uri> = wavs.map { it.second } + listOfNotNull(video)
}

object TakeStore {
    fun load(ctx: Context): List<TakeInfo> {
        val takes = LinkedHashMap<String, TakeInfo>()
        val cr = ctx.contentResolver
        val audio = MediaStore.Audio.Media.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY)
        cr.query(audio, arrayOf(MediaStore.MediaColumns._ID, MediaStore.MediaColumns.DISPLAY_NAME, MediaStore.MediaColumns.RELATIVE_PATH, MediaStore.MediaColumns.SIZE),
            "${MediaStore.MediaColumns.RELATIVE_PATH} LIKE ?", arrayOf("Music/EMBERLINE/%"), null)?.use { c ->
            while (c.moveToNext()) {
                val path = c.getString(2) ?: continue
                val take = path.removePrefix("Music/EMBERLINE/").trimEnd('/')
                if (take.isEmpty() || take.contains('/')) continue
                val t = takes.getOrPut(take) { TakeInfo(take) }
                val name = c.getString(1) ?: ""
                val size = c.getLong(3)
                t.wavs.add(name to ContentUris.withAppendedId(audio, c.getLong(0)))
                t.bytes += size
                val isMain = name == "Master.wav" || name == "Main.wav"
                if (isMain) { t.mainBytes = size; t.haveMain = true } else if (!t.haveMain) t.mainBytes = maxOf(t.mainBytes, size)
            }
        }
        val video = MediaStore.Video.Media.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY)
        cr.query(video, arrayOf(MediaStore.MediaColumns._ID, MediaStore.MediaColumns.DISPLAY_NAME, MediaStore.MediaColumns.SIZE, MediaStore.Video.VideoColumns.DURATION),
            "${MediaStore.MediaColumns.RELATIVE_PATH} LIKE ?", arrayOf("Movies/EMBERLINE/%"), null)?.use { c ->
            while (c.moveToNext()) {
                val name = c.getString(1) ?: continue
                val take = name.removePrefix("EMBERLINE ").removeSuffix(".mp4")
                val t = takes.getOrPut(take) { TakeInfo(take) }
                t.video = ContentUris.withAppendedId(video, c.getLong(0))
                t.bytes += c.getLong(2)
                t.videoMs = c.getLong(3)
            }
        }
        return takes.values.sortedByDescending { it.name }
    }

    fun delete(ctx: Context, t: TakeInfo): Boolean {
        var ok = true
        for (u in t.all()) try { ctx.contentResolver.delete(u, null, null) } catch (_: Exception) { ok = false }
        return ok
    }
}
