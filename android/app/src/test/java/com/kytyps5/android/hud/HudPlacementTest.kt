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
    @Test fun customLayoutNeverCoversAControl() {
        assertNull(HudPlacement.find(400,200,160,20,listOf(ControlBox(200f,100f,400f,200f)),5))
        assertNull(HudPlacement.find(400,200,401,20,emptyList(),5))
        assertEquals(HudPlacement.Position(120,5), HudPlacement.find(400,200,160,20,emptyList(),5))
    }
}
