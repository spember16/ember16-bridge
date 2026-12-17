// EMBERLINE on a phone: TAKES. Finds this app's recordings, one entry per take:
//  on the phone   Music/EMBERLINE/<take>/*.wav and Movies/EMBERLINE/EMBERLINE <take>[ back| front].mp4 (media library;
//                 the app owns them, so reading and deleting needs no storage permission)
//  on the drive   <picked folder>/EMBERLINE/<take>/ (WAVs and videos together), when the drive is plugged in
// Licence: AGPL-3.0, as EMBER16.
package com.ember16.emberline

import android.content.ContentUris
import android.content.Context
import android.net.Uri
import android.provider.DocumentsContract
import android.provider.MediaStore
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

class TakeInfo(val name: String, val onDrive: Boolean = false) {
    val wavs = ArrayList<Pair<String, Uri>>()       // file name -> uri
    val videos = ArrayList<Pair<String, Uri>>()     // file name -> uri ("... back.mp4" first)
    var dirDoc: Uri? = null                          // the take's folder on the drive
    var bytes = 0L
    var mainBytes = 0L                               // the Master / Main WAV (for the length)
    var haveMain = false
    var videoMs = 0L
    val video: Uri? get() = videos.firstOrNull()?.second
    val date: Date? get() = try { SimpleDateFormat("yyyy-MM-dd HH-mm-ss", Locale.US).parse(name) } catch (_: Exception) { null }
    val seconds: Long get() = if (mainBytes > 44) (mainBytes - 44) / (44100L * 6) else videoMs / 1000
    val stems: Boolean get() = wavs.size > 1
    fun kind(): String {
        val v = when { videos.size > 1 -> "2 videos"; videos.size == 1 -> "Video"; else -> "" }
        val a = if (stems) "all tracks" else "main mix"
        return (if (v.isNotEmpty()) "$v + $a" else a.replaceFirstChar { it.uppercase() } + if (stems) " · ${wavs.size} files" else "") + if (onDrive) " · USB" else ""
    }
    fun playUri(): Pair<Uri, String>? = video?.let { it to "video/mp4" }
        ?: (wavs.firstOrNull { it.first == "Master.wav" || it.first == "Main.wav" } ?: wavs.firstOrNull())?.let { it.second to "audio/x-wav" }
    fun all(): List<Uri> = wavs.map { it.second } + videos.map { it.second }

    fun addWav(fileName: String, uri: Uri, size: Long) {
        wavs.add(fileName to uri); bytes += size
        val isMain = fileName == "Master.wav" || fileName == "Main.wav"
        if (isMain) { mainBytes = size; haveMain = true } else if (!haveMain) mainBytes = maxOf(mainBytes, size)
    }
    fun addVideo(fileName: String, uri: Uri, size: Long, ms: Long) {
        if (fileName.contains(" front")) videos.add(fileName to uri) else videos.add(0, fileName to uri)
        bytes += size; if (ms > 0) videoMs = ms
    }
}

object TakeStore {
    fun takeOfVideo(fileName: String) = fileName.removePrefix("EMBERLINE ").removeSuffix(".mp4").removeSuffix(" back").removeSuffix(" front")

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
                takes.getOrPut(take) { TakeInfo(take) }.addWav(c.getString(1) ?: "", ContentUris.withAppendedId(audio, c.getLong(0)), c.getLong(3))
            }
        }
        val video = MediaStore.Video.Media.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY)
        cr.query(video, arrayOf(MediaStore.MediaColumns._ID, MediaStore.MediaColumns.DISPLAY_NAME, MediaStore.MediaColumns.SIZE, MediaStore.Video.VideoColumns.DURATION),
            "${MediaStore.MediaColumns.RELATIVE_PATH} LIKE ?", arrayOf("Movies/EMBERLINE/%"), null)?.use { c ->
            while (c.moveToNext()) {
                val name = c.getString(1) ?: continue
                takes.getOrPut(takeOfVideo(name)) { TakeInfo(takeOfVideo(name)) }.addVideo(name, ContentUris.withAppendedId(video, c.getLong(0)), c.getLong(2), c.getLong(3))
            }
        }
        try { loadDrive(ctx, takes) } catch (_: Exception) {}
        return takes.values.sortedByDescending { it.name }
    }

    private fun loadDrive(ctx: Context, into: MutableMap<String, TakeInfo>) {
        val tree = Storage.tree(ctx) ?: return
        if (!Storage.driveReady(ctx)) return
        val cr = ctx.contentResolver
        val ember = Storage.emberDir(ctx, tree)
        val cols = arrayOf(DocumentsContract.Document.COLUMN_DOCUMENT_ID, DocumentsContract.Document.COLUMN_DISPLAY_NAME,
            DocumentsContract.Document.COLUMN_MIME_TYPE, DocumentsContract.Document.COLUMN_SIZE)
        cr.query(DocumentsContract.buildChildDocumentsUriUsingTree(tree, DocumentsContract.getDocumentId(ember)), cols, null, null, null)?.use { c ->
            while (c.moveToNext()) {
                if (c.getString(2) != DocumentsContract.Document.MIME_TYPE_DIR) continue
                val name = c.getString(1) ?: continue
                val t = TakeInfo(name, onDrive = true)
                t.dirDoc = DocumentsContract.buildDocumentUriUsingTree(tree, c.getString(0))
                cr.query(DocumentsContract.buildChildDocumentsUriUsingTree(tree, c.getString(0)), cols, null, null, null)?.use { f ->
                    while (f.moveToNext()) {
                        val fn = f.getString(1) ?: continue
                        val u = DocumentsContract.buildDocumentUriUsingTree(tree, f.getString(0))
                        if (fn.endsWith(".wav", true)) t.addWav(fn, u, f.getLong(3))
                        else if (fn.endsWith(".mp4", true)) t.addVideo(fn, u, f.getLong(3), 0)
                    }
                }
                if (t.wavs.isNotEmpty() || t.videos.isNotEmpty()) into["usb:$name"] = t
            }
        }
    }

    fun delete(ctx: Context, t: TakeInfo): Boolean {
        val d = t.dirDoc
        if (d != null) return try { DocumentsContract.deleteDocument(ctx.contentResolver, d) } catch (_: Exception) { false }
        var ok = true
        for (u in t.all()) try { ctx.contentResolver.delete(u, null, null) } catch (_: Exception) { ok = false }
        return ok
    }
}
