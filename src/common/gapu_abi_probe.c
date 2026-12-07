/* SPDX-License-Identifier: MIT */
#include "gapu_abi_probe.h"

#include <string.h>

static uint32_t rd_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static bool is_rex_w_load(uint8_t b) {
    return b == 0x48u || b == 0x49u || b == 0x4cu || b == 0x4du;
}

static bool is_next_fn_prologue(const uint8_t *code, size_t i, size_t len) {
    return i >= 16u && i + 4u <= len &&
           code[i] == 0x55u && code[i + 1] == 0x48u &&
           code[i + 2] == 0x89u && code[i + 3] == 0xe5u;
}

/* Collect disp32 values from `mov r64, [r64 + disp32]` (excluding rsp/rbp/r12/r13 bases). */
static size_t collect_mov64_disp32_loads(const uint8_t *code,
                                         size_t         len,
                                         uint32_t       min_off,
                                         uint32_t       max_off,
                                         uint32_t      *out,
                                         size_t         cap) {
    size_t n = 0;
    for (size_t i = 0; i + 7u <= len && n < cap; ++i) {
        if (is_next_fn_prologue(code, i, len)) {
            break;
        }
        if (!is_rex_w_load(code[i]) || code[i + 1] != 0x8bu) {
            continue;
        }
        uint8_t modrm = code[i + 2];
        uint8_t mod   = (uint8_t)(modrm >> 6);
        uint8_t rm    = (uint8_t)(modrm & 7u);
        if (mod != 2u || rm == 4u || rm == 5u) {
            continue;
        }
        uint32_t disp = rd_le32(code + i + 3);
        if (disp >= min_off && disp <= max_off && (disp & 7u) == 0u) {
            out[n++] = disp;
        }
    }
    return n;
}

bool gapu_probe_ttl_icm_offset(const uint8_t *reg_code,
                               size_t         reg_len,
                               const uint8_t *unreg_code,
                               size_t         unreg_len,
                               uint32_t      *out_offset) {
    if (!reg_code || !unreg_code || !out_offset || reg_len < 16u || unreg_len < 16u) {
        return false;
    }
    uint32_t reg_offs[16];
    uint32_t unreg_offs[16];
    size_t nr = collect_mov64_disp32_loads(reg_code, reg_len, 0x100u, 0x2000u, reg_offs, 16u);
    size_t nu = collect_mov64_disp32_loads(unreg_code, unreg_len, 0x100u, 0x2000u, unreg_offs, 16u);
    for (size_t i = 0; i < nr; ++i) {
        for (size_t j = 0; j < nu; ++j) {
            if (reg_offs[i] == unreg_offs[j]) {
                *out_offset = reg_offs[i];
                return true;
            }
        }
    }
    return false;
}

bool gapu_probe_psp_asic_offset(const uint8_t *code,
                                size_t         len,
                                uint32_t      *out_offset) {
    if (!code || !out_offset || len < 32u) {
        return false;
    }
    uint32_t cands[16];
    uint32_t hits[16];
    size_t   ncand = 0;

    for (size_t i = 0; i + 10u <= len; ++i) {
        if (is_next_fn_prologue(code, i, len)) {
            break;
        }
        size_t op = i;
        if (code[op] == 0x41u && op + 11u <= len) {
            op++;
        }
        if (code[op] != 0xc7u) {
            continue;
        }
        uint8_t modrm = code[op + 1];
        if ((modrm & 0xf8u) != 0x80u) {
            continue;
        }
        uint8_t rm = (uint8_t)(modrm & 7u);
        if (rm == 4u || rm == 5u) {
            continue;
        }
        uint32_t disp = rd_le32(code + op + 2);
        uint32_t imm  = rd_le32(code + op + 6);
        if (disp < 0x1000u || disp > 0x40000u || (disp & 3u) != 0u || imm == 0u || imm > 64u) {
            continue;
        }
        size_t found = ncand;
        for (size_t k = 0; k < ncand; ++k) {
            if (cands[k] == disp) {
                found = k;
                break;
            }
        }
        if (found < ncand) {
            hits[found]++;
            if (hits[found] >= 2u) {
                *out_offset = disp;
                return true;
            }
        } else if (ncand < 16u) {
            cands[ncand] = disp;
            hits[ncand]  = 1u;
            ncand++;
        }
        /* Advance past full instruction so 0x41-prefixed stores are never counted twice. */
        i = op + 9u;
    }
    return false;
}

