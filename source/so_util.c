#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#include "so_util.h"

#define PT_LOAD 1
#define PT_DYNAMIC 2
#define PF_X 1
#define PF_W 2
#define SHT_DYNSYM 11

#define DT_NULL 0
#define DT_PLTRELSZ 2
#define DT_STRTAB 5
#define DT_SYMTAB 6
#define DT_RELA 7
#define DT_RELASZ 8
#define DT_INIT 12
#define DT_JMPREL 23
#define DT_INIT_ARRAY 25
#define DT_INIT_ARRAYSZ 27

#define R_AARCH64_NONE 0
#define R_AARCH64_ABS64 257
#define R_AARCH64_GLOB_DAT 1025
#define R_AARCH64_JUMP_SLOT 1026
#define R_AARCH64_RELATIVE 1027

#define ALIGN_UP(x, a) (((x) + ((a) - 1)) & ~((uint64_t)(a) - 1))
#define ALIGN_DOWN(x, a) ((x) & ~((uint64_t)(a) - 1))

so_module *so_list = NULL;
static so_module *g_order[64];
static int g_norder;
static Mutex g_xlock;

static inline uint8_t *P(so_module *m, uint64_t off) {
  return (m->mapped ? (uint8_t *)m->base : m->heap) + off;
}
static inline Elf64_Sym_ *SYM(so_module *m, size_t i) {
  return (Elf64_Sym_ *)P(m, m->dynsym) + i;
}
static inline const char *STR(so_module *m, uint32_t off) {
  return (const char *)P(m, m->dynstr) + off;
}

/* asm stub (stubs.s): saves x16 (GOT slot) and lr, then calls unresolved_called */
extern void unresolved_stub(void);

void unresolved_called(uint64_t got, uint64_t lr) {
  char where[160];
  const char *name = "?";
  for (so_module *m = so_list; m; m = m->next) {
    if (!m->mapped || got < m->base || got >= m->base + m->size) continue;
    uint64_t off = got - m->base;
    Elf64_Rela_ *r = (Elf64_Rela_ *)P(m, m->jmprel);
    for (size_t i = 0; i < m->num_jmprel; i++) {
      if (r[i].r_offset == off) { name = STR(m, SYM(m, r[i].r_info >> 32)->st_name); break; }
    }
    if (!strcmp(name, "?")) {
      r = (Elf64_Rela_ *)P(m, m->rela);
      for (size_t i = 0; i < m->num_rela; i++)
        if (r[i].r_offset == off) { name = STR(m, SYM(m, r[i].r_info >> 32)->st_name); break; }
    }
  }
  log_printf("UNRESOLVED IMPORT CALLED: %s (from %s)", name, so_describe_addr(lr, where, sizeof(where)));
}

static uint32_t name_hash(const char *s) {
  uint32_t h = 2166136261u;
  while (*s) { h ^= (uint8_t)*s++; h *= 16777619u; }
  return h;
}
static void build_index(so_module *m) {
  uint32_t n = 1;
  while (n < m->num_syms * 2) n <<= 1;
  m->hidx = calloc(n, sizeof(uint32_t));
  m->hmask = n - 1;
  if (!m->hidx) return;
  for (size_t i = 1; i < m->num_syms; i++) {
    Elf64_Sym_ *s = SYM(m, i);
    if (s->st_shndx == 0 || !s->st_name) continue;
    uint32_t h = name_hash(STR(m, s->st_name)) & m->hmask;
    while (m->hidx[h]) h = (h + 1) & m->hmask;
    m->hidx[h] = (uint32_t)i;
  }
}

