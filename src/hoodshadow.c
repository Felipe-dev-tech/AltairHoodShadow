/*
 * Altair Hood Shadow Mod - Etapa 3, passo 1: escurecimento UNIFORME do rosto de Altair.
 *
 * Valida o mecanismo "alterar o draw e restaurar o estado": somente no draw do rosto de
 * Altair (origem: jogo), a textura de oclusao do estagio 2 (branca 16x16, neutra) e trocada
 * por uma textura uniforme de valor FaceFactor; o shader de pele multiplica o albedo por
 * s2.x. Logo apos o draw original, a textura original e recolocada (mesmo ponteiro) e a
 * restauracao e conferida com GetTexture. Draws internos do ReShade nunca sao alterados.
 * Tecla (padrao F9) liga/desliga o efeito durante o jogo.
 *
 * Arquitetura (herdada do plugin de diagnostico da Etapa 2):
 *  - Nenhuma vtable e alterada (o ModernFixes troca entradas de vtable; nao disputamos nenhuma).
 *  - Um unico desvio "hot-patch" (metodo oficial da Microsoft: mov edi,edi + 5 bytes livres)
 *    na FUNCAO DrawIndexedPrimitive do d3d9.dll do sistema, abaixo do wrapper do ReShade.
 *    No Windows 10 cada dispositivo tem a sua propria vtable no heap, mas todas apontam
 *    para a mesma funcao.
 *  - A funcao e localizada com um dispositivo auxiliar criado pelo IDirect3D9 REAL do sistema.
 *  - Leituras em texturas/shaders usam ponteiros "de fabrica" lidos do arquivo d3d9.dll em
 *    disco: nao passam pelos ganchos que outros mods colocam nessas vtables.
 */
#define _WIN32_WINNT 0x0A00
#define NTDDI_VERSION 0x0A000000
#define WIN32_LEAN_AND_MEAN
#define CINTERFACE
#define COBJMACROS
#include <windows.h>
#include <d3d9.h>
#include <bcrypt.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include <intrin.h>
#include "catalog.h"

#pragma intrinsic(_ReturnAddress)

/* vtables guardam ponteiros de funcao como void*: conversao valida no Windows/x86 */
#pragma warning(disable : 4152)

#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "user32.lib")

#define PLUGIN_NAME    "AltairHoodShadow"
#define PLUGIN_VERSION "3.3.0"
#define INI_SECTION    "HoodShadow"
#define WAIT_D3D9_SEC  600 /* espera maxima pelo d3d9 do sistema ser carregado pelo jogo/ReShade */

/* SHA-256 (8 primeiros bytes) do nivel 0, confirmados nas capturas 1 e 2 */
#define TEX_FACE_DIFFUSE 0xAE1D74653EA7E39Full
#define TEX_EYE_DIFFUSE  0xF31FF5AC579D5E2Dull
#define TEX_WHITE_OCC    0xF19997C0626BBF8Eull

#define SLOT(vtbl, member) ((int)(offsetof(vtbl, member) / sizeof(void *)))

/* ------------------------------------------------------------------ log */
static char g_dir[MAX_PATH];
static HANDLE g_log = INVALID_HANDLE_VALUE;
static CRITICAL_SECTION g_logLock;

static void Log(const char *fmt, ...)
{
    char buf[1400];
    SYSTEMTIME st;
    int n;
    va_list ap;
    DWORD w;
    if (g_log == INVALID_HANDLE_VALUE) return;
    GetLocalTime(&st);
    n = sprintf_s(buf, sizeof buf, "%02u:%02u:%02u.%03u [%5lu] ", st.wHour, st.wMinute, st.wSecond,
                  st.wMilliseconds, GetCurrentThreadId());
    va_start(ap, fmt);
    vsnprintf_s(buf + n, sizeof buf - n - 3, _TRUNCATE, fmt, ap);
    va_end(ap);
    strcat_s(buf, sizeof buf, "\r\n");
    EnterCriticalSection(&g_logLock);
    WriteFile(g_log, buf, (DWORD)strlen(buf), &w, NULL);
    LeaveCriticalSection(&g_logLock);
}

static const char *ModuleOf(const void *p, char *out, size_t cap)
{
    HMODULE m = NULL;
    char path[MAX_PATH];
    const char *b;
    if (!p || !GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                  (LPCSTR)p, &m) || !GetModuleFileNameA(m, path, MAX_PATH)) {
        strcpy_s(out, cap, "heap/?");
        return out;
    }
    b = strrchr(path, '\\');
    strcpy_s(out, cap, b ? b + 1 : path);
    return out;
}

/* ------------------------------------------------- PE: valores de fabrica */
typedef struct {
    BYTE *file;
    DWORD size;
    DWORD imageBase;
    BYTE *modBase;
    DWORD modSize;
    IMAGE_SECTION_HEADER *sec;
    WORD nsec;
} PeImage;

static PeImage g_pe;

static BOOL Pe_Load(PeImage *pe, HMODULE mod)
{
    WCHAR path[MAX_PATH];
    HANDLE f;
    DWORD rd;
    IMAGE_DOS_HEADER *dos;
    IMAGE_NT_HEADERS32 *nt, *ntMem;
    if (!GetModuleFileNameW(mod, path, MAX_PATH)) return FALSE;
    f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return FALSE;
    pe->size = GetFileSize(f, NULL);
    pe->file = (BYTE *)HeapAlloc(GetProcessHeap(), 0, pe->size);
    if (!pe->file || !ReadFile(f, pe->file, pe->size, &rd, NULL) || rd != pe->size) {
        CloseHandle(f);
        return FALSE;
    }
    CloseHandle(f);
    dos = (IMAGE_DOS_HEADER *)pe->file;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return FALSE;
    nt = (IMAGE_NT_HEADERS32 *)(pe->file + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_I386) return FALSE;
    pe->imageBase = nt->OptionalHeader.ImageBase;
    pe->sec = IMAGE_FIRST_SECTION(nt);
    pe->nsec = nt->FileHeader.NumberOfSections;
    pe->modBase = (BYTE *)mod;
    ntMem = (IMAGE_NT_HEADERS32 *)(pe->modBase + ((IMAGE_DOS_HEADER *)mod)->e_lfanew);
    pe->modSize = ntMem->OptionalHeader.SizeOfImage;
    return TRUE;
}

static BOOL Pe_Contains(const PeImage *pe, const void *p)
{
    return (const BYTE *)p >= pe->modBase && (const BYTE *)p < pe->modBase + pe->modSize;
}

static const BYTE *Pe_FileAt(const PeImage *pe, DWORD rva, DWORD len)
{
    WORD i;
    for (i = 0; i < pe->nsec; i++) {
        const IMAGE_SECTION_HEADER *s = &pe->sec[i];
        DWORD vs = s->Misc.VirtualSize ? s->Misc.VirtualSize : s->SizeOfRawData;
        if (rva >= s->VirtualAddress && rva + len <= s->VirtualAddress + vs) {
            DWORD off = rva - s->VirtualAddress;
            if (off + len > s->SizeOfRawData) return NULL;
            return pe->file + s->PointerToRawData + off;
        }
    }
    return NULL;
}

/* valor original de uma entrada de vtable estatica (ponteiro absoluto, com relocacao) */
static void *Pe_PristineSlot(const PeImage *pe, void *const *slot)
{
    const BYTE *p;
    DWORD v;
    if (!Pe_Contains(pe, slot)) return NULL;
    p = Pe_FileAt(pe, (DWORD)((const BYTE *)slot - pe->modBase), 4);
    if (!p) return NULL;
    memcpy(&v, p, 4);
    return (void *)(v - pe->imageBase + (DWORD)pe->modBase);
}

/* bytes de codigo iguais ao arquivo? (detecta desvios); preenche texto hex para o log */
static BOOL Pe_CodeIntact(const PeImage *pe, const void *fn, DWORD len, char *mem, char *disk)
{
    const BYTE *f;
    DWORD i;
    mem[0] = disk[0] = 0;
    if (!Pe_Contains(pe, fn)) return FALSE;
    f = Pe_FileAt(pe, (DWORD)((const BYTE *)fn - pe->modBase), len);
    if (!f) return FALSE;
    for (i = 0; i < len; i++) {
        sprintf_s(mem + i * 3, 4, "%02X ", ((const BYTE *)fn)[i]);
        sprintf_s(disk + i * 3, 4, "%02X ", f[i]);
    }
    return memcmp(f, fn, len) == 0;
}

/* --------------------------------------------------------------- SHA-256 */
static BCRYPT_ALG_HANDLE g_sha;

static uint64_t Sha256Prefix(const void *p, ULONG n)
{
    UCHAR out[32];
    uint64_t v = 0;
    int i;
    if (!g_sha || BCryptHash(g_sha, NULL, 0, (PUCHAR)p, n, out, 32) != 0) return 0;
    for (i = 0; i < 8; i++) v = (v << 8) | out[i];
    return v;
}

/* ------------------------------------------------------------- ponteiros */
typedef HRESULT(STDMETHODCALLTYPE *PFN_DIP)(IDirect3DDevice9 *, D3DPRIMITIVETYPE, INT, UINT, UINT, UINT, UINT);
typedef HRESULT(STDMETHODCALLTYPE *PFN_GetTexture)(IDirect3DDevice9 *, DWORD, IDirect3DBaseTexture9 **);
typedef HRESULT(STDMETHODCALLTYPE *PFN_GetPixelShader)(IDirect3DDevice9 *, IDirect3DPixelShader9 **);
typedef ULONG(STDMETHODCALLTYPE *PFN_Release)(void *);
typedef HRESULT(STDMETHODCALLTYPE *PFN_TexGetLevelDesc)(IDirect3DTexture9 *, UINT, D3DSURFACE_DESC *);
typedef DWORD(STDMETHODCALLTYPE *PFN_TexGetLevelCount)(IDirect3DTexture9 *);
typedef HRESULT(STDMETHODCALLTYPE *PFN_TexLockRect)(IDirect3DTexture9 *, UINT, D3DLOCKED_RECT *, const RECT *, DWORD);
typedef HRESULT(STDMETHODCALLTYPE *PFN_TexUnlockRect)(IDirect3DTexture9 *, UINT);
typedef HRESULT(STDMETHODCALLTYPE *PFN_PsGetFunction)(IDirect3DPixelShader9 *, void *, UINT *);
typedef IDirect3D9 *(WINAPI *PFN_Direct3DCreate9)(UINT);
typedef HRESULT(STDMETHODCALLTYPE *PFN_CreateDevice)(IDirect3D9 *, UINT, D3DDEVTYPE, HWND, DWORD,
                                                     D3DPRESENT_PARAMETERS *, IDirect3DDevice9 **);
