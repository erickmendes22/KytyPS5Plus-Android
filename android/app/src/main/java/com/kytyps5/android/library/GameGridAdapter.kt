package com.kytyps5.android.library

import android.content.Context
import com.kytyps5.android.tr
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.text.TextUtils
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.BaseAdapter
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.TextView
import com.kytyps5.android.GameEntry
import com.kytyps5.android.GameLibrary

/** Cover-first game cards: a responsive first row with larger artwork and actions. */
class GameGridAdapter(
    private val context: Context,
    private val covers: CoverLoader,
    private val coverPx: Int,
    private val onPlay: (GameEntry) -> Unit,
    private val onSettings: (GameEntry) -> Unit,
) : BaseAdapter() {

    var games: List<GameEntry> = emptyList()
        set(value) { field = value; notifyDataSetChanged() }

    private val density = context.resources.displayMetrics.density
    private val Int.dp: Int get() = (this * density).toInt()
    private var artHeight = 136.dp
    fun setAvailableHeight(height: Int) {
        if (height <= 0) return
        val next = LibraryCardSize.coverHeight((height / density).toInt()).dp
        if (next != artHeight) { artHeight = next; notifyDataSetChanged() }
    }

    private class Holder(
        val image: FrameLayout, val cover: ImageView, val placeholder: TextView, val title: TextView,
        val subtitle: TextView, val badge: TextView, val play: TextView, val gear: TextView,
    )

    override fun getCount() = games.size
    override fun getItem(position: Int) = games[position]
    override fun getItemId(position: Int) = games[position].path.hashCode().toLong()

    override fun getView(position: Int, convertView: View?, parent: ViewGroup?): View {
        val view = convertView ?: createCard()
        val h = view.tag as Holder
        val game = getItem(position)
        h.title.text = game.title
        if (h.image.layoutParams.height != artHeight) {
            h.image.layoutParams = h.image.layoutParams.apply { height = artHeight }
        }
        view.contentDescription = game.title + (game.titleId?.let { " · $it" } ?: "")
        h.subtitle.text = game.titleId ?: if (game.folder.isFile) GameLibrary.imageLabel(game.folder) else context.tr("PS5 game")
        h.badge.text = "PS5  •  " + (game.titleId ?: context.tr("EXTERNAL"))
        h.placeholder.text = game.title.split(' ', '-', '_').filter { it.isNotEmpty() }
            .take(2).joinToString("") { it.take(1).uppercase() }
        h.placeholder.visibility = View.GONE
        covers.load(game.banner ?: game.icon, h.cover) {
            if (game.banner != null && game.icon != null && game.banner != game.icon) {
                covers.load(game.icon, h.cover) { h.placeholder.visibility = View.VISIBLE }
            } else h.placeholder.visibility = View.VISIBLE
        }
        view.setOnClickListener { onPlay(game) }
        view.setOnLongClickListener { onSettings(game); true }
        h.play.setOnClickListener { onPlay(game) }
        h.gear.setOnClickListener { onSettings(game) }
        return view
    }

    private fun createCard(): View {
        fun rounded(color: Int, radius: Int, stroke: Int? = null) = GradientDrawable().apply {
            cornerRadius = radius.dp.toFloat()
            setColor(color)
            if (stroke != null) setStroke(1.dp, stroke)
        }
        fun text(value: String, sp: Float, color: Int, bold: Boolean = false) =
            TextView(context).apply {
                this.text = value
                textSize = sp
                setTextColor(color)
                if (bold) setTypeface(typeface, Typeface.BOLD)
                maxLines = 2
                ellipsize = TextUtils.TruncateAt.END
            }
        val cover = ImageView(context).apply {
            // Fill the complete width without stretching the artwork. Prefer the game's
            // landscape artwork, with a centered crop for square icons.
            scaleType = ImageView.ScaleType.CENTER_CROP
            background = rounded(Color.rgb(9, 17, 29), 12)
        }
        val placeholder = text("", 30f, Color.rgb(154, 213, 250), true).apply {
            gravity = Gravity.CENTER
            background = rounded(Color.rgb(24, 53, 107), 12)
        }
        val badge = text("PS5", 10f, Color.rgb(202, 226, 245), true).apply {
            setSingleLine(true)
            setPadding(7.dp, 3.dp, 7.dp, 3.dp)
            background = rounded(Color.argb(215, 9, 17, 29), 7)
        }
        val image = FrameLayout(context).apply {
            background = rounded(Color.rgb(9, 17, 29), 12)
            clipToOutline = true
            addView(cover, FrameLayout.LayoutParams(-1, -1))
            addView(placeholder, FrameLayout.LayoutParams(-1, -1))
            addView(badge, FrameLayout.LayoutParams(-2, -2, Gravity.TOP or Gravity.END).apply {
                setMargins(8.dp, 7.dp, 8.dp, 0)
            })
        }
        val name = text("", 15f, Color.WHITE, true).apply {
            minLines = 2
            includeFontPadding = false
            gravity = Gravity.CENTER_VERTICAL
        }
        // Keep the identifier on the artwork badge and in accessibility.
        val sub = text("", 11f, Color.rgb(159, 178, 203)).apply { visibility = View.GONE }
        val play = text(context.tr("▶ Jogar"), 14f, Color.WHITE, true).apply {
            background = rounded(Color.rgb(39, 124, 206), 11)
            gravity = Gravity.CENTER
            minHeight = 46.dp
        }
        val gear = text("⚙", 26f, Color.rgb(174, 210, 238)).apply {
            background = rounded(Color.rgb(25, 45, 69), 11, Color.rgb(51, 78, 108))
            gravity = Gravity.CENTER
            contentDescription = context.tr("Configurações do jogo")
        }
        val info = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(8.dp, 3.dp, 8.dp, 5.dp)
            addView(name)
            addView(sub)
            addView(LinearLayout(context).apply {
                orientation = LinearLayout.HORIZONTAL
                addView(play, LinearLayout.LayoutParams(0, 46.dp, 1f))
                addView(gear, LinearLayout.LayoutParams(48.dp, 46.dp).apply { marginStart = 8.dp })
            })
        }
        return LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(4.dp, 4.dp, 4.dp, 0)
            background = rounded(Color.rgb(17, 31, 53), 15, Color.rgb(39, 64, 94))
            addView(image, LinearLayout.LayoutParams(-1, artHeight))
            addView(info, LinearLayout.LayoutParams(-1, -2))
            tag = Holder(image, cover, placeholder, name, sub, badge, play, gear)
        }
    }
}
