#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <ctype.h>
#include <windows.h>
#include <shellapi.h>
#include <mmsystem.h>
#include <commdlg.h>
#include <stdarg.h>

#define INES_HEADER_SIZE 16
#define TRAINER_SIZE     512
#define PRG_BANK_SIZE    16384  // 16 KB
#define CHR_BANK_SIZE    8192   // 8 KB

#define NES_WIDTH        256
#define NES_HEIGHT       240
#define WINDOW_SCALE     2

// ~29780 ciclos de CPU por frame NTSC (1.789773 MHz / 60 Hz)
#define CPU_CYCLES_PER_FRAME 29780

typedef enum {
    MIRROR_HORIZONTAL  = 0,
    MIRROR_VERTICAL    = 1,
    MIRROR_FOUR_SCREEN = 2,
    MIRROR_SINGLE_LOW  = 3,
    MIRROR_SINGLE_HIGH = 4
} MirroringMode;

typedef struct {
    // Copia intacta del archivo .nes original en memoria (nunca se modifica)
    uint8_t *raw_original;
    size_t   raw_original_size;

    // Datos parseados actuales (pueden estar parcheados en memoria)
    uint8_t *prg_rom;
    size_t   prg_size;
    uint8_t  prg_banks;

    uint8_t *chr_rom;
    size_t   chr_size;
    uint8_t  chr_banks;
    bool     has_chr_ram;

    uint8_t  mapper_id;
    MirroringMode mirroring;
    bool     has_battery;
    bool     has_trainer;
    bool     is_nes2;

	bool     is_patched;
    char     rom_name[MAX_PATH];
    char     patch_name[MAX_PATH];
} Cartridge;

// Flags de estado del procesador 6502 (Registro P)
enum {
    FLAG_C = (1 << 0), // Carry
    FLAG_Z = (1 << 1), // Zero
    FLAG_I = (1 << 2), // Disable Interrupts
    FLAG_D = (1 << 3), // Decimal (no usado en la NES, pero existe el bit)
    FLAG_B = (1 << 4), // Break
    FLAG_U = (1 << 5), // Unused (siempre 1)
    FLAG_V = (1 << 6), // Overflow
    FLAG_N = (1 << 7)  // Negative
};

typedef struct {
    uint8_t  a;   // Acumulador
    uint8_t  x;   // Indice X
    uint8_t  y;   // Indice Y
    uint8_t  sp;  // Stack Pointer ($0100 - $01FF)
    uint16_t pc;  // Program Counter
    uint8_t  p;   // Status Register

    uint64_t total_cycles;
    uint64_t total_instructions;
} CPU6502;


typedef struct {
    uint8_t  vram[4096];       // Nametables (2 KB internos, 4 KB para Four-Screen)
    uint8_t  palette_ram[32];  // Paletas de fondo y sprites ($3F00-$3F1F)
    uint8_t  oam[256];         // Memoria de 64 sprites (4 bytes por sprite)

    uint8_t  ctrl;             // $2000 PPUCTRL
    uint8_t  mask;             // $2001 PPUMASK
    uint8_t  status;           // $2002 PPUSTATUS
    uint8_t  oam_addr;         // $2003 OAMADDR

    uint8_t  scroll_x;         // $2005 PPUSCROLL X
    uint8_t  scroll_y;         // $2005 PPUSCROLL Y
    uint16_t vram_addr;        // $2006 PPUADDR
    uint8_t  data_buffer;      // Buffer de lectura retardada de $2007
    bool     write_latch;      // Toggle primer/segundo byte para $2005 y $2006
} PPU;

#define AUDIO_SAMPLE_RATE  44100
#define AUDIO_BUF_SAMPLES  735   // ~1 frame NTSC a 44100 Hz
#define AUDIO_NUM_BUFFERS  6

typedef struct {
    bool     enabled;
    uint8_t  duty;
    uint8_t  duty_pos;
    bool     halt_loop;
    bool     const_vol;
    uint8_t  vol_period;
    bool     env_start;
    uint8_t  env_divider;
    uint8_t  env_decay;

    bool     sweep_enabled;
    uint8_t  sweep_period;
    bool     sweep_negate;
    uint8_t  sweep_shift;
    bool     sweep_reload;
    uint8_t  sweep_divider;

    uint16_t timer_period;
    uint16_t timer_val;
    uint8_t  length_counter;
} APUPulse;

typedef struct {
    bool     enabled;
    bool     ctrl_flag;
    uint8_t  linear_reload_val;
    uint8_t  linear_counter;
    bool     linear_reload;
    uint16_t timer_period;
    uint16_t timer_val;
    uint8_t  seq_pos;
    uint8_t  length_counter;
} APUTriangle;

typedef struct {
    bool     enabled;
    bool     halt_loop;
    bool     const_vol;
    uint8_t  vol_period;
    bool     env_start;
    uint8_t  env_divider;
    uint8_t  env_decay;
    bool     mode;
    uint16_t timer_period;
    uint16_t timer_val;
    uint16_t lfsr;
    uint8_t  length_counter;
} APUNoise;

typedef struct {
    APUPulse    pulse1;
    APUPulse    pulse2;
    APUTriangle triangle;
    APUNoise    noise;

    uint8_t     frame_mode;
    uint32_t    frame_cycle;
    uint8_t     frame_step;
    bool        even_cycle;

    double      sample_accum;
    double      hp_prev_in;
    double      hp_prev_out;
} APU;



typedef struct {
    // MMC1 (Mapper 1)
    uint8_t  mmc1_shift;
    uint8_t  mmc1_count;
    uint8_t  mmc1_ctrl;
    uint8_t  mmc1_chr0;
    uint8_t  mmc1_chr1;
    uint8_t  mmc1_prg;

    // UxROM (Mapper 2) y CNROM (Mapper 3)
    uint8_t  uxrom_bank;
    uint8_t  cnrom_chr_bank;

    // MMC3 (Mapper 4)
    uint8_t  mmc3_bank_select;
    uint8_t  mmc3_regs[8];
    uint8_t  mmc3_irq_latch;
    uint8_t  mmc3_irq_counter;
    bool     mmc3_irq_reload;
    bool     mmc3_irq_enabled;
    bool     mmc3_irq_pending;
} MapperState;

typedef struct {
    Cartridge   cart;
    CPU6502     cpu;
    PPU         ppu;
    APU         apu;
    MapperState mapper;
    uint8_t     ram[2048];
    uint8_t     prg_ram[8192]; // 8 KB WRAM/SRAM del cartucho ($6000 - $7FFF)
    int         dma_cycles;

    // Controlador 1 ($4016)
    uint8_t     joy1_state;
    uint8_t     joy1_shift;
    uint8_t     joy_strobe;
} NES;

// Estado global
static uint32_t   g_framebuffer[NES_WIDTH * NES_HEIGHT];
static BITMAPINFO g_bmi;
static bool       g_running = true;
static bool       g_paused  = false;
static NES        g_nes;
static double     g_fps = 0.0;

// ==========================================
// OSD (LOGS EN ESQUINA DE PANTALLA)
// ==========================================

#define OSD_MAX_LINES 5
#define OSD_DURATION  240 // ~4 segundos a 60 FPS

typedef struct {
    char text[128];
    int  frames_left;
} OSDLine;

static OSDLine g_osd[OSD_MAX_LINES];

static void osd_log(const char *fmt, ...) {
    char msg[128];
    va_list args;
    va_start(args, fmt);
    vsnprintf(msg, sizeof(msg), fmt, args);
    va_end(args);

    // Tambien lo imprime en consola por si la tienes abierta
    printf("%s\n", msg);

    // Desplazar las lineas hacia arriba y poner la nueva abajo
    for (int i = 0; i < OSD_MAX_LINES - 1; i++) {
        g_osd[i] = g_osd[i + 1];
    }
    snprintf(g_osd[OSD_MAX_LINES - 1].text, sizeof(g_osd[0].text), "%s", msg);
    g_osd[OSD_MAX_LINES - 1].frames_left = OSD_DURATION;
}

static void osd_tick(void) {
    for (int i = 0; i < OSD_MAX_LINES; i++) {
        if (g_osd[i].frames_left > 0) {
            g_osd[i].frames_left--;
        }
    }
}

static void osd_draw(HDC hdc) {
    HGDIOBJ old_font = SelectObject(hdc, GetStockObject(ANSI_FIXED_FONT));
    SetBkMode(hdc, OPAQUE);
    SetBkColor(hdc, RGB(15, 15, 25));       // Fondo oscuro para que se lea bien
    SetTextColor(hdc, RGB(160, 255, 160));  // Texto verde claro

    int y = 8;
    for (int i = 0; i < OSD_MAX_LINES; i++) {
        if (g_osd[i].frames_left > 0) {
            TextOutA(hdc, 8, y, g_osd[i].text, (int)strlen(g_osd[i].text));
            y += 16;
        }
    }

    SelectObject(hdc, old_font);
}


// ==========================================
// UTILIDADES DE ARCHIVOS Y STRINGS
// ==========================================

static const char *get_filename_only(const char *path) {
    const char *slash1 = strrchr(path, '\\');
    const char *slash2 = strrchr(path, '/');
    const char *last = (slash1 > slash2) ? slash1 : slash2;
    return last ? (last + 1) : path;
}

static bool has_extension_ci(const char *path, const char *ext) {
    size_t path_len = strlen(path);
    size_t ext_len  = strlen(ext);
    if (path_len < ext_len) return false;

    const char *tail = path + (path_len - ext_len);
    for (size_t i = 0; i < ext_len; i++) {
        if (tolower((unsigned char)tail[i]) != tolower((unsigned char)ext[i])) {
            return false;
        }
    }
    return true;
}

static uint8_t *read_entire_file(const char *filepath, size_t *out_size) {
    FILE *f = fopen(filepath, "rb");
    if (!f) return NULL;

    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }

    long sz = ftell(f);
    if (sz <= 0) {
        fclose(f);
        return NULL;
    }
    rewind(f);

    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf) {
        fclose(f);
        return NULL;
    }

    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        free(buf);
        fclose(f);
        return NULL;
    }

    fclose(f);
    *out_size = (size_t)sz;
    return buf;
}

// ==========================================
// 1. CARGADOR DE CARTUCHO (iNES DESDE RAM)
// ==========================================

static void cartridge_free_parsed(Cartridge *cart) {
    free(cart->prg_rom);
    free(cart->chr_rom);
    cart->prg_rom  = NULL;
    cart->chr_rom  = NULL;
    cart->prg_size = 0;
    cart->chr_size = 0;
}

static void cartridge_free_all(Cartridge *cart) {
    if (!cart) return;
    cartridge_free_parsed(cart);
    free(cart->raw_original);
    memset(cart, 0, sizeof(Cartridge));
}

static bool cartridge_parse_from_buffer(const uint8_t *data, size_t size, Cartridge *cart) {
    if (size < INES_HEADER_SIZE) {
        fprintf(stderr, "Error: Buffer demasiado pequeno para contener un header iNES.\n");
        return false;
    }

    if (data[0] != 'N' || data[1] != 'E' || data[2] != 'S' || data[3] != 0x1A) {
        fprintf(stderr, "Error: Firma iNES invalida (se esperaba NES\\x1A).\n");
        return false;
    }

    uint8_t prg_banks = data[4];
    uint8_t chr_banks = data[5];
    uint8_t flags6    = data[6];
    uint8_t flags7    = data[7];

    bool has_trainer = (flags6 & 0x04) != 0;
    size_t offset = INES_HEADER_SIZE + (has_trainer ? TRAINER_SIZE : 0);

    size_t prg_size = (size_t)prg_banks * PRG_BANK_SIZE;
    if (prg_size == 0 || offset + prg_size > size) {
        fprintf(stderr, "Error: Datos de PRG-ROM invalidos o truncados.\n");
        return false;
    }

    uint8_t *new_prg = (uint8_t *)malloc(prg_size);
    if (!new_prg) return false;
    memcpy(new_prg, data + offset, prg_size);
    offset += prg_size;

    uint8_t *new_chr = NULL;
    size_t chr_size = 0;
    bool has_chr_ram = false;

    if (chr_banks == 0) {
        has_chr_ram = true;
        chr_size = CHR_BANK_SIZE;
        new_chr = (uint8_t *)calloc(1, chr_size);
        if (!new_chr) {
            free(new_prg);
            return false;
        }
    } else {
        chr_size = (size_t)chr_banks * CHR_BANK_SIZE;
        if (offset + chr_size > size) {
            fprintf(stderr, "Error: Datos de CHR-ROM truncados.\n");
            free(new_prg);
            return false;
        }
        new_chr = (uint8_t *)malloc(chr_size);
        if (!new_chr) {
            free(new_prg);
            return false;
        }
        memcpy(new_chr, data + offset, chr_size);
    }

    cartridge_free_parsed(cart);
    cart->prg_rom     = new_prg;
    cart->prg_size    = prg_size;
    cart->prg_banks   = prg_banks;
    cart->chr_rom     = new_chr;
    cart->chr_size    = chr_size;
    cart->chr_banks   = chr_banks;
    cart->has_chr_ram = has_chr_ram;
    cart->is_nes2     = ((flags7 & 0x0C) == 0x08);
    cart->has_battery = (flags6 & 0x02) != 0;
    cart->has_trainer = has_trainer;
    cart->mapper_id   = (flags7 & 0xF0) | (flags6 >> 4);

    if (flags6 & 0x08) {
        cart->mirroring = MIRROR_FOUR_SCREEN;
    } else if (flags6 & 0x01) {
        cart->mirroring = MIRROR_VERTICAL;
    } else {
        cart->mirroring = MIRROR_HORIZONTAL;
    }

    return true;
}

