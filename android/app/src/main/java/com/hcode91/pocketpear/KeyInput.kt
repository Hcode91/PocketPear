package com.hcode91.pocketpear

import android.content.Context
import android.text.InputType
import android.view.KeyEvent
import android.view.View
import android.view.inputmethod.BaseInputConnection
import android.view.inputmethod.EditorInfo
import android.view.inputmethod.InputConnection
import android.view.inputmethod.InputMethodManager

/**
 * An invisible view that takes the phone's keyboard while a game edits text: what is typed goes
 * to [onText], deletes to [onBack] (how many characters), and Return / Done to [onEnter]. The
 * text itself lives in the game, so nothing is kept here.
 */
class KeyInput(
    context: Context,
    private val onText: (String) -> Unit,
    private val onBack: (Int) -> Unit,
    private val onEnter: () -> Unit,
) : View(context) {
    init {
        isFocusable = true
        isFocusableInTouchMode = true
    }

    override fun onCheckIsTextEditor() = true

    override fun onCreateInputConnection(outAttrs: EditorInfo): InputConnection {
        // no suggestions or autocorrect: each key goes straight to the game
        outAttrs.inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_VISIBLE_PASSWORD or
            InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
        outAttrs.imeOptions = EditorInfo.IME_ACTION_DONE or EditorInfo.IME_FLAG_NO_EXTRACT_UI or
            EditorInfo.IME_FLAG_NO_FULLSCREEN
        return object : BaseInputConnection(this, false) {
            private var composing = ""

            override fun commitText(text: CharSequence, newCursorPosition: Int): Boolean {
                val t = text.toString()
                // a keyboard that composes first commits the word it already sent piece by piece
                val add = if (composing.isNotEmpty() && t.startsWith(composing)) t.substring(composing.length) else {
                    if (composing.isNotEmpty()) onBack(composing.length)
                    t
                }
                composing = ""
                sendText(add)
                return true
            }

            override fun setComposingText(text: CharSequence, newCursorPosition: Int): Boolean {
                val t = text.toString()
                // send only the change, so the game shows the word as it is typed
                var same = 0
                while (same < t.length && same < composing.length && t[same] == composing[same]) same++
                if (composing.length > same) onBack(composing.length - same)
                sendText(t.substring(same))
                composing = t
                return true
            }

            override fun finishComposingText(): Boolean { composing = ""; return true }

            override fun deleteSurroundingText(beforeLength: Int, afterLength: Int): Boolean {
                if (beforeLength > 0) onBack(beforeLength)
                return true
            }

            override fun sendKeyEvent(event: KeyEvent): Boolean {
                if (event.action != KeyEvent.ACTION_DOWN) return true
                when (event.keyCode) {
                    KeyEvent.KEYCODE_DEL -> onBack(1)
                    KeyEvent.KEYCODE_ENTER, KeyEvent.KEYCODE_NUMPAD_ENTER -> onEnter()
                    else -> {
                        val c = event.unicodeChar
                        if (c != 0) onText(String(Character.toChars(c)))
                    }
                }
                return true
            }

            override fun performEditorAction(actionCode: Int): Boolean { onEnter(); return true }

            private fun sendText(t: String) {
                if (t.isEmpty()) return
                // Return typed as a character ends the editing like the key does
                val parts = t.split('\n')
                parts.forEachIndexed { i, p ->
                    if (p.isNotEmpty()) onText(p)
                    if (i < parts.size - 1) onEnter()
                }
            }
        }
    }

    /** Shows the keyboard (or hides it), and keeps this view focused while it is up. */
    fun show(on: Boolean) {
        val imm = context.getSystemService(Context.INPUT_METHOD_SERVICE) as InputMethodManager
        if (on) {
            requestFocus()
            imm.restartInput(this)
            imm.showSoftInput(this, InputMethodManager.SHOW_IMPLICIT)
        } else {
            imm.hideSoftInputFromWindow(windowToken, 0)
            clearFocus()
        }
    }
}