int so_load(so_module *mod, const char *path, const char *name) {
  memset(mod, 0, sizeof(*mod));
  strncpy(mod->name, name, sizeof(mod->name) - 1);

  FILE *f = fopen(path, "rb");
  if (!f) { log_printf("so_load: cannot open %s", path); return -1; }
  fseek(f, 0, SEEK_END);
  long fsize = ftell(f);
  fseek(f, 0, SEEK_SET);
  uint8_t *buf = malloc(fsize);
  if (!buf) { fclose(f); log_printf("so_load: out of memory reading %s (%ld bytes)", path, fsize); return -1; }
  if (fread(buf, 1, fsize, f) != (size_t)fsize) { fclose(f); free(buf); log_printf("so_load: short read %s", path); return -1; }
  fclose(f);

  Elf64_Ehdr_ *eh = (Elf64_Ehdr_ *)buf;
  if (memcmp(eh->e_ident, "\x7f" "ELF", 4) || eh->e_ident[4] != 2 || eh->e_machine != 183) {
    log_printf("so_load: %s is not an AArch64 ELF64 (machine %u)", path, eh->e_machine);
    free(buf);
    return -2;
  }

  Elf64_Phdr_ *ph = (Elf64_Phdr_ *)(buf + eh->e_phoff);
  uint64_t max_end = 0;
  mod->phnum = eh->e_phnum > 16 ? 16 : eh->e_phnum;
  mod->phoff = eh->e_phoff;
  for (int i = 0; i < eh->e_phnum; i++) {
    if (i < 16) mod->phdrs[i] = ph[i];
    if (ph[i].p_type == PT_LOAD && ph[i].p_vaddr + ph[i].p_memsz > max_end)
      max_end = ph[i].p_vaddr + ph[i].p_memsz;
  }
  mod->size = ALIGN_UP(max_end, 0x1000);
  mod->tramp_off = mod->size;
  mod->tramp_used = 0;
  mod->size += 0x2000;

  mod->heap = memalign(0x1000, mod->size);
  if (!mod->heap) { free(buf); log_printf("so_load: out of memory (%zu bytes) for %s", mod->size, name); return -3; }
  memset(mod->heap, 0, mod->size);
  for (int i = 0; i < eh->e_phnum; i++)
    if (ph[i].p_type == PT_LOAD)
      memcpy(mod->heap + ph[i].p_vaddr, buf + ph[i].p_offset, ph[i].p_filesz);

  /* dynamic symbol table size from the section headers */
  Elf64_Shdr_ *sh = (Elf64_Shdr_ *)(buf + eh->e_shoff);
  for (int i = 0; i < eh->e_shnum; i++) {
    if (sh[i].sh_type == SHT_DYNSYM) {
      mod->dynsym = sh[i].sh_addr;
      mod->num_syms = sh[i].sh_size / sizeof(Elf64_Sym_);
      mod->dynstr = sh[sh[i].sh_link].sh_addr;
    }
  }

  for (int i = 0; i < eh->e_phnum; i++) {
    if (ph[i].p_type != PT_DYNAMIC) continue;
    uint64_t *dyn = (uint64_t *)(mod->heap + ph[i].p_vaddr);
    for (; dyn[0] != DT_NULL; dyn += 2) {
      switch (dyn[0]) {
        case DT_RELA: mod->rela = dyn[1]; break;
        case DT_RELASZ: mod->num_rela = dyn[1] / sizeof(Elf64_Rela_); break;
        case DT_JMPREL: mod->jmprel = dyn[1]; break;
        case DT_PLTRELSZ: mod->num_jmprel = dyn[1] / sizeof(Elf64_Rela_); break;
        case DT_INIT_ARRAY: mod->init_array = dyn[1]; break;
        case DT_INIT_ARRAYSZ: mod->num_init = dyn[1] / 8; break;
        case DT_INIT: mod->init_func = dyn[1]; break;
        case DT_SYMTAB: if (!mod->dynsym) mod->dynsym = dyn[1]; break;
        case DT_STRTAB: if (!mod->dynstr) mod->dynstr = dyn[1]; break;
        default: break;
      }
    }
  }
  free(buf);

  if (!mod->dynsym || !mod->num_syms) { log_printf("so_load: %s has no dynsym", name); return -4; }

  virtmemLock();
  void *va = virtmemFindCodeMemory(mod->size, 0x1000);
  if (va) virtmemAddReservation(va, mod->size);
  virtmemUnlock();
  if (!va) { log_printf("so_load: no virtual address space for %s", name); return -5; }
  mod->base = (uintptr_t)va;

  mod->symcache = calloc(mod->num_syms, sizeof(uintptr_t));
  mod->wx = calloc(mod->size / 0x1000, 1);
  build_index(mod);
  mod->next = so_list;
  so_list = mod;
  if (g_norder < 64) g_order[g_norder++] = mod;
  log_printf("so_load: %s size=0x%zx base=0x%lx syms=%zu rela=%zu plt=%zu init=%zu",
             name, mod->size, (unsigned long)mod->base, mod->num_syms, mod->num_rela, mod->num_jmprel, mod->num_init);
  return 0;
}