static PFN_CreateDevice g_createDevice; /* original de fabrica (lido do arquivo), codigo verificado */

static IDirect3D9 *g_d3d;    /* IDirect3D9 real (do sistema) */
static BYTE *g_dipFn;        /* funcao DrawIndexedPrimitive no d3d9.dll */
static PFN_DIP g_origDIP;    /* = g_dipFn + 2 (depois do mov edi,edi) */
static void **g_texVtbl, **g_psVtbl;
static PFN_GetTexture P_GetTexture;
static PFN_GetPixelShader P_GetPixelShader;
static PFN_Release P_TexRelease, P_PsRelease;
static PFN_TexGetLevelDesc P_TexGetLevelDesc;
static PFN_TexGetLevelCount P_TexGetLevelCount;
static PFN_TexLockRect P_TexLockRect;
static PFN_TexUnlockRect P_TexUnlockRect;
static PFN_PsGetFunction P_PsGetFunction;

static int SLOT_DIP, SLOT_GETTEX, SLOT_GETPS, SLOT_SETTEX, SLOT_CREATETEX, SLOT_GETSS, SLOT_SETPSC, SLOT_GETPSC;

/* funcoes do dispositivo REAL (as mesmas do dispositivo auxiliar, conferidas por dispositivo) */
typedef HRESULT(STDMETHODCALLTYPE *PFN_SetTexture)(IDirect3DDevice9 *, DWORD, IDirect3DBaseTexture9 *);
typedef HRESULT(STDMETHODCALLTYPE *PFN_CreateTexture)(IDirect3DDevice9 *, UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL,
                                                      IDirect3DTexture9 **, HANDLE *);
typedef HRESULT(STDMETHODCALLTYPE *PFN_GetSamplerState)(IDirect3DDevice9 *, DWORD, D3DSAMPLERSTATETYPE, DWORD *);
static PFN_SetTexture P_SetTexture;
static PFN_CreateTexture P_CreateTexture;
static PFN_GetSamplerState P_GetSamplerState;
typedef HRESULT(STDMETHODCALLTYPE *PFN_PSConstF)(IDirect3DDevice9 *, UINT, float *, UINT);
static PFN_PSConstF P_SetPSConstF, P_GetPSConstF;

/* ------------------------------------------------------------------ efeito */
static volatile LONG g_effectOn = 1; /* alternado pela tecla */
static int g_toggleVk = VK_F9;
static double g_faceFactor = 0.50;   /* modo uniforme (passo 1): fator do albedo do rosto */
static int g_faceMode = 1;           /* 1 = mascara v3 (passo 2), 0 = uniforme (passo 1) */
static int g_maskSpec = 1;           /* 1 = mascara tambem o especular (s4) */
static double g_eyeFactor = 0.15;   /* passo 3: fator da cor final do olho (inclui brilho/reflexo) */
static int g_lastPsInCatalog = 0;    /* PS do ultimo draw analisado esta no catalogo? */
static LONGLONG g_eyApplied, g_eyRestoredOk, g_eyMismatch, g_eySkipCatalog;
static int g_lastS2 = 0;             /* classe da textura do estagio 2 no ultimo draw de rosto */
typedef struct { void *dev; IDirect3DTexture9 *occTex, *specTex; void *specFrom; int failed, specFailed; } DevFx;
static DevFx g_fx[8];
static int g_nfx;
static LONGLONG g_fxSpecApplied, g_fxSpecSkip;
static LONGLONG g_fxApplied, g_fxRestoredOk, g_fxRestoreMismatch, g_fxSkipS2, g_fxSkipOrigin, g_fxSkipOff;
static LONGLONG g_fxAppliedTotal;
static int SLOT_TEX_RELEASE, SLOT_TEX_DESC, SLOT_TEX_COUNT, SLOT_TEX_LOCK, SLOT_TEX_UNLOCK;
static int SLOT_PS_RELEASE, SLOT_PS_GETFUNC;

/* ----------------------------------------------------------- configuracao */
static int g_enabled = 1;
static int g_active = 0; /* 1 = processo-alvo (log aberto) */
static int g_summarySec = 10;
static volatile LONG g_analysis = 0; /* 1 = analisando draws */

/* ----------------------------------------------------------- classificacao */
enum { TC_NONE, TC_OTHER, TC_NOTMIPMAP, TC_FACE, TC_EYE, TC_WHITE, TC_CAND_UNKNOWN };
static const char *TC_NAME[] = {"nenhuma", "outra", "nao-mipmap", "ROSTO(diffuse)", "OLHO(diffuse)",
                                "branca16", "candidata-desconhecida"};
enum { FAM_OTHER, FAM_PELE, FAM_OLHO };
static const char *FAM_NAME[] = {"outra", "PELE", "OLHO"};

typedef struct { void *ptr; UINT w, h, levels; D3DFORMAT fmt; uint64_t quick, full; int cls; } TexEntry;
typedef struct { void *ptr; UINT size; uint64_t hash; int fam; int inCatalog; } PsEntry;
#define TEX_CACHE 1024
#define PS_CACHE 2048
static TexEntry g_tex[TEX_CACHE];
static PsEntry g_ps[PS_CACHE];
static BYTE g_buf[131072];
static CRITICAL_SECTION g_cacheLock;

/* dispositivos observados (vtable propria por dispositivo) */
typedef struct { void *dev; void **vtbl; int ok; } DevEntry;
static DevEntry g_devs[16];
static int g_ndevs;

/* contadores */
enum { K_ROSTO, K_OLHO, K_OLHO_OUTRO, K_PELE_OUTRA, K_ROSTO_SHADER_FORA, K_OLHO_SHADER_FORA, K_COUNT };
static const char *K_NAME[] = {"ROSTO_ALTAIR", "OLHOS_ALTAIR", "olho_de_outro_personagem", "pele_nao_rosto",
                               "textura_rosto_com_outro_shader", "textura_olho_com_outro_shader"};
static LONGLONG g_cnt[K_COUNT], g_cntTotal[K_COUNT];
static LONGLONG g_draws, g_drawsTotal, g_faults, g_skips, g_devSkipped;
static LONGLONG g_qpcAnalysis, g_qpcMax, g_qpcFreq, g_qpcLastSummary;

typedef struct { int kind; uint64_t ps; UINT prims, verts; int s2; } Sig;
static Sig g_sig[512];
static int g_nsig;
static uint64_t g_loggedTex[256];
static int g_nLoggedTex;

static int BlockBytes(D3DFORMAT f)
{
    return f == D3DFMT_DXT1 ? 8 : (f == D3DFMT_DXT3 || f == D3DFMT_DXT5) ? 16 : 0;
}

/* hash de um nivel de textura gerenciada (LockRect SOMENTE LEITURA, ponteiros de fabrica) */
static BOOL HashLevel(IDirect3DTexture9 *t, UINT level, D3DFORMAT fmt, uint64_t *out)
{
    D3DSURFACE_DESC d;
    D3DLOCKED_RECT lr;
    UINT bw, bh, row, total, r;
    int bs = BlockBytes(fmt);
    if (!bs || FAILED(P_TexGetLevelDesc(t, level, &d))) return FALSE;
    bw = (d.Width + 3) / 4; if (!bw) bw = 1;
    bh = (d.Height + 3) / 4; if (!bh) bh = 1;
    row = bw * bs;
    total = row * bh;
    if (total > sizeof g_buf) return FALSE;
    if (FAILED(P_TexLockRect(t, level, &lr, NULL, D3DLOCK_READONLY))) return FALSE;
    for (r = 0; r < bh; r++) memcpy(g_buf + r * row, (BYTE *)lr.pBits + r * lr.Pitch, row);
    P_TexUnlockRect(t, level);
    *out = Sha256Prefix(g_buf, total);
    return TRUE;
}

static void LogTextureOnce(const char *what, void *ptr, uint64_t full, int cls)
{
    int i;
    for (i = 0; i < g_nLoggedTex; i++) if (g_loggedTex[i] == full) return;
    if (g_nLoggedTex < 256) g_loggedTex[g_nLoggedTex++] = full;
    Log("TEXTURA %s em 0x%p: nivel0 sha256=%016llX -> %s", what, ptr, full, TC_NAME[cls]);
}

static int ClassifyTexture(IDirect3DBaseTexture9 *bt)
{
    IDirect3DTexture9 *t = (IDirect3DTexture9 *)bt;
    D3DSURFACE_DESC d;
    DWORD lv;
    int cand, quickLevel, slot, i;
    uint64_t quick, full;
    TexEntry *e = NULL;
    if (!bt) return TC_NONE;
    if (*(void ***)bt != g_texVtbl) return TC_NOTMIPMAP;
    if (FAILED(P_TexGetLevelDesc(t, 0, &d))) return TC_OTHER;
    lv = P_TexGetLevelCount(t);
    if (d.Pool != D3DPOOL_MANAGED) return TC_OTHER;
    if (d.Width == 512 && d.Height == 512 && d.Format == D3DFMT_DXT1 && lv == 10) { cand = TC_FACE; quickLevel = 4; }
    else if (d.Width == 128 && d.Height == 128 && d.Format == D3DFMT_DXT5 && lv == 8) { cand = TC_EYE; quickLevel = 2; }
    else if (d.Width == 16 && d.Height == 16 && d.Format == D3DFMT_DXT1 && lv == 5) { cand = TC_WHITE; quickLevel = 0; }
    else return TC_OTHER;
    if (!HashLevel(t, quickLevel, d.Format, &quick)) return TC_OTHER;

    slot = (int)(((uintptr_t)bt >> 4) % TEX_CACHE);
    for (i = 0; i < 8; i++) {
        e = &g_tex[(slot + i) % TEX_CACHE];
        if (e->ptr == bt) {
            if (e->quick == quick && e->w == d.Width && e->h == d.Height && e->fmt == d.Format && e->levels == lv)
                return e->cls;
            break; /* endereco reutilizado por outra textura: reclassifica */
        }
        if (!e->ptr) break;
    }
    if (e->ptr != bt && e->ptr) e = &g_tex[slot]; /* regiao cheia: substitui */
    if (!HashLevel(t, 0, d.Format, &full)) return TC_OTHER;
    e->ptr = bt; e->w = d.Width; e->h = d.Height; e->levels = lv; e->fmt = d.Format;
    e->quick = quick; e->full = full;
    if (cand == TC_FACE && full == TEX_FACE_DIFFUSE) e->cls = TC_FACE;
    else if (cand == TC_EYE && full == TEX_EYE_DIFFUSE) e->cls = TC_EYE;
    else if (cand == TC_WHITE && full == TEX_WHITE_OCC) e->cls = TC_WHITE;
    else e->cls = TC_CAND_UNKNOWN;
    LogTextureOnce(cand == TC_FACE ? "512x512 DXT1 L10" : cand == TC_EYE ? "128x128 DXT5 L8" : "16x16 DXT1 L5",
                   bt, full, e->cls);
    return e->cls;
}