bool gapu_probe_psp_staging_offsets(const uint8_t *code,
                                    size_t         len,
                                    uint32_t      *out_mc_off,
                                    uint32_t      *out_cpu_off) {
    if (!code || !out_mc_off || !out_cpu_off || len < 32u) {
        return false;
    }
    uint32_t mc_off  = 0u;
    uint32_t cpu_off = 0u;
    uint8_t  mc_base = 0xFFu;
    uint8_t  cpu_base = 0xFFu;

    /* Match `lea disp32(base), %r8` (arg5: &mcAddr) and `lea disp32(base), %r9` (arg6: &cpuPtr). */
    for (size_t i = 0; i + 7u <= len; ++i) {
        if (is_next_fn_prologue(code, i, len)) {
            break;
        }
        if ((code[i] != 0x4cu && code[i] != 0x4du) || code[i + 1] != 0x8du) {
            continue;
        }
        uint8_t modrm = code[i + 2];
        uint8_t mod   = (uint8_t)(modrm >> 6);
        uint8_t reg   = (uint8_t)((modrm >> 3) & 7u);
        uint8_t rm    = (uint8_t)(modrm & 7u);
        if (mod != 2u || rm == 4u || rm == 5u) {
            continue;
        }
        uint32_t disp = rd_le32(code + i + 3);
        if (disp < 0x200u || disp > 0x4000u || (disp & 7u) != 0u) {
            continue;
        }
        uint8_t base_id = (uint8_t)(((code[i] & 1u) << 3) | rm);
        if (reg == 0u && mc_off == 0u) {
            mc_off  = disp;
            mc_base = base_id;
            i += 6u;
        } else if (reg == 1u && cpu_off == 0u) {
            cpu_off  = disp;
            cpu_base = base_id;
            i += 6u;
        }
        if (mc_off != 0u && cpu_off != 0u) {
            break;
        }
    }

    if (mc_off == 0u || cpu_off <= mc_off || cpu_off - mc_off > 0x20u || mc_base != cpu_base) {
        return false;
    }
    *out_mc_off  = mc_off;
    *out_cpu_off = cpu_off;
    return true;
}

