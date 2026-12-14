// rivr - DWARF line table, compile unit and call frame information
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only
//
// DWARF 4 .debug_line/.debug_info/.debug_abbrev and a .debug_frame with
// one FDE per function, for ELF32 and ELF64 in either byte order. Static
// executables need no relocations, addresses are final here. Inlined code
// is a DW_TAG_inlined_subroutine with .debug_ranges, its variables inside.
#include "codegen/dwarf.h"
#include "codegen/link.h"
#include <unistd.h>

namespace {

enum {
  DW_TAG_compile_unit = 0x11,
  DW_TAG_subprogram = 0x2e,
  DW_AT_name = 0x03,
  DW_AT_stmt_list = 0x10,
  DW_AT_low_pc = 0x11,
  DW_AT_high_pc = 0x12,
  DW_AT_language = 0x13,
  DW_AT_comp_dir = 0x1b,
  DW_AT_producer = 0x25,
  DW_AT_decl_file = 0x3a,
  DW_AT_decl_line = 0x3b,
  DW_AT_external = 0x3f,
  DW_AT_location = 0x02,
  DW_AT_byte_size = 0x0b,
  DW_AT_encoding = 0x3e,
  DW_AT_type = 0x49,
  DW_AT_frame_base = 0x40,
  DW_AT_count = 0x37,
  DW_TAG_formal_parameter = 0x05,
  DW_TAG_pointer_type = 0x0f,
  DW_TAG_array_type = 0x01,
  DW_TAG_subrange_type = 0x21,
  DW_TAG_base_type = 0x24,
  DW_TAG_variable = 0x34,
  DW_TAG_structure_type = 0x13,
  DW_TAG_union_type = 0x17,
  DW_TAG_member = 0x0d,
  DW_AT_data_member_location = 0x38,
  DW_TAG_enumeration_type = 0x04,
  DW_TAG_enumerator = 0x28,
  DW_AT_const_value = 0x1c,
  DW_TAG_volatile_type = 0x35,
  DW_TAG_subroutine_type = 0x15,
  DW_AT_prototyped = 0x27,
  DW_TAG_inlined_subroutine = 0x1d,
  DW_AT_inline = 0x20,
  DW_AT_abstract_origin = 0x31,
  DW_AT_ranges = 0x55,
  DW_AT_call_file = 0x58,
  DW_AT_call_line = 0x59,
  DW_INL_inlined = 1,
  DW_FORM_data1 = 0x0b,
  DW_FORM_ref4 = 0x13,
  DW_FORM_exprloc = 0x18,
  DW_OP_addr = 0x03,
  DW_OP_consts = 0x11,
  DW_OP_regx = 0x90,
  DW_OP_fbreg = 0x91,
  DW_OP_piece = 0x93,
  DW_OP_call_frame_cfa = 0x9c,
  DW_OP_implicit_value = 0x9e,
  DW_OP_stack_value = 0x9f,
  DW_FORM_addr = 0x01,
  DW_FORM_data2 = 0x05,
  DW_FORM_data4 = 0x06,
  DW_FORM_string = 0x08,
  DW_FORM_udata = 0x0f,
  DW_FORM_sec_offset = 0x17,
  DW_FORM_flag_present = 0x19,
  DW_FORM_sdata = 0x0d,
  DW_FORM_block1 = 0x0a,
  DW_LANG_C99 = 0x0c,
  DW_LNS_copy = 1,
  DW_LNS_advance_pc = 2,
  DW_LNS_advance_line = 3,
  DW_LNS_set_file = 4,
  DW_LNE_end_sequence = 1,
  DW_LNE_set_address = 2,
  DW_CFA_advance_loc1 = 0x02,
  DW_CFA_advance_loc2 = 0x03,
  DW_CFA_advance_loc4 = 0x04,
  DW_CFA_restore_extended = 0x06,
  DW_CFA_remember_state = 0x0a,
  DW_CFA_restore_state = 0x0b,
  DW_CFA_def_cfa = 0x0c,
  DW_CFA_def_cfa_offset = 0x0e,
  DW_CFA_offset_extended_sf = 0x11,
  DW_CFA_register = 0x09,
  DW_CFA_def_cfa_register = 0x0d,
  DW_CFA_GNU_window_save = 0x2d,
  DW_CFA_def_cfa_offset_sf = 0x13,
};

struct W {
  Vec<u8>& b;
  bool be;
  u32 asz;
  Vec<DwarfFix>* fix = nullptr;
  const Layout* L = nullptr;
  const Obj* o = nullptr;
  RIVR_NOINLINE void u8_(u64 v) { b.push((u8)v); }
  // addresses in code or data and offsets into debug sections
  RIVR_NOINLINE void ref(u64 v, u32 size, u8 target, i64 addend) {
    if (fix)
      fix->push(DwarfFix{b.n, (u8)size, target, addend});
    putN(b, v, size, be);
  }
  RIVR_NOINLINE void text(u64 off) { ref(L->textVA + off, asz, DS_TEXT, (i64)off); }
  // the address of global g, relocated against its section
  RIVR_NOINLINE void global(u32 g) { ref(dataAddr(*o, *L, g), asz, (u8)(DS_RODATA + o->dataSec[g]), (i64)o->dataOff[g]); }
  RIVR_NOINLINE void secOff(u32 off, u8 sec) { ref(off, 4, sec, off); }
  RIVR_NOINLINE void u16_(u64 v) { putN(b, v, 2, be); }
  RIVR_NOINLINE void u32_(u64 v) { putN(b, v, 4, be); }
  RIVR_NOINLINE void addr(u64 v) { putN(b, v, asz, be); }
  RIVR_NOINLINE void str(const char* s) { putZStr(b, s); }
  RIVR_NOINLINE void uleb(u64 v) {
    do {
      u8 c = v & 0x7f;
      v >>= 7;
      b.push((u8)(c | (v ? 0x80 : 0)));
    } while (v);
  }
  RIVR_NOINLINE void sleb(i64 v) {
    for (;;) {
      u8 c = v & 0x7f;
      v >>= 7;
      bool done = (v == 0 && !(c & 0x40)) || (v == -1 && (c & 0x40));
      b.push((u8)(c | (done ? 0 : 0x80)));
      if (done)
        return;
    }
  }
  // a 32-bit length field, patched once the unit is complete
  RIVR_NOINLINE u32 lengthStart() {
    u32 at = b.n;
    u32_(0);
    return at;
  }
  RIVR_NOINLINE void lengthEnd(u32 at) { setN(&b[at], b.n - at - 4, 4, be); }
};

enum Abbrev : u32 {
  AB_CU = 1,
  AB_SUB,
  AB_SUBT,
  AB_BASE,
  AB_PTR,
  AB_ARRAY,
  AB_RANGE,
  AB_STRUCT,
  AB_MEMBER,
  AB_GVAR,
  AB_ENUM,
  AB_ENUMERATOR,
  AB_PARAM_LIST,
  AB_PARAM_EXPR,
  AB_PARAM,
  AB_VAR_LIST,
  AB_VAR_EXPR,
  AB_VAR,
  AB_ABSTRACT,
  AB_INLINED,
  AB_VOLATILE,
  AB_SUBR,
  AB_SUBR_T,
  AB_FPARAM,
  AB_UNION,
  AB_GCONST,
};

void abbrev(Vec<u8>& out, bool be) {
  W w{out, be, 0};
  auto start = [&](u32 code, u32 tag, bool kids) { w.uleb(code); w.uleb(tag); w.u8_(kids); };
  auto attr = [&](u32 at, u32 form) { w.uleb(at); w.uleb(form); };
  auto end = [&]() { w.uleb(0); w.uleb(0); };
  start(AB_CU, DW_TAG_compile_unit, true);
  attr(DW_AT_producer, DW_FORM_string);
  attr(DW_AT_language, DW_FORM_data2);
  attr(DW_AT_name, DW_FORM_string);
  attr(DW_AT_comp_dir, DW_FORM_string);
  attr(DW_AT_low_pc, DW_FORM_addr);
  attr(DW_AT_high_pc, DW_FORM_data4);
  attr(DW_AT_stmt_list, DW_FORM_sec_offset);
  end();
  for (u32 typed = 0; typed < 2; typed++) {
    start(typed ? AB_SUBT : AB_SUB, DW_TAG_subprogram, true);
    attr(DW_AT_name, DW_FORM_string);
    attr(DW_AT_decl_file, DW_FORM_udata);
    attr(DW_AT_decl_line, DW_FORM_udata);
    if (typed)
      attr(DW_AT_type, DW_FORM_ref4);
    attr(DW_AT_low_pc, DW_FORM_addr);
    attr(DW_AT_high_pc, DW_FORM_data4);
    attr(DW_AT_frame_base, DW_FORM_exprloc);
    attr(DW_AT_external, DW_FORM_flag_present);
    end();
  }
  start(AB_BASE, DW_TAG_base_type, false);
  attr(DW_AT_name, DW_FORM_string);
  attr(DW_AT_encoding, DW_FORM_data1);
  attr(DW_AT_byte_size, DW_FORM_data1);
  end();
  start(AB_PTR, DW_TAG_pointer_type, false);
  attr(DW_AT_byte_size, DW_FORM_data1);
  attr(DW_AT_type, DW_FORM_ref4);
  end();
  start(AB_ARRAY, DW_TAG_array_type, true);
  attr(DW_AT_type, DW_FORM_ref4);
  end();
  start(AB_RANGE, DW_TAG_subrange_type, false);
  attr(DW_AT_count, DW_FORM_udata);
  end();
  for (u32 u = 0; u < 2; u++) {
    start(u ? AB_UNION : AB_STRUCT, u ? DW_TAG_union_type : DW_TAG_structure_type, true);
    attr(DW_AT_name, DW_FORM_string);
    attr(DW_AT_byte_size, DW_FORM_udata);
    end();
  }
  start(AB_MEMBER, DW_TAG_member, false);
  attr(DW_AT_name, DW_FORM_string);
  attr(DW_AT_type, DW_FORM_ref4);
  attr(DW_AT_data_member_location, DW_FORM_udata);
  end();
  start(AB_ENUM, DW_TAG_enumeration_type, true);
  attr(DW_AT_name, DW_FORM_string);
  attr(DW_AT_byte_size, DW_FORM_udata);
  end();
  start(AB_ENUMERATOR, DW_TAG_enumerator, false);
  attr(DW_AT_name, DW_FORM_string);
  attr(DW_AT_const_value, DW_FORM_sdata);
  end();
  start(AB_GVAR, DW_TAG_variable, false);
  attr(DW_AT_name, DW_FORM_string);
  attr(DW_AT_decl_file, DW_FORM_udata);
  attr(DW_AT_decl_line, DW_FORM_udata);
  attr(DW_AT_type, DW_FORM_ref4);
  attr(DW_AT_external, DW_FORM_flag_present);
  attr(DW_AT_location, DW_FORM_exprloc);
  end();
  start(AB_GCONST, DW_TAG_variable, false);
  attr(DW_AT_name, DW_FORM_string);
  attr(DW_AT_decl_file, DW_FORM_udata);
  attr(DW_AT_decl_line, DW_FORM_udata);
  attr(DW_AT_type, DW_FORM_ref4);
  attr(DW_AT_const_value, DW_FORM_block1);
  end();
  start(AB_ABSTRACT, DW_TAG_subprogram, false);
  attr(DW_AT_name, DW_FORM_string);
  attr(DW_AT_decl_file, DW_FORM_udata);
  attr(DW_AT_decl_line, DW_FORM_udata);
  attr(DW_AT_inline, DW_FORM_data1);
  end();
  start(AB_VOLATILE, DW_TAG_volatile_type, false);
  attr(DW_AT_type, DW_FORM_ref4);
  end();
  for (u32 typed = 0; typed < 2; typed++) {
    start(typed ? AB_SUBR_T : AB_SUBR, DW_TAG_subroutine_type, true);
    attr(DW_AT_prototyped, DW_FORM_flag_present);
    if (typed)
      attr(DW_AT_type, DW_FORM_ref4);
    end();
  }
  start(AB_FPARAM, DW_TAG_formal_parameter, false);
  attr(DW_AT_type, DW_FORM_ref4);
  end();
  start(AB_INLINED, DW_TAG_inlined_subroutine, true);
  attr(DW_AT_abstract_origin, DW_FORM_ref4);
  attr(DW_AT_ranges, DW_FORM_sec_offset);
  attr(DW_AT_call_file, DW_FORM_udata);
  attr(DW_AT_call_line, DW_FORM_udata);
  end();
  // parameters and variables with a location list, a fixed location or none
  static const u32 tags[] = {DW_TAG_formal_parameter, DW_TAG_variable};
  for (u32 t = 0; t < countof(tags); t++)
    for (u32 form = 0; form < 3; form++) {
      start((t ? AB_VAR_LIST : AB_PARAM_LIST) + form, tags[t], false);
      attr(DW_AT_name, DW_FORM_string);
      attr(DW_AT_decl_file, DW_FORM_udata);
      attr(DW_AT_decl_line, DW_FORM_udata);
      attr(DW_AT_type, DW_FORM_ref4);
      if (form == 0)
        attr(DW_AT_location, DW_FORM_sec_offset);
      if (form == 1)
        attr(DW_AT_location, DW_FORM_exprloc);
      end();
    }
  w.uleb(0);
}

struct Ctx {
  Obj& o;
  ObjTarget& T;
  const Layout& L;
  bool be;
  u32 asz;
};

// one piece of a location: DW_OP_regx, a frame base offset, a constant or address
RIVR_NOINLINE void piece(W& w, Ctx& c, const VarRange& r, u32 p, u32 size) {
  switch (r.kind[p]) {
  case DK_REG:
    w.u8_(DW_OP_regx);
    w.uleb(c.T.dwarfReg(r.reg[p]));
    break;
  case DK_SPILL:
    w.u8_(DW_OP_fbreg);
    w.sleb(r.val[p]);
    break;
  case DK_CONST:
    w.u8_(DW_OP_consts);
    w.sleb(r.val[p]);
    w.u8_(DW_OP_stack_value);
    break;
  case DK_FCONST: {
    w.u8_(DW_OP_implicit_value);
    w.uleb(size);
    putN(w.b, (u64)r.val[p], size, c.be);
    break;
  }
  case DK_SLOTADDR:
    w.u8_(DW_OP_fbreg);
    w.sleb(r.val[p]);
    w.u8_(DW_OP_stack_value);
    break;
  case DK_GLOBAL:
    w.u8_(DW_OP_addr);
    w.global((u32)r.val[p]);
    w.u8_(DW_OP_stack_value);
    break;
  case DK_FUNC:
    w.u8_(DW_OP_addr);
    w.text(c.o.funcs[(u32)r.val[p]].off);
    w.u8_(DW_OP_stack_value);
    break;
  }
}

// two word pieces in memory order: the high word first on big endian
void location(W& w, Ctx& c, const VarRange& r, u32 size) {
  if (r.pieces == 1) {
    piece(w, c, r, 0, size);
    return;
  }
  u32 psz = c.T.wordBits() / 8;
  for (u32 k = 0; k < countof(r.kind); k++) {
    u32 p = c.be ? 1 - k : k;
    piece(w, c, r, p, psz);
    w.u8_(DW_OP_piece);
    w.uleb(psz);
  }
}

// a function's variables and its inline sites, nested as they were inlined
struct FuncInfo {
  W& w;
  W& lw;
  Ctx& c;
  const IRModule& M;
  const IRFunc& irf;
  ObjFunc& f;
  const Vec<u32>& tref;
  const Vec<u32>& abstractRef;
  W& rw;
  Vec<Vec<std::pair<u32, u32>>> ranges;  // by site: text covered, descendants included
  Vec<Vec<u32>> kids;                    // by site (0 the function): inner sites
  Vec<Vec<u32>> varRanges;               // by dbgVar: valid indices in f.vars
  Vec<Vec<u32>> siteVars;                // by site: dbgVar indices

