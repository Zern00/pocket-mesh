package dev.pocketscene.app.rendering

import android.content.Context
import android.net.Uri
import android.provider.OpenableColumns
import java.io.File
import java.security.MessageDigest
import java.util.UUID
import kotlinx.coroutines.currentCoroutineContext
import kotlinx.coroutines.ensureActive

/** Copy a GLB, or a glTF and its selected sibling files, into private storage. */
internal data class LocalModel(val name: String, val path: String)

internal suspend fun stageModel(context: Context, files: List<Uri>): LocalModel {
    val resolver = context.contentResolver
    val root = File(context.cacheDir, "models").apply { mkdirs() }
    val folder = File(root, UUID.randomUUID().toString())
    check(folder.mkdir())
    try {
        val inputs = files.map { uri ->
            val name = resolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)
                ?.use { if (it.moveToFirst()) it.getString(0) else null }
                ?: error("Missing file name")
            require(name.isNotBlank() && name != "." && name != ".." && name == File(name).name)
            name to uri
        }
        val name = inputs.single { it.first.substringAfterLast('.').lowercase() in setOf("glb", "gltf") }.first
        val binary = name.endsWith(".glb", ignoreCase = true)
        require(!binary || files.size == 1)
        val hash = MessageDigest.getInstance("SHA-256")
        val buffer = ByteArray(64 * 1024)
        for ((entry, uri) in inputs) {
            val target = File(folder, entry)
            check(target.createNewFile())
            checkNotNull(resolver.openInputStream(uri)).use { input ->
                target.outputStream().use { output ->
                    while (true) {
                        currentCoroutineContext().ensureActive()
                        val n = input.read(buffer)
                        if (n < 0) break
                        output.write(buffer, 0, n)
                        if (binary) hash.update(buffer, 0, n)
                    }
                }
            }
        }
        val file = File(folder, name)
        val target = if (binary) {
            val digest = hash.digest().joinToString("") { "%02x".format(it) }
            File(root, "$digest.glb")
        } else {
            File(folder, name.dropLast(4) + "gltf")
        }
        if (target != file) check(file.renameTo(target))
        if (binary) folder.delete()
        return LocalModel(name, target.absolutePath)
    } catch (e: Exception) {
        folder.deleteRecursively()
        throw e
    }
}