static uintptr_t resolve_sym(so_module *mod, size_t idx, so_resolver res, int *unresolved) {
  if (idx == 0) return 0;
  if (mod->symcache[idx]) return mod->symcache[idx];
  Elf64_Sym_ *s = SYM(mod, idx);
  const char *name = STR(mod, s->st_name);
  uintptr_t v = 0;
  if (s->st_shndx != 0) {
    v = mod->base + s->st_value;
  } else {
    v = (uintptr_t)res(mod, name);
    if (!v) {
      int bind = s->st_info >> 4;
      if (bind == 2 /* STB_WEAK */) {
        mod->symcache[idx] = 0;
        return 0;
      }
      log_printf("  unresolved: %s", name);
      (*unresolved)++;
      v = (uintptr_t)unresolved_stub;
    }
  }
  mod->symcache[idx] = v;
  return v;
}

static int do_relocs(so_module *mod, uint64_t off, size_t n, so_resolver res, int *unresolved) {
  Elf64_Rela_ *r = (Elf64_Rela_ *)(mod->heap + off);
  for (size_t i = 0; i < n; i++) {
    uint32_t type = (uint32_t)r[i].r_info;
    size_t symidx = r[i].r_info >> 32;
    uint64_t *where = (uint64_t *)(mod->heap + r[i].r_offset);
    switch (type) {
      case R_AARCH64_NONE: break;
      case R_AARCH64_RELATIVE: *where = mod->base + r[i].r_addend; break;
      case R_AARCH64_ABS64:
      case R_AARCH64_GLOB_DAT:
      case R_AARCH64_JUMP_SLOT: {
        uintptr_t s = resolve_sym(mod, symidx, res, unresolved);
        *where = s ? s + r[i].r_addend : 0;
        break;
      }
      default:
        log_printf("so_relocate: %s unknown relocation type %u at 0x%lx", mod->name, type, (unsigned long)r[i].r_offset);
        return -1;
    }
  }
  return 0;
}

int so_relocate(so_module *mod, so_resolver res) {
  int unresolved = 0;
  if (do_relocs(mod, mod->rela, mod->num_rela, res, &unresolved)) return -1;
  if (do_relocs(mod, mod->jmprel, mod->num_jmprel, res, &unresolved)) return -1;
  log_printf("so_relocate: %s done, %d unresolved imports", mod->name, unresolved);
  return 0;
}

/* Hooks are a single "b veneer" at the function entry; the veneer (in the module's trampoline page) does
   the absolute jump. Geode/TulipHook can relocate a plain branch, but not a literal load whose data it then
   overwrites with its own patch (that made hooked calls loop back into themselves). */
static uint32_t *hook_entry(so_module *mod, const char *sym, uint64_t *entry_off) {
  for (size_t i = 1; i < mod->num_syms; i++) {
    Elf64_Sym_ *s = SYM(mod, i);
    if (s->st_shndx == 0 || strcmp(STR(mod, s->st_name), sym)) continue;
    *entry_off = s->st_value;
    return (uint32_t *)(mod->heap + s->st_value);
  }
  log_printf("so_hook: symbol %s not found in %s", sym, mod->name);
  return NULL;
}
static int write_branch_to_veneer(so_module *mod, uint64_t entry_off, void *dst) {
  if (mod->tramp_used + 16 > 0x1000) { log_printf("so_hook: trampoline page full"); return -1; }
  uint64_t voff = mod->tramp_off + mod->tramp_used;
  uint32_t *v = (uint32_t *)(mod->heap + voff);
  v[0] = 0x58000050; /* ldr x16, #8 */
  v[1] = 0xd61f0200; /* br x16 */
  uint64_t a = (uint64_t)dst;
  memcpy(&v[2], &a, 8);
  mod->tramp_used += 16;
  int64_t rel = (int64_t)voff - (int64_t)entry_off;
  if (rel >= (1LL << 27) || rel < -(1LL << 27)) { log_printf("so_hook: veneer out of branch range"); return -1; }
  *(uint32_t *)(mod->heap + entry_off) = 0x14000000 | ((uint32_t)(rel >> 2) & 0x3ffffff);
  return 0;
}

int so_hook(so_module *mod, const char *sym, void *dst) {
  if (mod->mapped) return -1;
  uint64_t off;
  if (!hook_entry(mod, sym, &off) || write_branch_to_veneer(mod, off, dst)) return -1;
  log_printf("so_hook: %s -> %p", sym, dst);
  return 0;
}

static int pc_relative(uint32_t w) {
  return (w & 0x1f000000) == 0x10000000 ||  /* adr/adrp */
         (w & 0x7c000000) == 0x14000000 ||  /* b/bl */
         (w & 0xff000010) == 0x54000000 ||  /* b.cond */
         (w & 0x7e000000) == 0x34000000 ||  /* cbz/cbnz */
         (w & 0x7e000000) == 0x36000000 ||  /* tbz/tbnz */
         (w & 0x3b000000) == 0x18000000;    /* ldr literal */
}

