package com.kytyps5.android.hud

import com.kytyps5.android.input.ControlBox
import kotlin.math.abs

/** Find a rectangle wholly outside visible controls; coordinates are in overlay pixels. */
object HudPlacement {
    data class Position(val x: Int, val y: Int)

    fun find(width: Int, height: Int, hudWidth: Int, hudHeight: Int,
             controls: Collection<ControlBox>, gap: Int): Position? {
        if (hudWidth <= 0 || hudHeight <= 0 || width < hudWidth + 2 * gap ||
            height < hudHeight + 2 * gap) return null
        val maxX = width - hudWidth - gap
        val maxY = height - hudHeight - gap
        val center = (width - hudWidth) / 2
        val xs = (listOf(gap, center, maxX) + controls.flatMap {
            listOf(kotlin.math.floor(it.left - hudWidth - gap).toInt(),
                kotlin.math.ceil(it.right + gap).toInt())
        }).filter { it in gap..maxX }.distinct()
        val ys = (listOf(gap, maxY) + controls.flatMap {
            listOf(kotlin.math.floor(it.top - hudHeight - gap).toInt(),
                kotlin.math.ceil(it.bottom + gap).toInt())
        }).filter { it in gap..maxY }.distinct()
        return ys.flatMap { y -> xs.map { x -> Position(x, y) } }
            .filter { p -> controls.none { c ->
                p.x < c.right + gap && p.x + hudWidth > c.left - gap &&
                p.y < c.bottom + gap && p.y + hudHeight > c.top - gap
            } }
            .minWithOrNull(compareBy<Position> { it.y }.thenBy { abs(it.x - center) })
    }
}