bool gapu_probe_psp_sw_layout(const uint8_t        *code,
                              size_t                len,
                              gapu_psp_sw_layout_t *out) {
    if (!code || !out || len < 64u) {
        return false;
    }
    memset(out, 0, sizeof(*out));

    /* Find repeated mov $imm32, %esi/%edx (ctx_size passed to cos_alloc + cos_zero). */
    uint32_t sz_cands[16];
    uint32_t sz_hits[16];
    size_t   nsz      = 0;
    uint32_t ctx_size = 0;

    for (size_t i = 0; i + 5u <= len; ++i) {
        if (is_next_fn_prologue(code, i, len)) {
            break;
        }
        if (code[i] == 0xbeu || code[i] == 0xbau) {
            uint32_t imm = rd_le32(code + i + 1);
            if (imm >= 0x1000u && imm <= 0x20000u && (imm & 7u) == 0u) {
                size_t k = 0;
                for (; k < nsz; ++k) {
                    if (sz_cands[k] == imm) {
                        sz_hits[k]++;
                        if (sz_hits[k] >= 2u && ctx_size == 0u) {
                            ctx_size = imm;
                        }
                        break;
                    }
                }
                if (k == nsz && nsz < 16u) {
                    sz_cands[nsz] = imm;
                    sz_hits[nsz]  = 1u;
                    nsz++;
                }
            }
        }
    }

    uint32_t in_size  = 0;
    uint32_t out_size = 0;
    for (size_t i = 0; i + 3u <= len; ++i) {
        if (is_next_fn_prologue(code, i, len)) {
            break;
        }
        size_t op = i;
        if (code[op] == 0x41u && op + 4u <= len) {
            op++;
        }
        /* cmp dword ptr [reg], imm32 -> [41] 81 (mod=00, reg=7, rm!=4,5) imm32 */
        if (code[op] == 0x81u && op + 6u <= len) {
            uint8_t modrm = code[op + 1];
            uint8_t rm    = (uint8_t)(modrm & 7u);
            if ((modrm & 0xf8u) == 0x38u && rm != 4u && rm != 5u) {
                uint32_t imm = rd_le32(code + op + 2);
                if (in_size == 0u && imm >= 0x100u && imm <= 0x1000u && (imm & 3u) == 0u) {
                    in_size = imm;
                    i = op + 5u;
                    continue;
                }
            }
        }
        /* cmp dword ptr [reg], imm8 -> [41] 83 (mod=00, reg=7, rm!=4,5) imm8 */
        if (in_size != 0u && out_size == 0u && code[op] == 0x83u && op + 3u <= len) {
            uint8_t modrm = code[op + 1];
            uint8_t rm    = (uint8_t)(modrm & 7u);
            if ((modrm & 0xf8u) == 0x38u && rm != 4u && rm != 5u) {
                uint32_t imm = code[op + 2];
                if (imm >= 0x10u && imm <= 0x7fu && (imm & 7u) == 0u) {
                    out_size = imm;
                    i = op + 2u;
                    continue;
                }
            }
        }
    }

    if (ctx_size == 0u || in_size == 0u || out_size == 0u) {
        return false;
    }
    out->ctx_size      = ctx_size;
    out->init_in_size  = in_size;
    out->init_out_size = out_size;
    return true;
}

bool gapu_probe_psp_hw_table(const uint8_t *code,
                             size_t         len,
                             uint32_t      *out_min_off,
                             uint32_t      *out_max_off,
                             uint32_t      *out_count) {
    if (!code || !out_min_off || !out_max_off || !out_count || len < 64u) {
        return false;
    }
    uint32_t min_off = 0xFFFFFFFFu;
    uint32_t max_off = 0u;
    uint32_t count   = 0u;

    /* Match `lea rax, [rip+rel32]` (48 8d 05 xx xx xx xx) followed by `mov [reg+disp], rax`. */
    for (size_t i = 0; i + 11u <= len; ++i) {
        if (is_next_fn_prologue(code, i, len)) {
            break;
        }
        if (code[i] != 0x48u || code[i + 1] != 0x8du || code[i + 2] != 0x05u) {
            continue;
        }
        size_t st = i + 7u;
        if ((code[st] != 0x48u && code[st] != 0x49u) || code[st + 1] != 0x89u) {
            continue;
        }
        uint8_t modrm = code[st + 2];
        uint8_t mod   = (uint8_t)(modrm >> 6);
        uint8_t reg   = (uint8_t)((modrm >> 3) & 7u);
        uint8_t rm    = (uint8_t)(modrm & 7u);
        if (reg != 0u || rm == 4u || rm == 5u) {
            continue;
        }
        uint32_t off = 0u;
        if (mod == 1u && st + 4u <= len) {
            if ((code[st + 3] & 0x80u) != 0u) {
                continue;
            }
            off = code[st + 3];
        } else if (mod == 2u && st + 7u <= len) {
            off = rd_le32(code + st + 3);
        } else {
            continue;
        }
        if (off >= 0x08u && off <= 0x200u && (off & 7u) == 0u) {
            if (off < min_off) min_off = off;
            if (off > max_off) max_off = off;
            count++;
        }
    }

    if (count < 12u || min_off > max_off) {
        return false;
    }
    *out_min_off = min_off;
    *out_max_off = max_off;
    *out_count   = count;
    return true;
}