static bool cartridge_load_file(const char *filepath, Cartridge *cart) {
    size_t raw_size = 0;
    uint8_t *raw = read_entire_file(filepath, &raw_size);
    if (!raw) {
        fprintf(stderr, "Error: No se pudo leer el archivo '%s'.\n", filepath);
        return false;
    }

    Cartridge temp = {0};
    if (!cartridge_parse_from_buffer(raw, raw_size, &temp)) {
        free(raw);
        return false;
    }

    cartridge_free_all(cart);
    *cart = temp;
    cart->raw_original      = raw;
    cart->raw_original_size = raw_size;
    cart->is_patched        = false;
    snprintf(cart->rom_name, sizeof(cart->rom_name), "%s", get_filename_only(filepath));
    cart->patch_name[0] = '\0';

    return true;
}

// ==========================================
// 2. PARCHEADOR IPS TEMPORAL (EN MEMORIA)
// ==========================================

static bool cartridge_apply_ips_temp(const char *ips_path, Cartridge *cart) {
 if (!cart->raw_original || cart->raw_original_size == 0) {
        osd_log("Error: Primero debes cargar una ROM");
        return false;
    }

    size_t ips_size = 0;
    uint8_t *ips = read_entire_file(ips_path, &ips_size);
    if (!ips) {
        fprintf(stderr, "Error: No se pudo abrir el parche IPS '%s'.\n", ips_path);
        return false;
    }

    if (ips_size < 8 || memcmp(ips, "PATCH", 5) != 0) {
        fprintf(stderr, "Error: '%s' no es un archivo IPS valido.\n", ips_path);
        free(ips);
        return false;
    }

    size_t patched_size = cart->raw_original_size;
    uint8_t *patched = (uint8_t *)malloc(patched_size);
    if (!patched) {
        free(ips);
        return false;
    }
    memcpy(patched, cart->raw_original, patched_size);

    size_t pos = 5;
    int records_applied = 0;

    while (pos + 3 <= ips_size) {
        if (ips[pos] == 'E' && ips[pos + 1] == 'O' && ips[pos + 2] == 'F') {
            pos += 3;
            if (pos + 3 == ips_size) {
                size_t trunc_size = ((size_t)ips[pos] << 16) |
                                    ((size_t)ips[pos + 1] << 8) |
                                    (size_t)ips[pos + 2];
                if (trunc_size < patched_size) {
                    patched_size = trunc_size;
                }
            }
            break;
        }

        uint32_t offset = ((uint32_t)ips[pos] << 16) |
                          ((uint32_t)ips[pos + 1] << 8) |
                          (uint32_t)ips[pos + 2];
        pos += 3;

        if (pos + 2 > ips_size) {
            free(patched);
            free(ips);
            return false;
        }

        uint16_t rec_size = (uint16_t)((ips[pos] << 8) | ips[pos + 1]);
        pos += 2;

        if (rec_size > 0) {
            if (pos + rec_size > ips_size) {
                free(patched);
                free(ips);
                return false;
            }

            size_t needed = (size_t)offset + rec_size;
            if (needed > patched_size) {
                uint8_t *grown = (uint8_t *)realloc(patched, needed);
                if (!grown) {
                    free(patched);
                    free(ips);
                    return false;
                }
                memset(grown + patched_size, 0, needed - patched_size);
                patched = grown;
                patched_size = needed;
            }

            memcpy(patched + offset, ips + pos, rec_size);
            pos += rec_size;
        } else {
            if (pos + 3 > ips_size) {
                free(patched);
                free(ips);
                return false;
            }

            uint16_t rle_size = (uint16_t)((ips[pos] << 8) | ips[pos + 1]);
            uint8_t  rle_val  = ips[pos + 2];
            pos += 3;

            size_t needed = (size_t)offset + rle_size;
            if (needed > patched_size) {
                uint8_t *grown = (uint8_t *)realloc(patched, needed);
                if (!grown) {
                    free(patched);
                    free(ips);
                    return false;
                }
                memset(grown + patched_size, 0, needed - patched_size);
                patched = grown;
                patched_size = needed;
            }

            memset(patched + offset, rle_val, rle_size);
        }

        records_applied++;
    }

    free(ips);

    bool ok = cartridge_parse_from_buffer(patched, patched_size, cart);
    free(patched);

    if (!ok) {
        fprintf(stderr, "Error: El parche IPS dejo el header o la ROM invalidos.\n");
        return false;
    }

cart->is_patched = true;
    snprintf(cart->patch_name, sizeof(cart->patch_name), "%s", get_filename_only(ips_path));
    osd_log("IPS temporal: %s (%d bloques)", cart->patch_name, records_applied);
    return true;
}

static bool cartridge_revert_patch(Cartridge *cart) {
    if (!cart->raw_original || !cart->is_patched) return false;
    if (!cartridge_parse_from_buffer(cart->raw_original, cart->raw_original_size, cart)) {
        return false;
    }
    cart->is_patched = false;
    cart->patch_name[0] = '\0';
    osd_log("Parche descartado - ROM original");
    return true;
}

// ==========================================
// 2.3. MAPPERS (NROM, MMC1, UxROM, CNROM, MMC3)
// ==========================================

static void mapper_reset(NES *nes) {
    memset(&nes->mapper, 0, sizeof(MapperState));
    // MMC1 arranca con PRG modo 3 (ultimo banco fijo en $C000-$FFFF)
    nes->mapper.mmc1_ctrl = 0x0C;
}

static void mapper_clock_irq(NES *nes) {
    if (nes->cart.mapper_id != 4) return;

    MapperState *m = &nes->mapper;
    if (m->mmc3_irq_counter == 0 || m->mmc3_irq_reload) {
        m->mmc3_irq_counter = m->mmc3_irq_latch;
        m->mmc3_irq_reload  = false;
    } else {
        m->mmc3_irq_counter--;
    }

    if (m->mmc3_irq_counter == 0 && m->mmc3_irq_enabled) {
        m->mmc3_irq_pending = true;
    }
}

static uint8_t mapper_prg_read(NES *nes, uint16_t addr) {
    Cartridge *c = &nes->cart;
    MapperState *m = &nes->mapper;
    if (!c->prg_rom || c->prg_size == 0) return 0x00;

    switch (c->mapper_id) {
        case 0: // NROM
        case 3: // CNROM
            if (c->prg_banks == 1) return c->prg_rom[addr & 0x3FFF];
            return c->prg_rom[addr & 0x7FFF];

        case 1: { // MMC1
            uint8_t mode = (uint8_t)((m->mmc1_ctrl >> 2) & 0x03);
            uint8_t prg_bank = (uint8_t)(m->mmc1_prg & 0x0F);
            size_t offset = 0;

            if (mode == 0 || mode == 1) {
                // Modo 32 KB
                size_t bank32 = (size_t)(prg_bank & 0x0E) * PRG_BANK_SIZE;
                offset = (bank32 + (addr - 0x8000)) % c->prg_size;
            } else if (mode == 2) {
                // Primer banco 16 KB fijo en $8000, banco seleccionable en $C000
                if (addr < 0xC000) {
                    offset = addr - 0x8000;
                } else {
                    offset = ((size_t)prg_bank * PRG_BANK_SIZE + (addr - 0xC000)) % c->prg_size;
                }
            } else {
                // Modo 3: banco seleccionable en $8000, ultimo banco 16 KB fijo en $C000
                if (addr < 0xC000) {
                    offset = ((size_t)prg_bank * PRG_BANK_SIZE + (addr - 0x8000)) % c->prg_size;
                } else {
                    offset = (c->prg_size - PRG_BANK_SIZE) + (addr - 0xC000);
                }
            }
            return c->prg_rom[offset];
        }

        case 2: { // UxROM
            if (addr < 0xC000) {
                size_t offset = ((size_t)m->uxrom_bank * PRG_BANK_SIZE + (addr - 0x8000)) % c->prg_size;
                return c->prg_rom[offset];
            } else {
                return c->prg_rom[(c->prg_size - PRG_BANK_SIZE) + (addr - 0xC000)];
            }
        }

        case 4: { // MMC3 (bancos de 8 KB)
            size_t banks_8k = c->prg_size / 8192;
            if (banks_8k == 0) return 0x00;

            uint8_t prg_mode = (uint8_t)((m->mmc3_bank_select >> 6) & 1);
            size_t bank = 0;

            if (addr < 0xA000) {
                bank = prg_mode ? (banks_8k - 2) : (m->mmc3_regs[6] & 0x3F);
            } else if (addr < 0xC000) {
                bank = m->mmc3_regs[7] & 0x3F;
            } else if (addr < 0xE000) {
                bank = prg_mode ? (m->mmc3_regs[6] & 0x3F) : (banks_8k - 2);
            } else {
                bank = banks_8k - 1;
            }

            bank %= banks_8k;
            return c->prg_rom[bank * 8192 + (addr & 0x1FFF)];
        }

        default:
            if (c->prg_banks == 1) return c->prg_rom[addr & 0x3FFF];
            if (addr < 0xC000) return c->prg_rom[addr - 0x8000];
            return c->prg_rom[(c->prg_size - PRG_BANK_SIZE) + (addr - 0xC000)];
    }
}

static void mapper_prg_write(NES *nes, uint16_t addr, uint8_t data) {
    Cartridge *c = &nes->cart;
    MapperState *m = &nes->mapper;

    switch (c->mapper_id) {
        case 1: { // MMC1
            if (data & 0x80) {
                m->mmc1_shift = 0;
                m->mmc1_count = 0;
                m->mmc1_ctrl |= 0x0C;
            } else {
                m->mmc1_shift = (uint8_t)((m->mmc1_shift >> 1) | ((data & 0x01) << 4));
                m->mmc1_count++;
                if (m->mmc1_count == 5) {
                    uint8_t reg = (uint8_t)((addr >> 13) & 0x03);
                    uint8_t val = m->mmc1_shift;
                    if (reg == 0) {
                        m->mmc1_ctrl = val;
                        switch (val & 0x03) {
                            case 0: c->mirroring = MIRROR_SINGLE_LOW;  break;
                            case 1: c->mirroring = MIRROR_SINGLE_HIGH; break;
                            case 2: c->mirroring = MIRROR_VERTICAL;    break;
                            case 3: c->mirroring = MIRROR_HORIZONTAL;  break;
                        }
                    } else if (reg == 1) {
                        m->mmc1_chr0 = val;
                    } else if (reg == 2) {
                        m->mmc1_chr1 = val;
                    } else {
                        m->mmc1_prg = val;
                    }
                    m->mmc1_shift = 0;
                    m->mmc1_count = 0;
                }
            }
            break;
        }

        case 2: // UxROM
            m->uxrom_bank = data;
            break;

        case 3: // CNROM
            m->cnrom_chr_bank = data;
            break;

        case 4: { // MMC3
            bool even = (addr & 1) == 0;
            if (addr < 0xA000) {
                if (even) {
                    m->mmc3_bank_select = data;
                } else {
                    m->mmc3_regs[m->mmc3_bank_select & 0x07] = data;
                }
            } else if (addr < 0xC000) {
                if (even && c->mirroring != MIRROR_FOUR_SCREEN) {
                    c->mirroring = (data & 1) ? MIRROR_HORIZONTAL : MIRROR_VERTICAL;
                }
            } else if (addr < 0xE000) {
                if (even) {
                    m->mmc3_irq_latch = data;
                } else {
                    m->mmc3_irq_reload = true;
                }
            } else {
                if (even) {
                    m->mmc3_irq_enabled = false;
                    m->mmc3_irq_pending = false;
                } else {
                    m->mmc3_irq_enabled = true;
                }
            }
            break;
        }
    }
}

static size_t mapper_chr_offset(const NES *nes, uint16_t addr) {
    const Cartridge *c = &nes->cart;
    const MapperState *m = &nes->mapper;
    if (c->chr_size == 0) return 0;

    switch (c->mapper_id) {
        case 1: { // MMC1
            if (c->has_chr_ram) return addr % c->chr_size;
            if (m->mmc1_ctrl & 0x10) {
                // Dos bancos de 4 KB
                uint8_t bank = (addr < 0x1000) ? m->mmc1_chr0 : m->mmc1_chr1;
                return ((size_t)bank * 4096 + (addr & 0x0FFF)) % c->chr_size;
            } else {
                // Un banco de 8 KB
                size_t bank = (size_t)(m->mmc1_chr0 & 0x1E) * 4096;
                return (bank + addr) % c->chr_size;
            }
        }

        case 3: // CNROM (bancos de 8 KB)
            return ((size_t)m->cnrom_chr_bank * CHR_BANK_SIZE + addr) % c->chr_size;

        case 4: { // MMC3 (bancos de 1 KB)
            if (c->has_chr_ram) return addr % c->chr_size;
            size_t banks_1k = c->chr_size / 1024;
            if (banks_1k == 0) return 0;

            uint8_t inv = (uint8_t)((m->mmc3_bank_select >> 7) & 1);
            int slot = (addr >> 10) & 7;
            size_t bank = 0;

            if (!inv) {
                switch (slot) {
                    case 0: bank = (size_t)(m->mmc3_regs[0] & 0xFE); break;
                    case 1: bank = (size_t)(m->mmc3_regs[0] & 0xFE) + 1; break;
                    case 2: bank = (size_t)(m->mmc3_regs[1] & 0xFE); break;
                    case 3: bank = (size_t)(m->mmc3_regs[1] & 0xFE) + 1; break;
                    case 4: bank = m->mmc3_regs[2]; break;
                    case 5: bank = m->mmc3_regs[3]; break;
                    case 6: bank = m->mmc3_regs[4]; break;
                    case 7: bank = m->mmc3_regs[5]; break;
                }
            } else {
                switch (slot) {
                    case 0: bank = m->mmc3_regs[2]; break;
                    case 1: bank = m->mmc3_regs[3]; break;
                    case 2: bank = m->mmc3_regs[4]; break;
                    case 3: bank = m->mmc3_regs[5]; break;
                    case 4: bank = (size_t)(m->mmc3_regs[0] & 0xFE); break;
                    case 5: bank = (size_t)(m->mmc3_regs[0] & 0xFE) + 1; break;
                    case 6: bank = (size_t)(m->mmc3_regs[1] & 0xFE); break;
                    case 7: bank = (size_t)(m->mmc3_regs[1] & 0xFE) + 1; break;
                }
            }
            return ((bank % banks_1k) * 1024 + (addr & 0x03FF)) % c->chr_size;
        }

        default:
            return addr % c->chr_size;
    }
}

