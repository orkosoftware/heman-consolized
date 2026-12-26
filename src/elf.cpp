// Minimal ARM32 ELF shared-object loader (REL relocations, imports bound to HLE thunks).
#include "rt.h"
#include <fstream>
#include <algorithm>
#include <unordered_map>

namespace elf {
#pragma pack(push, 1)
struct Ehdr { u8 ident[16]; u16 type, machine; u32 version, entry, phoff, shoff, flags; u16 ehsize, phentsize, phnum, shentsize, shnum, shstrndx; };
struct Phdr { u32 type, offset, vaddr, paddr, filesz, memsz, flags, align; };
struct Dyn { s32 tag; u32 val; };
struct Sym { u32 name, value, size; u8 info, other; u16 shndx; };
struct Rel { u32 offset, info; };
#pragma pack(pop)

static u32 g_base = 0;
static u32 g_exidx = 0, g_exidx_size = 0;
static u32 g_init_array = 0, g_init_count = 0;
static std::unordered_map<std::string, u32> g_exports;
struct FuncSym { u32 addr, size; const char* name; };
static std::vector<FuncSym> g_funcs;
static std::vector<FuncSym> g_objects;
static std::vector<char> g_strtab_copy;

bool load(const std::string& path) {
    std::ifstream f(std::filesystem::u8path(path), std::ios::binary);
    if (!f) return false;
    std::vector<u8> file((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    auto* eh = (Ehdr*)file.data();
    if (memcmp(eh->ident, "\x7f" "ELF", 4) != 0 || eh->machine != 40) fatal("not an ARM ELF");
    g_base = mem::ELF_BASE;
    auto* ph = (Phdr*)(file.data() + eh->phoff);
    u32 max_end = 0;
    u32 dyn_vaddr = 0;
    for (int i = 0; i < eh->phnum; i++) {
        if (ph[i].type == 1) max_end = std::max(max_end, ph[i].vaddr + ph[i].memsz);
        if (ph[i].type == 2) dyn_vaddr = ph[i].vaddr;
        if (ph[i].type == 0x70000001) { g_exidx = g_base + ph[i].vaddr; g_exidx_size = ph[i].memsz; }
    }
    mem::commit(g_base, max_end + 0x1000);
    for (int i = 0; i < eh->phnum; i++) {
        if (ph[i].type != 1) continue;
        memcpy(mem::ptr(g_base + ph[i].vaddr), file.data() + ph[i].offset, ph[i].filesz);
        memset(mem::ptr(g_base + ph[i].vaddr + ph[i].filesz), 0, ph[i].memsz - ph[i].filesz);
    }
    // dynamic section
    u32 symtab = 0, strtab = 0, strsz = 0, rel = 0, relsz = 0, jmprel = 0, pltrelsz = 0, hash = 0;
    for (u32 a = g_base + dyn_vaddr;; a += 8) {
        s32 tag = (s32)mem::r32(a);
        u32 val = mem::r32(a + 4);
        if (tag == 0) break;
        switch (tag) {
        case 4: hash = val; break;
        case 5: strtab = val; break;
        case 6: symtab = val; break;
        case 10: strsz = val; break;
        case 17: rel = val; break;
        case 18: relsz = val; break;
        case 23: jmprel = val; break;
        case 2: pltrelsz = val; break;
        case 25: g_init_array = val; break;
        case 27: g_init_count = val / 4; break;
        }
    }
    u32 nsyms = mem::r32(g_base + hash + 4);  // nchain == number of symbols
    auto* syms = mem::p<Sym>(g_base + symtab);
    g_strtab_copy.assign(mem::p<char>(g_base + strtab), mem::p<char>(g_base + strtab) + strsz);
    const char* strs = g_strtab_copy.data();

    for (u32 i = 0; i < nsyms; i++) {
        Sym& s = syms[i];
        if (s.shndx == 0 || !s.name) continue;
        const char* n = strs + s.name;
        g_exports[n] = g_base + s.value;
        if ((s.info & 0xF) == 2 /*FUNC*/) g_funcs.push_back({(g_base + s.value) & ~1u, s.size, n});
        else if ((s.info & 0xF) == 1 /*OBJECT*/) g_objects.push_back({g_base + s.value, s.size, n});
    }
    std::sort(g_funcs.begin(), g_funcs.end(), [](const FuncSym& a, const FuncSym& b) { return a.addr < b.addr; });
    std::sort(g_objects.begin(), g_objects.end(), [](const FuncSym& a, const FuncSym& b) { return a.addr < b.addr; });

    // resolve imports
    std::unordered_map<std::string, u32> data_syms;
    for (auto& d : data_registry()) data_syms[d.name] = 0;
    auto resolve = [&](u32 symidx) -> u32 {
        Sym& s = syms[symidx];
        const char* n = strs + s.name;
        if (s.shndx != 0) return g_base + s.value;
        auto it = data_syms.find(n);
        if (it != data_syms.end()) {
            if (!it->second)
                for (auto& d : data_registry())
                    if (strcmp(d.name, n) == 0) { it->second = d.make(); break; }
            return it->second;
        }
        return cpu::thunk_for(n);
    };
    auto apply = [&](u32 table, u32 size) {
        for (u32 off = 0; off < size; off += 8) {
            Rel r;
            memcpy(&r, mem::ptr(g_base + table + off), 8);
            u32 type = r.info & 0xFF, symidx = r.info >> 8;
            u32 P = g_base + r.offset;
            switch (type) {
            case 23: mem::w32(P, mem::r32(P) + g_base); break;               // RELATIVE
            case 21: case 22: mem::w32(P, resolve(symidx)); break;           // GLOB_DAT, JUMP_SLOT
            case 2: mem::w32(P, mem::r32(P) + resolve(symidx)); break;       // ABS32
            case 0: break;
            default: fatal("unsupported relocation type %u", type);
            }
        }
    };
    apply(rel, relsz);
    apply(jmprel, pltrelsz);
    mem::code_changed(g_base, max_end);
    log_info("loaded %s: %u symbols, %zu functions, image %08x-%08x", path.c_str(), nsyms, g_funcs.size(), g_base, g_base + max_end);
    return true;
}

void run_init_array() {
    for (u32 i = 0; i < g_init_count; i++) {
        u32 fn = mem::r32(g_base + g_init_array + i * 4);
        if (fn == 0 || fn == 0xFFFFFFFF) continue;
        cpu::call(fn, {});
    }
}

u32 sym(const char* name) {
    auto it = g_exports.find(name);
    return it == g_exports.end() ? 0 : it->second;
}
u32 exidx_start() { return g_exidx; }
u32 exidx_count() { return g_exidx_size / 8; }

const char* object_for(u32 addr, u32* off) {
    auto it = std::upper_bound(g_objects.begin(), g_objects.end(), addr, [](u32 a, const FuncSym& f) { return a < f.addr; });
    if (it == g_objects.begin()) return nullptr;
    --it;
    if (addr - it->addr >= std::max<u32>(it->size, 4)) return nullptr;
    *off = addr - it->addr;
    return it->name;
}

const char* name_for(u32 addr, u32* off) {
    auto it = std::upper_bound(g_funcs.begin(), g_funcs.end(), addr, [](u32 a, const FuncSym& f) { return a < f.addr; });
    if (it == g_funcs.begin()) return nullptr;
    --it;
    u32 lim = it->size ? it->size : 0x1000;
    if (addr - it->addr >= lim) return nullptr;
    *off = addr - it->addr;
    return it->name;
}
}  // namespace elf