  // a range whose value is the address of data the program left out, or empty
  RIVR_NOINLINE bool gone(const VarRange& r) {
    if (!r.pieces || (r.pieces == 1 && r.kind[0] == DK_NONE))
      return true;
    for (u32 p = 0; p < r.pieces; p++)
      if (r.kind[p] == DK_GLOBAL && c.o.dataSec[(u32)r.val[p]] == Global::NONE)
        return true;
    return false;
  }

  RIVR_NOINLINE void var(u32 vi) {
    const DbgVar& v = irf.dbgVars[vi];
    u32 size = M.dbgTypes[v.type].size;
    u32 base = v.param ? AB_PARAM_LIST : AB_VAR_LIST;
    bool any = varRanges[vi].n != 0;
    w.uleb(v.slot >= 0 ? base + 1 : any ? base
                                        : base + 2);
    w.str(S(v.name));
    w.uleb(v.loc.file + 1);
    w.uleb(v.loc.line);
    w.u32_(tref[v.type]);
    if (v.slot >= 0) {
      // a stack slot, the same address in the whole function
      Vec<u8> e;
      W ew{e, c.be, c.asz};
      ew.u8_(DW_OP_fbreg);
      ew.sleb(f.slotFb[(u32)v.slot]);
      w.uleb(e.n);
      for (u8 b : e)
        w.u8_(b);
    } else if (any) {
      // DWARF 4 location list, addresses relative to the CU base
      Vec<u8>& loc = lw.b;
      w.secOff(loc.n, DS_LOC);
      for (u32 ri : varRanges[vi]) {
        VarRange& r = f.vars[ri];
        lw.addr(r.start);
        lw.addr(r.end);
        u32 at = loc.n;
        lw.u16_(0);
        location(lw, c, r, size);
        setN(&loc[at], loc.n - at - 2, 2, c.be);
      }
      lw.addr(0);
      lw.addr(0);
    }
  }

