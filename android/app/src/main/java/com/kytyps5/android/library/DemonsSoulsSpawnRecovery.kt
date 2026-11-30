package com.kytyps5.android.library

import java.io.File
import java.io.FileOutputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.file.Files
import java.nio.file.LinkOption
import java.nio.file.StandardCopyOption
import java.security.MessageDigest

/** Recovery of the exact invalid tutorial save reproduced in APK 774. No general warp or save reset. */
object DemonsSoulsSpawnRecovery {
    private const val TITLE = "PPSA01341"
    private const val MSB = "cp11demonssouls/dvdroot/map/mapstudio/m08_00_00_00.msb"
    private const val MSB_SHA = "31fb79a516fa0648dca13bf78b9765c2ba6c0f4ea0e8d8afc83f4fe4a2f263b0"
    private const val EBOOT_SHA = "d499226cdc4b074eb8ec72ac03ad469bb80f48e580164c08157e6fd0c608c2c5"
    private const val MAX_SAVE = 1024 * 1024
    private val profileName = Regex("SAVEDATA0PlayerProfile[0-9]+")
    private val badPosition = intArrayOf(20f.toRawBits(), 10f.toRawBits(), (-20f).toRawBits(), 0)
    private data class Fields(val position: Int, val rotation: Int)
    data class Result(val recovered: Int = 0, val warnings: List<String> = emptyList())

