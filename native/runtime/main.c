/* Starts the recompiled game: memory, the image, the runtime classes, static constructors, main(). */
#include "objc.h"
#include <unistd.h>

void load_image(const char *exe);
void foundation_setup(void);
void uikit_setup(void);
void gl_init(void);
void libc_setup_stdio(void);
uint32_t make_rune_locale(void);
extern uint32_t guest_stdin, guest_stdout, guest_stderr;
void platform_window_size(int *w, int *h);
void gl_set_surface(int w, int h);
void gl_set_logical(int w, int h);
extern int ui_width, ui_height;

static uint32_t ptr_to(uint32_t v) { uint32_t p = gmalloc(4); ST32(p, v); return p; }

/* objc classes and the data symbols the image binds to; runs before the image's pointers are bound */
void rt_define_data_symbols(void) {
    objc_runtime_init();
    foundation_setup();
    uikit_setup();
    extern void text_setup(void); text_setup();
    extern void nib_setup(void); nib_setup();
    extern void cf_setup(void); cf_setup();
    extern void net_setup(void); net_setup();
    extern void foundation2_setup(void); foundation2_setup();
    extern void cxx_setup(void); cxx_setup();
    rt_define_data("__objc_empty_cache", objc_empty_word());
    rt_define_data("__objc_empty_vtable", objc_empty_word());
    libc_setup_stdio();
    rt_define_data("___stdinp", ptr_to(guest_stdin));
    rt_define_data("___stdoutp", ptr_to(guest_stdout));
    rt_define_data("___stderrp", ptr_to(guest_stderr));
    rt_define_data("__DefaultRuneLocale", make_rune_locale());
    rt_define_data("_kCFAllocatorDefault", ptr_to(0));
    rt_define_data("_kCFAllocatorSystemDefault", ptr_to(0));
    extern uint32_t ns_string_new(const char *s);
    rt_define_data("_kCFRunLoopCommonModes", ptr_to(ns_string_new("kCFRunLoopCommonModes")));
    rt_define_data("_NSDefaultRunLoopMode", ptr_to(ns_string_new("kCFRunLoopDefaultMode")));
    rt_define_data("_kEAGLColorFormatRGBA8", ptr_to(ns_string_new("EAGLColorFormatRGBA8")));
    /* string constants from AVFoundation, MediaPlayer, CFNetwork and CoreFoundation */
    static const char *const strs[] = {"_AVAudioSessionCategoryAmbient", "_AVAudioSessionCategorySoloAmbient",
        "_AVAudioSessionCategoryPlayback", "_MPMediaItemPropertyGenre", "_MPMediaItemPropertyTitle",
        "_MPMoviePlayerPlaybackDidFinishNotification", "_MPMusicPlayerControllerNowPlayingItemDidChangeNotification",
        "_MPMusicPlayerControllerPlaybackStateDidChangeNotification", "_NSHTTPCookieDomain", "_NSHTTPCookieName",
        "_NSHTTPCookiePath", "_NSHTTPCookieValue", "_NSLocalizedDescriptionKey", "_kCAGravityCenter",
        "_kCFBundleVersionKey", "_kCFLocaleLanguageCode", "_kCFBundleIdentifierKey"};
    for (unsigned k = 0; k < sizeof strs / sizeof *strs; k++) {
        const char *v = strs[k] + 1;
        if (!strncmp(v, "kCF", 3)) v += 1;          /* kCFBundleVersionKey's value is "CFBundleVersion" */
        char buf[96]; snprintf(buf, sizeof buf, "%s", v);
        size_t l = strlen(buf);
        if (!strncmp(strs[k], "_kCFBundle", 10) && l > 3 && !strcmp(buf + l - 3, "Key")) buf[l - 3] = 0;
        if (!strcmp(strs[k], "_kCFLocaleLanguageCode")) snprintf(buf, sizeof buf, "kCFLocaleLanguageCodeKey");
        rt_define_data(strs[k], ptr_to(ns_string_new(buf)));
    }
    rt_define_data("_kEAGLColorFormatRGB565", ptr_to(ns_string_new("EAGLColorFormatRGB565")));
    rt_define_data("_kEAGLDrawablePropertyColorFormat", ptr_to(ns_string_new("EAGLDrawablePropertyColorFormat")));
    rt_define_data("_kEAGLDrawablePropertyRetainedBacking", ptr_to(ns_string_new("EAGLDrawablePropertyRetainedBacking")));
    /* more string constants (the value is the name without its leading k) */
    static const char *const more[][2] = {
        {"_NSInternalInconsistencyException", "NSInternalInconsistencyException"},
        {"_NSLocaleCountryCode", "kCFLocaleCountryCodeKey"}, {"_NSMachErrorDomain", "NSMachErrorDomain"},
        {"_NSOSStatusErrorDomain", "NSOSStatusErrorDomain"}, {"_NSPOSIXErrorDomain", "NSPOSIXErrorDomain"},
        {"_NSUnderlyingErrorKey", "NSUnderlyingError"}, {"_kCFHTTPVersion1_1", "HTTP/1.1"},
        {"_kCFRunLoopDefaultMode", "kCFRunLoopDefaultMode"},
        {"_kCFStreamPropertySSLSettings", "kCFStreamPropertySSLSettings"},
        {"_kCFStreamPropertyShouldCloseNativeSocket", "kCFStreamPropertyShouldCloseNativeSocket"},
        {"_kCFStreamPropertySocketNativeHandle", "kCFStreamPropertySocketNativeHandle"}};
    for (unsigned k = 0; k < sizeof more / sizeof *more; k++) rt_define_data(more[k][0], ptr_to(ns_string_new(more[k][1])));
    /* CFStream error domains are numbers */
    static const char *const domains[] = {"_kCFStreamErrorDomainNetDB", "_kCFStreamErrorDomainSystemConfiguration",
        "_kCFStreamErrorDomainSSL", "_kCFStreamErrorDomainMach", "_kCFStreamErrorDomainNetServices", "_kCFStreamErrorDomainSOCKS"};
    static const uint32_t dvals[] = {12, 13, 3, 11, 10, 9};
    for (unsigned k = 0; k < 6; k++) { uint32_t w = gmalloc(4); ST32(w, dvals[k]); rt_define_data(domains[k], w); }
    /* networking and Mach words */
    rt_define_data("_in6addr_any", gcalloc(1, 16));
    uint32_t lo = gcalloc(1, 16); M[lo + 15] = 1; rt_define_data("_in6addr_loopback", lo);
    rt_define_data("_h_errno", gcalloc(1, 4));
    uint32_t task = gmalloc(4); ST32(task, 0x103); rt_define_data("_mach_task_self_", task);
    /* C++ type_info vtables: only their addresses are compared */
    rt_define_data("__ZTVN10__cxxabiv117__class_type_infoE", gcalloc(1, 64));
    rt_define_data("__ZTVN10__cxxabiv120__si_class_type_infoE", gcalloc(1, 64));
    rt_define_data("__ZTVN10__cxxabiv121__vmi_class_type_infoE", gcalloc(1, 64));
}