bool gapu_probe_smu_sw_layout(const uint8_t        *code,
                              size_t                len,
                              gapu_smu_sw_layout_t *out) {
    if (!code || !out || len < 64u) {
        return false;
    }
    memset(out, 0, sizeof(*out));

    /* Find repeated mov $imm32, %esi/%edx (ctx_size passed to bzero + cos_alloc). */
    uint32_t sz_cands[16];
    uint32_t sz_hits[16];
    size_t   nsz = 0;
    uint32_t ctx_size = 0;

    for (size_t i = 0; i + 5u <= len; ++i) {
        if (is_next_fn_prologue(code, i, len)) {
            break;
        }
        if (code[i] == 0xbeu || code[i] == 0xbau) {
            uint32_t imm = rd_le32(code + i + 1);
            if (imm >= 0x200u && imm <= 0x4000u && (imm & 7u) == 0u) {
                size_t k = 0;
                for (; k < nsz; ++k) {
                    if (sz_cands[k] == imm) {
                        sz_hits[k]++;
                        if (sz_hits[k] >= 2u && ctx_size == 0u) {
                            ctx_size = imm;
                        }
                        break;
                    }
                }
                if (k == nsz && nsz < 16u) {
                    sz_cands[nsz] = imm;
                    sz_hits[nsz]  = 1u;
                    nsz++;
                }
            }
        }
    }

    uint32_t in_size  = 0;
    uint32_t out_size = 0;
    for (size_t i = 0; i + 3u <= len; ++i) {
        if (is_next_fn_prologue(code, i, len)) {
            break;
        }
        size_t op = i;
        if (code[op] == 0x41u && op + 4u <= len) {
            op++;
        }
        /* cmp dword ptr [reg], imm32 -> [41] 81 (mod=00, reg=7, rm!=4,5) imm32 */
        if (code[op] == 0x81u && op + 6u <= len) {
            uint8_t modrm = code[op + 1];
            uint8_t rm    = (uint8_t)(modrm & 7u);
            if ((modrm & 0xf8u) == 0x38u && rm != 4u && rm != 5u) {
                uint32_t imm = rd_le32(code + op + 2);
                if (in_size == 0u && imm >= 0x100u && imm <= 0x1000u && (imm & 3u) == 0u) {
                    in_size = imm;
                    i = op + 5u;
                    continue;
                }
                if (in_size != 0u && out_size == 0u && imm >= 0x20u && imm <= 0x200u && (imm & 7u) == 0u) {
                    out_size = imm;
                    i = op + 5u;
                    continue;
                }
            }
        }
        /* cmp dword ptr [reg], imm8 -> [41] 83 (mod=00, reg=7, rm!=4,5) imm8 */
        if (out_size == 0u && code[op] == 0x83u && op + 3u <= len) {
            uint8_t modrm = code[op + 1];
            uint8_t rm    = (uint8_t)(modrm & 7u);
            if ((modrm & 0xf8u) == 0x38u && rm != 4u && rm != 5u) {
                uint32_t imm = code[op + 2];
                if (imm >= 0x20u && imm <= 0x7fu && (imm & 7u) == 0u) {
                    out_size = imm;
                    i = op + 2u;
                    continue;
                }
            }
        }
    }

    if (ctx_size == 0u || in_size == 0u || out_size == 0u) {
        return false;
    }
    out->ctx_size      = ctx_size;
    out->init_in_size  = in_size;
    out->init_out_size = out_size;
    return true;
}