void *so_hook_tramp(so_module *mod, const char *sym, void *dst) {
  if (mod->mapped) return NULL;
  uint64_t off;
  uint32_t *code = hook_entry(mod, sym, &off);
  if (!code) return NULL;
  for (int k = 0; k < 4; k++)
    if (pc_relative(code[k])) { log_printf("so_hook_tramp: %s starts with PC-relative code, not hooked", sym); return NULL; }
  if (mod->tramp_used + 32 + 16 > 0x1000) { log_printf("so_hook_tramp: trampoline page full"); return NULL; }
  /* original: its first 4 instructions, then back to entry+16 (past our branch, or a 16-byte TulipHook patch) */
  uint32_t *t = (uint32_t *)(mod->heap + mod->tramp_off + mod->tramp_used);
  memcpy(t, code, 16);
  t[4] = 0x58000050; /* ldr x16, #8 */
  t[5] = 0xd61f0200; /* br x16 */
  uint64_t back = mod->base + off + 16;
  memcpy(&t[6], &back, 8);
  void *orig = (void *)(mod->base + mod->tramp_off + mod->tramp_used);
  mod->tramp_used += 32;
  if (write_branch_to_veneer(mod, off, dst)) return NULL;
  log_printf("so_hook_tramp: %s -> %p (original via %p)", sym, dst, orig);
  return orig;
}

int so_map(so_module *mod) {
  Handle self = envGetOwnProcessHandle();
  if (self == INVALID_HANDLE) { log_printf("so_map: own process handle unavailable"); return -1; }
  armDCacheFlush(mod->heap, mod->size);
  Result rc = svcMapProcessCodeMemory(self, mod->base, (u64)mod->heap, mod->size);
  if (R_FAILED(rc)) { log_printf("so_map: svcMapProcessCodeMemory(%s) failed 0x%x", mod->name, rc); return -2; }

  rc = svcSetProcessMemoryPermission(self, mod->base, mod->size, Perm_R);
  if (R_FAILED(rc)) log_printf("so_map: base perm R failed 0x%x", rc);
  for (int i = 0; i < mod->phnum; i++) {
    Elf64_Phdr_ *p = &mod->phdrs[i];
    if (p->p_type != PT_LOAD) continue;
    uint64_t start = ALIGN_DOWN(p->p_vaddr, 0x1000);
    uint64_t end = ALIGN_UP(p->p_vaddr + p->p_memsz, 0x1000);
    u32 perm = (p->p_flags & PF_W) ? Perm_Rw : (p->p_flags & PF_X) ? Perm_Rx : Perm_R;
    rc = svcSetProcessMemoryPermission(self, mod->base + start, end - start, perm);
    if (R_FAILED(rc)) {
      log_printf("so_map: perm %u for %s [0x%lx-0x%lx] failed 0x%x", perm, mod->name,
                 (unsigned long)start, (unsigned long)end, rc);
      return -3;
    }
  }
  rc = svcSetProcessMemoryPermission(self, mod->base + mod->tramp_off, 0x2000, Perm_Rx);
  if (R_FAILED(rc)) log_printf("so_map: trampoline page perm failed 0x%x", rc);
  armICacheInvalidate((void *)mod->base, mod->size);
  mod->mapped = 1;
  if (mod->patchable) xmem_register_module(mod);
  log_printf("so_map: %s mapped at 0x%lx", mod->name, (unsigned long)mod->base);
  return 0;
}

void so_run_init(so_module *mod) {
  if (mod->init_func) {
    log_printf("so_run_init: %s DT_INIT", mod->name);
    ((void (*)(void))(mod->base + mod->init_func))();
  }
  uintptr_t *arr = (uintptr_t *)(mod->base + mod->init_array);
  for (size_t i = 0; i < mod->num_init; i++) {
    if (arr[i] == 0 || arr[i] == (uintptr_t)-1) continue;
    ((void (*)(void))arr[i])();
  }
  log_printf("so_run_init: %s ran %zu constructors", mod->name, mod->num_init);
}

void *so_symbol(so_module *mod, const char *name) {
  if (!mod->hidx) return NULL;
  for (uint32_t h = name_hash(name) & mod->hmask, i; (i = mod->hidx[h]); h = (h + 1) & mod->hmask) {
    Elf64_Sym_ *s = SYM(mod, i);
    if (!strcmp(STR(mod, s->st_name), name)) return (void *)(mod->base + s->st_value);
  }
  return NULL;
}