static BOOL HasName(const BYTE *code, UINT size, const char *name)
{
    size_t n = strlen(name);
    UINT i;
    for (i = 0; i + n + 1 <= size; i++)
        if (code[i] == (BYTE)name[0] && memcmp(code + i, name, n) == 0 && code[i + n] == 0) return TRUE;
    return FALSE;
}

static int InCatalog(uint64_t h, const uint64_t *cat, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) if (cat[i] == h) return 1;
    return 0;
}

static PsEntry *ClassifyPs(IDirect3DPixelShader9 *ps)
{
    UINT size = 0;
    int slot, i, byName;
    PsEntry *e = NULL;
    BYTE *code;
    if (!ps || *(void ***)ps != g_psVtbl || FAILED(P_PsGetFunction(ps, NULL, &size)) || !size) return NULL;
    slot = (int)(((uintptr_t)ps >> 4) % PS_CACHE);
    for (i = 0; i < 8; i++) {
        e = &g_ps[(slot + i) % PS_CACHE];
        if (e->ptr == ps && e->size == size) return e;
        if (e->ptr == ps || !e->ptr) break;
    }
    if (e->ptr && e->ptr != ps) e = &g_ps[slot];
    code = (BYTE *)HeapAlloc(GetProcessHeap(), 0, size);
    if (!code) return NULL;
    if (FAILED(P_PsGetFunction(ps, code, &size))) { HeapFree(GetProcessHeap(), 0, code); return NULL; }
    e->ptr = ps; e->size = size; e->hash = Sha256Prefix(code, size);
    e->fam = FAM_OTHER; e->inCatalog = 0;
    if (InCatalog(e->hash, CATALOG_PELE, CATALOG_PELE_COUNT)) { e->fam = FAM_PELE; e->inCatalog = 1; }
    else if (InCatalog(e->hash, CATALOG_OLHO, CATALOG_OLHO_COUNT)) { e->fam = FAM_OLHO; e->inCatalog = 1; }
    else {
        byName = 0;
        if (HasName(code, size, "Diffuse_1") && HasName(code, size, "Operator15_2") &&
            HasName(code, size, "skinramp_3") && HasName(code, size, "SpecularMap_4")) byName = FAM_PELE;
        else if (HasName(code, size, "EyeColor_4") && HasName(code, size, "EyeColorblend_6") &&
                 HasName(code, size, "CubeMap_0") && HasName(code, size, "DiffuseMap_1")) byName = FAM_OLHO;
        if (byName) {
            e->fam = byName;
            Log("AVISO: PS 0x%p (%u bytes, sha256=%016llX) pertence a familia %s pelos nomes, mas NAO esta no catalogo"
                " (variante nova)", ps, size, e->hash, FAM_NAME[byName]);
        }
    }
    HeapFree(GetProcessHeap(), 0, code);
    return e;
}

static void ReleaseTex(IDirect3DBaseTexture9 *t)
{
    if (!t) return;
    if (*(void ***)t == g_texVtbl) P_TexRelease(t);
    else IDirect3DBaseTexture9_Release(t); /* outra classe (cubo/volume/RT): sem ganchos conhecidos */
}

static void ReleasePs(IDirect3DPixelShader9 *p)
{
    if (!p) return;
    if (*(void ***)p == g_psVtbl) P_PsRelease(p);
    else IDirect3DPixelShader9_Release(p);
}

static void RecordSig(int kind, PsEntry *pe, UINT prims, UINT verts, int s2, int t1cls)
{
    int i;
    uint64_t ph = pe ? pe->hash : 0;
    for (i = 0; i < g_nsig; i++)
        if (g_sig[i].kind == kind && g_sig[i].ps == ph && g_sig[i].prims == prims && g_sig[i].verts == verts &&
            g_sig[i].s2 == s2) return;
    if (g_nsig < 512) {
        g_sig[g_nsig].kind = kind; g_sig[g_nsig].ps = ph; g_sig[g_nsig].prims = prims;
        g_sig[g_nsig].verts = verts; g_sig[g_nsig].s2 = s2; g_nsig++;
    }
    Log("DRAW novo tipo: %s | prims=%u verts=%u | PS sha256=%016llX familia=%s catalogo=%s | estagio1=%s%s%s",
        K_NAME[kind], prims, verts, ph, pe ? FAM_NAME[pe->fam] : "?", pe && pe->inCatalog ? "sim" : "nao",
        TC_NAME[t1cls], kind == K_ROSTO ? " | estagio2(oclusao)=" : "", kind == K_ROSTO ? TC_NAME[s2] : "");
}

/* o dispositivo usa as mesmas funcoes do d3d9 que o auxiliar? (cada um tem vtable propria) */
static BOOL DeviceOk(IDirect3DDevice9 *dev)
{
    void **vt = *(void ***)dev;
    int i;
    char m1[64], m2[64];
    for (i = 0; i < g_ndevs; i++)
        if (g_devs[i].dev == dev && g_devs[i].vtbl == vt) return g_devs[i].ok;
    i = g_ndevs < 16 ? g_ndevs++ : 15;
    g_devs[i].dev = dev;
    g_devs[i].vtbl = vt;
    g_devs[i].ok = vt[SLOT_GETTEX] == (void *)P_GetTexture && vt[SLOT_GETPS] == (void *)P_GetPixelShader &&
                   vt[SLOT_SETTEX] == (void *)P_SetTexture && vt[SLOT_CREATETEX] == (void *)P_CreateTexture &&
                   vt[SLOT_GETSS] == (void *)P_GetSamplerState && vt[SLOT_SETPSC] == (void *)P_SetPSConstF &&
                   vt[SLOT_GETPSC] == (void *)P_GetPSConstF;
    Log("DISPOSITIVO observado 0x%p (vtable 0x%p): GetTexture=0x%p (%s) GetPixelShader=0x%p (%s) -> %s", dev, vt,
        vt[SLOT_GETTEX], ModuleOf(vt[SLOT_GETTEX], m1, sizeof m1), vt[SLOT_GETPS],
        ModuleOf(vt[SLOT_GETPS], m2, sizeof m2),
        g_devs[i].ok ? "mesmas funcoes do d3d9: analisado" : "funcoes diferentes: NAO analisado");
    return g_devs[i].ok;
}

/* retorna o tipo reconhecido (K_*) ou -1 */
static int Analyze(IDirect3DDevice9 *dev, UINT verts, UINT prims)
{
    IDirect3DBaseTexture9 *t1 = NULL, *t2 = NULL;
    IDirect3DPixelShader9 *ps = NULL;
    PsEntry *pe = NULL;
    int c1, c2 = TC_NONE, fam, kind = -1;

    if (!DeviceOk(dev)) { g_devSkipped++; return -1; }
    g_draws++;
    if (FAILED(P_GetPixelShader(dev, &ps)) || !ps) return -1;
    pe = ClassifyPs(ps);
    fam = pe ? pe->fam : FAM_OTHER;
    if (P_GetTexture(dev, 1, &t1) != D3D_OK) t1 = NULL;
    c1 = ClassifyTexture(t1);
    if (c1 == TC_FACE && fam == FAM_PELE) {
        kind = K_ROSTO;
        if (P_GetTexture(dev, 2, &t2) != D3D_OK) t2 = NULL;
        c2 = ClassifyTexture(t2);
        g_lastS2 = c2;
    }
    else if (c1 == TC_EYE && fam == FAM_OLHO) { kind = K_OLHO; g_lastPsInCatalog = pe && pe->inCatalog; }
    else if (fam == FAM_OLHO) kind = K_OLHO_OUTRO;
    else if (fam == FAM_PELE) kind = K_PELE_OUTRA;
    else if (c1 == TC_FACE) kind = K_ROSTO_SHADER_FORA;
    else if (c1 == TC_EYE) kind = K_OLHO_SHADER_FORA;
    if (kind >= 0) {
        g_cnt[kind]++;
        RecordSig(kind, pe, prims, verts, c2, c1);
    }
    ReleaseTex(t2);
    ReleaseTex(t1);
    ReleasePs(ps);
    return kind;
}

/* ------------------------------------------------ origem de cada draw
 * O desvio fica ABAIXO do ReShade: por ele passam os draws do jogo (encaminhados pelo wrapper
 * do ReShade) e os draws proprios do ReShade (overlay/efeitos que usem DrawIndexedPrimitive).
 * Cada ponto de chamada (endereco de retorno) e classificado UMA vez, com uma leitura da pilha:
 *  - chamador fora de um d3d9.dll wrapper            -> direto (ex.: d3dretrace nos replays)
 *  - chamador no wrapper, quadro seguinte fora dele  -> jogo encaminhado pelo ReShade
 *  - chamador no wrapper, quadro seguinte nele       -> interno do ReShade
 * A leitura da pilha e uma heuristica (depende de frame pointers); por isso o log tambem lista
 * cada ponto de chamada com as suas contagens, para conferencia.
 */
enum { O_DIRETO, O_ENCAMINHADO, O_RESHADE, O_INDET };
static const char *O_NAME[] = {"direto (sem wrapper)", "jogo encaminhado pelo ReShade",
                               "interno do ReShade (overlay/efeitos)", "ReShade, origem indeterminada"};
typedef struct { void *ret; int origin; char mod[64]; DWORD rva; LONGLONG draws, recog; } Site;
#define MAX_SITES 64
static Site g_sites[MAX_SITES];
static int g_nsites;
static LONGLONG g_siteOverflow;
static int g_alertReshade;

static HMODULE ModuleHandleOf(const void *p)
{
    HMODULE m = NULL;
    if (!p || !GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                  (LPCSTR)p, &m)) return NULL;
    return m;
}

