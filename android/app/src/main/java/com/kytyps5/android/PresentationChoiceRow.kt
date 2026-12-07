package com.kytyps5.android

import android.app.Activity
import android.app.AlertDialog
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.view.Gravity
import android.view.View
import android.widget.LinearLayout
import android.widget.TextView

/** Compact, accessible single-choice settings row; the choice list opens only on demand. */
object PresentationChoiceRow {
    fun create(activity: Activity, entry: PresentationOptions.Entry,
               choices: List<Pair<String?,String>>, selectedValue: String?,
               onChange: (String?) -> Unit): View {
        fun dp(n: Int)=(n*activity.resources.displayMetrics.density).toInt()
        var selected=choices.indexOfFirst { it.first==selectedValue }.coerceAtLeast(0)
        val summary=TextView(activity).apply {
            textSize=13f
            setTextColor(Color.rgb(112,219,255))
            setTypeface(typeface,Typeface.BOLD)
            gravity=Gravity.END or Gravity.CENTER_VERTICAL
            maxWidth=dp(170)
        }
        return LinearLayout(activity).apply {
            orientation=LinearLayout.HORIZONTAL
            gravity=Gravity.CENTER_VERTICAL
            minimumHeight=dp(60)
            setPadding(dp(13),dp(9),dp(13),dp(9))
            background=GradientDrawable().apply {
                setColor(Color.rgb(16,27,42))
                cornerRadius=dp(12).toFloat()
                setStroke(dp(1),Color.rgb(37,58,83))
            }
            layoutParams=LinearLayout.LayoutParams(-1,-2).apply { bottomMargin=dp(7) }
            addView(LinearLayout(activity).apply {
                orientation=LinearLayout.VERTICAL
                addView(TextView(activity).apply {
                    text=activity.tr(entry.title)
                    textSize=15f
                    setTextColor(Color.rgb(233,242,253))
                    setTypeface(typeface,Typeface.BOLD)
                })
                addView(TextView(activity).apply {
                    text=activity.tr(entry.description)
                    textSize=12f
                    setTextColor(Color.rgb(156,177,199))
                    setPadding(0,dp(3),dp(8),0)
                })
            },LinearLayout.LayoutParams(0,-2,1f))
            addView(summary,LinearLayout.LayoutParams(-2,-2))
            fun update() {
                summary.text=activity.tr(choices[selected].second)
                contentDescription=activity.tr(entry.title)+": "+activity.tr(choices[selected].second)
            }
            update()
            isFocusable=true
            setOnClickListener {
                AlertDialog.Builder(activity).setTitle(activity.tr(entry.title))
                    .setSingleChoiceItems(choices.map { activity.tr(it.second) }.toTypedArray(),selected) { dialog,which ->
                        selected=which
                        onChange(choices[which].first)
                        update()
                        dialog.dismiss()
                    }.setNegativeButton(activity.tr("Cancelar"),null).show()
            }
        }
    }
}