bool gapu_probe_smu_hw_table(const uint8_t *code,
                             size_t         len,
                             uint32_t      *out_min_off,
                             uint32_t      *out_max_off,
                             uint32_t      *out_count) {
    if (!code || !out_min_off || !out_max_off || !out_count || len < 64u) {
        return false;
    }
    uint32_t min_off = 0xFFFFFFFFu;
    uint32_t max_off = 0u;
    uint32_t count   = 0u;

    /* Match `lea rax, [rip+rel32]` (48 8d 05 xx xx xx xx) followed by `mov [reg+disp], rax`. */
    for (size_t i = 0; i + 11u <= len; ++i) {
        if (is_next_fn_prologue(code, i, len)) {
            break;
        }
        if (count > 0u && code[i] == 0x5du && code[i + 1] == 0xc3u) {
            break;
        }
        if (code[i] != 0x48u || code[i + 1] != 0x8du || code[i + 2] != 0x05u) {
            continue;
        }
        size_t st = i + 7u;
        if ((code[st] != 0x48u && code[st] != 0x49u) || code[st + 1] != 0x89u) {
            continue;
        }
        uint8_t modrm = code[st + 2];
        uint8_t mod   = (uint8_t)(modrm >> 6);
        uint8_t reg   = (uint8_t)((modrm >> 3) & 7u);
        uint8_t rm    = (uint8_t)(modrm & 7u);
        if (reg != 0u || rm == 4u || rm == 5u) {
            continue;
        }
        uint32_t off = 0u;
        if (mod == 1u && st + 4u <= len) {
            if ((code[st + 3] & 0x80u) != 0u) {
                continue;
            }
            off = code[st + 3];
        } else if (mod == 2u && st + 7u <= len) {
            off = rd_le32(code + st + 3);
        } else {
            continue;
        }
        if (off >= 0x08u && off <= 0x200u && (off & 7u) == 0u) {
            if (off < min_off) min_off = off;
            if (off > max_off) max_off = off;
            count++;
        }
    }

    if (count < 8u || min_off > max_off) {
        return false;
    }
    *out_min_off = min_off;
    *out_max_off = max_off;
    *out_count   = count;
    return true;
}

bool gapu_probe_ipconfig_layout(const uint8_t          *code,
                                size_t                  len,
                                gapu_ipconfig_layout_t *out) {
    if (!code || !out || len < 24u) {
        return false;
    }
    memset(out, 0, sizeof(*out));

    uint32_t num_slots_off   = 0;
    uint32_t array_start_off = 0;
    uint32_t slot_stride     = 0;

    for (size_t i = 0; i < len; ++i) {
        if (is_next_fn_prologue(code, i, len)) {
            break;
        }
        if (i + 2u <= len && code[i] == 0x5du && code[i + 1] == 0xc3u) {
            break;
        }
        /* mov r32, [rdi + disp8] -> 8b (mod=01, rm=7) disp8 */
        if (num_slots_off == 0u && i + 3u <= len && code[i] == 0x8bu &&
            (code[i + 1] & 0xc7u) == 0x47u && (code[i + 2] & 0x80u) == 0u) {
            uint32_t d = code[i + 2];
            if (d >= 4u && d <= 0x80u && (d & 3u) == 0u) {
                num_slots_off = d;
            }
        }
        /* add $imm8, %rax -> 48 83 c0 imm8, or lea disp8(%rdi), %rax -> 48 8d 47 disp8 */
        if (array_start_off == 0u && i + 4u <= len && code[i] == 0x48u &&
            ((code[i + 1] == 0x83u && code[i + 2] == 0xc0u) ||
             (code[i + 1] == 0x8du && code[i + 2] == 0x47u)) &&
            (code[i + 3] & 0x80u) == 0u) {
            uint32_t d = code[i + 3];
            if (d >= 8u && d <= 0x100u && (d & 3u) == 0u) {
                array_start_off = d;
            }
        }
        /* add $imm32, %rax -> 48 05 imm32 */
        if (slot_stride == 0u && i + 6u <= len && code[i] == 0x48u && code[i + 1] == 0x05u) {
            uint32_t s = rd_le32(code + i + 2);
            if (s >= 0x100u && s <= 0x1000u && (s & 3u) == 0u) {
                slot_stride = s;
            }
        }
        /* add $imm32, r64 -> 48 81 c0..c7 imm32 */
        if (slot_stride == 0u && i + 7u <= len && code[i] == 0x48u && code[i + 1] == 0x81u &&
            (code[i + 2] & 0xf8u) == 0xc0u) {
            uint32_t s = rd_le32(code + i + 3);
            if (s >= 0x100u && s <= 0x1000u && (s & 3u) == 0u) {
                slot_stride = s;
            }
        }
    }

    if (num_slots_off == 0u || array_start_off <= num_slots_off || slot_stride == 0u) {
        return false;
    }
    out->num_slots_off   = num_slots_off;
    out->array_start_off = array_start_off;
    out->slot_stride     = slot_stride;
    return true;
}