static Site *SiteOf(void *ret)
{
    Site *s;
    HMODULE m, m2;
    void *fr[32];
    USHORT n, j;
    int i;
    char next[64] = "-", full[MAX_PATH] = "?";
    BOOL wrapper;
    for (i = 0; i < g_nsites; i++) if (g_sites[i].ret == ret) return &g_sites[i];
    if (g_nsites >= MAX_SITES) { g_siteOverflow++; return NULL; }
    s = &g_sites[g_nsites++];
    s->ret = ret;
    m = ModuleHandleOf(ret);
    ModuleOf(ret, s->mod, sizeof s->mod);
    s->rva = m ? (DWORD)((BYTE *)ret - (BYTE *)m) : 0;
    if (m) GetModuleFileNameA(m, full, MAX_PATH);
    wrapper = m && (BYTE *)m != g_pe.modBase && _stricmp(s->mod, "d3d9.dll") == 0;
    if (!wrapper) s->origin = O_DIRETO;
    else {
        s->origin = O_INDET;
        n = RtlCaptureStackBackTrace(0, 32, fr, NULL);
        for (j = 0; j < n; j++) if (fr[j] == ret) break;
        if (j + 1 < n) {
            m2 = ModuleHandleOf(fr[j + 1]);
            ModuleOf(fr[j + 1], next, sizeof next);
            s->origin = m2 == m ? O_RESHADE : O_ENCAMINHADO;
        }
    }
    Log("ORIGEM nova #%d: chamada de %s+0x%lX (%s) -> %s (quadro seguinte: %s)", g_nsites, s->mod, s->rva, full,
        O_NAME[s->origin], next);
    return s;
}

static void LogSites(void)
{
    int i;
    LONGLONG rsDraws = 0, rsRecog = 0;
    for (i = 0; i < g_nsites; i++) {
        Site *s = &g_sites[i];
        Log("  origem #%d %s+0x%lX [%s]: draws=%lld reconhecidos_como_Altair=%lld", i + 1, s->mod, s->rva,
            O_NAME[s->origin], s->draws, s->recog);
        if (s->origin == O_RESHADE || s->origin == O_INDET) { rsDraws += s->draws; rsRecog += s->recog; }
    }
    Log("  FILTRO x ReShade: draws internos/indeterminados do ReShade=%lld, reconhecidos como Altair=%lld -> %s%s",
        rsDraws, rsRecog, rsRecog ? "ALERTA: filtro NAO rejeitou todos" : "OK, todos rejeitados",
        g_siteOverflow ? " (tabela de origens cheia: parte nao classificada)" : "");
}

static void CheckIntegrity(void);

static void Summary(void)
{
    int k;
    char line[600];
    int n = 0;
    double avgUs = g_draws ? (double)g_qpcAnalysis * 1e6 / g_qpcFreq / g_draws : 0;
    double maxUs = (double)g_qpcMax * 1e6 / g_qpcFreq;
    for (k = 0; k < K_COUNT; k++) {
        g_cntTotal[k] += g_cnt[k];
        n += sprintf_s(line + n, sizeof line - n, " %s=%lld", K_NAME[k], g_cnt[k]);
        g_cnt[k] = 0;
    }
    g_drawsTotal += g_draws;
    Log("RESUMO %ds: draws=%lld%s | analise media=%.2fus max=%.1fus | falhas=%lld disputas=%lld disp_ignorados=%lld",
        g_summarySec, g_draws, line, avgUs, maxUs, g_faults, g_skips, g_devSkipped);
    g_draws = 0; g_qpcAnalysis = 0; g_qpcMax = 0;
    g_fxAppliedTotal += g_fxApplied;
    Log("EFEITO (%s%s): %s | aplicados=%lld (especular mascarado=%lld) restauracoes_conferidas=%lld divergencias=%lld |"
        " nao aplicados: efeito_desligado=%lld s2_inesperada=%lld origem_nao_jogo=%lld s4_diferente_de_s1=%lld",
        g_faceMode ? "mascara v3" : "uniforme", g_maskSpec ? " + especular" : "", g_effectOn ? "LIGADO" : "desligado",
        g_fxApplied, g_fxSpecApplied, g_fxRestoredOk, g_fxRestoreMismatch, g_fxSkipOff, g_fxSkipS2, g_fxSkipOrigin,
        g_fxSpecSkip);
    g_fxApplied = g_fxSpecApplied = g_fxRestoredOk = g_fxSkipOff = g_fxSkipS2 = g_fxSkipOrigin = g_fxSpecSkip = 0;
    Log("OLHOS (fator %.2f): aplicados=%lld restauracoes_conferidas=%lld divergencias=%lld | nao aplicados: PS_fora_do_catalogo=%lld",
        g_eyeFactor, g_eyApplied, g_eyRestoredOk, g_eyMismatch, g_eySkipCatalog);
    g_eyApplied = g_eyRestoredOk = g_eySkipCatalog = 0;
    Log("ORIGENS (acumulado):");
    LogSites();
    CheckIntegrity();
}

/* ------------------------------------------------ efeito: texturas do rosto
 * Estagio 2 (Operator15, oclusao): o PS multiplica o albedo por s2.x ANTES de toda a iluminacao difusa
 * (sol, ambiente, luzes pontuais). Estagio 4 (SpecularMap): no rosto de Altair e a PROPRIA textura
 * diffuse (s4 == s1, canal x, UV * c130 = 1), e o especular NAO passa pela oclusao. Para a sombra ficar
 * fixa sob sol forte, o especular tambem e mascarado: s4 recebe uma copia do diffuse com R,G,B * mascara,
 * gerada em memoria a partir da textura do proprio jogo (nenhum dado do jogo e distribuido com o mod).
 */
#include "mask_v3.h"

static BYTE LinearToSrgb8(double v)
{
    double s = v <= 0.0031308 ? v * 12.92 : 1.055 * pow(v, 1.0 / 2.4) - 0.055;
    return (BYTE)(s * 255.0 + 0.5);
}

static void LogSampler(IDirect3DDevice9 *dev, DWORD stage, DWORD *srgbOut)
{
    static const struct { D3DSAMPLERSTATETYPE t; const char *n; } ss[] = {
        {D3DSAMP_ADDRESSU, "ADDRESSU"}, {D3DSAMP_ADDRESSV, "ADDRESSV"}, {D3DSAMP_MAGFILTER, "MAGFILTER"},
        {D3DSAMP_MINFILTER, "MINFILTER"}, {D3DSAMP_MIPFILTER, "MIPFILTER"}, {D3DSAMP_MAXMIPLEVEL, "MAXMIPLEVEL"},
        {D3DSAMP_MAXANISOTROPY, "MAXANISOTROPY"}, {D3DSAMP_SRGBTEXTURE, "SRGBTEXTURE"}};
    char line[400];
    int i, n = 0;
    DWORD v;
    for (i = 0; i < (int)(sizeof ss / sizeof ss[0]); i++) {
        v = 0xFFFFFFFF;
        P_GetSamplerState(dev, stage, ss[i].t, &v);
        if (ss[i].t == D3DSAMP_SRGBTEXTURE && srgbOut) *srgbOut = v;
        n += sprintf_s(line + n, sizeof line - n, " %s=%lu", ss[i].n, v);
    }
    Log("Estagio %lu do rosto (amostrador, somente leitura):%s", stage, line);
}

/* preenche todos os niveis de uma textura A8R8G8B8 a partir do nivel 0 (img, size x size), media 2x2 */
static BOOL FillMips(IDirect3DTexture9 *t, DWORD *img, UINT size, UINT levels)
{
    UINT lv, x, y, s = size;
    D3DLOCKED_RECT lr;
    for (lv = 0; lv < levels; lv++) {
        if (FAILED(P_TexLockRect(t, lv, &lr, NULL, 0))) return FALSE;
        for (y = 0; y < s; y++) memcpy((BYTE *)lr.pBits + y * lr.Pitch, img + y * s, s * 4);
        P_TexUnlockRect(t, lv);
        if (s == 1) break;
        for (y = 0; y < s / 2; y++)
            for (x = 0; x < s / 2; x++) {
                DWORD p[4], o = 0;
                int k, c;
                p[0] = img[(2 * y) * s + 2 * x]; p[1] = img[(2 * y) * s + 2 * x + 1];
                p[2] = img[(2 * y + 1) * s + 2 * x]; p[3] = img[(2 * y + 1) * s + 2 * x + 1];
                for (c = 0; c < 32; c += 8) {
                    DWORD sum = 2;
                    for (k = 0; k < 4; k++) sum += (p[k] >> c) & 0xFF;
                    o |= (sum / 4) << c;
                }
                img[y * (s / 2) + x] = o; /* in-place: escreve sempre atras do que ainda sera lido */
            }
        s /= 2;
    }
    return TRUE;
}

static IDirect3DTexture9 *NewTex(IDirect3DDevice9 *dev, UINT size, UINT levels, const char *what)
{
    IDirect3DTexture9 *t = NULL;
    HRESULT hr = P_CreateTexture(dev, size, size, levels, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &t, NULL);
    if (FAILED(hr) || !t || *(void ***)t != g_texVtbl) {
        Log("ERRO: textura %s nao criada (0x%08lX).", what, hr);
        return NULL;
    }
    return t;
}

static UINT LevelsFor(UINT size) { UINT n = 1; while (size > 1) { size /= 2; n++; } return n; }

/* textura de oclusao (estagio 2): mascara v3 512x512 com mipmaps, ou uniforme 16x16 (modo do passo 1) */
static IDirect3DTexture9 *BuildOcclusion(IDirect3DDevice9 *dev, DWORD srgb)
{
    IDirect3DTexture9 *t;
    DWORD *img;
    UINT i, size = g_faceMode ? MASK_SIZE : 16, levels = g_faceMode ? LevelsFor(MASK_SIZE) : 1;
    if (srgb == 1 && g_faceMode) { Log("ERRO: estagio 2 em sRGB; a mascara foi feita para leitura linear."); return NULL; }
    img = (DWORD *)HeapAlloc(GetProcessHeap(), 0, size * size * 4);
    if (!img) return NULL;
    for (i = 0; i < size * size; i++) {
        BYTE v = g_faceMode ? g_maskV3[i]
                            : (srgb == 1 ? LinearToSrgb8(g_faceFactor) : (BYTE)(g_faceFactor * 255.0 + 0.5));
        img[i] = 0xFF000000u | (DWORD)v << 16 | (DWORD)v << 8 | v;
    }
    t = NewTex(dev, size, levels, "de oclusao");
    if (t && !FillMips(t, img, size, levels)) { P_TexRelease(t); t = NULL; Log("ERRO: preenchimento da oclusao."); }
    HeapFree(GetProcessHeap(), 0, img);
    if (t) Log("Textura de oclusao criada: 0x%p, %ux%u A8R8G8B8 gerenciada, %u niveis (%s)", t, size, size, levels,
               g_faceMode ? "mascara v3" : "uniforme");
    return t;
}