    private fun buffer(bytes: ByteArray) = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN)
    private fun fnv(bytes: ByteArray, start: Int): Int {
        var hash = 0x811c9dc5u.toInt()
        for (i in start until bytes.size) hash = (hash xor (bytes[i].toInt() and 255)) * 0x01000193
        return hash
    }
    private fun prefix(key: Long, type: Int, length: Int? = null): ByteArray =
        ByteBuffer.allocate(if (length == null) 5 else 6).order(ByteOrder.LITTLE_ENDIAN)
            .putInt(key.toInt()).put(type.toByte()).apply { if (length != null) put(length.toByte()) }.array()

    private fun uniqueValue(bytes: ByteArray, prefix: ByteArray, size: Int): Int? {
        var found = -1
        for (i in 16..bytes.size - prefix.size) {
            if (prefix.indices.any { bytes[i + it] != prefix[it] }) continue
            if (found >= 0 || i + prefix.size + size > bytes.size) return null
            found = i + prefix.size
        }
        return found.takeIf { it >= 0 }
    }

    private fun invalidFields(bytes: ByteArray): Fields? {
        if (bytes.size !in 16..MAX_SAVE) return null
        val b = buffer(bytes)
        if (b.getInt(0) != 7 || b.getInt(8) != bytes.size - 16 || b.getInt(4) != fnv(bytes, 16)) return null
        val map = uniqueValue(bytes, prefix(0x9243d4c1, 0x04), 4) ?: return null
        if (b.getInt(map) != 0x08000000) return null
        val placed = uniqueValue(bytes, prefix(0x4819bb27, 0x0c), 1) ?: return null
        val position = uniqueValue(bytes, prefix(0xfb0faeb2, 0x0e, 16), 16) ?: return null
        val rotation = uniqueValue(bytes, prefix(0x739273b8, 0x0e, 16), 16) ?: return null
        if (bytes[placed] != 1.toByte() || position != placed + 7 || rotation != position + 22) return null
        if (badPosition.indices.any { b.getInt(position + it * 4) != badPosition[it] }) return null
        if ((0..3).any { !b.getFloat(rotation + it * 4).isFinite() }) return null
        return Fields(position, rotation)
    }

    private fun sha(bytes: ByteArray): String = MessageDigest.getInstance("SHA-256").digest(bytes)
        .joinToString("") { "%02x".format(it.toInt() and 255) }
    private fun shaFile(file: File): String {
        val digest = MessageDigest.getInstance("SHA-256")
        file.inputStream().use { input ->
            val chunk = ByteArray(64 * 1024)
            while (true) {
                val n = input.read(chunk)
                if (n < 0) break
                digest.update(chunk, 0, n)
            }
        }
        return digest.digest().joinToString("") { "%02x".format(it.toInt() and 255) }
    }

    /** Exact known MSB only; offsets refer to its verified c0000_0000 player record. */
    fun recoverBytes(original: ByteArray, msb: ByteArray): ByteArray? {
        if (msb.size != 77450 || sha(msb) != MSB_SHA) return null
        val map = buffer(msb)
        val part = 0xc538
        if (map.getInt(part + 8) != 4) return null
        return patchKnownPosition(original, FloatArray(3) { map.getFloat(part + 0x20 + it * 4) }, map.getFloat(part + 0x30))
    }

    // Called only after verifying the map. Exposed internally for synthetic regression tests.
    internal fun patchKnownPosition(original: ByteArray, spawn: FloatArray, yaw: Float): ByteArray? {
        val fields = invalidFields(original) ?: return null
        if (spawn.size != 3 || spawn.any { !it.isFinite() } || !yaw.isFinite()) return null
        val data = original.copyOf()
        val out = buffer(data)
        for (i in 0..2) out.putFloat(fields.position + i * 4, spawn[i])
        out.putFloat(fields.position + 12, 1f)
        out.putFloat(fields.rotation, 0f)
        out.putFloat(fields.rotation + 4, (yaw * Math.PI / 180.0).toFloat())
        out.putFloat(fields.rotation + 8, 0f)
        out.putFloat(fields.rotation + 12, 0f)
        out.putInt(4, fnv(data, 16))
        return data
    }

    private fun regular(file: File) = Files.isRegularFile(file.toPath(), LinkOption.NOFOLLOW_LINKS)
    private fun atomicWrite(target: File, bytes: ByteArray) {
        val temp = File.createTempFile(".kyty-spawn-", ".tmp", target.parentFile)
        try {
            FileOutputStream(temp).use { out -> out.write(bytes); out.fd.sync() }
            Files.move(temp.toPath(), target.toPath(), StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING)
        } finally { temp.delete() }
    }

    /** Call only before starting the guest, while no save writer is running. */
    fun recover(gameDir: File, dataDir: File): Result {
        val profiles = File(dataDir, "_SaveData/$TITLE").listFiles()?.filter {
            profileName.matches(it.name) && Files.isDirectory(it.toPath(), LinkOption.NOFOLLOW_LINKS)
        } ?: return Result()
        var verifiedMsb: ByteArray? = null
        var recovered = 0
        val warnings = mutableListOf<String>()
        for (profile in profiles) {
            val save = File(profile, "USR-DATA")
            try {
                if (!regular(save) || save.length() !in 16L..MAX_SAVE.toLong()) continue
                val original = save.readBytes()
                if (invalidFields(original) == null) continue
                val msb = verifiedMsb ?: run {
                    val eboot = File(gameDir, "eboot.bin")
                    val map = File(gameDir, MSB)
                    require(regular(eboot) && eboot.length() == 45719603L && shaFile(eboot) == EBOOT_SHA) {
                        "Unverified executable; save left unchanged"
                    }
                    require(regular(map) && map.length() == 77450L) { "Unverified map; save left unchanged" }
                    map.readBytes().also { require(sha(it) == MSB_SHA) { "Unverified map; save left unchanged" }; verifiedMsb = it }
                }
                val replacement = recoverBytes(original, msb) ?: error("Recovery validation failed")
                val backups = File(dataDir, "spawn-recovery/$TITLE")
                backups.mkdirs()
                require(Files.isDirectory(backups.toPath(), LinkOption.NOFOLLOW_LINKS)) { "Cannot create backup directory" }
                val backup = File(backups, "${profile.name}-${sha(original)}.USR-DATA")
                if (backup.exists()) require(regular(backup) && backup.readBytes().contentEquals(original)) { "Backup mismatch" }
                else atomicWrite(backup, original)
                require(backup.readBytes().contentEquals(original)) { "Backup verification failed" }
                require(regular(save) && save.readBytes().contentEquals(original)) { "Save changed during recovery" }
                atomicWrite(save, replacement)
                recovered++
            } catch (e: Exception) {
                warnings += "${profile.name}: ${e.message ?: e.javaClass.simpleName}"
            }
        }
        return Result(recovered, warnings)
    }
}