/* GD statically links libc++abi; Geode's launcher hides these so Geode and mods use libc++_shared's */
static const char *const cxx_eh_syms[] = {
  "__gxx_personality_v0", "__cxa_throw", "__cxa_rethrow", "__cxa_allocate_exception", "__cxa_end_catch",
  "__cxa_begin_catch", "__cxa_guard_abort", "__cxa_guard_acquire", "__cxa_guard_release", "__cxa_free_exception",
};
void *so_global_lookup(const char *name, so_module *req) {
  for (int i = 0; i < g_norder; i++) {
    so_module *m = g_order[i];
    if (m == req || !m->mapped) continue;
    if (m->hide_cxx_eh && name[0] == '_' && name[1] == '_') {
      int hidden = 0;
      for (size_t k = 0; k < sizeof(cxx_eh_syms) / sizeof(cxx_eh_syms[0]); k++)
        if (!strcmp(name, cxx_eh_syms[k])) { hidden = 1; break; }
      if (hidden) continue;
    }
    void *p = so_symbol(m, name);
    if (p) return p;
  }
  return NULL;
}
so_module *so_by_name(const char *name) {
  for (int i = 0; i < g_norder; i++)
    if (!strcmp(g_order[i]->name, name)) return g_order[i];
  return NULL;
}
so_module *so_open(const char *path, so_resolver res) {
  const char *name = strrchr(path, '/');
  name = name ? name + 1 : path;
  so_module *m = so_by_name(name);
  if (m) return m;
  m = calloc(1, sizeof(*m));
  if (!m) return NULL;
  uint64_t t0 = armTicksToNs(armGetSystemTick());
  if (so_load(m, path, name)) { free(m); return NULL; }
  m->patchable = 1;
  if (so_relocate(m, res) || so_map(m)) return NULL;
  so_run_init(m);
  log_printf("so_open: %s ready in %llu ms", name, (unsigned long long)((armTicksToNs(armGetSystemTick()) - t0) / 1000000));
  return m;
}

const char *so_nearest_symbol(uintptr_t addr, uintptr_t *sym_addr) {
  so_module *m = so_find_addr(addr);
  if (!m || !m->mapped) return NULL;
  uint64_t off = addr - m->base, best = 0;
  const char *bname = NULL;
  for (size_t i = 1; i < m->num_syms; i++) {
    Elf64_Sym_ *s = SYM(m, i);
    if (s->st_shndx == 0 || !s->st_name) continue;
    if (s->st_value <= off && s->st_value >= best && off < s->st_value + (s->st_size ? s->st_size : 1)) { best = s->st_value; bname = STR(m, s->st_name); }
  }
  if (sym_addr) *sym_addr = bname ? m->base + best : 0;
  return bname;
}

/* ------------------------------------------------------------------ */
/* Patchable code (Geode hooks). Horizon never lets a code page become executable again once it was made
   writable, so code always stays Rx and writes go through an Rw mirror of it (svcMapProcessMemory), or,
   if the kernel refuses the mirror, through a brief per-page unmap / write / remap of its backing heap. */
#define PAGE 0x1000UL
typedef struct { uintptr_t code; size_t size; uint8_t *heap; uintptr_t rw; VirtmemReservation *resv; int alloc; } xregion;
static xregion g_xr[128];
static volatile int g_nxr;
static volatile uintptr_t g_busy_page;
static uint8_t g_xbuf[PAGE];