static uint8_t mapper_chr_read(NES *nes, uint16_t addr) {
    if (!nes->cart.chr_rom || nes->cart.chr_size == 0) return 0x00;
    return nes->cart.chr_rom[mapper_chr_offset(nes, addr)];
}

static void mapper_chr_write(NES *nes, uint16_t addr, uint8_t data) {
    if (nes->cart.has_chr_ram && nes->cart.chr_rom && nes->cart.chr_size > 0) {
        nes->cart.chr_rom[mapper_chr_offset(nes, addr)] = data;
    }
}
// ==========================================
// 2.5. PPU (PICTURE PROCESSING UNIT)
// ==========================================

static const uint32_t g_nes_palette[64] = {
    0x666666, 0x002A88, 0x1412A7, 0x3B00A4, 0x5C007E, 0x6E0040, 0x6C0600, 0x561D00,
    0x333500, 0x0B4800, 0x005200, 0x004F08, 0x00404D, 0x000000, 0x000000, 0x000000,
    0xADADAD, 0x155FD9, 0x4240FF, 0x7527FE, 0xA01ACC, 0xB71E7B, 0xB53120, 0x994E00,
    0x6B6D00, 0x388700, 0x0C9300, 0x008F32, 0x007C8D, 0x000000, 0x000000, 0x000000,
    0xFFFEFF, 0x64B0FF, 0x9290FF, 0xC676FF, 0xF36AFF, 0xFE6ECC, 0xFE8170, 0xEA9E22,
    0xBCBE00, 0x88D800, 0x5CE430, 0x45E082, 0x48CDDE, 0x4F4F4F, 0x000000, 0x000000,
    0xFFFEFF, 0xC0DFFF, 0xD3D2FF, 0xE8C8FF, 0xFBC2FF, 0xFEC4EA, 0xFECCC5, 0xF7D8A5,
    0xE4E594, 0xCFEF96, 0xBDF4AB, 0xB3F3CC, 0xB5EBF2, 0xB8B8B8, 0x000000, 0x000000
};

static uint16_t ppu_mirror_nametable(MirroringMode mode, uint16_t addr) {
    addr &= 0x0FFF;
    uint16_t table  = addr / 0x0400;
    uint16_t offset = addr % 0x0400;
    if (mode == MIRROR_VERTICAL) {
        return (uint16_t)((table & 1) * 0x0400 + offset);
    } else if (mode == MIRROR_HORIZONTAL) {
        return (uint16_t)(((table >> 1) & 1) * 0x0400 + offset);
    } else if (mode == MIRROR_SINGLE_LOW) {
        return offset;
    } else if (mode == MIRROR_SINGLE_HIGH) {
        return (uint16_t)(0x0400 + offset);
    }
    return addr; // Four-Screen
}

static uint8_t ppu_mirror_palette(uint16_t addr) {
    uint8_t idx = (uint8_t)(addr & 0x1F);
    if (idx == 0x10 || idx == 0x14 || idx == 0x18 || idx == 0x1C) {
        idx &= 0x0F;
    }
    return idx;
}

static uint8_t ppu_vram_read(NES *nes, uint16_t addr) {
    addr &= 0x3FFF;
    if (addr < 0x2000) {
        return mapper_chr_read(nes, addr);
    } else if (addr < 0x3F00) {
        return nes->ppu.vram[ppu_mirror_nametable(nes->cart.mirroring, addr)];
    } else {
        return nes->ppu.palette_ram[ppu_mirror_palette(addr)];
    }
}

static void ppu_vram_write(NES *nes, uint16_t addr, uint8_t data) {
    addr &= 0x3FFF;
    if (addr < 0x2000) {
        mapper_chr_write(nes, addr, data);
    } else if (addr < 0x3F00) {
        nes->ppu.vram[ppu_mirror_nametable(nes->cart.mirroring, addr)] = data;
    } else {
        nes->ppu.palette_ram[ppu_mirror_palette(addr)] = data & 0x3F;
    }
}

static uint8_t ppu_reg_read(NES *nes, uint16_t reg) {
    PPU *p = &nes->ppu;
    switch (reg) {
        case 0x2002: { // PPUSTATUS
            uint8_t val = p->status;
            p->status &= ~0x80; // Limpiar VBlank al leer
            p->write_latch = false;
            return val;
        }
        case 0x2004: // OAMDATA
            return p->oam[p->oam_addr];
        case 0x2007: { // PPUDATA
            uint8_t data = p->data_buffer;
            p->data_buffer = ppu_vram_read(nes, p->vram_addr);
            if ((p->vram_addr & 0x3FFF) >= 0x3F00) {
                data = p->data_buffer;
            }
            p->vram_addr = (uint16_t)(p->vram_addr + ((p->ctrl & 0x04) ? 32 : 1));
            return data;
        }
        default:
            return 0x00;
    }
}

static void ppu_reg_write(NES *nes, uint16_t reg, uint8_t data) {
    PPU *p = &nes->ppu;
    switch (reg) {
        case 0x2000: p->ctrl = data; break;
        case 0x2001: p->mask = data; break;
        case 0x2003: p->oam_addr = data; break;
        case 0x2004: p->oam[p->oam_addr++] = data; break;
        case 0x2005: // PPUSCROLL
            if (!p->write_latch) {
                p->scroll_x = data;
            } else {
                p->scroll_y = data;
            }
            p->write_latch = !p->write_latch;
            break;
		case 0x2006: // PPUADDR
            if (!p->write_latch) {
                p->vram_addr = (uint16_t)((p->vram_addr & 0x00FF) | ((uint16_t)(data & 0x3F) << 8));
                // En la NES real, el primer byte de $2006 tambien actualiza la Nametable activa
                p->ctrl = (uint8_t)((p->ctrl & ~0x03) | ((data >> 2) & 0x03));
            } else {
                p->vram_addr = (uint16_t)((p->vram_addr & 0xFF00) | data);
            }
            p->write_latch = !p->write_latch;
            break;
        case 0x2007: // PPUDATA
            ppu_vram_write(nes, p->vram_addr, data);
            p->vram_addr = (uint16_t)(p->vram_addr + ((p->ctrl & 0x04) ? 32 : 1));
            break;
    }
}

static void ppu_render_scanline(NES *nes, int y) {
    PPU *p = &nes->ppu;
    uint32_t bg_color = g_nes_palette[p->palette_ram[0] & 0x3F];
    uint8_t bg_opaque[NES_WIDTH];
    memset(bg_opaque, 0, sizeof(bg_opaque));

    // 1. Rellenar la linea con el color de fondo universal
    for (int x = 0; x < NES_WIDTH; x++) {
        g_framebuffer[y * NES_WIDTH + x] = bg_color;
    }

    // 2. Renderizar Fondo (Background) si esta habilitado en PPUMASK bit 3
    if (p->mask & 0x08) {
        uint16_t base_nt_x = (p->ctrl & 0x01) ? 256 : 0;
        uint16_t base_nt_y = (p->ctrl & 0x02) ? 240 : 0;
        uint16_t bg_pattern = (p->ctrl & 0x10) ? 0x1000 : 0x0000;

        int world_y = (y + p->scroll_y + base_nt_y) % 480;
        int nt_y    = (world_y >= 240) ? 1 : 0;
        int local_y = world_y % 240;
        int tile_y  = local_y >> 3;
        int fine_y  = local_y & 7;

        for (int x = 0; x < NES_WIDTH; x++) {
            int world_x = (x + p->scroll_x + base_nt_x) % 512;
            int nt_x    = (world_x >= 256) ? 1 : 0;
            int local_x = world_x & 255;
            int tile_x  = local_x >> 3;
            int fine_x  = local_x & 7;

            uint16_t nt_base   = (uint16_t)(0x2000 + (nt_y * 2 + nt_x) * 0x0400);
            uint8_t  tile_id   = ppu_vram_read(nes, (uint16_t)(nt_base + tile_y * 32 + tile_x));
            uint16_t attr_addr = (uint16_t)(nt_base + 0x03C0 + (tile_y >> 2) * 8 + (tile_x >> 2));
            uint8_t  attr_byte = ppu_vram_read(nes, attr_addr);

            int shift = ((tile_y & 2) ? 4 : 0) + ((tile_x & 2) ? 2 : 0);
            uint8_t pal_hi = (uint8_t)((attr_byte >> shift) & 0x03);

            uint16_t tile_addr = (uint16_t)(bg_pattern + tile_id * 16 + fine_y);
            uint8_t plane0 = ppu_vram_read(nes, tile_addr);
            uint8_t plane1 = ppu_vram_read(nes, (uint16_t)(tile_addr + 8));

            int bit = 7 - fine_x;
            uint8_t pix = (uint8_t)(((plane0 >> bit) & 1) | (((plane1 >> bit) & 1) << 1));

            if (pix != 0) {
                bg_opaque[x] = 1;
                uint8_t color_idx = p->palette_ram[(pal_hi << 2) | pix] & 0x3F;
                g_framebuffer[y * NES_WIDTH + x] = g_nes_palette[color_idx];
            }
        }
    }

    // 3. Renderizar Sprites si estan habilitados en PPUMASK bit 4
    if (p->mask & 0x10) {
        int sprite_h = (p->ctrl & 0x20) ? 16 : 8;
        uint16_t spr_pattern = (p->ctrl & 0x08) ? 0x1000 : 0x0000;

        // Recorrer de atras hacia adelante (63 -> 0) para respetar prioridad de sprites
        for (int i = 63; i >= 0; i--) {
            int sy = p->oam[i * 4 + 0] + 1;
            if (y < sy || y >= sy + sprite_h) continue;

            uint8_t tile_id = p->oam[i * 4 + 1];
            uint8_t attr    = p->oam[i * 4 + 2];
            int     sx      = p->oam[i * 4 + 3];

            bool flip_h = (attr & 0x40) != 0;
            bool flip_v = (attr & 0x80) != 0;
            bool behind = (attr & 0x20) != 0;
            uint8_t pal = (attr & 0x03) + 4; // Paletas 4..7 son de sprites

            int row = y - sy;
            if (flip_v) row = (sprite_h - 1) - row;

            uint16_t tile_addr;
            if (sprite_h == 8) {
                tile_addr = (uint16_t)(spr_pattern + tile_id * 16 + row);
            } else {
                uint16_t bank = (tile_id & 1) ? 0x1000 : 0x0000;
                uint8_t  idx  = (uint8_t)((tile_id & 0xFE) + (row >= 8 ? 1 : 0));
                tile_addr = (uint16_t)(bank + idx * 16 + (row & 7));
            }

            uint8_t plane0 = ppu_vram_read(nes, tile_addr);
            uint8_t plane1 = ppu_vram_read(nes, (uint16_t)(tile_addr + 8));

            for (int col = 0; col < 8; col++) {
                int px = sx + col;
                if (px < 0 || px >= NES_WIDTH) continue;

                int bit = flip_h ? col : (7 - col);
                uint8_t pix = (uint8_t)(((plane0 >> bit) & 1) | (((plane1 >> bit) & 1) << 1));
                if (pix == 0) continue; // Transparente

                // Sprite 0 Hit
                if (i == 0 && bg_opaque[px] && (p->mask & 0x08) && px < 255) {
                    p->status |= 0x40;
                }

                if (!behind || !bg_opaque[px]) {
                    uint8_t color_idx = p->palette_ram[(pal << 2) | pix] & 0x3F;
                    g_framebuffer[y * NES_WIDTH + px] = g_nes_palette[color_idx];
                }
            }
        }
    }
}


// ==========================================
// 2.8. APU (AUDIO PROCESSING UNIT + WAVEOUT)
// ==========================================

static HWAVEOUT g_waveout = NULL;
static WAVEHDR  g_wave_hdrs[AUDIO_NUM_BUFFERS];
static int16_t  g_audio_bufs[AUDIO_NUM_BUFFERS][AUDIO_BUF_SAMPLES];
static int      g_audio_buf_idx = 0;
static int      g_audio_sample_pos = 0;

static const uint8_t g_apu_length_table[32] = {
    10, 254, 20,  2, 40,  4, 80,  6, 160,  8, 60, 10, 14, 12, 26, 14,
    12,  16, 24, 18, 48, 20, 96, 22, 192, 24, 72, 26, 16, 28, 32, 30
};

static const uint8_t g_apu_duty_table[4][8] = {
    {0, 1, 0, 0, 0, 0, 0, 0}, // 12.5%
    {0, 1, 1, 0, 0, 0, 0, 0}, // 25%
    {0, 1, 1, 1, 1, 0, 0, 0}, // 50%
    {1, 0, 0, 1, 1, 1, 1, 1}  // 75%
};