bool gapu_probe_vm_fb_offset(const uint8_t *code,
                             size_t         len,
                             uint32_t      *out_offset) {
    if (!code || !out_offset || len < 16u) {
        return false;
    }
    /* Match `shlq $24, %rax` (48 c1 e0 18) followed by `movq %rax, disp(reg)`. */
    for (size_t i = 0; i + 8u <= len; ++i) {
        if (is_next_fn_prologue(code, i, len)) {
            break;
        }
        if (code[i] != 0x48u || code[i + 1] != 0xc1u || code[i + 2] != 0xe0u || code[i + 3] != 0x18u) {
            continue;
        }
        for (size_t j = i + 4u; j + 4u <= len && j <= i + 12u; ++j) {
            if ((code[j] != 0x48u && code[j] != 0x49u) || code[j + 1] != 0x89u) {
                continue;
            }
            uint8_t modrm = code[j + 2];
            uint8_t mod   = (uint8_t)(modrm >> 6);
            uint8_t reg   = (uint8_t)((modrm >> 3) & 7u);
            uint8_t rm    = (uint8_t)(modrm & 7u);
            if (reg != 0u || rm == 4u || rm == 5u) {
                continue;
            }
            uint32_t off = 0u;
            if (mod == 1u && (code[j + 3] & 0x80u) == 0u) {
                off = code[j + 3];
            } else if (mod == 2u && j + 7u <= len) {
                off = rd_le32(code + j + 3);
            } else {
                continue;
            }
            if (off >= 0x20u && off <= 0x2000u && (off & 7u) == 0u) {
                *out_offset = off;
                return true;
            }
        }
    }
    return false;
}

bool gapu_probe_hwmem_vram_layout(const uint8_t            *code,
                                  size_t                    len,
                                  gapu_hwmem_vram_layout_t *out) {
    if (!code || !out || len < 48u) {
        return false;
    }
    memset(out, 0, sizeof(*out));

    uint32_t hw_iface_off = 0u;
    for (size_t i = 0; i + 4u <= len && i < 32u; ++i) {
        if ((code[i] == 0x48u || code[i] == 0x4cu) && code[i + 1] == 0x8bu &&
            (code[i + 2] & 0xc7u) == 0x47u && (code[i + 3] & 0x80u) == 0u) {
            uint32_t d = code[i + 3];
            if (d >= 0x08u && d <= 0x40u && (d & 7u) == 0u) {
                hw_iface_off = d;
                break;
            }
        }
    }

    /* Collect pairs: mov r64, [rbp + sdisp8]; mov [base + odisp8], r64 (matching reg). */
    int32_t  sdisps[16];
    uint32_t odisps[16];
    size_t   npairs = 0;

    for (size_t i = 0; i + 8u <= len && npairs < 16u; ++i) {
        if (is_next_fn_prologue(code, i, len)) {
            break;
        }
        if ((code[i] != 0x48u && code[i] != 0x4cu) || code[i + 1] != 0x8bu ||
            (code[i + 2] & 0xc7u) != 0x45u) {
            continue;
        }
        uint8_t rex_r = (uint8_t)(code[i] & 4u);
        uint8_t reg   = (uint8_t)((code[i + 2] >> 3) & 7u);
        int32_t sd    = (int8_t)code[i + 3];
        if (!is_rex_w_load(code[i + 4]) || (code[i + 4] & 4u) != rex_r || code[i + 5] != 0x89u) {
            continue;
        }
        uint8_t smodrm = code[i + 6];
        uint8_t smod   = (uint8_t)(smodrm >> 6);
        uint8_t sreg   = (uint8_t)((smodrm >> 3) & 7u);
        uint8_t srm    = (uint8_t)(smodrm & 7u);
        if (sreg != reg || srm == 4u || srm == 5u) {
            continue;
        }
        uint32_t od = 0u;
        if (smod == 1u && (code[i + 7] & 0x80u) == 0u) {
            od = code[i + 7];
        } else if (smod == 2u && i + 11u <= len) {
            od = rd_le32(code + i + 7);
        } else {
            continue;
        }
        if (od >= 0x10u && od <= 0x400u && (od & 7u) == 0u) {
            sdisps[npairs] = sd;
            odisps[npairs] = od;
            npairs++;
        }
    }

    /* Find consecutive stack offsets S (mc_base), S+8 (total), S+16 (visible). */
    for (size_t a = 0; a < npairs; ++a) {
        int32_t base_s = sdisps[a];
        size_t idx_tot = npairs;
        size_t idx_vis = npairs;
        for (size_t b = 0; b < npairs; ++b) {
            if (sdisps[b] == base_s + 8)  idx_tot = b;
            if (sdisps[b] == base_s + 16) idx_vis = b;
        }
        if (idx_tot < npairs && idx_vis < npairs && hw_iface_off != 0u) {
            out->hw_iface_off = hw_iface_off;
            out->mc_base_off  = odisps[a];
            out->total_off    = odisps[idx_tot];
            out->visible_off  = odisps[idx_vis];
            return true;
        }
    }
    return false;
}

