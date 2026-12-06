#pragma once
#include "rt.h"

typedef struct { uint64_t *keys, *vals; uint32_t cap, count; } HMap;
void hmap_put(HMap *h, uint64_t k, uint64_t v);
int hmap_get(HMap *h, uint64_t k, uint64_t *v);
void hmap_del(HMap *h, uint64_t k);

typedef struct NClass NClass;
NClass *native_class(const char *name, const char *super, uint32_t instance_size);
void native_method(NClass *n, const char *sel, GuestFn fn);   /* "+name" for class methods */
uint32_t native_class_addr(NClass *n);

const char *sel_name(uint32_t sel);
const char *class_name(uint32_t cls);
uint32_t class_super(uint32_t cls);
uint32_t object_class(uint32_t obj);
uint32_t lookup_imp(uint32_t cls, uint32_t sel);
int responds(uint32_t obj, uint32_t sel);
int is_kind_of(uint32_t obj, uint32_t cls);
uint32_t objc_alloc(uint32_t cls);
uint32_t class_instance_size(uint32_t cls);
void obj_retain(uint32_t o);
int obj_release(uint32_t o);
uint32_t obj_retain_count(uint32_t o);
void *native_state(uint32_t o);
void set_native_state(uint32_t o, void *p);
void objc_load_image(void);
void objc_runtime_init(void);
uint32_t objc_empty_word(void);
const ImageSection *image_section(const char *seg, const char *name);
void rt_define_data(const char *name, uint32_t addr);

/* Foundation helpers */
uint32_t ns_string(const char *s);              /* an autoreleased NSString */
const char *ns_cstr(uint32_t str);              /* host view of a string's UTF-8 (NUL-terminated) */
uint32_t ns_number_int(int v);
uint32_t autorelease(uint32_t o);

#define SELF (c->r[0])
#define NM(n) static void n(CPU *c)