GuestFn import_function(const char *name) { (void)name; return NULL; }

#include <dlfcn.h>
/* loads a compiled game (its .so) and starts it */
int game_start(const char *game_so, const char *exe, const char *bundle, const char *documents) {
    void *lib = dlopen(game_so, RTLD_NOW);
    if (!lib) rt_fatal(NULL, "cannot load %s: %s", game_so, dlerror());
    G = dlsym(lib, "ppn_game");
    if (!G) rt_fatal(NULL, "%s is not a compiled game", game_so);
    if (G->abi != PPN_ABI) rt_fatal(NULL, "%s was compiled for another version of the runtime", game_so);
    snprintf(rt_bundle_path, sizeof rt_bundle_path, "%s", bundle);
    snprintf(rt_documents_path, sizeof rt_documents_path, "%s", documents);
    load_image(exe);
    objc_load_image();
    CPU *c = cpu_new();
    current_cpu = c;
    extern CPU *main_cpu_for_trace; main_cpu_for_trace = c;
    /* an iPad-only game (UIDeviceFamily 2 alone) gets an iPad's 768x1024 screen */
    extern int app_device_family(void); extern int ui_width, ui_height;
    int family = app_device_family();
    if ((family & 4) && !(family & 2)) { ui_width = 768; ui_height = 1024; rt_log("[ui] an iPad game: 768x1024 screen"); }
    int w, h; platform_window_size(&w, &h);
    gl_init();
    extern int app_start_landscape(void); extern void gl_set_orientation(int);
    int land = app_start_landscape();
    if (land) rt_log("[ui] starts in landscape (home button on the %s)", land > 0 ? "right" : "left");
    gl_set_orientation(land);
    gl_set_logical(ui_width, ui_height);
    gl_set_surface(w, h);
    if (chdir(bundle)) rt_log("cannot chdir to %s", bundle);
    /* static constructors */
    const ImageSection *s = image_section("__DATA", "__mod_init_func");
    if (s) {
        rt_log("running %u static constructors", s->size / 4);
        for (uint32_t a = s->addr; a < s->addr + s->size; a += 4) call_guest4(c, LD32(a), 0, 0, 0, 0);
    }
    /* main(argc, argv, envp, apple) */
    uint32_t argv = gmalloc(16), path = gstrdup(exe);
    ST32(argv, path); ST32(argv + 4, 0);
    uint32_t envp = gcalloc(1, 8);
    rt_log("calling main");
    call_guest4(c, G->main, 1, argv, envp, envp);
    rt_log("main returned %d", (int)c->r[0]);
    return (int)c->r[0];
}