static const uint8_t g_apu_tri_table[32] = {
    15, 14, 13, 12, 11, 10,  9,  8,  7,  6,  5,  4,  3,  2,  1,  0,
     0,  1,  2,  3,  4,  5,  6,  7,  8,  9, 10, 11, 12, 13, 14, 15
};

static const uint16_t g_apu_noise_periods[16] = {
    4, 8, 16, 32, 64, 96, 128, 160, 202, 254, 380, 508, 762, 1016, 2034, 4068
};

static void audio_init(void) {
    WAVEFORMATEX wfx = {0};
    wfx.wFormatTag      = WAVE_FORMAT_PCM;
    wfx.nChannels       = 1;
    wfx.nSamplesPerSec  = AUDIO_SAMPLE_RATE;
    wfx.wBitsPerSample  = 16;
    wfx.nBlockAlign     = (WORD)(wfx.nChannels * (wfx.wBitsPerSample / 8));
    wfx.nAvgBytesPerSec = wfx.nSamplesPerSec * wfx.nBlockAlign;

    if (waveOutOpen(&g_waveout, WAVE_MAPPER, &wfx, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) {
        fprintf(stderr, "Aviso: No se pudo inicializar el dispositivo de audio.\n");
        g_waveout = NULL;
        return;
    }

    for (int i = 0; i < AUDIO_NUM_BUFFERS; i++) {
        memset(&g_wave_hdrs[i], 0, sizeof(WAVEHDR));
        memset(g_audio_bufs[i], 0, sizeof(g_audio_bufs[i]));
        g_wave_hdrs[i].lpData         = (LPSTR)g_audio_bufs[i];
        g_wave_hdrs[i].dwBufferLength = AUDIO_BUF_SAMPLES * sizeof(int16_t);
        waveOutPrepareHeader(g_waveout, &g_wave_hdrs[i], sizeof(WAVEHDR));
    }
    g_audio_buf_idx = 0;
    g_audio_sample_pos = 0;
}

static void audio_shutdown(void) {
    if (!g_waveout) return;
    waveOutReset(g_waveout);
    for (int i = 0; i < AUDIO_NUM_BUFFERS; i++) {
        waveOutUnprepareHeader(g_waveout, &g_wave_hdrs[i], sizeof(WAVEHDR));
    }
    waveOutClose(g_waveout);
    g_waveout = NULL;
}

static void audio_push_sample(int16_t sample) {
    if (!g_waveout) return;
    g_audio_bufs[g_audio_buf_idx][g_audio_sample_pos++] = sample;

    if (g_audio_sample_pos >= AUDIO_BUF_SAMPLES) {
        WAVEHDR *hdr = &g_wave_hdrs[g_audio_buf_idx];
        if (!(hdr->dwFlags & WHDR_INQUEUE)) {
            waveOutWrite(g_waveout, hdr, sizeof(WAVEHDR));
        }
        g_audio_buf_idx = (g_audio_buf_idx + 1) % AUDIO_NUM_BUFFERS;
        g_audio_sample_pos = 0;
    }
}

static void apu_reset(APU *a) {
    memset(a, 0, sizeof(APU));
    a->noise.lfsr = 1;
}

static uint16_t pulse_sweep_target(const APUPulse *p, bool is_pulse1) {
    uint16_t delta = (uint16_t)(p->timer_period >> p->sweep_shift);
    if (p->sweep_negate) {
        uint16_t sub = (uint16_t)(delta + (is_pulse1 ? 1 : 0));
        return (p->timer_period > sub) ? (uint16_t)(p->timer_period - sub) : 0;
    }
    return (uint16_t)(p->timer_period + delta);
}

static void pulse_clock_env(APUPulse *p) {
    if (p->env_start) {
        p->env_start   = false;
        p->env_decay   = 15;
        p->env_divider = p->vol_period;
    } else if (p->env_divider > 0) {
        p->env_divider--;
    } else {
        p->env_divider = p->vol_period;
        if (p->env_decay > 0) p->env_decay--;
        else if (p->halt_loop) p->env_decay = 15;
    }
}

static void pulse_clock_length_sweep(APUPulse *p, bool is_pulse1) {
    if (!p->halt_loop && p->length_counter > 0) {
        p->length_counter--;
    }

    uint16_t target = pulse_sweep_target(p, is_pulse1);
    bool muted = (p->timer_period < 8) || (target > 0x7FF);

    if (p->sweep_divider == 0 && p->sweep_enabled && p->sweep_shift > 0 && !muted) {
        p->timer_period = target;
    }
    if (p->sweep_divider == 0 || p->sweep_reload) {
        p->sweep_divider = p->sweep_period;
        p->sweep_reload  = false;
    } else {
        p->sweep_divider--;
    }
}

static void apu_clock_quarter_frame(APU *a) {
    pulse_clock_env(&a->pulse1);
    pulse_clock_env(&a->pulse2);

    // Noise envelope
    APUNoise *n = &a->noise;
    if (n->env_start) {
        n->env_start   = false;
        n->env_decay   = 15;
        n->env_divider = n->vol_period;
    } else if (n->env_divider > 0) {
        n->env_divider--;
    } else {
        n->env_divider = n->vol_period;
        if (n->env_decay > 0) n->env_decay--;
        else if (n->halt_loop) n->env_decay = 15;
    }

    // Triangle linear counter
    APUTriangle *t = &a->triangle;
    if (t->linear_reload) {
        t->linear_counter = t->linear_reload_val;
    } else if (t->linear_counter > 0) {
        t->linear_counter--;
    }
    if (!t->ctrl_flag) {
        t->linear_reload = false;
    }
}

static void apu_clock_half_frame(APU *a) {
    pulse_clock_length_sweep(&a->pulse1, true);
    pulse_clock_length_sweep(&a->pulse2, false);

    if (!a->triangle.ctrl_flag && a->triangle.length_counter > 0) {
        a->triangle.length_counter--;
    }
    if (!a->noise.halt_loop && a->noise.length_counter > 0) {
        a->noise.length_counter--;
    }
}

static void apu_reg_write(NES *nes, uint16_t addr, uint8_t data) {
    APU *a = &nes->apu;
    switch (addr) {
        // --- Pulse 1 ($4000 - $4003) ---
        case 0x4000:
            a->pulse1.duty       = (uint8_t)((data >> 6) & 0x03);
            a->pulse1.halt_loop  = (data & 0x20) != 0;
            a->pulse1.const_vol  = (data & 0x10) != 0;
            a->pulse1.vol_period = (uint8_t)(data & 0x0F);
            break;
        case 0x4001:
            a->pulse1.sweep_enabled = (data & 0x80) != 0;
            a->pulse1.sweep_period  = (uint8_t)((data >> 4) & 0x07);
            a->pulse1.sweep_negate  = (data & 0x08) != 0;
            a->pulse1.sweep_shift   = (uint8_t)(data & 0x07);
            a->pulse1.sweep_reload  = true;
            break;
        case 0x4002:
            a->pulse1.timer_period = (uint16_t)((a->pulse1.timer_period & 0x0700) | data);
            break;
        case 0x4003:
            a->pulse1.timer_period = (uint16_t)((a->pulse1.timer_period & 0x00FF) | ((uint16_t)(data & 0x07) << 8));
            if (a->pulse1.enabled) a->pulse1.length_counter = g_apu_length_table[data >> 3];
            a->pulse1.duty_pos  = 0;
            a->pulse1.env_start = true;
            break;

        // --- Pulse 2 ($4004 - $4007) ---
        case 0x4004:
            a->pulse2.duty       = (uint8_t)((data >> 6) & 0x03);
            a->pulse2.halt_loop  = (data & 0x20) != 0;
            a->pulse2.const_vol  = (data & 0x10) != 0;
            a->pulse2.vol_period = (uint8_t)(data & 0x0F);
            break;
        case 0x4005:
            a->pulse2.sweep_enabled = (data & 0x80) != 0;
            a->pulse2.sweep_period  = (uint8_t)((data >> 4) & 0x07);
            a->pulse2.sweep_negate  = (data & 0x08) != 0;
            a->pulse2.sweep_shift   = (uint8_t)(data & 0x07);
            a->pulse2.sweep_reload  = true;
            break;
        case 0x4006:
            a->pulse2.timer_period = (uint16_t)((a->pulse2.timer_period & 0x0700) | data);
            break;
        case 0x4007:
            a->pulse2.timer_period = (uint16_t)((a->pulse2.timer_period & 0x00FF) | ((uint16_t)(data & 0x07) << 8));
            if (a->pulse2.enabled) a->pulse2.length_counter = g_apu_length_table[data >> 3];
            a->pulse2.duty_pos  = 0;
            a->pulse2.env_start = true;
            break;

        // --- Triangle ($4008 - $400B) ---
        case 0x4008:
            a->triangle.ctrl_flag         = (data & 0x80) != 0;
            a->triangle.linear_reload_val = (uint8_t)(data & 0x7F);
            break;
        case 0x400A:
            a->triangle.timer_period = (uint16_t)((a->triangle.timer_period & 0x0700) | data);
            break;
        case 0x400B:
            a->triangle.timer_period = (uint16_t)((a->triangle.timer_period & 0x00FF) | ((uint16_t)(data & 0x07) << 8));
            if (a->triangle.enabled) a->triangle.length_counter = g_apu_length_table[data >> 3];
            a->triangle.linear_reload = true;
            break;

        // --- Noise ($400C - $400F) ---
        case 0x400C:
            a->noise.halt_loop  = (data & 0x20) != 0;
            a->noise.const_vol  = (data & 0x10) != 0;
            a->noise.vol_period = (uint8_t)(data & 0x0F);
            break;
        case 0x400E:
            a->noise.mode         = (data & 0x80) != 0;
            a->noise.timer_period = g_apu_noise_periods[data & 0x0F];
            break;
        case 0x400F:
            if (a->noise.enabled) a->noise.length_counter = g_apu_length_table[data >> 3];
            a->noise.env_start = true;
            break;

        // --- Status ($4015) ---
        case 0x4015:
            a->pulse1.enabled   = (data & 0x01) != 0;
            a->pulse2.enabled   = (data & 0x02) != 0;
            a->triangle.enabled = (data & 0x04) != 0;
            a->noise.enabled    = (data & 0x08) != 0;
            if (!a->pulse1.enabled)   a->pulse1.length_counter   = 0;
            if (!a->pulse2.enabled)   a->pulse2.length_counter   = 0;
            if (!a->triangle.enabled) a->triangle.length_counter = 0;
            if (!a->noise.enabled)    a->noise.length_counter    = 0;
            break;

        // --- Frame Counter ($4017) ---
        case 0x4017:
            a->frame_mode  = (uint8_t)((data >> 7) & 1);
            a->frame_cycle = 0;
            a->frame_step  = 0;
            if (a->frame_mode) {
                apu_clock_quarter_frame(a);
                apu_clock_half_frame(a);
            }
            break;
    }
}

static uint8_t apu_reg_read(NES *nes, uint16_t addr) {
    if (addr == 0x4015) {
        APU *a = &nes->apu;
        uint8_t st = 0;
        if (a->pulse1.length_counter   > 0) st |= 0x01;
        if (a->pulse2.length_counter   > 0) st |= 0x02;
        if (a->triangle.length_counter > 0) st |= 0x04;
        if (a->noise.length_counter    > 0) st |= 0x08;
        return st;
    }
    return 0x00;
}

static uint8_t pulse_output(const APUPulse *p, bool is_pulse1) {
    if (!p->enabled || p->length_counter == 0) return 0;
    if (p->timer_period < 8 || pulse_sweep_target(p, is_pulse1) > 0x7FF) return 0;
    if (g_apu_duty_table[p->duty][p->duty_pos] == 0) return 0;
    return p->const_vol ? p->vol_period : p->env_decay;
}

static void apu_step(NES *nes, int cpu_cycles) {
    APU *a = &nes->apu;
    const double cycles_per_sample = 1789773.0 / (double)AUDIO_SAMPLE_RATE;

    for (int i = 0; i < cpu_cycles; i++) {
        // Triangle se actualiza a reloj de CPU
        if (a->triangle.timer_val == 0) {
            a->triangle.timer_val = a->triangle.timer_period;
            if (a->triangle.length_counter > 0 && a->triangle.linear_counter > 0 && a->triangle.timer_period >= 2) {
                a->triangle.seq_pos = (uint8_t)((a->triangle.seq_pos + 1) & 31);
            }
        } else {
            a->triangle.timer_val--;
        }

        // Noise (tabla ya en ciclos de CPU)
        if (a->noise.timer_val == 0) {
            a->noise.timer_val = a->noise.timer_period;
            uint16_t fb = (uint16_t)((a->noise.lfsr & 1) ^ ((a->noise.lfsr >> (a->noise.mode ? 6 : 1)) & 1));
            a->noise.lfsr = (uint16_t)((a->noise.lfsr >> 1) | (fb << 14));
        } else {
            a->noise.timer_val--;
        }

        // Pulse 1 y 2 se actualizan cada 2 ciclos de CPU
        a->even_cycle = !a->even_cycle;
        if (a->even_cycle) {
            if (a->pulse1.timer_val == 0) {
                a->pulse1.timer_val = a->pulse1.timer_period;
                a->pulse1.duty_pos  = (uint8_t)((a->pulse1.duty_pos + 1) & 7);
            } else {
                a->pulse1.timer_val--;
            }

            if (a->pulse2.timer_val == 0) {
                a->pulse2.timer_val = a->pulse2.timer_period;
                a->pulse2.duty_pos  = (uint8_t)((a->pulse2.duty_pos + 1) & 7);
            } else {
                a->pulse2.timer_val--;
            }
        }

        // Secuenciador de Frame (~240 Hz)
        a->frame_cycle++;
        if (a->frame_cycle >= 7457) {
            a->frame_cycle = 0;
            a->frame_step++;
            if (a->frame_mode == 0) {
                apu_clock_quarter_frame(a);
                if (a->frame_step == 2 || a->frame_step == 4) {
                    apu_clock_half_frame(a);
                }
                if (a->frame_step >= 4) a->frame_step = 0;
            } else {
                if (a->frame_step != 4) {
                    apu_clock_quarter_frame(a);
                }
                if (a->frame_step == 2 || a->frame_step == 5) {
                    apu_clock_half_frame(a);
                }
                if (a->frame_step >= 5) a->frame_step = 0;
            }
        }

        // Muestreo a 44100 Hz con mezclador no lineal NES + filtro pasa-altos
        a->sample_accum += 1.0;
        if (a->sample_accum >= cycles_per_sample) {
            a->sample_accum -= cycles_per_sample;

            uint8_t p1 = pulse_output(&a->pulse1, true);
            uint8_t p2 = pulse_output(&a->pulse2, false);
            uint8_t tr = (a->triangle.enabled && a->triangle.timer_period >= 2)
                         ? g_apu_tri_table[a->triangle.seq_pos] : 0;
            uint8_t ns = (a->noise.enabled && a->noise.length_counter > 0 && (a->noise.lfsr & 1) == 0)
                         ? (a->noise.const_vol ? a->noise.vol_period : a->noise.env_decay) : 0;

            double pulse_out = (p1 + p2 > 0)
                               ? (95.88 / ((8128.0 / (double)(p1 + p2)) + 100.0)) : 0.0;
            double tnd_sum   = (double)tr / 8227.0 + (double)ns / 12241.0;
            double tnd_out   = (tnd_sum > 0.0)
                               ? (159.79 / ((1.0 / tnd_sum) + 100.0)) : 0.0;

            double mix = pulse_out + tnd_out;
            double filtered = mix - a->hp_prev_in + 0.996 * a->hp_prev_out;
            a->hp_prev_in  = mix;
            a->hp_prev_out = filtered;

            int32_t s = (int32_t)(filtered * 26000.0);
            if (s >  32767) s =  32767;
            if (s < -32768) s = -32768;
            audio_push_sample((int16_t)s);
        }
    }
}



// ==========================================
// 3. BUS DE MEMORIA DE LA NES
// ==========================================

static uint8_t bus_read(NES *nes, uint16_t addr) {
	if (addr < 0x2000) {
        // 2 KB RAM interna espejada cada 0x0800
        return nes->ram[addr & 0x07FF];
    } else if (addr < 0x4000) {
        return ppu_reg_read(nes, (uint16_t)(0x2000 + (addr & 0x0007)));
    } else if (addr == 0x4016) {
        if (nes->joy_strobe) {
            nes->joy1_shift = nes->joy1_state;
        }
        uint8_t bit = nes->joy1_shift & 0x01;
        if (!nes->joy_strobe) {
            // Desplazar y rellenar con 1s (comportamiento estandar de control NES)
            nes->joy1_shift = (uint8_t)((nes->joy1_shift >> 1) | 0x80);
        }
        return (uint8_t)(bit | 0x40);
	} else if (addr == 0x4015) {
        return apu_reg_read(nes, addr);
    } else if (addr < 0x4018) {
        return 0x00;
} else if (addr >= 0x6000 && addr < 0x8000) {
        return nes->prg_ram[addr - 0x6000];
    } else if (addr >= 0x8000) {
        return mapper_prg_read(nes, addr);
    }
    return 0x00;
}

static void bus_write(NES *nes, uint16_t addr, uint8_t data) {
    if (addr < 0x2000) {
        nes->ram[addr & 0x07FF] = data;
	} else if (addr < 0x4000) {
        ppu_reg_write(nes, (uint16_t)(0x2000 + (addr & 0x0007)), data);
    } else if (addr == 0x4014) {
        // OAM DMA: copia 256 bytes desde pagina (data * 0x100) a la memoria de sprites
        uint16_t base = (uint16_t)data << 8;
        for (int i = 0; i < 256; i++) {
            nes->ppu.oam[(uint8_t)(nes->ppu.oam_addr + i)] = bus_read(nes, (uint16_t)(base + i));
        }
        nes->cpu.total_cycles += 513;
        nes->dma_cycles += 513;
	} else if (addr == 0x4016) {
        nes->joy_strobe = data & 0x01;
        if (nes->joy_strobe) {
            nes->joy1_shift = nes->joy1_state;
        }
	} else if (addr < 0x4018) {
        apu_reg_write(nes, addr, data);
    } else if (addr >= 0x6000 && addr < 0x8000) {
        nes->prg_ram[addr - 0x6000] = data;
    } else if (addr >= 0x8000) {
        mapper_prg_write(nes, addr, data);
    }
}

static uint16_t bus_read16(NES *nes, uint16_t addr) {
    uint16_t lo = bus_read(nes, addr);
    uint16_t hi = bus_read(nes, (uint16_t)(addr + 1));
    return (uint16_t)(lo | (hi << 8));
}

// ==========================================
// 4. CPU 6502 (RICOH 2A03)
// ==========================================

static inline bool cpu_get_flag(const CPU6502 *cpu, uint8_t flag) {
    return (cpu->p & flag) != 0;
}

static inline void cpu_set_flag(CPU6502 *cpu, uint8_t flag, bool cond) {
    if (cond) cpu->p |= flag;
    else      cpu->p &= (uint8_t)(~flag);
}

static inline void cpu_update_zn(CPU6502 *cpu, uint8_t val) {
    cpu_set_flag(cpu, FLAG_Z, val == 0);
    cpu_set_flag(cpu, FLAG_N, (val & 0x80) != 0);
}

static inline void cpu_push(NES *nes, uint8_t val) {
    bus_write(nes, (uint16_t)(0x0100 + nes->cpu.sp), val);
    nes->cpu.sp--;
}

static inline uint8_t cpu_pop(NES *nes) {
    nes->cpu.sp++;
    return bus_read(nes, (uint16_t)(0x0100 + nes->cpu.sp));
}

static inline void cpu_push16(NES *nes, uint16_t val) {
    cpu_push(nes, (uint8_t)(val >> 8));
    cpu_push(nes, (uint8_t)(val & 0xFF));
}

static inline uint16_t cpu_pop16(NES *nes) {
    uint16_t lo = cpu_pop(nes);
    uint16_t hi = cpu_pop(nes);
    return (uint16_t)(lo | (hi << 8));
}

static void nes_reset(NES *nes) {
    memset(nes->ram, 0, sizeof(nes->ram));
	memset(&nes->ppu, 0, sizeof(PPU));
	apu_reset(&nes->apu);
	memset(nes->prg_ram, 0, sizeof(nes->prg_ram));
    mapper_reset(nes);
	nes->dma_cycles = 0;
    nes->joy1_state = 0;
    nes->joy1_shift = 0;
    nes->joy_strobe = 0;

    CPU6502 *c = &nes->cpu;
    c->a  = 0;
    c->x  = 0;
    c->y  = 0;
    c->sp = 0xFD;
    c->p  = FLAG_I | FLAG_U;
    c->pc = bus_read16(nes, 0xFFFC);
    c->total_cycles = 7;
    c->total_instructions = 0;

    osd_log("RESET -> PC:$%04X (Mapper %u)", c->pc, nes->cart.mapper_id);
}

static void cpu_nmi(NES *nes) {
    CPU6502 *c = &nes->cpu;
    cpu_push16(nes, c->pc);
    cpu_push(nes, (uint8_t)((c->p & ~FLAG_B) | FLAG_U));
    cpu_set_flag(c, FLAG_I, true);
    c->pc = bus_read16(nes, 0xFFFA);
    c->total_cycles += 7;
}

static void cpu_irq(NES *nes) {
    CPU6502 *c = &nes->cpu;
    if (cpu_get_flag(c, FLAG_I)) return;
    cpu_push16(nes, c->pc);
    cpu_push(nes, (uint8_t)((c->p & ~FLAG_B) | FLAG_U));
    cpu_set_flag(c, FLAG_I, true);
    c->pc = bus_read16(nes, 0xFFFE);
    c->total_cycles += 7;
}

// Helpers de direccionamiento
static uint16_t addr_imm(NES *nes) { return nes->cpu.pc++; }
static uint16_t addr_zp0(NES *nes) { return bus_read(nes, nes->cpu.pc++); }
static uint16_t addr_zpx(NES *nes) { return (uint8_t)(bus_read(nes, nes->cpu.pc++) + nes->cpu.x); }
static uint16_t addr_zpy(NES *nes) { return (uint8_t)(bus_read(nes, nes->cpu.pc++) + nes->cpu.y); }
static uint16_t addr_abs(NES *nes) {
    uint16_t a = bus_read16(nes, nes->cpu.pc);
    nes->cpu.pc += 2;
    return a;
}
static uint16_t addr_abx(NES *nes, bool *page_cross) {
    uint16_t base = addr_abs(nes);
    uint16_t eff  = (uint16_t)(base + nes->cpu.x);
    if (page_cross) *page_cross = ((base & 0xFF00) != (eff & 0xFF00));
    return eff;
}
static uint16_t addr_aby(NES *nes, bool *page_cross) {
    uint16_t base = addr_abs(nes);
    uint16_t eff  = (uint16_t)(base + nes->cpu.y);
    if (page_cross) *page_cross = ((base & 0xFF00) != (eff & 0xFF00));
    return eff;
}
static uint16_t addr_izx(NES *nes) {
    uint8_t ptr = (uint8_t)(bus_read(nes, nes->cpu.pc++) + nes->cpu.x);
    uint16_t lo = bus_read(nes, ptr);
    uint16_t hi = bus_read(nes, (uint8_t)(ptr + 1));
    return (uint16_t)(lo | (hi << 8));
}
static uint16_t addr_izy(NES *nes, bool *page_cross) {
    uint8_t ptr = bus_read(nes, nes->cpu.pc++);
    uint16_t lo = bus_read(nes, ptr);
    uint16_t hi = bus_read(nes, (uint8_t)(ptr + 1));
    uint16_t base = (uint16_t)(lo | (hi << 8));
    uint16_t eff  = (uint16_t)(base + nes->cpu.y);
    if (page_cross) *page_cross = ((base & 0xFF00) != (eff & 0xFF00));
    return eff;
}

// Helpers de operaciones ALU
static void op_adc(CPU6502 *c, uint8_t val) {
    uint16_t sum = (uint16_t)c->a + val + (cpu_get_flag(c, FLAG_C) ? 1 : 0);
    cpu_set_flag(c, FLAG_C, sum > 0xFF);
    cpu_set_flag(c, FLAG_V, (~(c->a ^ val) & (c->a ^ sum) & 0x80) != 0);
    c->a = (uint8_t)(sum & 0xFF);
    cpu_update_zn(c, c->a);
}

static void op_sbc(CPU6502 *c, uint8_t val) {
    op_adc(c, (uint8_t)(val ^ 0xFF));
}

static void op_cmp(CPU6502 *c, uint8_t reg, uint8_t val) {
    uint8_t res = (uint8_t)(reg - val);
    cpu_set_flag(c, FLAG_C, reg >= val);
    cpu_update_zn(c, res);
}

static int op_branch(NES *nes, bool cond) {
    int8_t rel = (int8_t)bus_read(nes, nes->cpu.pc++);
    if (!cond) return 2;
    uint16_t old_pc = nes->cpu.pc;
    nes->cpu.pc = (uint16_t)(nes->cpu.pc + rel);
    return ((old_pc & 0xFF00) != (nes->cpu.pc & 0xFF00)) ? 4 : 3;
}

// Ejecuta 1 instruccion 6502 y retorna los ciclos consumidos
static int cpu_step(NES *nes, bool trace) {
    CPU6502 *c = &nes->cpu;
    uint16_t start_pc = c->pc;
    uint8_t opcode = bus_read(nes, c->pc++);

    if (trace) {
        printf("PC:$%04X OP:$%02X | A:$%02X X:$%02X Y:$%02X SP:$%02X P:$%02X | Cyc:%llu\n",
               start_pc, opcode, c->a, c->x, c->y, c->sp, c->p,
               (unsigned long long)c->total_cycles);
    }

    int cycles = 2;
    bool cross = false;
    uint16_t addr = 0;
    uint8_t val = 0;

    switch (opcode) {
        // --- LDA ---
        case 0xA9: c->a = bus_read(nes, addr_imm(nes)); cpu_update_zn(c, c->a); cycles = 2; break;
        case 0xA5: c->a = bus_read(nes, addr_zp0(nes)); cpu_update_zn(c, c->a); cycles = 3; break;
        case 0xB5: c->a = bus_read(nes, addr_zpx(nes)); cpu_update_zn(c, c->a); cycles = 4; break;
        case 0xAD: c->a = bus_read(nes, addr_abs(nes)); cpu_update_zn(c, c->a); cycles = 4; break;
        case 0xBD: c->a = bus_read(nes, addr_abx(nes, &cross)); cpu_update_zn(c, c->a); cycles = 4 + cross; break;
        case 0xB9: c->a = bus_read(nes, addr_aby(nes, &cross)); cpu_update_zn(c, c->a); cycles = 4 + cross; break;
        case 0xA1: c->a = bus_read(nes, addr_izx(nes)); cpu_update_zn(c, c->a); cycles = 6; break;
        case 0xB1: c->a = bus_read(nes, addr_izy(nes, &cross)); cpu_update_zn(c, c->a); cycles = 5 + cross; break;

        // --- LDX ---
        case 0xA2: c->x = bus_read(nes, addr_imm(nes)); cpu_update_zn(c, c->x); cycles = 2; break;
        case 0xA6: c->x = bus_read(nes, addr_zp0(nes)); cpu_update_zn(c, c->x); cycles = 3; break;
        case 0xB6: c->x = bus_read(nes, addr_zpy(nes)); cpu_update_zn(c, c->x); cycles = 4; break;
        case 0xAE: c->x = bus_read(nes, addr_abs(nes)); cpu_update_zn(c, c->x); cycles = 4; break;
        case 0xBE: c->x = bus_read(nes, addr_aby(nes, &cross)); cpu_update_zn(c, c->x); cycles = 4 + cross; break;

        // --- LDY ---
        case 0xA0: c->y = bus_read(nes, addr_imm(nes)); cpu_update_zn(c, c->y); cycles = 2; break;
        case 0xA4: c->y = bus_read(nes, addr_zp0(nes)); cpu_update_zn(c, c->y); cycles = 3; break;
        case 0xB4: c->y = bus_read(nes, addr_zpx(nes)); cpu_update_zn(c, c->y); cycles = 4; break;
        case 0xAC: c->y = bus_read(nes, addr_abs(nes)); cpu_update_zn(c, c->y); cycles = 4; break;
        case 0xBC: c->y = bus_read(nes, addr_abx(nes, &cross)); cpu_update_zn(c, c->y); cycles = 4 + cross; break;

        // --- STA ---
        case 0x85: bus_write(nes, addr_zp0(nes), c->a); cycles = 3; break;
        case 0x95: bus_write(nes, addr_zpx(nes), c->a); cycles = 4; break;
        case 0x8D: bus_write(nes, addr_abs(nes), c->a); cycles = 4; break;
        case 0x9D: bus_write(nes, addr_abx(nes, NULL), c->a); cycles = 5; break;
        case 0x99: bus_write(nes, addr_aby(nes, NULL), c->a); cycles = 5; break;
        case 0x81: bus_write(nes, addr_izx(nes), c->a); cycles = 6; break;
        case 0x91: bus_write(nes, addr_izy(nes, NULL), c->a); cycles = 6; break;

        // --- STX ---
        case 0x86: bus_write(nes, addr_zp0(nes), c->x); cycles = 3; break;
        case 0x96: bus_write(nes, addr_zpy(nes), c->x); cycles = 4; break;
        case 0x8E: bus_write(nes, addr_abs(nes), c->x); cycles = 4; break;

        // --- STY ---
        case 0x84: bus_write(nes, addr_zp0(nes), c->y); cycles = 3; break;
        case 0x94: bus_write(nes, addr_zpx(nes), c->y); cycles = 4; break;
        case 0x8C: bus_write(nes, addr_abs(nes), c->y); cycles = 4; break;

        // --- Transferencias ---
        case 0xAA: c->x = c->a; cpu_update_zn(c, c->x); cycles = 2; break; // TAX
        case 0x8A: c->a = c->x; cpu_update_zn(c, c->a); cycles = 2; break; // TXA
        case 0xA8: c->y = c->a; cpu_update_zn(c, c->y); cycles = 2; break; // TAY
        case 0x98: c->a = c->y; cpu_update_zn(c, c->a); cycles = 2; break; // TYA
        case 0xBA: c->x = c->sp; cpu_update_zn(c, c->x); cycles = 2; break; // TSX
        case 0x9A: c->sp = c->x; cycles = 2; break; // TXS

        // --- Pila (Stack) ---
        case 0x48: cpu_push(nes, c->a); cycles = 3; break; // PHA
        case 0x68: c->a = cpu_pop(nes); cpu_update_zn(c, c->a); cycles = 4; break; // PLA
        case 0x08: cpu_push(nes, (uint8_t)(c->p | FLAG_B | FLAG_U)); cycles = 3; break; // PHP
        case 0x28: c->p = (uint8_t)((cpu_pop(nes) & ~FLAG_B) | FLAG_U); cycles = 4; break; // PLP

        // --- Logicas: AND ---
        case 0x29: c->a &= bus_read(nes, addr_imm(nes)); cpu_update_zn(c, c->a); cycles = 2; break;
        case 0x25: c->a &= bus_read(nes, addr_zp0(nes)); cpu_update_zn(c, c->a); cycles = 3; break;
        case 0x35: c->a &= bus_read(nes, addr_zpx(nes)); cpu_update_zn(c, c->a); cycles = 4; break;
        case 0x2D: c->a &= bus_read(nes, addr_abs(nes)); cpu_update_zn(c, c->a); cycles = 4; break;
        case 0x3D: c->a &= bus_read(nes, addr_abx(nes, &cross)); cpu_update_zn(c, c->a); cycles = 4 + cross; break;
        case 0x39: c->a &= bus_read(nes, addr_aby(nes, &cross)); cpu_update_zn(c, c->a); cycles = 4 + cross; break;
        case 0x21: c->a &= bus_read(nes, addr_izx(nes)); cpu_update_zn(c, c->a); cycles = 6; break;
        case 0x31: c->a &= bus_read(nes, addr_izy(nes, &cross)); cpu_update_zn(c, c->a); cycles = 5 + cross; break;

        // --- Logicas: ORA ---
        case 0x09: c->a |= bus_read(nes, addr_imm(nes)); cpu_update_zn(c, c->a); cycles = 2; break;
        case 0x05: c->a |= bus_read(nes, addr_zp0(nes)); cpu_update_zn(c, c->a); cycles = 3; break;
        case 0x15: c->a |= bus_read(nes, addr_zpx(nes)); cpu_update_zn(c, c->a); cycles = 4; break;
        case 0x0D: c->a |= bus_read(nes, addr_abs(nes)); cpu_update_zn(c, c->a); cycles = 4; break;
        case 0x1D: c->a |= bus_read(nes, addr_abx(nes, &cross)); cpu_update_zn(c, c->a); cycles = 4 + cross; break;
        case 0x19: c->a |= bus_read(nes, addr_aby(nes, &cross)); cpu_update_zn(c, c->a); cycles = 4 + cross; break;
        case 0x01: c->a |= bus_read(nes, addr_izx(nes)); cpu_update_zn(c, c->a); cycles = 6; break;
        case 0x11: c->a |= bus_read(nes, addr_izy(nes, &cross)); cpu_update_zn(c, c->a); cycles = 5 + cross; break;

        // --- Logicas: EOR ---
        case 0x49: c->a ^= bus_read(nes, addr_imm(nes)); cpu_update_zn(c, c->a); cycles = 2; break;
        case 0x45: c->a ^= bus_read(nes, addr_zp0(nes)); cpu_update_zn(c, c->a); cycles = 3; break;
        case 0x55: c->a ^= bus_read(nes, addr_zpx(nes)); cpu_update_zn(c, c->a); cycles = 4; break;
        case 0x4D: c->a ^= bus_read(nes, addr_abs(nes)); cpu_update_zn(c, c->a); cycles = 4; break;
        case 0x5D: c->a ^= bus_read(nes, addr_abx(nes, &cross)); cpu_update_zn(c, c->a); cycles = 4 + cross; break;
        case 0x59: c->a ^= bus_read(nes, addr_aby(nes, &cross)); cpu_update_zn(c, c->a); cycles = 4 + cross; break;
        case 0x41: c->a ^= bus_read(nes, addr_izx(nes)); cpu_update_zn(c, c->a); cycles = 6; break;
        case 0x51: c->a ^= bus_read(nes, addr_izy(nes, &cross)); cpu_update_zn(c, c->a); cycles = 5 + cross; break;

        // --- BIT ---
        case 0x24:
            val = bus_read(nes, addr_zp0(nes));
            cpu_set_flag(c, FLAG_Z, (c->a & val) == 0);
            cpu_set_flag(c, FLAG_V, (val & 0x40) != 0);
            cpu_set_flag(c, FLAG_N, (val & 0x80) != 0);
            cycles = 3; break;
        case 0x2C:
            val = bus_read(nes, addr_abs(nes));
            cpu_set_flag(c, FLAG_Z, (c->a & val) == 0);
            cpu_set_flag(c, FLAG_V, (val & 0x40) != 0);
            cpu_set_flag(c, FLAG_N, (val & 0x80) != 0);
            cycles = 4; break;

        // --- ADC ---
        case 0x69: op_adc(c, bus_read(nes, addr_imm(nes))); cycles = 2; break;
        case 0x65: op_adc(c, bus_read(nes, addr_zp0(nes))); cycles = 3; break;
        case 0x75: op_adc(c, bus_read(nes, addr_zpx(nes))); cycles = 4; break;
        case 0x6D: op_adc(c, bus_read(nes, addr_abs(nes))); cycles = 4; break;
        case 0x7D: op_adc(c, bus_read(nes, addr_abx(nes, &cross))); cycles = 4 + cross; break;
        case 0x79: op_adc(c, bus_read(nes, addr_aby(nes, &cross))); cycles = 4 + cross; break;
        case 0x61: op_adc(c, bus_read(nes, addr_izx(nes))); cycles = 6; break;
        case 0x71: op_adc(c, bus_read(nes, addr_izy(nes, &cross))); cycles = 5 + cross; break;

        // --- SBC ---
        case 0xE9: op_sbc(c, bus_read(nes, addr_imm(nes))); cycles = 2; break;
        case 0xE5: op_sbc(c, bus_read(nes, addr_zp0(nes))); cycles = 3; break;
        case 0xF5: op_sbc(c, bus_read(nes, addr_zpx(nes))); cycles = 4; break;
        case 0xED: op_sbc(c, bus_read(nes, addr_abs(nes))); cycles = 4; break;
        case 0xFD: op_sbc(c, bus_read(nes, addr_abx(nes, &cross))); cycles = 4 + cross; break;
        case 0xF9: op_sbc(c, bus_read(nes, addr_aby(nes, &cross))); cycles = 4 + cross; break;
        case 0xE1: op_sbc(c, bus_read(nes, addr_izx(nes))); cycles = 6; break;
        case 0xF1: op_sbc(c, bus_read(nes, addr_izy(nes, &cross))); cycles = 5 + cross; break;

        // --- CMP / CPX / CPY ---
        case 0xC9: op_cmp(c, c->a, bus_read(nes, addr_imm(nes))); cycles = 2; break;
        case 0xC5: op_cmp(c, c->a, bus_read(nes, addr_zp0(nes))); cycles = 3; break;
        case 0xD5: op_cmp(c, c->a, bus_read(nes, addr_zpx(nes))); cycles = 4; break;
        case 0xCD: op_cmp(c, c->a, bus_read(nes, addr_abs(nes))); cycles = 4; break;
        case 0xDD: op_cmp(c, c->a, bus_read(nes, addr_abx(nes, &cross))); cycles = 4 + cross; break;
        case 0xD9: op_cmp(c, c->a, bus_read(nes, addr_aby(nes, &cross))); cycles = 4 + cross; break;
        case 0xC1: op_cmp(c, c->a, bus_read(nes, addr_izx(nes))); cycles = 6; break;
        case 0xD1: op_cmp(c, c->a, bus_read(nes, addr_izy(nes, &cross))); cycles = 5 + cross; break;

        case 0xE0: op_cmp(c, c->x, bus_read(nes, addr_imm(nes))); cycles = 2; break;
        case 0xE4: op_cmp(c, c->x, bus_read(nes, addr_zp0(nes))); cycles = 3; break;
        case 0xEC: op_cmp(c, c->x, bus_read(nes, addr_abs(nes))); cycles = 4; break;

        case 0xC0: op_cmp(c, c->y, bus_read(nes, addr_imm(nes))); cycles = 2; break;
        case 0xC4: op_cmp(c, c->y, bus_read(nes, addr_zp0(nes))); cycles = 3; break;
        case 0xCC: op_cmp(c, c->y, bus_read(nes, addr_abs(nes))); cycles = 4; break;

        // --- INC / DEC / INX / DEX / INY / DEY ---
        case 0xE6: addr = addr_zp0(nes); val = (uint8_t)(bus_read(nes, addr) + 1); bus_write(nes, addr, val); cpu_update_zn(c, val); cycles = 5; break;
        case 0xF6: addr = addr_zpx(nes); val = (uint8_t)(bus_read(nes, addr) + 1); bus_write(nes, addr, val); cpu_update_zn(c, val); cycles = 6; break;
        case 0xEE: addr = addr_abs(nes); val = (uint8_t)(bus_read(nes, addr) + 1); bus_write(nes, addr, val); cpu_update_zn(c, val); cycles = 6; break;
        case 0xFE: addr = addr_abx(nes, NULL); val = (uint8_t)(bus_read(nes, addr) + 1); bus_write(nes, addr, val); cpu_update_zn(c, val); cycles = 7; break;

        case 0xC6: addr = addr_zp0(nes); val = (uint8_t)(bus_read(nes, addr) - 1); bus_write(nes, addr, val); cpu_update_zn(c, val); cycles = 5; break;
        case 0xD6: addr = addr_zpx(nes); val = (uint8_t)(bus_read(nes, addr) - 1); bus_write(nes, addr, val); cpu_update_zn(c, val); cycles = 6; break;
        case 0xCE: addr = addr_abs(nes); val = (uint8_t)(bus_read(nes, addr) - 1); bus_write(nes, addr, val); cpu_update_zn(c, val); cycles = 6; break;
        case 0xDE: addr = addr_abx(nes, NULL); val = (uint8_t)(bus_read(nes, addr) - 1); bus_write(nes, addr, val); cpu_update_zn(c, val); cycles = 7; break;

        case 0xE8: c->x++; cpu_update_zn(c, c->x); cycles = 2; break; // INX
        case 0xCA: c->x--; cpu_update_zn(c, c->x); cycles = 2; break; // DEX
        case 0xC8: c->y++; cpu_update_zn(c, c->y); cycles = 2; break; // INY
        case 0x88: c->y--; cpu_update_zn(c, c->y); cycles = 2; break; // DEY

        // --- Shifts: ASL ---
        case 0x0A: cpu_set_flag(c, FLAG_C, (c->a & 0x80) != 0); c->a <<= 1; cpu_update_zn(c, c->a); cycles = 2; break;
        case 0x06: addr = addr_zp0(nes); val = bus_read(nes, addr); cpu_set_flag(c, FLAG_C, (val & 0x80) != 0); val <<= 1; bus_write(nes, addr, val); cpu_update_zn(c, val); cycles = 5; break;
        case 0x16: addr = addr_zpx(nes); val = bus_read(nes, addr); cpu_set_flag(c, FLAG_C, (val & 0x80) != 0); val <<= 1; bus_write(nes, addr, val); cpu_update_zn(c, val); cycles = 6; break;
        case 0x0E: addr = addr_abs(nes); val = bus_read(nes, addr); cpu_set_flag(c, FLAG_C, (val & 0x80) != 0); val <<= 1; bus_write(nes, addr, val); cpu_update_zn(c, val); cycles = 6; break;
        case 0x1E: addr = addr_abx(nes, NULL); val = bus_read(nes, addr); cpu_set_flag(c, FLAG_C, (val & 0x80) != 0); val <<= 1; bus_write(nes, addr, val); cpu_update_zn(c, val); cycles = 7; break;

        // --- Shifts: LSR ---
        case 0x4A: cpu_set_flag(c, FLAG_C, (c->a & 0x01) != 0); c->a >>= 1; cpu_update_zn(c, c->a); cycles = 2; break;
        case 0x46: addr = addr_zp0(nes); val = bus_read(nes, addr); cpu_set_flag(c, FLAG_C, (val & 0x01) != 0); val >>= 1; bus_write(nes, addr, val); cpu_update_zn(c, val); cycles = 5; break;
        case 0x56: addr = addr_zpx(nes); val = bus_read(nes, addr); cpu_set_flag(c, FLAG_C, (val & 0x01) != 0); val >>= 1; bus_write(nes, addr, val); cpu_update_zn(c, val); cycles = 6; break;
        case 0x4E: addr = addr_abs(nes); val = bus_read(nes, addr); cpu_set_flag(c, FLAG_C, (val & 0x01) != 0); val >>= 1; bus_write(nes, addr, val); cpu_update_zn(c, val); cycles = 6; break;
        case 0x5E: addr = addr_abx(nes, NULL); val = bus_read(nes, addr); cpu_set_flag(c, FLAG_C, (val & 0x01) != 0); val >>= 1; bus_write(nes, addr, val); cpu_update_zn(c, val); cycles = 7; break;

        // --- Shifts: ROL ---
        case 0x2A: { uint8_t old_c = cpu_get_flag(c, FLAG_C) ? 1 : 0; cpu_set_flag(c, FLAG_C, (c->a & 0x80) != 0); c->a = (uint8_t)((c->a << 1) | old_c); cpu_update_zn(c, c->a); cycles = 2; break; }
        case 0x26: { addr = addr_zp0(nes); val = bus_read(nes, addr); uint8_t oc = cpu_get_flag(c, FLAG_C) ? 1 : 0; cpu_set_flag(c, FLAG_C, (val & 0x80) != 0); val = (uint8_t)((val << 1) | oc); bus_write(nes, addr, val); cpu_update_zn(c, val); cycles = 5; break; }
        case 0x36: { addr = addr_zpx(nes); val = bus_read(nes, addr); uint8_t oc = cpu_get_flag(c, FLAG_C) ? 1 : 0; cpu_set_flag(c, FLAG_C, (val & 0x80) != 0); val = (uint8_t)((val << 1) | oc); bus_write(nes, addr, val); cpu_update_zn(c, val); cycles = 6; break; }
        case 0x2E: { addr = addr_abs(nes); val = bus_read(nes, addr); uint8_t oc = cpu_get_flag(c, FLAG_C) ? 1 : 0; cpu_set_flag(c, FLAG_C, (val & 0x80) != 0); val = (uint8_t)((val << 1) | oc); bus_write(nes, addr, val); cpu_update_zn(c, val); cycles = 6; break; }
        case 0x3E: { addr = addr_abx(nes, NULL); val = bus_read(nes, addr); uint8_t oc = cpu_get_flag(c, FLAG_C) ? 1 : 0; cpu_set_flag(c, FLAG_C, (val & 0x80) != 0); val = (uint8_t)((val << 1) | oc); bus_write(nes, addr, val); cpu_update_zn(c, val); cycles = 7; break; }

        // --- Shifts: ROR ---
        case 0x6A: { uint8_t old_c = cpu_get_flag(c, FLAG_C) ? 0x80 : 0; cpu_set_flag(c, FLAG_C, (c->a & 0x01) != 0); c->a = (uint8_t)((c->a >> 1) | old_c); cpu_update_zn(c, c->a); cycles = 2; break; }
        case 0x66: { addr = addr_zp0(nes); val = bus_read(nes, addr); uint8_t oc = cpu_get_flag(c, FLAG_C) ? 0x80 : 0; cpu_set_flag(c, FLAG_C, (val & 0x01) != 0); val = (uint8_t)((val >> 1) | oc); bus_write(nes, addr, val); cpu_update_zn(c, val); cycles = 5; break; }
        case 0x76: { addr = addr_zpx(nes); val = bus_read(nes, addr); uint8_t oc = cpu_get_flag(c, FLAG_C) ? 0x80 : 0; cpu_set_flag(c, FLAG_C, (val & 0x01) != 0); val = (uint8_t)((val >> 1) | oc); bus_write(nes, addr, val); cpu_update_zn(c, val); cycles = 6; break; }
        case 0x6E: { addr = addr_abs(nes); val = bus_read(nes, addr); uint8_t oc = cpu_get_flag(c, FLAG_C) ? 0x80 : 0; cpu_set_flag(c, FLAG_C, (val & 0x01) != 0); val = (uint8_t)((val >> 1) | oc); bus_write(nes, addr, val); cpu_update_zn(c, val); cycles = 6; break; }
        case 0x7E: { addr = addr_abx(nes, NULL); val = bus_read(nes, addr); uint8_t oc = cpu_get_flag(c, FLAG_C) ? 0x80 : 0; cpu_set_flag(c, FLAG_C, (val & 0x01) != 0); val = (uint8_t)((val >> 1) | oc); bus_write(nes, addr, val); cpu_update_zn(c, val); cycles = 7; break; }

        // --- Saltos y Subrutinas ---
        case 0x4C: c->pc = addr_abs(nes); cycles = 3; break; // JMP ABS
        case 0x6C: { // JMP IND (con bug de limite de pagina del 6502)
            uint16_t ptr = addr_abs(nes);
            uint16_t lo = bus_read(nes, ptr);
            uint16_t hi = bus_read(nes, (uint16_t)((ptr & 0xFF00) | ((ptr + 1) & 0x00FF)));
            c->pc = (uint16_t)(lo | (hi << 8));
            cycles = 5; break;
        }
        case 0x20: addr = addr_abs(nes); cpu_push16(nes, (uint16_t)(c->pc - 1)); c->pc = addr; cycles = 6; break; // JSR
        case 0x60: c->pc = (uint16_t)(cpu_pop16(nes) + 1); cycles = 6; break; // RTS
        case 0x40: c->p = (uint8_t)((cpu_pop(nes) & ~FLAG_B) | FLAG_U); c->pc = cpu_pop16(nes); cycles = 6; break; // RTI

        // --- Branches ---
        case 0x90: cycles = op_branch(nes, !cpu_get_flag(c, FLAG_C)); break; // BCC
        case 0xB0: cycles = op_branch(nes,  cpu_get_flag(c, FLAG_C)); break; // BCS
        case 0xF0: cycles = op_branch(nes,  cpu_get_flag(c, FLAG_Z)); break; // BEQ
        case 0x30: cycles = op_branch(nes,  cpu_get_flag(c, FLAG_N)); break; // BMI
        case 0xD0: cycles = op_branch(nes, !cpu_get_flag(c, FLAG_Z)); break; // BNE
        case 0x10: cycles = op_branch(nes, !cpu_get_flag(c, FLAG_N)); break; // BPL
        case 0x50: cycles = op_branch(nes, !cpu_get_flag(c, FLAG_V)); break; // BVC
        case 0x70: cycles = op_branch(nes,  cpu_get_flag(c, FLAG_V)); break; // BVS

        // --- Flags ---
        case 0x18: cpu_set_flag(c, FLAG_C, false); cycles = 2; break; // CLC
        case 0x38: cpu_set_flag(c, FLAG_C, true);  cycles = 2; break; // SEC
        case 0x58: cpu_set_flag(c, FLAG_I, false); cycles = 2; break; // CLI
        case 0x78: cpu_set_flag(c, FLAG_I, true);  cycles = 2; break; // SEI
        case 0xB8: cpu_set_flag(c, FLAG_V, false); cycles = 2; break; // CLV
        case 0xD8: cpu_set_flag(c, FLAG_D, false); cycles = 2; break; // CLD
        case 0xF8: cpu_set_flag(c, FLAG_D, true);  cycles = 2; break; // SED

		case 0x00: // BRK
            printf("[ALERTA] BRK ejecutado en PC=$%04X (A=$%02X X=$%02X Y=$%02X SP=$%02X)\n",
                   start_pc, c->a, c->x, c->y, c->sp);
            c->pc++;
            cpu_push16(nes, c->pc);
            cpu_push(nes, (uint8_t)(c->p | FLAG_B | FLAG_U));
            cpu_set_flag(c, FLAG_I, true);
            c->pc = bus_read16(nes, 0xFFFE);
            cycles = 7; break;
        case 0xEA: cycles = 2; break; // NOP

        default:
            printf("[ALERTA] Opcode ilegal $%02X en PC=$%04X\n", opcode, start_pc);
            cycles = 2;
            break;
    }

    c->total_cycles += (uint64_t)cycles;
    c->total_instructions++;
    return cycles;
}

static void nes_run_frame(NES *nes) {
for (int scanline = 0; scanline < 262; scanline++) {
        if (scanline < 240) {
            ppu_render_scanline(nes, scanline);
            if (nes->ppu.mask & 0x18) {
                mapper_clock_irq(nes);
            }
        } else if (scanline == 241) {
            nes->ppu.status |= 0x80;
            if (nes->ppu.ctrl & 0x80) {
                cpu_nmi(nes);
            }
        } else if (scanline == 261) {
            nes->ppu.status &= ~(0x80 | 0x40 | 0x20);
        }

        if (nes->mapper.mmc3_irq_pending && !cpu_get_flag(&nes->cpu, FLAG_I)) {
            cpu_irq(nes);
        }

        int cycles_target = (scanline % 3 == 0) ? 113 : 114;
        int cycles_done = 0;

		while (cycles_done < cycles_target) {
            int step_cyc;
            if (nes->dma_cycles > 0) {
                step_cyc = cycles_target - cycles_done;
                if (nes->dma_cycles < step_cyc) step_cyc = nes->dma_cycles;
                nes->dma_cycles -= step_cyc;
            } else {
                step_cyc = cpu_step(nes, false);
            }
            apu_step(nes, step_cyc);
            cycles_done += step_cyc;
        }
    }
}

// ==========================================
// 4.5. SAVESTATES (F5 GUARDAR / F7 CARGAR)
// ==========================================

static bool nes_save_state(const NES *nes) {
    char path[MAX_PATH + 16];
    snprintf(path, sizeof(path), "%s.nst", nes->cart.rom_name);

    FILE *f = fopen(path, "wb");
    if (!f) {
        osd_log("Error: No se pudo crear '%s'", path);
        return false;
    }

    const char magic[8] = "NESST01";
    uint8_t  has_chr_ram = nes->cart.has_chr_ram ? 1 : 0;
    uint32_t chr_sz      = (uint32_t)(nes->cart.has_chr_ram ? nes->cart.chr_size : 0);

    bool ok = true;
    ok = ok && (fwrite(magic, 1, 8, f) == 8);
    ok = ok && (fwrite(&nes->cpu, sizeof(CPU6502), 1, f) == 1);
    ok = ok && (fwrite(&nes->ppu, sizeof(PPU), 1, f) == 1);
    ok = ok && (fwrite(&nes->apu, sizeof(APU), 1, f) == 1);
    ok = ok && (fwrite(&nes->mapper, sizeof(MapperState), 1, f) == 1);
    ok = ok && (fwrite(nes->ram, 1, sizeof(nes->ram), f) == sizeof(nes->ram));
    ok = ok && (fwrite(nes->prg_ram, 1, sizeof(nes->prg_ram), f) == sizeof(nes->prg_ram));
    ok = ok && (fwrite(&nes->dma_cycles, sizeof(int), 1, f) == 1);
    ok = ok && (fwrite(&nes->cart.mirroring, sizeof(MirroringMode), 1, f) == 1);
    ok = ok && (fwrite(&has_chr_ram, 1, 1, f) == 1);
    ok = ok && (fwrite(&chr_sz, sizeof(uint32_t), 1, f) == 1);

    if (ok && chr_sz > 0 && nes->cart.chr_rom) {
        ok = (fwrite(nes->cart.chr_rom, 1, chr_sz, f) == chr_sz);
    }

    fclose(f);
    if (ok) {
        osd_log("Estado guardado: %s", path);
    } else {
        osd_log("Error al escribir: %s", path);
    }
    return ok;
}

static bool nes_load_state(NES *nes) {
    char path[MAX_PATH + 16];
    snprintf(path, sizeof(path), "%s.nst", nes->cart.rom_name);

    FILE *f = fopen(path, "rb");
    if (!f) {
        osd_log("No hay estado guardado (%s)", path);
        return false;
    }

    char magic[8] = {0};
    if (fread(magic, 1, 8, f) != 8 || memcmp(magic, "NESST01", 8) != 0) {
        osd_log("Error: Savestate invalido o incompatible");
        fclose(f);
        return false;
    }

    uint8_t  has_chr_ram = 0;
    uint32_t chr_sz      = 0;

    bool ok = true;
    ok = ok && (fread(&nes->cpu, sizeof(CPU6502), 1, f) == 1);
    ok = ok && (fread(&nes->ppu, sizeof(PPU), 1, f) == 1);
    ok = ok && (fread(&nes->apu, sizeof(APU), 1, f) == 1);
    ok = ok && (fread(&nes->mapper, sizeof(MapperState), 1, f) == 1);
    ok = ok && (fread(nes->ram, 1, sizeof(nes->ram), f) == sizeof(nes->ram));
    ok = ok && (fread(nes->prg_ram, 1, sizeof(nes->prg_ram), f) == sizeof(nes->prg_ram));
    ok = ok && (fread(&nes->dma_cycles, sizeof(int), 1, f) == 1);
    ok = ok && (fread(&nes->cart.mirroring, sizeof(MirroringMode), 1, f) == 1);
    ok = ok && (fread(&has_chr_ram, 1, 1, f) == 1);
    ok = ok && (fread(&chr_sz, sizeof(uint32_t), 1, f) == 1);

    if (ok && has_chr_ram && chr_sz > 0) {
        if (nes->cart.has_chr_ram && nes->cart.chr_rom && nes->cart.chr_size == (size_t)chr_sz) {
            ok = (fread(nes->cart.chr_rom, 1, chr_sz, f) == chr_sz);
        }
    }

    fclose(f);

    if (ok) {
        // Limpiar controles para evitar teclas trabadas tras cargar
        nes->joy1_state = 0;
        nes->joy1_shift = 0;
        nes->joy_strobe = 0;
        osd_log("Estado cargado: %s", path);
    } else {
        osd_log("Error: Savestate corrupto o incompleto");
    }
    return ok;
}


// ==========================================
// 6. VENTANA GRAFICA (WIN32 + DRAG & DROP)
// ==========================================

static void update_window_title(HWND hwnd) {
    char title[1024];
    const char *state = g_paused ? "PAUSADO" : "EJECUTANDO";
    if (g_nes.cart.is_patched) {
        snprintf(title, sizeof(title),
                 "NES Emu [%.1f FPS | %s | PC:$%04X] - %s [+ %s (TEMP)]",
                 g_fps, state, g_nes.cpu.pc, g_nes.cart.rom_name, g_nes.cart.patch_name);
    } else {
        snprintf(title, sizeof(title),
                 "NES Emu [%.1f FPS | %s | PC:$%04X] - %s (Arrastra .IPS | P:Pausa S:Paso R:Revertir)",
                 g_fps, state, g_nes.cpu.pc, g_nes.cart.rom_name);
    }
    SetWindowTextA(hwnd, title);
}

static void present_framebuffer(HWND hwnd) {
    HDC hdc = GetDC(hwnd);
    RECT rect;
    GetClientRect(hwnd, &rect);

    if (rect.right > 0 && rect.bottom > 0) {
        HDC memdc = CreateCompatibleDC(hdc);
        HBITMAP membmp = CreateCompatibleBitmap(hdc, rect.right, rect.bottom);
        HGDIOBJ oldbmp = SelectObject(memdc, membmp);

        StretchDIBits(
            memdc,
            0, 0, rect.right, rect.bottom,
            0, 0, NES_WIDTH, NES_HEIGHT,
            g_framebuffer,
            &g_bmi,
            DIB_RGB_COLORS,
            SRCCOPY
        );

        osd_draw(memdc);

        BitBlt(hdc, 0, 0, rect.right, rect.bottom, memdc, 0, 0, SRCCOPY);

        SelectObject(memdc, oldbmp);
        DeleteObject(membmp);
        DeleteDC(memdc);
    }

    ReleaseDC(hwnd, hdc);
}

static void joy1_set_key(WPARAM key, bool pressed) {
    uint8_t mask = 0;
    switch (key) {
		case 'X':       mask = (1 << 0); break; // A (Saltar)
        case 'Z':       mask = (1 << 1); break; // B (Correr / Disparar)
        case VK_SHIFT:  mask = (1 << 2); break; // Select
        case VK_RETURN: mask = (1 << 3); break; // Start
        case VK_UP:     mask = (1 << 4); break; // Up
        case VK_DOWN:   mask = (1 << 5); break; // Down
        case VK_LEFT:   mask = (1 << 6); break; // Left
        case VK_RIGHT:  mask = (1 << 7); break; // Right
        default: return;
    }

    if (pressed) g_nes.joy1_state |= mask;
    else         g_nes.joy1_state &= (uint8_t)(~mask);
}


static LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    switch (msg) {
        case WM_CLOSE:
        case WM_DESTROY:
            g_running = false;
            PostQuitMessage(0);
            return 0;

        case WM_KEYDOWN:
			joy1_set_key(wparam, true);
		
            if (wparam == VK_ESCAPE) {
                g_running = false;
                PostQuitMessage(0);
} else if (wparam == 'P') {
                g_paused = !g_paused;
                osd_log(g_paused ? "PAUSADO (PC:$%04X)" : "REANUDADO", g_nes.cpu.pc);
                update_window_title(hwnd);
			} else if (wparam == 'S') {
                g_paused = true;
                cpu_step(&g_nes, true);
                printf("   PPU -> CTRL:$%02X MASK:$%02X STAT:$%02X SCR:(%u,%u) | SPR0 -> Y:%u X:%u Tile:$%02X\n",
                       g_nes.ppu.ctrl, g_nes.ppu.mask, g_nes.ppu.status,
                       g_nes.ppu.scroll_x, g_nes.ppu.scroll_y,
                       g_nes.ppu.oam[0], g_nes.ppu.oam[3], g_nes.ppu.oam[1]);
                update_window_title(hwnd);
            } else if (wparam == 'R') {
                if (cartridge_revert_patch(&g_nes.cart)) {
                    nes_reset(&g_nes);
                    update_window_title(hwnd);
                    present_framebuffer(hwnd);
                }
				
            } else if (wparam == VK_F5) {
                nes_save_state(&g_nes);
            } else if (wparam == VK_F7) {
                if (nes_load_state(&g_nes)) {
                    update_window_title(hwnd);
                }
            }
            return 0;
			
			case WM_KEYUP:
            joy1_set_key(wparam, false);
            return 0;

        case WM_DROPFILES: {
            HDROP hdrop = (HDROP)wparam;
            char dropped_path[MAX_PATH];

            if (DragQueryFileA(hdrop, 0, dropped_path, MAX_PATH) > 0) {
                if (has_extension_ci(dropped_path, ".ips")) {
                    if (cartridge_apply_ips_temp(dropped_path, &g_nes.cart)) {
                        nes_reset(&g_nes);
                        update_window_title(hwnd);
                        present_framebuffer(hwnd);
                    }
                } else if (has_extension_ci(dropped_path, ".nes")) {
                    if (cartridge_load_file(dropped_path, &g_nes.cart)) {
                        nes_reset(&g_nes);
                        update_window_title(hwnd);
                        present_framebuffer(hwnd);
                    }
                } else {
                    fprintf(stderr, "Archivo ignorado (arrastra un .nes o .ips): %s\n", dropped_path);
                }
            }

            DragFinish(hdrop);
            return 0;
        }

        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            RECT rect;
            GetClientRect(hwnd, &rect);

            StretchDIBits(
                hdc,
                0, 0, rect.right, rect.bottom,
                0, 0, NES_WIDTH, NES_HEIGHT,
                g_framebuffer,
                &g_bmi,
                DIB_RGB_COLORS,
                SRCCOPY
            );

            EndPaint(hwnd, &ps);
            return 0;
        }
    }
    return DefWindowProcA(hwnd, msg, wparam, lparam);
}

