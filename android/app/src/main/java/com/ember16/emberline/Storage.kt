// EMBERLINE on a phone: WHERE takes go. The phone (Music/EMBERLINE/<take>/ + Movies/EMBERLINE/, in the media
// library) or a USB drive: the user picks a folder on the drive once (Android's folder picker; the app keeps the
// permission), and takes go to <folder>/EMBERLINE/<take>/ (WAVs and the video together) whenever that drive is
// plugged in. Not plugged in: the take goes to the phone, and the screen says so.
// Licence: AGPL-3.0, as EMBER16.
package com.ember16.emberline

import android.content.ContentValues
import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.ParcelFileDescriptor
import android.os.StatFs
import android.os.storage.StorageManager
import android.provider.DocumentsContract
import android.provider.MediaStore

object Storage {
    private fun prefs(ctx: Context) = ctx.getSharedPreferences("emberline", Context.MODE_PRIVATE)

    fun useDrive(ctx: Context) = prefs(ctx).getBoolean("use_drive", false)
    fun setUseDrive(ctx: Context, on: Boolean) = prefs(ctx).edit().putBoolean("use_drive", on).apply()
    fun tree(ctx: Context): Uri? = prefs(ctx).getString("tree", null)?.let { Uri.parse(it) }

    fun setTree(ctx: Context, uri: Uri) {
        val flags = Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_WRITE_URI_PERMISSION
        tree(ctx)?.let { old -> if (old != uri) try { ctx.contentResolver.releasePersistableUriPermission(old, flags) } catch (_: Exception) {} }
        ctx.contentResolver.takePersistableUriPermission(uri, flags)
        prefs(ctx).edit().putString("tree", uri.toString()).putBoolean("use_drive", true).apply()
    }

    private fun rootDoc(tree: Uri) = DocumentsContract.buildDocumentUriUsingTree(tree, DocumentsContract.getTreeDocumentId(tree))

    // the picked folder is there (drive plugged in, permission kept)
    fun driveReady(ctx: Context): Boolean {
        val t = tree(ctx) ?: return false
        return try {
            ctx.contentResolver.query(rootDoc(t), arrayOf(DocumentsContract.Document.COLUMN_DOCUMENT_ID), null, null, null)?.use { it.moveToFirst() } == true
        } catch (_: Exception) { false }
    }

    // the drive's name ("SanDisk", "USB drive") and free space, when it is plugged in
    fun driveInfo(ctx: Context): Pair<String, Long?>? {
        val t = tree(ctx) ?: return null
        val docId = DocumentsContract.getTreeDocumentId(t)          // "ABCD-1234:Music/Jams"
        val uuid = docId.substringBefore(':')
        val sm = ctx.getSystemService(StorageManager::class.java)
        val v = sm.storageVolumes.firstOrNull { it.uuid.equals(uuid, true) } ?: return null
        val free = try { v.directory?.let { StatFs(it.path).availableBytes } } catch (_: Exception) { null }
        val folder = docId.substringAfter(':', "")
        return (v.getDescription(ctx) + if (folder.isNotEmpty()) " › $folder" else "") to free
    }

    // where a new take goes: the drive when chosen and ready, else the phone
    fun target(ctx: Context, name: String): TakeTarget =
        if (useDrive(ctx) && driveReady(ctx)) TakeTarget(ctx, name, tree(ctx)) else TakeTarget(ctx, name, null)

    // a child folder of `parent` (a document in `tree`), made if missing
    fun childDir(ctx: Context, tree: Uri, parentDoc: Uri, name: String): Uri {
        val parentId = DocumentsContract.getDocumentId(parentDoc)
        val kids = DocumentsContract.buildChildDocumentsUriUsingTree(tree, parentId)
        ctx.contentResolver.query(kids, arrayOf(DocumentsContract.Document.COLUMN_DOCUMENT_ID, DocumentsContract.Document.COLUMN_DISPLAY_NAME, DocumentsContract.Document.COLUMN_MIME_TYPE), null, null, null)?.use { c ->
            while (c.moveToNext()) if (c.getString(1) == name && c.getString(2) == DocumentsContract.Document.MIME_TYPE_DIR)
                return DocumentsContract.buildDocumentUriUsingTree(tree, c.getString(0))
        }
        return DocumentsContract.createDocument(ctx.contentResolver, parentDoc, DocumentsContract.Document.MIME_TYPE_DIR, name)
            ?: throw IllegalStateException("cannot make the folder $name on the drive")
    }

    fun emberDir(ctx: Context, tree: Uri): Uri = childDir(ctx, tree, rootDoc(tree), "EMBERLINE")
}

// one take's files, on the phone or on the drive
class TakeTarget(private val ctx: Context, val name: String, val tree: Uri?) {
    val onDrive get() = tree != null
    val where: String get() = if (tree != null) "USB drive › EMBERLINE/$name" else "Music/EMBERLINE/$name"
    private var dir: Uri? = null

    @Synchronized private fun takeDir(): Uri {
        dir?.let { return it }
        val t = tree!!
        return Storage.childDir(ctx, t, Storage.emberDir(ctx, t), name).also { dir = it }
    }

    // a new file open for reading and writing (WAV headers and MP4s are patched in place)
    fun open(fileName: String, mime: String, video: Boolean): Pair<ParcelFileDescriptor, Uri> {
        val cr = ctx.contentResolver
        val uri: Uri = if (tree != null) {
            DocumentsContract.createDocument(cr, takeDir(), mime, fileName) ?: throw IllegalStateException("cannot create $fileName on the drive")
        } else {
            val cv = ContentValues().apply {
                put(MediaStore.MediaColumns.DISPLAY_NAME, fileName)
                put(MediaStore.MediaColumns.MIME_TYPE, mime)
                put(MediaStore.MediaColumns.RELATIVE_PATH, if (video) "Movies/EMBERLINE/" else "Music/EMBERLINE/$name/")
            }
            val coll = if (video) MediaStore.Video.Media.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY) else MediaStore.Audio.Media.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY)
            cr.insert(coll, cv) ?: throw IllegalStateException("cannot create $fileName")
        }
        val pfd = cr.openFileDescriptor(uri, "rw") ?: throw IllegalStateException("cannot open $fileName")
        return pfd to uri
    }
}