/* DXT1 -> A8R8G8B8 */
static DWORD Rgb565(WORD c)
{
    DWORD r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
    return 0xFF000000u | ((r << 3 | r >> 2) << 16) | ((g << 2 | g >> 4) << 8) | (b << 3 | b >> 2);
}
static DWORD Mix(DWORD a, DWORD b, int wa, int wb, int div)
{
    DWORD o = 0xFF000000u;
    int c;
    for (c = 0; c < 24; c += 8) o |= (DWORD)(((int)((a >> c) & 0xFF) * wa + (int)((b >> c) & 0xFF) * wb + div / 2) / div) << c;
    return o;
}
static void DecodeDxt1(const BYTE *src, UINT pitch, UINT w, UINT h, DWORD *out)
{
    UINT bx, by, x, y;
    for (by = 0; by < h / 4; by++)
        for (bx = 0; bx < w / 4; bx++) {
            const BYTE *b = src + by * pitch + bx * 8;
            WORD c0 = (WORD)(b[0] | b[1] << 8), c1 = (WORD)(b[2] | b[3] << 8);
            DWORD pal[4], bits = (DWORD)b[4] | (DWORD)b[5] << 8 | (DWORD)b[6] << 16 | (DWORD)b[7] << 24;
            pal[0] = Rgb565(c0); pal[1] = Rgb565(c1);
            if (c0 > c1) { pal[2] = Mix(pal[0], pal[1], 2, 1, 3); pal[3] = Mix(pal[0], pal[1], 1, 2, 3); }
            else { pal[2] = Mix(pal[0], pal[1], 1, 1, 2); pal[3] = 0; }
            for (y = 0; y < 4; y++)
                for (x = 0; x < 4; x++)
                    out[(by * 4 + y) * w + bx * 4 + x] = pal[(bits >> (2 * (y * 4 + x))) & 3];
        }
}

/* especular mascarado (estagio 4): copia do diffuse do rosto com R,G,B * mascara */
static IDirect3DTexture9 *BuildSpecular(IDirect3DDevice9 *dev, IDirect3DTexture9 *diffuse)
{
    IDirect3DTexture9 *t = NULL;
    D3DSURFACE_DESC d;
    D3DLOCKED_RECT lr;
    DWORD *img;
    UINT i, levels = LevelsFor(MASK_SIZE);
    if (FAILED(P_TexGetLevelDesc(diffuse, 0, &d)) || d.Width != MASK_SIZE || d.Height != MASK_SIZE ||
        d.Format != D3DFMT_DXT1) { Log("ERRO: diffuse do rosto com formato inesperado."); return NULL; }
    img = (DWORD *)HeapAlloc(GetProcessHeap(), 0, MASK_SIZE * MASK_SIZE * 4);
    if (!img) return NULL;
    if (FAILED(P_TexLockRect(diffuse, 0, &lr, NULL, D3DLOCK_READONLY))) { HeapFree(GetProcessHeap(), 0, img); return NULL; }
    DecodeDxt1((const BYTE *)lr.pBits, (UINT)lr.Pitch, MASK_SIZE, MASK_SIZE, img);
    P_TexUnlockRect(diffuse, 0);
    for (i = 0; i < MASK_SIZE * MASK_SIZE; i++) img[i] = Mix(img[i], 0, g_maskV3[i], 0, 255);
    t = NewTex(dev, MASK_SIZE, levels, "de especular");
    if (t && !FillMips(t, img, MASK_SIZE, levels)) { P_TexRelease(t); t = NULL; Log("ERRO: preenchimento do especular."); }
    HeapFree(GetProcessHeap(), 0, img);
    if (t) Log("Textura de especular mascarado criada: 0x%p, 512x512 A8R8G8B8 gerenciada, %u niveis", t, levels);
    return t;
}

static DevFx *FxFor(IDirect3DDevice9 *dev)
{
    int i;
    DevFx *fx;
    DWORD srgb2 = 0, srgb4 = 0;
    LARGE_INTEGER a, b;
    for (i = 0; i < g_nfx; i++) if (g_fx[i].dev == dev) return g_fx[i].failed ? NULL : &g_fx[i];
    if (g_nfx >= 8) return NULL;
    fx = &g_fx[g_nfx++];
    fx->dev = dev;
    QueryPerformanceCounter(&a);
    LogSampler(dev, 2, &srgb2);
    LogSampler(dev, 4, &srgb4);
    fx->occTex = BuildOcclusion(dev, srgb2);
    if (!fx->occTex) { fx->failed = 1; Log("Efeito desativado neste dispositivo."); return NULL; }
    if (g_maskSpec && srgb4 == 1) { fx->specFailed = 1; Log("AVISO: estagio 4 em sRGB; especular NAO sera mascarado."); }
    QueryPerformanceCounter(&b);
    Log("Texturas do efeito prontas no dispositivo 0x%p em %.1f ms", dev, (double)(b.QuadPart - a.QuadPart) * 1e3 / g_qpcFreq);
    return fx;
}

typedef struct { int n; DWORD stage[2]; IDirect3DBaseTexture9 *saved[2]; } SwapSet;

static BOOL SwapStage(IDirect3DDevice9 *dev, SwapSet *sw, DWORD stage, IDirect3DTexture9 *ours)
{
    IDirect3DBaseTexture9 *old = NULL;
    if (P_GetTexture(dev, stage, &old) != D3D_OK) return FALSE;
    if (FAILED(P_SetTexture(dev, stage, (IDirect3DBaseTexture9 *)ours))) { ReleaseTex(old); return FALSE; }
    sw->stage[sw->n] = stage;
    sw->saved[sw->n] = old;
    sw->n++;
    return TRUE;
}

/* troca os estagios (guardando os originais com referencia); 1 = algo trocado */
static int ApplyFace(IDirect3DDevice9 *dev, SwapSet *sw)
{
    DevFx *fx;
    IDirect3DBaseTexture9 *t1 = NULL, *t4 = NULL;
    sw->n = 0;
    if (g_lastS2 != TC_WHITE) { g_fxSkipS2++; return 0; } /* so substitui a oclusao neutra conhecida */
    fx = FxFor(dev);
    if (!fx) return 0;
    if (g_faceMode && g_maskSpec && !fx->specFailed) {
        if (P_GetTexture(dev, 1, &t1) != D3D_OK) t1 = NULL;
        if (P_GetTexture(dev, 4, &t4) != D3D_OK) t4 = NULL;
        if (t1 && t1 == t4) {
            if (!fx->specTex || fx->specFrom != (void *)t1) { /* (re)gera se o diffuse do rosto mudou de objeto */
                if (fx->specTex) P_TexRelease(fx->specTex);
                fx->specTex = BuildSpecular(dev, (IDirect3DTexture9 *)t1);
                fx->specFrom = t1;
                if (!fx->specTex) fx->specFailed = 1;
            }
        } else g_fxSpecSkip++;
    }
    if (!SwapStage(dev, sw, 2, fx->occTex)) { ReleaseTex(t1); ReleaseTex(t4); return 0; }
    if (t1 && t1 == t4 && fx->specTex && SwapStage(dev, sw, 4, fx->specTex)) g_fxSpecApplied++;
    ReleaseTex(t1);
    ReleaseTex(t4);
    return 1;
}

/* recoloca as texturas originais (ordem inversa) e confere com GetTexture que o estado e exatamente o de antes */
static void RestoreFace(IDirect3DDevice9 *dev, SwapSet *sw)
{
    int i;
    for (i = sw->n - 1; i >= 0; i--) {
        IDirect3DBaseTexture9 *now = NULL, *saved = sw->saved[i];
        HRESULT hr = P_SetTexture(dev, sw->stage[i], saved);
        if (P_GetTexture(dev, sw->stage[i], &now) != D3D_OK) now = NULL;
        if (SUCCEEDED(hr) && now == saved) g_fxRestoredOk++;
        else {
            g_fxRestoreMismatch++;
            Log("CONFLITO: restauracao do estagio %lu divergiu (hr=0x%08lX, esperado 0x%p, atual 0x%p). Efeito DESLIGADO.",
                sw->stage[i], hr, saved, now);
            g_effectOn = 0;
        }
        ReleaseTex(now);
        ReleaseTex(saved);
    }
    sw->n = 0;
}
/* ------------------------------------------------ efeito: olhos (passo 3)
 * Em todas as 32 variantes do PS de olho do catalogo (conferido na analise do bytecode durante o desenvolvimento),
 * c16 (g_FogColor) e c17 (g_FogParams) so sao usados na neblina final:
 *     oC0.xyz = cor + sat((dist - c17.x) * c17.y) * c17.z * (c16 - cor)
 * onde "cor" ja inclui o reflexo do cubemap e o brilho especular. Com c16 = 0 e c17 = (-1000, 1, 1 - f)
 * o olho inteiro sai multiplicado por f. O draw NAO e pulado (nao abre buraco no rosto).
 * As constantes originais sao lidas antes e regravadas logo apos o draw, com conferencia bit a bit.
 */
typedef struct { int active; float saved[8]; } EyeSave;

static int ApplyEyes(IDirect3DDevice9 *dev, EyeSave *e)
{
    float v[8];
    e->active = 0;
    if (FAILED(P_GetPSConstF(dev, 16, e->saved, 2))) return 0;
    v[0] = v[1] = v[2] = v[3] = 0.0f;                                  /* c16: cor da neblina = preto */
    v[4] = -1000.0f; v[5] = 1.0f; v[6] = (float)(1.0 - g_eyeFactor);  /* c17: neblina total = 1 - f */
    v[7] = e->saved[7];                                                 /* c17.w nao e usado: mantem */
    if (FAILED(P_SetPSConstF(dev, 16, v, 2))) return 0;
    e->active = 1;
    return 1;
}