static HWND create_nes_window(void) {
    HINSTANCE hinst = GetModuleHandleA(NULL);
    const char *class_name = "NESEmulatorWindowClass";

    WNDCLASSA wc = {0};
    wc.lpfnWndProc   = window_proc;
    wc.hInstance     = hinst;
    wc.lpszClassName = class_name;
    wc.hCursor       = LoadCursor(NULL, IDC_ARROW);

    RegisterClassA(&wc);

    DWORD style = WS_OVERLAPPEDWINDOW | WS_VISIBLE;
    RECT wr = { 0, 0, NES_WIDTH * WINDOW_SCALE, NES_HEIGHT * WINDOW_SCALE };
    AdjustWindowRect(&wr, style, FALSE);

    HWND hwnd = CreateWindowExA(
        0,
        class_name,
        "NES Emulator",
        style,
        CW_USEDEFAULT, CW_USEDEFAULT,
        wr.right - wr.left,
        wr.bottom - wr.top,
        NULL, NULL, hinst, NULL
    );

    if (hwnd) {
        DragAcceptFiles(hwnd, TRUE);
    }

    memset(&g_bmi, 0, sizeof(g_bmi));
    g_bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    g_bmi.bmiHeader.biWidth       = NES_WIDTH;
    g_bmi.bmiHeader.biHeight      = -NES_HEIGHT;
    g_bmi.bmiHeader.biPlanes      = 1;
    g_bmi.bmiHeader.biBitCount    = 32;
    g_bmi.bmiHeader.biCompression = BI_RGB;

    return hwnd;
}

