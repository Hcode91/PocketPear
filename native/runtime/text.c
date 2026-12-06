/* The name-entry screen. The game loads TextEntry.nib: a view with a text field (the controller's
 * textField outlet) and OK / Cancel buttons wired to onCommitClicked: and onCancelClicked:. Instead of
 * drawing UIKit, the platform asks for the text with its own dialog, and the answer is handed to the
 * controller as if it had been typed and a button pressed. */
#include "objc.h"

static uint32_t S(const char *s) { return objc_sel(s); }

/* the platform's prompt: started with platform_text_prompt, polled with platform_text_poll
 * (0 = waiting, 1 = OK with the text in buf, -1 = cancelled) */
void platform_text_prompt(const char *initial);
int platform_text_poll(char *buf, size_t n);

static uint32_t cls_textfield;
static uint32_t pending_owner, pending_field;
static int prompting;

typedef struct { uint32_t text, delegate; } Field;
static Field *field_of(uint32_t o) { Field *f = native_state(o); if (!f) { f = calloc(1, sizeof *f); set_native_state(o, f); } return f; }

NM(tf_text) { Field *f = field_of(SELF); c->r[0] = f->text ? f->text : ns_string(""); }
NM(tf_set_text) {
    Field *f = field_of(SELF);
    extern uint32_t ns_string_new(const char *s);
    f->text = c->r[2] ? ns_string_new(ns_cstr(c->r[2])) : 0;
}
NM(tf_set_delegate) { field_of(SELF)->delegate = c->r[2]; }
NM(tf_delegate) { c->r[0] = field_of(SELF)->delegate; }
NM(tf_become_first) {
    uint32_t self = SELF;
    if (self == pending_field && !prompting) {
        Field *f = field_of(self);
        platform_text_prompt(f->text ? ns_cstr(f->text) : "");
        prompting = 1;
        rt_log("[text] asking for text (was \"%s\")", f->text ? ns_cstr(f->text) : "");
    }
    c->r[0] = 1;
}
NM(tf_nop) { (void)c; }

static uint32_t ivar_offset(uint32_t cls, const char *name) {
    for (uint32_t k = cls; k; k = LD32(k + 4)) {
        uint32_t ro = LD32(k + 16) & ~3u, il = LD32(ro + 28);
        if (!il) continue;
        uint32_t es = LD32(il), n = LD32(il + 4);
        for (uint32_t i = 0; i < n; i++) {
            uint32_t iv = il + 8 + es * i;
            if (!strcmp(STR(LD32(iv + 4)), name)) return LD32(LD32(iv));
        }
    }
    return 0;
}

void nib_load_text_entry(CPU *c, uint32_t owner) {
    extern int ui_width, ui_height;
    uint32_t viewcls = objc_class("UIView");
    uint32_t view = objc_send(c, objc_alloc(viewcls), S("initWithFrame:"), 4, 0, 0, f2u(480), f2u(320));
    uint32_t field = objc_send(c, objc_alloc(cls_textfield), S("initWithFrame:"), 4, 0, 0, f2u(234), f2u(31));
    objc_send(c, view, S("addSubview:"), 1, field);
    uint32_t off = ivar_offset(object_class(owner), "textField");
    if (off) ST32(owner + off, field);
    field_of(field)->delegate = owner;
    objc_send(c, owner, S("setView:"), 1, view);
    pending_owner = owner; pending_field = field;
    rt_log("[text] built the name entry view for %s", class_name(object_class(owner)));
    /* the keyboard comes up when the game makes the field first responder; ask now too, in case it doesn't */
    objc_send(c, field, S("becomeFirstResponder"), 0);
    (void)ui_width; (void)ui_height;
}

void text_input_pump(CPU *c) {
    if (!prompting) return;
    char buf[256];
    int r = platform_text_poll(buf, sizeof buf);
    if (!r) return;
    prompting = 0;
    uint32_t owner = pending_owner, field = pending_field;
    pending_owner = pending_field = 0;
    if (r > 0) {
        objc_send(c, field, S("setText:"), 1, ns_string(buf));
        if (responds(owner, S("onEditingChanged:"))) objc_send(c, owner, S("onEditingChanged:"), 1, field);
        rt_log("[text] OK: \"%s\"", buf);
        objc_send(c, owner, S("onCommitClicked:"), 1, 0);
    } else {
        rt_log("[text] cancelled");
        objc_send(c, owner, S("onCancelClicked:"), 1, 0);
    }
}

static NClass *K;
#define DEF(sel, fn) native_method(K, sel, fn)
void text_setup(void) {
    K = native_class("UIControl", "UIView", 8);
    K = native_class("UITextField", "UIControl", 8); cls_textfield = native_class_addr(K);
    DEF("text", tf_text); DEF("setText:", tf_set_text); DEF("setDelegate:", tf_set_delegate);
    DEF("delegate", tf_delegate); DEF("becomeFirstResponder", tf_become_first);
    DEF("resignFirstResponder", tf_nop); DEF("setPlaceholder:", tf_nop); DEF("setKeyboardType:", tf_nop);
    DEF("setReturnKeyType:", tf_nop); DEF("setAutocorrectionType:", tf_nop); DEF("setAutocapitalizationType:", tf_nop);
}