static void RestoreEyes(IDirect3DDevice9 *dev, EyeSave *e)
{
    float now[8];
    HRESULT hr = P_SetPSConstF(dev, 16, e->saved, 2);
    e->active = 0;
    if (SUCCEEDED(hr) && SUCCEEDED(P_GetPSConstF(dev, 16, now, 2)) && memcmp(now, e->saved, sizeof now) == 0)
        g_eyRestoredOk++;
    else {
        g_eyMismatch++;
        Log("CONFLITO: restauracao de c16/c17 divergiu (hr=0x%08lX). Efeito DESLIGADO.", hr);
        g_effectOn = 0;
    }
}
static HRESULT STDMETHODCALLTYPE Hook_DIP(IDirect3DDevice9 *dev, D3DPRIMITIVETYPE type, INT base, UINT minIdx,
                                         UINT numV, UINT start, UINT prims)
{
    SwapSet sw = {0};
    EyeSave eye = {0};
    volatile int applied = 0;
    HRESULT hr;
    if (g_analysis) {
        LARGE_INTEGER a, b;
        void *ret = _ReturnAddress(); /* entramos por salto: e o endereco de retorno de quem chamou o DIP */
        QueryPerformanceCounter(&a);
        if (TryEnterCriticalSection(&g_cacheLock)) {
            __try {
                Site *s = SiteOf(ret);
                int kind = Analyze(dev, numV, prims);
                if (kind == K_OLHO && g_effectOn && s && (s->origin == O_ENCAMINHADO || s->origin == O_DIRETO)) {
                    if (!g_lastPsInCatalog) g_eySkipCatalog++;
                    else if (ApplyEyes(dev, &eye)) g_eyApplied++;
                }
                if (kind == K_ROSTO) {
                    if (!g_effectOn) g_fxSkipOff++;
                    else if (!s || (s->origin != O_ENCAMINHADO && s->origin != O_DIRETO)) g_fxSkipOrigin++;
                    else if (ApplyFace(dev, &sw)) { applied = 1; g_fxApplied++; }
                }
                if (s) {
                    s->draws++;
                    if (kind == K_ROSTO || kind == K_OLHO) {
                        s->recog++;
                        if ((s->origin == O_RESHADE || s->origin == O_INDET) && !g_alertReshade) {
                            g_alertReshade = 1;
                            Log("ALERTA: draw de origem %s reconhecido como %s", O_NAME[s->origin], K_NAME[kind]);
                        }
                    }
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                g_faults++;
                Log("FALHA na analise (excecao 0x%08lX). Analise %s.", GetExceptionCode(),
                    g_faults >= 3 ? "DESATIVADA (o jogo segue sem o plugin analisar)" : "continua");
                if (g_faults >= 3) g_analysis = 0;
                if (eye.active) RestoreEyes(dev, &eye);
                if (sw.n) { RestoreFace(dev, &sw); applied = 0; } /* nunca deixa o estado trocado */
            }
            QueryPerformanceCounter(&b);
            g_qpcAnalysis += b.QuadPart - a.QuadPart;
            if (b.QuadPart - a.QuadPart > g_qpcMax) g_qpcMax = b.QuadPart - a.QuadPart;
            if (b.QuadPart - g_qpcLastSummary > (LONGLONG)g_summarySec * g_qpcFreq) {
                g_qpcLastSummary = b.QuadPart;
                Summary();
            }
            LeaveCriticalSection(&g_cacheLock);
        } else {
            g_skips++;
        }
    }
    hr = g_origDIP(dev, type, base, minIdx, numV, start, prims);
    if (eye.active) RestoreEyes(dev, &eye);
    if (sw.n) RestoreFace(dev, &sw); /* imediatamente apos o draw: estado exato de antes */
    return hr;
}

/* ------------------------------------------------ tecla liga/desliga */
static DWORD WINAPI KeyThread(LPVOID unused)
{
    int prev = 0, down;
    DWORD pid;
    (void)unused;
    for (;;) {
        Sleep(30);
        down = (GetAsyncKeyState(g_toggleVk) & 0x8000) != 0;
        if (down && !prev) {
            pid = 0;
            GetWindowThreadProcessId(GetForegroundWindow(), &pid);
            if (pid == GetCurrentProcessId()) { /* so com a janela do jogo em primeiro plano */
                g_effectOn = !g_effectOn;
                Log("TECLA: efeito %s", g_effectOn ? "LIGADO" : "DESLIGADO");
            }
        }
        prev = down;
    }
}

/* ------------------------------------------------ integridade / evidencias */
typedef struct { const char *name; void ***vtbl; const int *slot; void *last; } WatchSlot;
static WatchSlot g_watch[] = {
    {"Textura::Release", &g_texVtbl, &SLOT_TEX_RELEASE, NULL},
    {"Textura::GetLevelDesc", &g_texVtbl, &SLOT_TEX_DESC, NULL},
    {"Textura::LockRect", &g_texVtbl, &SLOT_TEX_LOCK, NULL},
    {"Textura::UnlockRect", &g_texVtbl, &SLOT_TEX_UNLOCK, NULL},
    {"PixelShader::Release", &g_psVtbl, &SLOT_PS_RELEASE, NULL},
    {"PixelShader::GetFunction", &g_psVtbl, &SLOT_PS_GETFUNC, NULL},
};

static BYTE g_patchExpected[7];

static void CheckIntegrity(void)
{
    size_t i;
    char m1[64], m2[64];
    if (g_dipFn && memcmp(g_dipFn - 5, g_patchExpected, 7) != 0 && g_analysis) {
        Log("CONFLITO: o desvio em DrawIndexedPrimitive foi alterado por outro modulo. Analise interrompida.");
        g_analysis = 0;
    }
    for (i = 0; i < sizeof g_watch / sizeof g_watch[0]; i++) {
        void **slotAddr = &(*g_watch[i].vtbl)[*g_watch[i].slot];
        void *cur = *slotAddr;
        void *orig = Pe_PristineSlot(&g_pe, slotAddr);
        if (cur == g_watch[i].last) continue;
        g_watch[i].last = cur;
        if (cur == orig)
            Log("VTABLE %-26s -> 0x%p em %s (intacto)", g_watch[i].name, cur, ModuleOf(cur, m1, sizeof m1));
        else
            Log("VTABLE %-26s -> 0x%p em %s (trocado por outro modulo; original 0x%p em %s: o plugin usa o original)",
                g_watch[i].name, cur, ModuleOf(cur, m1, sizeof m1), orig, ModuleOf(orig, m2, sizeof m2));
    }
}

/* ------------------------------------------------------------- iniciacao */
static BOOL EarlyInit(void);

static BOOL ResolveStatic(void **vtbl, int slot, const char *name, void **outPristine)
{
    char m1[64], m2[64];
    void *cur = vtbl[slot];
    void *orig = Pe_PristineSlot(&g_pe, &vtbl[slot]);
    *outPristine = orig;
    if (!orig || !Pe_Contains(&g_pe, orig)) {
        Log("ERRO: original de fabrica de %s nao resolvido", name);
        return FALSE;
    }
    Log("  %-28s atual=0x%p (%s) fabrica=0x%p (%s) %s", name, cur, ModuleOf(cur, m1, sizeof m1), orig,
        ModuleOf(orig, m2, sizeof m2), cur == orig ? "intacto" : "trocado por outro modulo");
    return TRUE;
}

/* desvio hot-patch: E9 rel32 nos 5 bytes livres antes da funcao + EB F9 no lugar do mov edi,edi */
static BOOL InstallHotpatch(BYTE *fn)
{
    static const BYTE kPad5[5] = {0xCC, 0xCC, 0xCC, 0xCC, 0xCC};
    static const BYTE kNop5[5] = {0x90, 0x90, 0x90, 0x90, 0x90};
    char mem[64], disk[64];
    DWORD old;
    if (!Pe_CodeIntact(&g_pe, fn - 5, 10, mem, disk)) {
        Log("CONFLITO: bytes em DrawIndexedPrimitive diferentes do arquivo (memoria %s| arquivo %s). Nenhum desvio"
            " instalado.", mem, disk);
        return FALSE;
    }
    if ((memcmp(fn - 5, kPad5, 5) != 0 && memcmp(fn - 5, kNop5, 5) != 0) || fn[0] != 0x8B || fn[1] != 0xFF) {
        Log("ERRO: DrawIndexedPrimitive sem o formato hot-patch esperado (%s). Nenhum desvio instalado.", mem);
        return FALSE;
    }
    Log("DrawIndexedPrimitive em 0x%p: bytes [-5..+5] %s= arquivo; formato hot-patch confirmado", fn, mem);
    g_origDIP = (PFN_DIP)(fn + 2);
    g_patchExpected[0] = 0xE9;
    *(DWORD *)(g_patchExpected + 1) = (DWORD)((BYTE *)Hook_DIP - fn);
    g_patchExpected[5] = 0xEB;
    g_patchExpected[6] = 0xF9;
    if (!VirtualProtect(fn - 5, 7, PAGE_EXECUTE_READWRITE, &old)) {
        Log("ERRO: VirtualProtect (%lu). Nenhum desvio instalado.", GetLastError());
        return FALSE;
    }
    memcpy(fn - 5, g_patchExpected, 5);                                   /* bytes livres: ninguem os executa */
    {
        SHORT jmpShort;                                                 /* EB F9 = jmp -7 (ate fn-5) */
        memcpy(&jmpShort, g_patchExpected + 5, 2);
        InterlockedExchange16((SHORT volatile *)fn, jmpShort);          /* troca atomica de 2 bytes */
    }
    VirtualProtect(fn - 5, 7, old, &old);
    FlushInstructionCache(GetCurrentProcess(), fn - 5, 7);
    g_dipFn = fn;
    return TRUE;
}

static DWORD WINAPI InitThread(LPVOID unused)
{
    HWND hwnd = NULL;
    D3DPRESENT_PARAMETERS pp;
    IDirect3DDevice9 *dev = NULL;
    IDirect3DTexture9 *tex = NULL;
    IDirect3DPixelShader9 *ps = NULL;
    static const DWORD psCode[] = {0xFFFF0200, 0x02000001, 0x800F0800, 0xA0E40000, 0x0000FFFF}; /* ps_2_0: mov oC0, c0 */
    HRESULT hr;
    void **devVt;
    void *pRel, *pDesc, *pCount, *pLock, *pUnlock, *pPsRel, *pGetFn;
    BOOL ok = FALSE;
    LARGE_INTEGER f, now;
    char m1[64], m2[64], m3[64];
    (void)unused;

    if (!EarlyInit()) { Log("Plugin INATIVO (nenhum desvio instalado)."); return 0; }
    if (BCryptOpenAlgorithmProvider(&g_sha, BCRYPT_SHA256_ALGORITHM, NULL, 0) != 0) {
        Log("ERRO: SHA-256 indisponivel (BCrypt). Plugin inativo.");
        return 0;
    }
    /* janela oculta de classe pre-definida do sistema ("STATIC"): sem RegisterClass (o ReShade intercepta
       RegisterClass para acompanhar janelas; assim nao lhe apresentamos nenhuma classe nova) */
    hwnd = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1, NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (!hwnd) { Log("ERRO: janela auxiliar (%lu). Plugin inativo.", GetLastError()); return 0; }
    memset(&pp, 0, sizeof pp);
    pp.Windowed = TRUE;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.BackBufferFormat = D3DFMT_UNKNOWN;
    pp.BackBufferWidth = 1;
    pp.BackBufferHeight = 1;
    pp.hDeviceWindow = hwnd;
    pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
    /* mesmas flags que o jogo usa (0x42), para obter as mesmas funcoes de dispositivo */
    /* pelo original de fabrica: nao passa por quem trocou a entrada da vtable (ex.: ReShade) */
    hr = g_createDevice(g_d3d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hwnd,
                        D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE, &pp, &dev);
    if (FAILED(hr)) { Log("ERRO: dispositivo auxiliar nao criado (0x%08lX). Plugin inativo.", hr); goto done; }
    devVt = *(void ***)dev;
    hr = IDirect3DDevice9_CreateTexture(dev, 16, 16, 1, 0, D3DFMT_DXT1, D3DPOOL_MANAGED, &tex, NULL);
    if (FAILED(hr)) { Log("ERRO: textura auxiliar (0x%08lX)", hr); goto done; }
    g_texVtbl = *(void ***)tex;
    hr = IDirect3DDevice9_CreatePixelShader(dev, psCode, &ps);
    if (FAILED(hr)) { Log("ERRO: pixel shader auxiliar (0x%08lX)", hr); goto done; }
    g_psVtbl = *(void ***)ps;
    Log("Dispositivo auxiliar: vtable 0x%p (%s, uma por dispositivo) | DIP 0x%p (%s) | GetTexture 0x%p (%s)", devVt,
        ModuleOf(devVt, m1, sizeof m1), devVt[SLOT_DIP], ModuleOf(devVt[SLOT_DIP], m2, sizeof m2), devVt[SLOT_GETTEX],
        ModuleOf(devVt[SLOT_GETTEX], m3, sizeof m3));
    if (!Pe_Contains(&g_pe, devVt[SLOT_DIP]) || !Pe_Contains(&g_pe, devVt[SLOT_GETTEX]) ||
        !Pe_Contains(&g_pe, devVt[SLOT_GETPS]) || !Pe_Contains(&g_pe, devVt[SLOT_SETTEX]) ||
        !Pe_Contains(&g_pe, devVt[SLOT_CREATETEX]) || !Pe_Contains(&g_pe, devVt[SLOT_GETSS]) || !Pe_Contains(&g_pe, devVt[SLOT_SETPSC]) ||
        !Pe_Contains(&g_pe, devVt[SLOT_GETPSC])) {
        Log("CONFLITO: funcoes do dispositivo real fora do d3d9 do sistema. Plugin inativo.");
        goto done;
    }
    if (!Pe_Contains(&g_pe, g_texVtbl) || !Pe_Contains(&g_pe, g_psVtbl)) {
        Log("ERRO: vtables de textura/shader fora do d3d9 do sistema (textura 0x%p, PS 0x%p). Plugin inativo.",
            g_texVtbl, g_psVtbl);
        goto done;
    }
    Log("Vtables estaticas do d3d9 (atual x original de fabrica lido do arquivo):");
    if (!ResolveStatic(g_texVtbl, SLOT_TEX_RELEASE, "Textura::Release", &pRel) ||
        !ResolveStatic(g_texVtbl, SLOT_TEX_DESC, "Textura::GetLevelDesc", &pDesc) ||
        !ResolveStatic(g_texVtbl, SLOT_TEX_COUNT, "Textura::GetLevelCount", &pCount) ||
        !ResolveStatic(g_texVtbl, SLOT_TEX_LOCK, "Textura::LockRect", &pLock) ||
        !ResolveStatic(g_texVtbl, SLOT_TEX_UNLOCK, "Textura::UnlockRect", &pUnlock) ||
        !ResolveStatic(g_psVtbl, SLOT_PS_RELEASE, "PixelShader::Release", &pPsRel) ||
        !ResolveStatic(g_psVtbl, SLOT_PS_GETFUNC, "PixelShader::GetFunction", &pGetFn))
        goto done;
    P_GetTexture = (PFN_GetTexture)devVt[SLOT_GETTEX];
    P_GetPixelShader = (PFN_GetPixelShader)devVt[SLOT_GETPS];
    P_SetTexture = (PFN_SetTexture)devVt[SLOT_SETTEX];
    P_CreateTexture = (PFN_CreateTexture)devVt[SLOT_CREATETEX];
    P_GetSamplerState = (PFN_GetSamplerState)devVt[SLOT_GETSS];
    P_SetPSConstF = (PFN_PSConstF)devVt[SLOT_SETPSC];
    P_GetPSConstF = (PFN_PSConstF)devVt[SLOT_GETPSC];
    P_TexRelease = (PFN_Release)pRel;
    P_TexGetLevelDesc = (PFN_TexGetLevelDesc)pDesc;
    P_TexGetLevelCount = (PFN_TexGetLevelCount)pCount;
    P_TexLockRect = (PFN_TexLockRect)pLock;
    P_TexUnlockRect = (PFN_TexUnlockRect)pUnlock;
    P_PsRelease = (PFN_Release)pPsRel;
    P_PsGetFunction = (PFN_PsGetFunction)pGetFn;
    g_dipFn = NULL;
    ok = TRUE;
    {
        BYTE *fn = (BYTE *)devVt[SLOT_DIP];
        QueryPerformanceFrequency(&f);
        g_qpcFreq = f.QuadPart;
        QueryPerformanceCounter(&now);
        g_qpcLastSummary = now.QuadPart;
        /* libera os objetos auxiliares antes de desviar (o desvio vale para todos os dispositivos) */
        IDirect3DPixelShader9_Release(ps); ps = NULL;
        IDirect3DTexture9_Release(tex); tex = NULL;
        IDirect3DDevice9_Release(dev); dev = NULL;
        if (!InstallHotpatch(fn)) ok = FALSE;
    }

done:
    if (ps) IDirect3DPixelShader9_Release(ps);
    if (tex) IDirect3DTexture9_Release(tex);
    if (dev) IDirect3DDevice9_Release(dev);
    if (hwnd) DestroyWindow(hwnd);
    if (!ok) { Log("Plugin INATIVO (nenhum desvio instalado)."); return 0; }
    g_analysis = 1;
    Log("Desvio instalado em DrawIndexedPrimitive do d3d9 do sistema. Etapa 3: rosto %s%s; efeito %s;"
        " tecla VK 0x%02X liga/desliga.", g_faceMode ? "com mascara v3" : "uniforme",
        g_faceMode ? (g_maskSpec ? " (difuso + especular)" : " (so difuso)") : "", g_effectOn ? "LIGADO" : "desligado",
        g_toggleVk);
    CloseHandle(CreateThread(NULL, 0, KeyThread, NULL, 0, NULL));
    EnterCriticalSection(&g_cacheLock);
    CheckIntegrity();
    LeaveCriticalSection(&g_cacheLock);
    return 0;
}

static void LogEnvironment(void)
{
    static const char *mods[] = {"d3d9.dll", "dinput8.dll", "ModernFixes.asi", "EaglePatchAC1.asi",
                                 "SubtitleSynchAC1.asi", "AC1MapMarkers.asi"};
    char exe[MAX_PATH], path[MAX_PATH];
    size_t i;
    GetModuleFileNameA(NULL, exe, MAX_PATH);
    Log("%s %s | processo: %s", PLUGIN_NAME, PLUGIN_VERSION, exe);
    for (i = 0; i < sizeof mods / sizeof mods[0]; i++) {
        HMODULE h = GetModuleHandleA(mods[i]);
        if (h && GetModuleFileNameA(h, path, MAX_PATH)) Log("  modulo carregado: %s", path);
        else Log("  modulo nao carregado (ainda): %s", mods[i]);
    }
}

/*
 * Obtem o IDirect3D9 REAL do sistema (roda na thread, fora do loader lock).
 * Se o Direct3DCreate9 do sistema ja tiver sido desviado no prologo (o ReShade desvia as
 * exportacoes do d3d9 do sistema na primeira chamada a uma exportacao dele), o original e
 * reproduzido com um trampolim: os 5 bytes originais (mov edi,edi / push ebp / mov ebp,esp,
 * sem enderecos relativos) + salto para funcao+5. So se o restante for identico ao arquivo.
 */
static BOOL EarlyInit(void)
{
    static const BYTE kHotpatch[5] = {0x8B, 0xFF, 0x55, 0x8B, 0xEC};
    WCHAR sys[MAX_PATH];
    HMODULE h;
    PFN_Direct3DCreate9 create;
    char mem[64], disk[64];
    void *pCreateDev;
    char m1[MAX_PATH];
    const BYTE *fileHead;

    BYTE snapA[16], snapB[16];
    int waited = 0;

    GetSystemDirectoryW(sys, MAX_PATH);
    wcscat_s(sys, MAX_PATH, L"\\d3d9.dll");
    /*
     * NUNCA carregamos o d3d9 do sistema por conta propria: um LoadLibrary nosso faria o ReShade
     * instalar os desvios de exportacao antes da hora (visto no teste ao vivo 1). Esperamos o
     * jogo/ReShade carrega-lo e so entao seguimos.
     */
    while (!(h = GetModuleHandleW(sys))) {
        if (waited >= WAIT_D3D9_SEC * 10) {
            Log("d3d9.dll do sistema nao foi carregado em %d s. Plugin inativo.", WAIT_D3D9_SEC);
            return FALSE;
        }
        Sleep(100);
        waited++;
    }
    Log("d3d9.dll do sistema carregado por outro modulo (esperado %d ms); o plugin nao chamou LoadLibrary",
        waited * 100);
    /* deixa quem o carregou terminar a iniciacao (ex.: ReShade instalando desvios) e exige bytes estaveis */
    create = (PFN_Direct3DCreate9)GetProcAddress(h, "Direct3DCreate9");
    if (!create) { Log("ERRO: Direct3DCreate9 nao encontrado"); return FALSE; }
    memcpy(snapA, create, 16);
    for (;;) {
        Sleep(1000);
        memcpy(snapB, create, 16);
        if (!memcmp(snapA, snapB, 16)) break;
        memcpy(snapA, snapB, 16);
    }
    if (!Pe_Load(&g_pe, h)) { Log("ERRO: leitura do arquivo d3d9.dll do sistema falhou"); return FALSE; }
    GetModuleFileNameA(h, m1, sizeof m1);
    Log("d3d9 do sistema: %s base=0x%p tamanho=0x%lX", m1, g_pe.modBase, g_pe.modSize);
    if (Pe_CodeIntact(&g_pe, create, 16, mem, disk)) {
        Log("Direct3DCreate9 do sistema intacto (%s): chamada direta", mem);
    } else {
        BYTE *stub;
        DWORD old;
        fileHead = Pe_FileAt(&g_pe, (DWORD)((BYTE *)create - g_pe.modBase), 16);
        if (!fileHead || memcmp(fileHead, kHotpatch, 5) != 0 ||
            memcmp((BYTE *)create + 5, fileHead + 5, 11) != 0) {
            Log("CONFLITO: Direct3DCreate9 do sistema alterado alem do prologo (memoria: %s / arquivo: %s)."
                " Plugin inativo.", mem, disk);
            return FALSE;
        }
        stub = (BYTE *)VirtualAlloc(NULL, 16, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!stub) return FALSE;
        memcpy(stub, kHotpatch, 5);
        stub[5] = 0xE9;
        *(DWORD *)(stub + 6) = (DWORD)((BYTE *)create + 5 - (stub + 10));
        VirtualProtect(stub, 16, PAGE_EXECUTE_READ, &old);
        FlushInstructionCache(GetCurrentProcess(), stub, 16);
        Log("Direct3DCreate9 do sistema desviado por outro modulo so no prologo (memoria: %s / arquivo: %s):"
            " original reproduzido via trampolim, sem passar pelo desvio", mem, disk);
        create = (PFN_Direct3DCreate9)stub;
    }
    g_d3d = create(D3D_SDK_VERSION);
    if (!g_d3d) { Log("ERRO: Direct3DCreate9 do sistema falhou"); return FALSE; }
    {
        void **vt = *(void ***)g_d3d;
        void **slot = &vt[SLOT(IDirect3D9Vtbl, CreateDevice)];
        void *fab;
        char m2[64];
        if (!Pe_Contains(&g_pe, vt)) {
            Log("CONFLITO: vtable de IDirect3D9 (0x%p, %s) fora do d3d9 do sistema. Plugin inativo.", vt,
                ModuleOf(vt, m2, sizeof m2));
            return FALSE;
        }
        pCreateDev = *slot;
        fab = Pe_PristineSlot(&g_pe, slot);
        if (!fab || !Pe_Contains(&g_pe, fab)) { Log("ERRO: original de fabrica de CreateDevice nao resolvido"); return FALSE; }
        Log("IDirect3D9::CreateDevice na vtable: atual=0x%p (%s) fabrica=0x%p (%s) -> %s", pCreateDev,
            ModuleOf(pCreateDev, m1, sizeof m1), fab, ModuleOf(fab, m2, sizeof m2),
            pCreateDev == fab ? "intacto" : "entrada trocada por outro modulo; o plugin chamara o original de fabrica");
        /* condicao: o codigo do original tem de estar intacto (sem desvio inline) */
        if (!Pe_CodeIntact(&g_pe, fab, 16, mem, disk)) {
            const BYTE *c = (const BYTE *)fab;
            const BYTE *tgt = NULL;
            __try {
                if (c[0] == 0xE9) tgt = c + 5 + *(const LONG *)(c + 1);                       /* jmp rel32 */
                else if (c[0] == 0xFF && c[1] == 0x25) tgt = **(const BYTE *const *const *)(c + 2); /* jmp [abs] */
                else if (c[0] == 0x68 && c[5] == 0xC3) tgt = *(const BYTE *const *)(c + 1);  /* push/ret */
                else if (c[0] == 0xEB) {                                                       /* jmp curto */
                    const BYTE *s = c + 2 + (signed char)c[1];
                    if (s[0] == 0xE9) tgt = s + 5 + *(const LONG *)(s + 1);
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) { tgt = NULL; }
            Log("CONFLITO: CreateDevice original tem desvio inline (memoria: %s/ arquivo: %s). Destino do desvio:"
                " 0x%p em %s. Plugin inativo.", mem, disk, tgt, tgt ? ModuleOf(tgt, m2, sizeof m2) : "desconhecido");
            return FALSE;
        }
        g_createDevice = (PFN_CreateDevice)fab;
        Log("IDirect3D9 real obtido: vtable=0x%p; codigo do CreateDevice original = arquivo (%s)", vt, mem);
    }
    return TRUE;
}

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID reserved)
{
    char ini[MAX_PATH], logp[MAX_PATH], prev[MAX_PATH], exe[MAX_PATH], only[MAX_PATH], base[MAX_PATH];
    char *slash, *dot;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(self);
        GetModuleFileNameA(self, g_dir, MAX_PATH);
        slash = strrchr(g_dir, '\\');
        if (slash) *slash = 0;
        sprintf_s(ini, sizeof ini, "%s\\%s.ini", g_dir, PLUGIN_NAME);
        /*
         * Processo-alvo: o jogo abre AssassinsCreed_Dx10.exe e AssassinsCreed_Dx9.exe e o carregador
         * de .asi carrega os plugins nos dois. Fora do processo-alvo o plugin nao faz NADA
         * (nem log, nem thread). OnlyProcess=* libera qualquer processo (replays no d3dretrace).
         */
        GetModuleFileNameA(NULL, exe, MAX_PATH);
        slash = strrchr(exe, '\\');
        strcpy_s(base, sizeof base, slash ? slash + 1 : exe);
        GetPrivateProfileStringA(INI_SECTION, "OnlyProcess", "AssassinsCreed_Dx9.exe", only, sizeof only, ini);
        if (strcmp(only, "*") != 0 && _stricmp(only, base) != 0) return TRUE;
        InitializeCriticalSection(&g_logLock);
        InitializeCriticalSection(&g_cacheLock);
        g_enabled = GetPrivateProfileIntA(INI_SECTION, "Enabled", 1, ini);
        g_summarySec = GetPrivateProfileIntA(INI_SECTION, "SummaryIntervalSec", 10, ini);
        g_effectOn = GetPrivateProfileIntA(INI_SECTION, "EffectOnAtStart", 1, ini) ? 1 : 0;
        g_toggleVk = GetPrivateProfileIntA(INI_SECTION, "ToggleKey", VK_F9, ini);
        if (g_toggleVk <= 0 || g_toggleVk > 0xFE) g_toggleVk = VK_F9;
        {
            char fv[32];
            GetPrivateProfileStringA(INI_SECTION, "FaceFactor", "0.50", fv, sizeof fv, ini);
            g_faceFactor = atof(fv);
            if (!(g_faceFactor >= 0.0 && g_faceFactor <= 1.0)) g_faceFactor = 0.50;
            g_faceMode = GetPrivateProfileIntA(INI_SECTION, "FaceMode", 1, ini) ? 1 : 0;
            g_maskSpec = GetPrivateProfileIntA(INI_SECTION, "MaskSpecular", 1, ini) ? 1 : 0;
            GetPrivateProfileStringA(INI_SECTION, "EyeFactor", "0.15", fv, sizeof fv, ini);
            g_eyeFactor = atof(fv);
            if (!(g_eyeFactor >= 0.0 && g_eyeFactor <= 1.0)) g_eyeFactor = 0.15;
        }
        if (g_summarySec < 1) g_summarySec = 1;
        /* log com o nome do processo; se estiver em uso (outra instancia), acrescenta o PID */
        dot = strrchr(base, '.');
        if (dot) *dot = 0;
        sprintf_s(logp, sizeof logp, "%s\\%s_%s.log", g_dir, PLUGIN_NAME, base);
        sprintf_s(prev, sizeof prev, "%s\\%s_%s.prev.log", g_dir, PLUGIN_NAME, base);
        MoveFileExA(logp, prev, MOVEFILE_REPLACE_EXISTING);
        g_log = CreateFileA(logp, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (g_log == INVALID_HANDLE_VALUE) {
            sprintf_s(logp, sizeof logp, "%s\\%s_%s_%lu.log", g_dir, PLUGIN_NAME, base, GetCurrentProcessId());
            g_log = CreateFileA(logp, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        }
        g_active = 1;
        LogEnvironment();
        SLOT_DIP = SLOT(IDirect3DDevice9Vtbl, DrawIndexedPrimitive);
        SLOT_GETTEX = SLOT(IDirect3DDevice9Vtbl, GetTexture);
        SLOT_GETPS = SLOT(IDirect3DDevice9Vtbl, GetPixelShader);
        SLOT_SETTEX = SLOT(IDirect3DDevice9Vtbl, SetTexture);
        SLOT_CREATETEX = SLOT(IDirect3DDevice9Vtbl, CreateTexture);
        SLOT_GETSS = SLOT(IDirect3DDevice9Vtbl, GetSamplerState);
        SLOT_SETPSC = SLOT(IDirect3DDevice9Vtbl, SetPixelShaderConstantF);
        SLOT_GETPSC = SLOT(IDirect3DDevice9Vtbl, GetPixelShaderConstantF);
        SLOT_TEX_RELEASE = SLOT(IDirect3DTexture9Vtbl, Release);
        SLOT_TEX_DESC = SLOT(IDirect3DTexture9Vtbl, GetLevelDesc);
        SLOT_TEX_COUNT = SLOT(IDirect3DTexture9Vtbl, GetLevelCount);
        SLOT_TEX_LOCK = SLOT(IDirect3DTexture9Vtbl, LockRect);
        SLOT_TEX_UNLOCK = SLOT(IDirect3DTexture9Vtbl, UnlockRect);
        SLOT_PS_RELEASE = SLOT(IDirect3DPixelShader9Vtbl, Release);
        SLOT_PS_GETFUNC = SLOT(IDirect3DPixelShader9Vtbl, GetFunction);
        if (!g_enabled) { Log("Desativado pelo .ini (Enabled=0). Nenhum desvio instalado."); return TRUE; }
        /* nada de D3D dentro do DllMain (loader lock): tudo roda na thread */
        CloseHandle(CreateThread(NULL, 0, InitThread, NULL, 0, NULL));
    } else if (reason == DLL_PROCESS_DETACH && g_active) {
        if (reserved == NULL && g_dipFn) { /* descarregamento explicito: desfaz o desvio */
            DWORD old;
            g_analysis = 0;
            if (VirtualProtect(g_dipFn, 2, PAGE_EXECUTE_READWRITE, &old)) {
                static const BYTE kMovEdiEdi[2] = {0x8B, 0xFF};
                SHORT orig2;
                memcpy(&orig2, kMovEdiEdi, 2);
                InterlockedExchange16((SHORT volatile *)g_dipFn, orig2);
                VirtualProtect(g_dipFn, 2, old, &old);
            }
        }
        if (g_drawsTotal || g_draws) {
            Log("Encerrando. draws analisados=%lld. Origens:", g_drawsTotal + g_draws);
            LogSites();
        }
        if (g_log != INVALID_HANDLE_VALUE) CloseHandle(g_log);
    }
    return TRUE;
}