static Handle self_handle(void) { return envGetOwnProcessHandle(); }
static u32 page_perm(uintptr_t a) {
  MemoryInfo mi; u32 pi;
  if (R_FAILED(svcQueryMemory(&mi, &pi, a))) return 0;
  return mi.perm;
}
static void set_perm(uintptr_t a, size_t len, u32 perm) {
  Result rc = svcSetProcessMemoryPermission(self_handle(), a, len, perm);
  if (R_FAILED(rc)) log_printf("xmem: perm %u at 0x%lx+0x%zx failed 0x%x", perm, (unsigned long)a, len, rc);
}
static xregion *xreg_find(uintptr_t a) {
  for (int i = 0; i < g_nxr; i++) if (a >= g_xr[i].code && a < g_xr[i].code + g_xr[i].size) return &g_xr[i];
  return NULL;
}
static void xreg_add(uintptr_t code, size_t size, uint8_t *heap, int alloc) {
  if (g_nxr >= 128) { log_printf("xmem: too many regions"); return; }
  xregion r = {code, size, heap, 0, NULL, alloc};
  virtmemLock();
  void *rw = virtmemFindAslr(size, 0);
  if (rw) r.resv = virtmemAddReservation(rw, size);
  virtmemUnlock();
  if (rw) {
    Result rc = svcMapProcessMemory(rw, self_handle(), code, size);
    if (R_SUCCEEDED(rc)) r.rw = (uintptr_t)rw;
    else {
      static int lg;
      if (lg++ < 3) log_printf("xmem: mirror of 0x%lx+0x%zx refused (0x%x), using page remapping", (unsigned long)code, size, rc);
      virtmemLock(); virtmemRemoveReservation(r.resv); virtmemUnlock();
      r.resv = NULL;
    }
  }
  g_xr[g_nxr] = r;
  __atomic_store_n(&g_nxr, g_nxr + 1, __ATOMIC_RELEASE);
}
/* code ranges of a mapped module that may be patched: executable segments and the trampoline pages */
void xmem_register_module(so_module *mod) {
  mutexLock(&g_xlock);
  for (int i = 0; i < mod->phnum; i++) {
    Elf64_Phdr_ *p = &mod->phdrs[i];
    if (p->p_type != PT_LOAD || !(p->p_flags & PF_X) || (p->p_flags & PF_W)) continue;
    uint64_t start = ALIGN_DOWN(p->p_vaddr, PAGE), end = ALIGN_UP(p->p_vaddr + p->p_memsz, PAGE);
    xreg_add(mod->base + start, end - start, (uint8_t *)mod->heap + start, 0);
  }
  xreg_add(mod->base + mod->tramp_off, 0x2000, (uint8_t *)mod->heap + mod->tramp_off, 0);
  mutexUnlock(&g_xlock);
}

/* write n bytes (src, or byte c if src is NULL) inside one page of region r; caller holds g_xlock */
static void xwrite_page(xregion *r, uintptr_t dst, const void *src, int c, size_t n) {
  uintptr_t off = dst - r->code;
  if (r->rw) {
    void *w = (void *)(r->rw + off);
    if (src) memmove(w, src, n); else memset(w, c, n);
    armDCacheFlush(w, n);
  } else {
    uintptr_t pg = ALIGN_DOWN(dst, PAGE);
    uint8_t *hp = r->heap + (pg - r->code);
    if (src) { memcpy(g_xbuf, src, n); src = g_xbuf; }   /* src may live in the page that goes away */
    Handle self = self_handle();
    g_busy_page = pg;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    Result rc = svcUnmapProcessCodeMemory(self, pg, (u64)hp, PAGE);
    if (R_FAILED(rc)) { g_busy_page = 0; log_printf("xmem: unmap 0x%lx failed 0x%x", (unsigned long)pg, rc); return; }
    if (src) memcpy(hp + (dst - pg), src, n); else memset(hp + (dst - pg), c, n);
    armDCacheFlush(hp, PAGE);
    rc = svcMapProcessCodeMemory(self, pg, (u64)hp, PAGE);
    if (R_FAILED(rc)) log_printf("xmem: remap 0x%lx failed 0x%x", (unsigned long)pg, rc);
    set_perm(pg, PAGE, Perm_Rx);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    g_busy_page = 0;
  }
  armICacheInvalidate((void *)dst, n);
}

/* Returns 1 if [dst, dst+n) is patchable code and was written, 0 if it is ordinary memory. */
int xmem_write(void *dst, const void *src, int c, size_t n) {
  if (!n || !g_nxr) return 0;
  xregion *r = xreg_find((uintptr_t)dst);
  if (!r || (uintptr_t)dst + n > r->code + r->size) return 0;
  mutexLock(&g_xlock);
  uintptr_t d = (uintptr_t)dst;
  const uint8_t *s = src;
  while (n) {
    size_t chunk = PAGE - (d & (PAGE - 1));
    if (chunk > n) chunk = n;
    xwrite_page(r, d, s, c, chunk);
    d += chunk; n -= chunk;
    if (s) s += chunk;
  }
  mutexUnlock(&g_xlock);
  return 1;
}