bool gapu_probe_vidmem_layout(const uint8_t        *code,
                              size_t                len,
                              gapu_vidmem_layout_t *out) {
    if (!code || !out || len < 32u) {
        return false;
    }
    memset(out, 0, sizeof(*out));

    uint32_t size_off   = 0u;
    uint32_t hw_mem_off = 0u;

    for (size_t i = 0; i + 4u <= len && i < 40u; ++i) {
        if ((code[i] == 0x48u || code[i] == 0x4cu) && code[i + 1] == 0x8bu &&
            (code[i + 2] & 0xc7u) == 0x47u && (code[i + 3] & 0x80u) == 0u) {
            uint32_t d = code[i + 3];
            if (d >= 0x10u && d <= 0x100u && (d & 7u) == 0u) {
                size_off = d;
                break;
            }
        }
    }

    /* Match `mov r64, [base + disp32]; lea r64, [base + disp32 + 8]` with same base reg. */
    for (size_t i = 0; i + 14u <= len; ++i) {
        if (is_next_fn_prologue(code, i, len)) {
            break;
        }
        if (!is_rex_w_load(code[i]) || code[i + 1] != 0x8bu) {
            continue;
        }
        uint8_t m1 = code[i + 2];
        if ((m1 >> 6) != 2u || (m1 & 7u) == 4u || (m1 & 7u) == 5u) {
            continue;
        }
        uint32_t d1 = rd_le32(code + i + 3);
        if (d1 < 0x40u || d1 > 0x800u || (d1 & 7u) != 0u) {
            continue;
        }
        size_t j = i + 7u;
        if (!is_rex_w_load(code[j]) || code[j + 1] != 0x8du) {
            continue;
        }
        uint8_t m2 = code[j + 2];
        if ((m2 >> 6) != 2u || (m2 & 7u) != (m1 & 7u)) {
            continue;
        }
        /* Base register REX.B bit must also match. */
        if ((code[i] & 1u) != (code[j] & 1u)) {
            continue;
        }
        uint32_t d2 = rd_le32(code + j + 3);
        if (d2 == d1 + 8u) {
            hw_mem_off = d1;
            break;
        }
    }

    if (size_off == 0u || hw_mem_off == 0u) {
        return false;
    }
    out->size_off   = size_off;
    out->hw_mem_off = hw_mem_off;
    return true;
}