  RIVR_NOINLINE void scope(u32 s) {
    for (u32 vi : siteVars[s])
      var(vi);
    for (u32 k : kids[s]) {
      if (!ranges[k].n)
        continue;  // no code left
      const InlineSite& is = irf.sites[k - 1];
      w.uleb(AB_INLINED);
      w.u32_(abstractRef[is.callee]);
      w.secOff(rw.b.n, DS_RANGES);
      for (auto& r : ranges[k]) {
        rw.addr(r.first);
        rw.addr(r.second);
      }
      rw.addr(0);
      rw.addr(0);
      w.uleb(is.call.file + 1);
      w.uleb(is.call.line);
      scope(k);
      w.u8_(0);
    }
  }

  RIVR_NOINLINE void run() {
    u32 ns = irf.sites.n + 1;
    ranges.resize(ns);
    kids.resize(ns);
    varRanges.resize(irf.dbgVars.n);
    for (u32 ri = 0; ri < f.vars.n; ri++) {
      VarRange& r = f.vars[ri];
      if (r.var < irf.dbgVars.n && r.end > r.start && !gone(r))
        varRanges[r.var].push(ri);
    }
    siteVars.resize(ns);
    for (u32 vi = 0; vi < irf.dbgVars.n; vi++)
      if (irf.dbgVars[vi].name)
        siteVars[irf.dbgVars[vi].site].push(vi);
    for (u32 k = 1; k < ns; k++)
      kids[irf.sites[k - 1].parent].push(k);
    for (SiteRange& r : f.sites)
      for (u32 s = r.site; s; s = irf.sites[s - 1].parent) {
        auto& v = ranges[s];
        if (v.n && v.back().second == r.start)
          v.back().second = r.end;
        else
          v.push(std::make_pair(r.start, r.end));
      }
    scope(0);
  }
};

void info(DebugSection& in, DebugSection& lc, DebugSection& rg, Ctx& c) {
  Obj& o = c.o;
  Vec<u8>& loc = lc.data;
  W w{in.data, c.be, c.asz, &in.fixes, &c.L, &c.o}, lw{loc, c.be, c.asz, &lc.fixes, &c.L, &c.o};
  W rw{rg.data, c.be, c.asz, &rg.fixes, &c.L, &c.o};
  const IRModule& M = *o.ir;
  u32 len = w.lengthStart();
  w.u16_(4);
  w.secOff(0, DS_ABBREV);
  w.u8_(w.asz);
  w.uleb(AB_CU);
  w.str("rivr");
  w.u16_(DW_LANG_C99);
  w.str(srcFiles.n ? srcFiles.back().name : "");
  char* cwd = getcwd(nullptr, 0);
  w.str(cwd ? cwd : ".");
  free(cwd);
  w.text(0);
  w.u32_(o.text.n);
  w.secOff(0, DS_LINE);

  // types first; references are patched afterwards, as a struct may point
  // back to itself
  Vec<u32> tref;
  Vec<std::pair<u32, u32>> refs;  // position, type index
  auto ref = [&](u32 type) { refs.push(std::make_pair(w.b.n, type)); w.u32_(0); };
  for (const DbgType& t : M.dbgTypes) {
    tref.push(w.b.n - len);
    switch (t.kind) {
    case DbgType::Base:
      w.uleb(AB_BASE);
      w.str(S(t.name));
      w.u8_(t.encoding);
      w.u8_(t.size);
      break;
    case DbgType::Pointer:
      w.uleb(AB_PTR);
      w.u8_(t.size);
      ref(t.elem);
      break;
    case DbgType::Volatile:
      w.uleb(AB_VOLATILE);
      ref(t.elem);
      break;
    case DbgType::Function:
      w.uleb(t.count ? AB_SUBR_T : AB_SUBR);
      if (t.count)
        ref(t.elem);
      for (const DbgMember& mb : t.members) {
        w.uleb(AB_FPARAM);
        ref(mb.type);
      }
      w.u8_(0);
      break;
    case DbgType::Array:
      w.uleb(AB_ARRAY);
      ref(t.elem);
      w.uleb(AB_RANGE);
      w.uleb(t.count);
      w.u8_(0);
      break;
    case DbgType::Enum:
      w.uleb(AB_ENUM);
      w.str(S(t.name));
      w.uleb(t.size);
      for (const DbgMember& mb : t.members) {
        w.uleb(AB_ENUMERATOR);
        w.str(S(mb.name));
        w.sleb((i64)mb.off);
      }
      w.u8_(0);
      break;
    case DbgType::Struct:
    case DbgType::Union:
      w.uleb(t.kind == DbgType::Union ? AB_UNION : AB_STRUCT);
      w.str(S(t.name));
      w.uleb(t.size);
      for (const DbgMember& mb : t.members) {
        w.uleb(AB_MEMBER);
        w.str(S(mb.name));
        ref(mb.type);
        w.uleb(mb.off);
      }
      w.u8_(0);
      break;
    }
  }
  for (auto& r : refs)
    setN(&w.b[r.first], tref[r.second], 4, w.be);

  // globals at their addresses, constants left out as their values
  for (const DbgGlobal& g : M.dbgGlobals) {
    if (o.dataSec[g.global] == Global::NONE) {
      if (!g.constSize)
        continue;
      w.uleb(AB_GCONST);
      w.str(S(g.name));
      w.uleb(g.loc.file + 1);
      w.uleb(g.loc.line);
      w.u32_(tref[g.type]);
      w.u8_(g.constSize);
      putN(w.b, g.value, g.constSize, w.be);
      continue;
    }
    w.uleb(AB_GVAR);
    w.str(S(g.name));
    w.uleb(g.loc.file + 1);
    w.uleb(g.loc.line);
    w.u32_(tref[g.type]);
    w.uleb(1 + w.asz);
    w.u8_(DW_OP_addr);
    w.global(g.global);
  }

  // the functions inlined into emitted code, inlined subroutines refer to them
  Vec<u32> abstractRef;
  abstractRef.resize(M.funcs.n);
  // (functions beyond the module's are target code without a description)
  for (u32 fi = 0; fi < M.funcs.n; fi++)
    if (o.funcs[fi].emitted)
      for (const InlineSite& s : M.funcs[fi]->sites) {
        if (abstractRef[s.callee])
          continue;
        const IRFunc& g = *M.funcs[s.callee];
        abstractRef[s.callee] = w.b.n - len;
        w.uleb(AB_ABSTRACT);
        w.str(S(g.name));
        w.uleb(g.loc.file + 1);
        w.uleb(g.loc.line);
        w.u8_(DW_INL_inlined);
      }

  for (u32 fi = 0; fi < M.funcs.n; fi++) {
    ObjFunc& f = o.funcs[fi];
    if (!f.emitted)
      continue;
    const IRFunc& irf = *M.funcs[fi];
    w.uleb(irf.dbgRet >= 0 ? AB_SUBT : AB_SUB);
    w.str(S(f.name));
    w.uleb(f.file + 1);
    w.uleb(f.line);
    if (irf.dbgRet >= 0)
      w.u32_(tref[(u32)irf.dbgRet]);
    w.text(f.off);
    w.u32_(f.size);
    w.uleb(1);
    w.u8_(DW_OP_call_frame_cfa);
    FuncInfo fn{w, lw, c, M, irf, f, tref, abstractRef, rw, {}, {}, {}, {}};
    fn.run();
    w.u8_(0);
  }
  w.u8_(0);
  w.lengthEnd(len);
}

void line(DebugSection& s, Obj& o, ObjTarget& T, const Layout& L) {
  W w{s.data, T.bigEndian, T.is64 ? 8u : 4u, &s.fixes, &L, &o};
  u32 len = w.lengthStart();
  w.u16_(4);
  u32 hdr = w.lengthStart();
  w.u8_(1);       // minimum_instruction_length
  w.u8_(1);       // maximum_operations_per_instruction
  w.u8_(1);       // default_is_stmt
  w.u8_((u8)-5);  // line_base
  w.u8_(14);      // line_range
  // the operand counts of the standard opcodes 1 .. opcode_base - 1
  static const u8 lengths[] = {0, 1, 1, 1, 1, 0, 0, 0, 1, 0, 0, 1};
  w.u8_(countof(lengths) + 1);  // opcode_base
  for (u8 c : lengths)
    w.u8_(c);
  w.u8_(0);  // no include directories, names are relative to comp_dir
  for (SrcFile& f : srcFiles) {
    w.str(f.name);
    w.uleb(0);
    w.uleb(0);
    w.uleb(0);
  }
  w.u8_(0);
  w.lengthEnd(hdr);
  w.u8_(0);
  w.uleb(1 + w.asz);
  w.u8_(DW_LNE_set_address);
  w.text(0);
  u64 addr = 0;
  u32 file = 1;
  i64 ln = 1;
  for (LineRow& r : o.lines) {
    if (r.file + 1 != file) {
      file = r.file + 1;
      w.u8_(DW_LNS_set_file);
      w.uleb(file);
    }
    if ((i64)r.line != ln) {
      w.u8_(DW_LNS_advance_line);
      w.sleb((i64)r.line - ln);
      ln = r.line;
    }
    if (r.off != addr) {
      w.u8_(DW_LNS_advance_pc);
      w.uleb(r.off - addr);
      addr = r.off;
    }
    w.u8_(DW_LNS_copy);
  }
  if (o.text.n > addr) {
    w.u8_(DW_LNS_advance_pc);
    w.uleb(o.text.n - addr);
  }
  w.u8_(0);
  w.uleb(1);
  w.u8_(DW_LNE_end_sequence);
  w.lengthEnd(len);
}

void pad(W& w, u32 start) {
  while ((w.b.n - start) % w.asz)
    w.u8_(0);  // DW_CFA_nop
}

void advance(W& w, u64 d) {
  if (!d)
    return;
  if (d < 0x100) {
    w.u8_(DW_CFA_advance_loc1);
    w.u8_(d);
  } else if (d < 0x10000) {
    w.u8_(DW_CFA_advance_loc2);
    w.u16_(d);
  } else {
    w.u8_(DW_CFA_advance_loc4);
    w.u32_(d);
  }
}

// one CIE with the entry state, then an FDE per function from its events
// (DWARF 4, 6.4 Call Frame Information); eh: the layout of .eh_frame (LSB
// 5.0, "Exception Frames"), the functions' start words at eh's offsets
RIVR_NOINLINE void frame(W& w, Obj& o, ObjTarget& T, Vec<std::pair<u32, u32>>* eh) {
  u32 cie = w.lengthStart();
  w.u32_(eh ? 0 : 0xffffffff);  // CIE id
  bool v1 = eh && T.dwarfRA < 256;
  w.u8_(v1 ? 1 : 3);  // version: .eh_frame's where the column fits its byte
  w.u8_(0);           // no augmentation
  w.uleb(1);          // code alignment, offsets are in bytes
  w.sleb(1);          // data alignment
  if (v1)
    w.u8_(T.dwarfRA);
  else
    w.uleb(T.dwarfRA);
  w.u8_(DW_CFA_def_cfa);
  w.uleb(T.dwarfSP);
  w.uleb((u64)T.cfaEntry);
  if (T.raOnStack) {
    w.u8_(DW_CFA_offset_extended_sf);
    w.uleb(T.dwarfRA);
    w.sleb(-(i64)T.cfaEntry);
  }
  pad(w, cie);
  w.lengthEnd(cie);
  for (u32 fi = 0; fi < o.funcs.n; fi++) {
    ObjFunc& f = o.funcs[fi];
    if (!f.emitted)
      continue;
    u32 fde = w.lengthStart();
    if (eh) {
      w.u32_(w.b.n - cie);
      eh->push(std::make_pair(w.b.n, fi));
      w.addr(0);
    } else {
      w.secOff(cie, DS_FRAME);
      w.text(f.off);
    }
    w.addr(f.size);
    u64 at = f.off;
    for (CfiEvent& e : f.cfi) {
      advance(w, e.off - at);
      at = e.off;
      switch (e.kind) {
      case CFI_DEF:
        if (e.val < 0) {
          w.u8_(DW_CFA_def_cfa_offset_sf);
          w.sleb(e.val);
        } else {
          w.u8_(DW_CFA_def_cfa_offset);
          w.uleb((u64)e.val);
        }
        break;
      case CFI_SAVE:
        w.u8_(DW_CFA_offset_extended_sf);
        w.uleb(e.reg);
        w.sleb(e.val);
        break;
      case CFI_RESTORE:
        w.u8_(DW_CFA_restore_extended);
        w.uleb(e.reg);
        break;
      case CFI_REMEMBER: w.u8_(DW_CFA_remember_state); break;
      case CFI_RESTATE: w.u8_(DW_CFA_restore_state); break;
      case CFI_WINDOW:
        w.u8_(DW_CFA_def_cfa_register);
        w.uleb(e.reg);
        w.u8_(DW_CFA_GNU_window_save);
        w.u8_(DW_CFA_register);
        w.uleb(T.dwarfRA);
        w.uleb((u64)e.val);
        break;
      case CFI_REG:
        w.u8_(DW_CFA_register);
        w.uleb(e.reg);
        w.uleb((u64)e.val);
        break;
      }
    }
    pad(w, fde);
    w.lengthEnd(fde);
  }
  if (eh) {
    w.addr(0);
    w.addr(0);
  }
}

}  // namespace

void buildEhFrame(Obj& o, ObjTarget& T, Vec<u8>& out, Vec<std::pair<u32, u32>>& starts) {
  W w{out, T.bigEndian, T.is64 ? 8u : 4u};
  frame(w, o, T, &starts);
}

void buildDwarf(Obj& o, ObjTarget& T, const Layout& L, Vec<DebugSection>& out) {
  Ctx c{o, T, L, T.bigEndian, T.is64 ? 8u : 4u};
  // sized up front, references stay valid
  out.resize(DS_COUNT);
  static const char* const names[DS_COUNT] = {".debug_abbrev", ".debug_info", ".debug_loc", ".debug_line", ".debug_frame", ".debug_ranges"};
  for (u32 k = 0; k < DS_COUNT; k++)
    out[k].name = names[k];
  abbrev(out[DS_ABBREV].data, T.bigEndian);
  info(out[DS_INFO], out[DS_LOC], out[DS_RANGES], c);
  line(out[DS_LINE], o, T, L);
  W fw{out[DS_FRAME].data, T.bigEndian, T.is64 ? 8u : 4u, &out[DS_FRAME].fixes, &L, &o};
  frame(fw, o, T, nullptr);
}
