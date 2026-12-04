package com.kytyps5.android.hud

import com.kytyps5.android.input.ControlBox
import kotlin.math.abs
import kotlin.math.ceil
import kotlin.math.floor
import kotlin.math.roundToInt

/** Find the nearest safe HUD position, using only the bounds of controls. */
object HudPlacement {
    data class Position(val x: Int, val y: Int)
    /** Fractions of the available travel, independent of resolution and HUD width. */
    data class Anchor(val x: Float, val y: Float) {
        fun position(width: Int, height: Int, hudWidth: Int, hudHeight: Int, gap: Int): Position =
            Position(gap + (x.coerceIn(0f,1f) * (width - hudWidth - 2 * gap).coerceAtLeast(0)).roundToInt(),
                gap + (y.coerceIn(0f,1f) * (height - hudHeight - 2 * gap).coerceAtLeast(0)).roundToInt())
        companion object {
            fun from(position: Position, width: Int, height: Int, hudWidth: Int, hudHeight: Int, gap: Int): Anchor =
                Anchor(((position.x - gap).toFloat() / (width - hudWidth - 2 * gap).coerceAtLeast(1)).coerceIn(0f,1f),
                    ((position.y - gap).toFloat() / (height - hudHeight - 2 * gap).coerceAtLeast(1)).coerceIn(0f,1f))
        }
    }

    fun find(width: Int, height: Int, hudWidth: Int, hudHeight: Int,
             controls: Collection<ControlBox>, gap: Int, preferred: Position? = null): Position? {
        if (hudWidth <= 0 || hudHeight <= 0 || width < hudWidth + 2 * gap ||
            height < hudHeight + 2 * gap) return null
        val maxX = width - hudWidth - gap
        val maxY = height - hudHeight - gap
        val center = (width - hudWidth) / 2
        val targetX = (preferred?.x ?: center).coerceIn(gap,maxX)
        val targetY = (preferred?.y ?: gap).coerceIn(gap,maxY)
        val xs = (listOf(gap, targetX, maxX) + controls.flatMap {
            listOf(floor(it.left - hudWidth - gap).toInt(), ceil(it.right + gap).toInt())
        }).filter { it in gap..maxX }.distinct()
        val ys = (listOf(gap, targetY, maxY) + controls.flatMap {
            listOf(floor(it.top - hudHeight - gap).toInt(), ceil(it.bottom + gap).toInt())
        }).filter { it in gap..maxY }.distinct()
        val safe = ys.flatMap { y -> xs.map { x -> Position(x, y) } }
            .filter { p -> controls.none { c ->
                p.x < c.right + gap && p.x + hudWidth > c.left - gap &&
                p.y < c.bottom + gap && p.y + hudHeight > c.top - gap
            } }
        return if (preferred == null) safe.minWithOrNull(compareBy<Position> { it.y }
            .thenBy { abs(it.x - center) }.thenBy { it.x })
        else safe.minWithOrNull(compareBy<Position> {
            val dx = it.x.toLong() - targetX
            val dy = it.y.toLong() - targetY
            dx * dx + dy * dy
        }.thenBy { it.y }.thenBy { it.x })
    }
}