// ==========================================
// 7. PUNTO DE ENTRADA
// ==========================================

static bool open_rom_dialog(char *out_path, size_t out_size) {
    if (out_size == 0) return false;
    out_path[0] = '\0';

    OPENFILENAMEA ofn;
    memset(&ofn, 0, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner   = NULL;
    ofn.lpstrFilter = "ROMs de NES (*.nes)\0*.nes\0Todos los archivos (*.*)\0*.*\0";
    ofn.lpstrFile   = out_path;
    ofn.nMaxFile    = (DWORD)out_size;
    ofn.lpstrTitle  = "Seleccionar ROM de NES";
    ofn.Flags       = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

    return GetOpenFileNameA(&ofn) != 0;
}


int main(int argc, char *argv[]) {
char rom_path[MAX_PATH] = {0};
    if (argc >= 2) {
        snprintf(rom_path, sizeof(rom_path), "%s", argv[1]);
    } else {
        if (!open_rom_dialog(rom_path, sizeof(rom_path))) {
            return 0; // El usuario cancelo la ventana de seleccion
        }
    }

    if (!cartridge_load_file(rom_path, &g_nes.cart)) {
        return 1;
    }

    nes_reset(&g_nes);

    HWND hwnd = create_nes_window();
    if (!hwnd) {
        fprintf(stderr, "Error: No se pudo crear la ventana grafica.\n");
        cartridge_free_all(&g_nes.cart);
        return 1;
    }

    update_window_title(hwnd);
	
	
	timeBeginPeriod(1); // Mejora la precision de Sleep() en Windows a 1 ms
    audio_init();

    LARGE_INTEGER freq, next_frame, now, fps_timer;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&next_frame);
    fps_timer = next_frame;
    int fps_frames = 0;

    // 60.0988 FPS exactos de NES NTSC (~16.639 ms por frame)
    const double frame_ticks = (double)freq.QuadPart / 60.0988;

    MSG msg;
    while (g_running) {
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                g_running = false;
            }
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }

