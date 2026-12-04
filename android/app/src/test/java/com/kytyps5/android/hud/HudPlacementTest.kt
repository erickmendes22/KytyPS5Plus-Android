package com.kytyps5.android.hud

import com.kytyps5.android.input.ControlBox
import com.kytyps5.android.input.OverlayGeometry
import com.kytyps5.android.input.OverlayLayout
import org.junit.Assert.*
import org.junit.Test

class HudPlacementTest {
    @Test fun fitsBetweenDefaultLandscapeControls() {
        for ((w,h) in listOf(840 to 380, 720 to 320, 1920 to 1080)) {
            val obstacles = OverlayGeometry.boxes(OverlayLayout.DEFAULT, w.toFloat(), h.toFloat()).values
            val hw = w / 3
            val hh = h / 12
            val p = requireNotNull(HudPlacement.find(w,h,hw,hh,obstacles,5))
            assertTrue(p.x >= 5 && p.y >= 5 && p.x + hw <= w - 5 && p.y + hh <= h - 5)
            assertTrue(obstacles.none { c -> p.x < c.right + 5 && p.x + hw > c.left - 5 &&
                p.y < c.bottom + 5 && p.y + hh > c.top - 5 })
        }
    }
    @Test fun dragFollowsFreeTargetAndSnapsOutsideObstacles() {
        val blocks = listOf(ControlBox(200f,70f,90f,70f))
        val free = HudPlacement.Position(20,10)
        assertEquals(free, HudPlacement.find(400,200,90,28,blocks,2,free))
        val target = HudPlacement.Position(170,50)
        val safe = requireNotNull(HudPlacement.find(400,200,90,28,blocks,2,target))
        assertTrue(blocks.none { b -> safe.x < b.right + 2 && safe.x + 90 > b.left - 2 &&
            safe.y < b.bottom + 2 && safe.y + 28 > b.top - 2 })
        val anchor = HudPlacement.Anchor.from(free,400,200,90,28,2)
        assertEquals(free, anchor.position(400,200,90,28,2))
        val scaled = anchor.position(800,400,180,56,4)
        assertEquals(40,scaled.x)
        assertEquals(20,scaled.y)
    }

    @Test fun compactHudFitsAboveDefaultControlRowOnPhone() {
        val width = 1840
        val height = 832
        val blocks = OverlayGeometry.boxes(OverlayLayout.DEFAULT,width.toFloat(),height.toFloat()).values.map {
            ControlBox(it.centerX,it.centerY,it.width*1.3f,it.height*1.3f)
        }
        val safe = requireNotNull(HudPlacement.find(width,height,336,61,blocks,4))
        assertEquals(4,safe.y)
    }

    @Test fun customLayoutNeverCoversAControl() {
        assertNull(HudPlacement.find(400,200,160,20,listOf(ControlBox(200f,100f,400f,200f)),5))
        assertNull(HudPlacement.find(400,200,401,20,emptyList(),5))
        assertEquals(HudPlacement.Position(120,5), HudPlacement.find(400,200,160,20,emptyList(),5))
    }
}