void *xmem_alloc(size_t len) {
  size_t sz = ALIGN_UP(len, PAGE) + PAGE;              /* last page: resume slots */
  void *heap = memalign(PAGE, sz);
  if (!heap) return NULL;
  memset(heap, 0, sz);
  virtmemLock();
  void *va = virtmemFindCodeMemory(sz, PAGE);
  if (va) virtmemAddReservation(va, sz);
  virtmemUnlock();
  if (!va) { free(heap); return NULL; }
  armDCacheFlush(heap, sz);
  Result rc = svcMapProcessCodeMemory(self_handle(), (u64)va, (u64)heap, sz);
  if (R_FAILED(rc)) { log_printf("xmem_alloc: map failed 0x%x", rc); free(heap); return NULL; }
  set_perm((uintptr_t)va, sz, Perm_Rx);
  mutexLock(&g_xlock);
  xreg_add((uintptr_t)va, sz, heap, 1);
  mutexUnlock(&g_xlock);
  log_printf("xmem_alloc: 0x%zx bytes at %p (code, writable through %s)", len, va, xreg_find((uintptr_t)va) && xreg_find((uintptr_t)va)->rw ? "mirror" : "remapping");
  return va;
}
int xmem_free(void *p) {
  mutexLock(&g_xlock);
  for (int i = 0; i < g_nxr; i++) {
    if (!g_xr[i].alloc || g_xr[i].code != (uintptr_t)p) continue;
    xregion r = g_xr[i];
    g_xr[i] = g_xr[--g_nxr];
    mutexUnlock(&g_xlock);
    Handle self = self_handle();
    if (r.rw) {
      svcUnmapProcessMemory((void *)r.rw, self, r.code, r.size);
      virtmemLock(); virtmemRemoveReservation(r.resv); virtmemUnlock();
    }
    if (R_SUCCEEDED(svcUnmapProcessCodeMemory(self, r.code, (u64)r.heap, r.size))) free(r.heap);
    else log_printf("xmem_free: unmap of %p failed, leaking it", p);
    return 1;
  }
  mutexUnlock(&g_xlock);
  return 0;
}

/* mprotect on patchable code: nothing to do, it is readable, executable and writable (through xmem_write) */
int xmem_protect(void *p, size_t len, int prot) {
  static int lg;
  if (xreg_find((uintptr_t)p) && lg++ < 10) log_printf("mprotect(%p, 0x%zx, %d) on code: emulated", p, len, prot);
  return 0;
}
void xmem_commit(void) {}

