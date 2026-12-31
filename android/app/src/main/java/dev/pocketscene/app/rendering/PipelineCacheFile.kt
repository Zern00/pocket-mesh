package dev.pocketscene.app.rendering

import android.util.AtomicFile
import java.io.DataInputStream
import java.io.DataOutputStream
import java.io.File
import java.io.IOException
import java.util.zip.CRC32

/** Only the app owns the envelope. The driver payload is opaque to us. */
internal class PipelineCacheFile(directory: File) {
    companion object {
        const val LIMIT = 16 * 1024 * 1024
        private const val VERSION = 1
        private val lock = Any()

        fun decode(input: DataInputStream): ByteArray? {
            try {
                if (input.readInt() != VERSION) return null
                val size = input.readInt()
                if (size !in 1..LIMIT) return null
                val checksum = input.readLong()
                val data = ByteArray(size)
                input.readFully(data)
                return data.takeIf { input.read() == -1 && crc(it) == checksum }
            } catch (_: IOException) {
                return null
            }
        }

        fun encode(output: DataOutputStream, data: ByteArray) {
            require(data.size in 1..LIMIT)
            output.writeInt(VERSION)
            output.writeInt(data.size)
            output.writeLong(crc(data))
            output.write(data)
        }

        private fun crc(data: ByteArray) = CRC32().apply { update(data) }.value
    }

    private val file = AtomicFile(File(directory, "pocketscene-vulkan.bin"))

    fun load(): ByteArray? = synchronized(lock) {
        try {
            DataInputStream(file.openRead().buffered()).use { decode(it) }
        } catch (_: IOException) {
            null
        }
    }

    fun save(data: ByteArray): Boolean = synchronized(lock) {
        if (data.size !in 1..LIMIT) return false
        try {
            val stream = file.startWrite()
            try {
                val output = DataOutputStream(stream.buffered())
                encode(output, data)
                output.flush()
                file.finishWrite(stream)
                true
            } catch (_: IOException) {
                file.failWrite(stream)
                false
            }
        } catch (_: IOException) {
            false
        }
    }
}