if (!g_paused) {
            nes_run_frame(&g_nes);
        }

        osd_tick();
        present_framebuffer(hwnd);

        // Medir FPS reales cada 0.5 segundos
        fps_frames++;
        QueryPerformanceCounter(&now);
        double elapsed_fps = (double)(now.QuadPart - fps_timer.QuadPart) / (double)freq.QuadPart;
        if (elapsed_fps >= 0.5) {
            g_fps = (double)fps_frames / elapsed_fps;
            fps_frames = 0;
            fps_timer = now;
            update_window_title(hwnd);
        }


        // Avanzar el objetivo exactamente 1 frame
        next_frame.QuadPart += (LONGLONG)frame_ticks;
        QueryPerformanceCounter(&now);

        // Si hubo una pausa larga (ej. mover la ventana), resincronizar
        if (now.QuadPart > next_frame.QuadPart + (LONGLONG)(frame_ticks * 2)) {
            next_frame = now;
        }

        // Dormir 1 ms mientras falten mas de 2 ms y ajustar fino al final
        while (now.QuadPart < next_frame.QuadPart) {
            double remaining_ms = (double)(next_frame.QuadPart - now.QuadPart) * 1000.0 / (double)freq.QuadPart;
            if (remaining_ms > 2.0) {
                Sleep(1);
            }
            QueryPerformanceCounter(&now);
        }
    }
	audio_shutdown();
    timeEndPeriod(1);
    cartridge_free_all(&g_nes.cart);
    return 0;
}