/* ---- fault handling: stores into patchable code (emulated) and pages that are being remapped (waited) ---- */
static uint64_t *greg(ThreadExceptionDump *c, int i) {
  return i < 29 ? &c->cpu_gprs[i].x : i == 29 ? &c->fp.x : &c->lr.x;
}
static int64_t sext(uint64_t v, int bits) { return (int64_t)(v << (64 - bits)) >> (64 - bits); }
static void reg_bytes(ThreadExceptionDump *c, int simd, int t, size_t sz, uint8_t *out) {
  if (simd) { memcpy(out, &c->fpu_gprs[t], sz); return; }
  uint64_t v = t == 31 ? 0 : *greg(c, t);
  memcpy(out, &v, sz);
}
static int emulate_store(ThreadExceptionDump *c) {
  uint32_t ins = *(const uint32_t *)c->pc.x;
  int rt = ins & 31, rn = (ins >> 5) & 31, rt2 = (ins >> 10) & 31, simd = (ins >> 26) & 1;
  size_t sz;
  int64_t off;
  int pair = 0, wb = 0, post = 0;
  if ((ins & 0x3b400000) == 0x39000000) {              /* STR (unsigned immediate) */
    int size = ins >> 30;
    if ((ins >> 23) & 1) { if (!simd || size) return 0; size = 4; }
    sz = (size_t)1 << size;
    off = (int64_t)((ins >> 10) & 0xfff) << size;
  } else if ((ins & 0x3b600000) == 0x38000000) {       /* STUR / STR pre/post-index */
    int size = ins >> 30;
    if ((ins >> 23) & 1) { if (!simd || size) return 0; size = 4; }
    sz = (size_t)1 << size;
    off = sext((ins >> 12) & 0x1ff, 9);
    int m = (ins >> 10) & 3;
    if (m == 1) wb = post = 1; else if (m == 3) wb = 1;
  } else if ((ins & 0x3a400000) == 0x28000000) {       /* STP / STNP */
    int opc = ins >> 30;
    sz = simd ? ((size_t)4 << opc) : opc == 0 ? 4 : opc == 2 ? 8 : 0;
    if (!sz || sz > 16) return 0;
    pair = 1;
    off = sext((ins >> 15) & 0x7f, 7) * (int64_t)sz;
    int m = (ins >> 23) & 3;
    if (m == 1) wb = post = 1; else if (m == 3) wb = 1;
  } else {
    return 0;
  }
  uint64_t base = rn == 31 ? c->sp.x : *greg(c, rn);
  uint64_t addr = post ? base : base + off;
  uint8_t buf[32];
  reg_bytes(c, simd, rt, sz, buf);
  if (pair) reg_bytes(c, simd, rt2, sz, buf + sz);
  if (!xmem_write((void *)addr, buf, 0, pair ? 2 * sz : sz)) return 0;
  if (wb) { if (rn == 31) c->sp.x = base + off; else *greg(c, rn) = base + off; }
  return 1;
}
/* a slot near `target`: ldp x16, x17, [sp], #16 ; b target (xmem_resume pushed x16/x17) */
static uintptr_t make_slot(uintptr_t target) {
  uintptr_t slotpg = 0;
  for (int i = 0; i < g_norder && !slotpg; i++) {
    so_module *m = g_order[i];
    if (m->mapped && target >= m->base && target < m->base + m->size) slotpg = m->base + m->tramp_off + PAGE;
  }
  for (int i = 0; i < g_nxr && !slotpg; i++)
    if (g_xr[i].alloc && target >= g_xr[i].code && target < g_xr[i].code + g_xr[i].size) slotpg = g_xr[i].code + g_xr[i].size - PAGE;
  if (!slotpg) return 0;
  static unsigned next;
  uintptr_t slot = slotpg + (__atomic_fetch_add(&next, 1, __ATOMIC_SEQ_CST) % (PAGE / 8)) * 8;
  int64_t off = (int64_t)target - (int64_t)(slot + 4);
  if (off >= (1LL << 27) || off < -(1LL << 27)) return 0;
  uint32_t w[2] = {0xA8C147F0, 0x14000000 | ((uint32_t)(off >> 2) & 0x3ffffff)};
  return xmem_write((void *)slot, w, 0, 8) ? slot : 0;
}
/* Called from the exception handler. Returns where to resume (through xmem_resume), or 0 if not ours. */
uintptr_t xmem_fault(ThreadExceptionDump *ctx) {
  if (!g_nxr) return 0;
  int ia = ctx->error_desc == ThreadExceptionDesc_InstructionAbort;
  int da = ctx->error_desc == ThreadExceptionDesc_Other && ((ctx->esr >> 26) & 0x3f) == 0x24;
  if (!ia && !da) return 0;
  uintptr_t pc = ctx->pc.x, addr = ia ? pc : ctx->far.x;
  if (!xreg_find(addr)) return 0;
  uintptr_t resume = pc;
  if (da && ((ctx->esr >> 6) & 1)) {
    if (!emulate_store(ctx)) { log_printf("xmem: cannot emulate store 0x%08x at 0x%lx", *(const uint32_t *)pc, (unsigned long)pc); return 0; }
    resume = pc + 4;
    static int lg;
    if (lg++ < 5) log_printf("xmem: emulated store into code at 0x%lx", (unsigned long)addr);
  } else {
    /* the page is being rewritten by another thread: wait for it to come back, then retry */
    static uintptr_t last_pc;
    static int repeats;
    if (pc == last_pc && ++repeats > 2000) return 0;
    if (pc != last_pc) { last_pc = pc; repeats = 0; }
    for (int i = 0; i < 100000 && page_perm(ALIGN_DOWN(addr, PAGE)) != Perm_Rx; i++) svcSleepThread(10000);
  }
  return make_slot(resume);
}

so_module *so_find_addr(uintptr_t addr) {
  for (so_module *m = so_list; m; m = m->next)
    if (addr >= m->base && addr < m->base + m->size) return m;
  return NULL;
}

const char *so_describe_addr(uintptr_t addr, char *buf, size_t len) {
  so_module *m = so_find_addr(addr);
  if (!m) { snprintf(buf, len, "0x%lx", (unsigned long)addr); return buf; }
  uint64_t off = addr - m->base, best = 0;
  const char *bname = NULL;
  if (m->mapped) {
    for (size_t i = 1; i < m->num_syms; i++) {
      Elf64_Sym_ *s = SYM(m, i);
      if (s->st_shndx == 0 || (s->st_info & 0xf) != 2 /* STT_FUNC */) continue;
      if (s->st_value <= off && s->st_value >= best) { best = s->st_value; bname = STR(m, s->st_name); }
    }
  }
  if (bname) snprintf(buf, len, "%s+0x%lx (%s+0x%lx)", m->name, (unsigned long)off, bname, (unsigned long)(off - best));
  else snprintf(buf, len, "%s+0x%lx", m->name, (unsigned long)off);
  return buf;
}
