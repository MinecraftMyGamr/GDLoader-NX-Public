#pragma once
#include "common.h"

/* Minimal ELF64 definitions (AArch64 Android .so files) */
typedef struct {
  unsigned char e_ident[16];
  uint16_t e_type, e_machine;
  uint32_t e_version;
  uint64_t e_entry, e_phoff, e_shoff;
  uint32_t e_flags;
  uint16_t e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx;
} Elf64_Ehdr_;

typedef struct {
  uint32_t p_type, p_flags;
  uint64_t p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align;
} Elf64_Phdr_;

typedef struct {
  uint32_t sh_name, sh_type;
  uint64_t sh_flags, sh_addr, sh_offset, sh_size;
  uint32_t sh_link, sh_info;
  uint64_t sh_addralign, sh_entsize;
} Elf64_Shdr_;

typedef struct {
  uint32_t st_name;
  unsigned char st_info, st_other;
  uint16_t st_shndx;
  uint64_t st_value, st_size;
} Elf64_Sym_;

typedef struct {
  uint64_t r_offset, r_info;
  int64_t r_addend;
} Elf64_Rela_;

typedef struct so_module {
  char name[64];
  uint8_t *heap;       /* writable staging copy (valid until mapped) */
  uintptr_t base;      /* final virtual address */
  size_t size;
  int mapped;
  uint64_t phoff;
  Elf64_Phdr_ phdrs[16];
  int phnum;
  uint64_t dynsym, dynstr; /* offsets */
  size_t num_syms;
  uint64_t rela, jmprel;   /* offsets */
  size_t num_rela, num_jmprel;
  uint64_t init_array, init_func;
  size_t num_init;
  uintptr_t *symcache;
  size_t tramp_off, tramp_used; /* extra pages: [tramp_off] hook trampolines, [tramp_off+0x1000] resume slots */
  uint32_t *hidx, hmask;        /* symbol name hash index */
  uint8_t *wx;                  /* unused */
  int patchable;                /* code may be patched at run time (Geode): set before so_map */
  int hide_cxx_eh;              /* hide C++ exception symbols from other modules (as Geode's launcher does) */
  struct so_module *next;
} so_module;

typedef void *(*so_resolver)(so_module *mod, const char *name);

extern so_module *so_list;

int so_load(so_module *mod, const char *path, const char *name);
int so_relocate(so_module *mod, so_resolver res);
int so_hook(so_module *mod, const char *sym, void *dst);
/* hook that keeps the original callable: returns a pointer to call the original, or NULL */
void *so_hook_tramp(so_module *mod, const char *sym, void *dst);
int so_map(so_module *mod);
void so_run_init(so_module *mod);
void *so_symbol(so_module *mod, const char *name);
so_module *so_find_addr(uintptr_t addr);
const char *so_describe_addr(uintptr_t addr, char *buf, size_t len);
/* nearest exported function at or below addr; returns its name and address */
const char *so_nearest_symbol(uintptr_t addr, uintptr_t *sym_addr);

/* global symbol lookup over loaded modules in load order (skips `req`) */
void *so_global_lookup(const char *name, so_module *req);
/* dlopen-style: load, relocate, map and run constructors (or return the already loaded module) */
so_module *so_open(const char *path, so_resolver res);
so_module *so_by_name(const char *name);
/* imports.c: resolver for libraries loaded after GD */
void *imports_resolve_dynamic(so_module *mod, const char *name);

/* Emulated read-write-execute memory (Horizon forbids W+X): pages flip between RW and RX on demand. */
void *xmem_alloc(size_t len);
int xmem_free(void *p);
int xmem_protect(void *p, size_t len, int prot);   /* prot: Linux PROT_* bits */
int xmem_write(void *dst, const void *src, int c, size_t n);   /* src NULL: fill with c; 1 if dst was code */
void xmem_register_module(so_module *mod);
void xmem_commit(void);                            /* make every pending RW code page RX again */
uintptr_t xmem_fault(ThreadExceptionDump *ctx);   /* returns a resume slot, or 0 if not ours */
void xmem_resume(ThreadExceptionDump *ctx, uintptr_t slot) __attribute__((noreturn));
