#include "RSDK/Core/RetroEngine.hpp"
#include "RSDK/Graphics/Vita/VitaGxm.hpp"
#include "RSDK/Dev/CTR/DevTools.hpp"
#include "RSDK/Graphics/Vita/VitaDev.hpp"

#if RETRO_PLATFORM == RETRO_VITA

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <psp2/common_dialog.h>
#include <psp2/display.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/modulemgr.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/shacccg.h>

using namespace RSDK;

namespace
{

enum { DISPLAY_BUFFERS = 3, ARENA_SLOTS = 3 };
const uint32_t kStride       = Gxm::DISPLAY_W;
const size_t kPatcherSize    = 256 * 1024;
const size_t kPatcherUsse    = 256 * 1024;
const size_t kArenaSlotBytes = 6 * 1024 * 1024;

struct DisplayData {
    void *address;
};

bool sReady;
SceGxmContext *sContext;
SceGxmShaderPatcher *sPatcher;
void *sContextHost;
Gxm::Block sVdmRing, sVertexRing, sFragmentRing, sFragmentUsseRing;
Gxm::Block sDisplay[DISPLAY_BUFFERS];
SceGxmColorSurface sSurface[DISPLAY_BUFFERS];
SceGxmSyncObject *sSync[DISPLAY_BUFFERS];
Gxm::Block sDepth;
SceGxmDepthStencilSurface sDepthSurface;
Gxm::Block sPatcherBuffer, sPatcherVertexUsse, sPatcherFragmentUsse;
int sBack  = 0;
int sFront = DISPLAY_BUFFERS - 1;

struct TargetEntry {
    uint32_t w, h;
    SceGxmRenderTarget *target;
};
TargetEntry sTargets[8];
int sTargetCount;

volatile unsigned int *sNotification;
uint32_t sSubmitted;

Gxm::Block sArena[ARENA_SLOTS];
size_t sArenaUsed;
int sArenaSlot;

bool sCompilerTried, sCompilerLoaded;

size_t Alignment(Gxm::Pool pool) { return pool == Gxm::POOL_CDRAM ? 256 * 1024 : 4 * 1024; }

Gxm::Block AllocUsse(size_t size, bool fragment, unsigned *offset, const char *name)
{
    Gxm::Block block;
    block.size = (size + 4095) & ~(size_t)4095;
    block.uid  = sceKernelAllocMemBlock(name, SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, block.size, nullptr);
    if (block.uid < 0) {
        DEV_LOG("gxm: %s: no memory for %u bytes of USSE", name, (unsigned)block.size);
        return Gxm::Block{};
    }
    sceKernelGetMemBlockBase(block.uid, &block.cpu);
    const int rc = fragment ? sceGxmMapFragmentUsseMemory(block.cpu, block.size, offset) : sceGxmMapVertexUsseMemory(block.cpu, block.size, offset);
    if (rc < 0) {
        DEV_LOG("gxm: %s: USSE mapping failed (0x%08x)", name, (unsigned)rc);
        sceKernelFreeMemBlock(block.uid);
        return Gxm::Block{};
    }
    return block;
}

void DisplayCallback(const void *callbackData)
{
    const DisplayData *data = (const DisplayData *)callbackData;
    SceDisplayFrameBuf frame;
    memset(&frame, 0, sizeof(frame));
    frame.size        = sizeof(frame);
    frame.base        = data->address;
    frame.pitch       = kStride;
    frame.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
    frame.width       = Gxm::DISPLAY_W;
    frame.height      = Gxm::DISPLAY_H;
    sceDisplaySetFrameBuf(&frame, SCE_DISPLAY_SETBUF_NEXTFRAME);
    sceDisplayWaitVblankStart();
}

void *PatcherAlloc(void *, SceSize size) { return malloc(size); }
void PatcherFree(void *, void *memory) { free(memory); }

// ---- the shader compiler (the console's own, loaded on demand)

const char *sCompileSource;
SceShaccCgSourceFile sCompileFile;

SceShaccCgSourceFile *CompilerOpenFile(const char *fileName, const SceShaccCgSourceLocation *, const SceShaccCgCompileOptions *, const char **errorString)
{
    if (!sCompileSource) {
        *errorString = "no source";
        return nullptr;
    }
    sCompileFile.fileName = fileName;
    sCompileFile.text     = sCompileSource;
    sCompileFile.size     = (SceUInt32)strlen(sCompileSource);
    return &sCompileFile;
}
void CompilerReleaseFile(const SceShaccCgSourceFile *, const SceShaccCgCompileOptions *) {}
void *CompilerMalloc(unsigned int size) { return malloc(size); }

bool LoadCompiler()
{
    if (sCompilerTried)
        return sCompilerLoaded;
    sCompilerTried     = true;
    const SceUID module = sceKernelLoadStartModule("ur0:data/libshacccg.suprx", 0, nullptr, 0, nullptr, nullptr);
    if (module < 0) {
        DEV_LOG("gxm: the shader compiler ur0:data/libshacccg.suprx did not load (0x%08x)", (unsigned)module);
        return false;
    }
    sceShaccCgSetDefaultAllocator(CompilerMalloc, free);
    DEV_LOG("gxm: shader compiler %s", sceShaccCgGetVersionString());
    sCompilerLoaded = true;
    return true;
}

SceGxmProgram *CompileHere(const char *name, const char *source, bool fragment)
{
    if (!LoadCompiler())
        return nullptr;
    SceShaccCgCallbackList callbacks;
    sceShaccCgInitializeCallbackList(&callbacks, SCE_SHACCCG_TRIVIAL);
    callbacks.openFile    = CompilerOpenFile;
    callbacks.releaseFile = CompilerReleaseFile;
    SceShaccCgCompileOptions options;
    sceShaccCgInitializeCompileOptions(&options);
    options.mainSourceFile    = name;
    options.targetProfile     = fragment ? SCE_SHACCCG_PROFILE_FP : SCE_SHACCCG_PROFILE_VP;
    options.entryFunctionName = "main";
    options.locale            = SCE_SHACCCG_ENGLISH;
    options.useFx             = 1;
    options.optimizationLevel = 3;
    options.useFastmath       = 1;
    options.useFastint        = 1;
    sCompileSource                         = source;
    const SceShaccCgCompileOutput *output = sceShaccCgCompileProgram(&options, &callbacks, 0);
    sCompileSource                         = nullptr;
    if (!output) {
        DEV_LOG("gxm: %s: the compiler gave no output", name);
        return nullptr;
    }
    for (int i = 0; i < output->diagnosticCount; ++i) {
        const SceShaccCgDiagnosticMessage &m = output->diagnostics[i];
        DEV_LOG("gxm: %s:%u: %s: %s", name, m.location ? (unsigned)m.location->lineNumber : 0u,
                m.level == SCE_SHACCCG_DIAGNOSTIC_LEVEL_ERROR ? "error" : m.level == SCE_SHACCCG_DIAGNOSTIC_LEVEL_WARNING ? "warning" : "info", m.message);
    }
    SceGxmProgram *program = nullptr;
    if (output->programData && output->programSize) {
        program = (SceGxmProgram *)malloc(output->programSize);
        if (program) {
            memcpy(program, output->programData, output->programSize);
            if (sceGxmProgramCheck(program) < 0) {
                DEV_LOG("gxm: %s: the compiled program fails sceGxmProgramCheck", name);
                free(program);
                program = nullptr;
            }
        }
    }
    else
        DEV_LOG("gxm: %s: not compiled", name);
    sceShaccCgDestroyCompileOutput(output);
    return program;
}

// SceShaccCg needs far more stack than the main thread may have left: every compile runs on a thread of its own.
struct CompileJob {
    const char *name;
    const char *source;
    bool fragment;
    SceGxmProgram *result;
};

int CompileThread(SceSize, void *argp)
{
    CompileJob *job = *(CompileJob **)argp;
    job->result     = CompileHere(job->name, job->source, job->fragment);
    return 0;
}

SceGxmProgram *Compile(const char *name, const char *source, bool fragment)
{
    CompileJob job        = { name, source, fragment, nullptr };
    CompileJob *jobPtr    = &job;
    const SceUID thread   = sceKernelCreateThread("mania_shacccg", CompileThread, 0x10000100, 1024 * 1024, 0, 0, nullptr);
    if (thread < 0) {
        DEV_LOG("gxm: %s: no compile thread (0x%08x)", name, (unsigned)thread);
        return nullptr;
    }
    sceKernelStartThread(thread, sizeof(jobPtr), &jobPtr);
    sceKernelWaitThreadEnd(thread, nullptr, nullptr);
    sceKernelDeleteThread(thread);
    return job.result;
}

uint64_t SourceHash(const char *source, bool fragment)
{
    uint64_t h = 0xcbf29ce484222325ull;
    h          = (h ^ (fragment ? 'F' : 'V')) * 0x100000001b3ull;
    for (const unsigned char *p = (const unsigned char *)source; *p; ++p) h = (h ^ *p) * 0x100000001b3ull;
    return h;
}

SceGxmProgram *ReadProgram(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return nullptr;
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    SceGxmProgram *program = size > 0 ? (SceGxmProgram *)malloc(size) : nullptr;
    if (program && fread(program, 1, size, f) != (size_t)size) {
        free(program);
        program = nullptr;
    }
    fclose(f);
    if (program && sceGxmProgramCheck(program) < 0) {
        DEV_LOG("gxm: %s fails sceGxmProgramCheck", path);
        free(program);
        program = nullptr;
    }
    return program;
}

} // namespace

Gxm::Block Gxm::Alloc(Pool pool, size_t size, unsigned attribs, const char *name)
{
    const Pool order[2] = { pool, pool == POOL_CDRAM ? POOL_LPDDR : POOL_CDRAM };
    for (const Pool candidate : order) {
        const size_t align = Alignment(candidate);
        Block block;
        block.size = (size + align - 1) & ~(align - 1);
        block.uid  = sceKernelAllocMemBlock(name, candidate == POOL_CDRAM ? SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW : SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,
                                           block.size, nullptr);
        if (block.uid < 0)
            continue;
        sceKernelGetMemBlockBase(block.uid, &block.cpu);
        const int rc = sceGxmMapMemory(block.cpu, block.size, (SceGxmMemoryAttribFlags)attribs);
        if (rc < 0) {
            DEV_LOG("gxm: %s: mapping %u bytes failed (0x%08x)", name, (unsigned)block.size, (unsigned)rc);
            sceKernelFreeMemBlock(block.uid);
            continue;
        }
        if (candidate != pool)
            DEV_LOG("gxm: %s: %u bytes in %s (the other pool was full)", name, (unsigned)block.size,
                    candidate == POOL_CDRAM ? "CDRAM" : "LPDDR");
        return block;
    }
    DEV_LOG("gxm: %s: no memory for %u bytes", name, (unsigned)size);
    return Block{};
}

void Gxm::Free(Block &block)
{
    if (block.uid >= 0) {
        sceGxmUnmapMemory(block.cpu);
        sceKernelFreeMemBlock(block.uid);
    }
    block = Block{};
}

bool Gxm::Ready() { return sReady; }
SceGxmContext *Gxm::Context() { return sContext; }
SceGxmShaderPatcher *Gxm::Patcher() { return sPatcher; }

bool Gxm::CompilerAvailable() { return LoadCompiler(); }

SceGxmProgram *Gxm::LoadProgram(const char *name, const char *source, bool fragment)
{
    const uint64_t hash = SourceHash(source, fragment);
    char shipped[0x80], cached[0x100];
    snprintf(shipped, sizeof(shipped), "app0:shaders/%016llx.gxp", (unsigned long long)hash);
    snprintf(cached, sizeof(cached), "%sshaders/%016llx.gxp", SKU::userFileDir, (unsigned long long)hash);
    SceGxmProgram *program = ReadProgram(shipped);
    if (program)
        return program;
    program = ReadProgram(cached);
    if (program)
        return program;
    program = Compile(name, source, fragment);
    if (!program)
        return nullptr;
    char dir[0x100];
    snprintf(dir, sizeof(dir), "%sshaders", SKU::userFileDir);
    sceIoMkdir(dir, 0777);
    if (FILE *f = fopen(cached, "wb")) {
        fwrite(program, 1, sceGxmProgramGetSize(program), f);
        fclose(f);
    }
    DEV_LOG("gxm: %s compiled -> %016llx.gxp (%u bytes)", name, (unsigned long long)hash, (unsigned)sceGxmProgramGetSize(program));
    return program;
}

bool Gxm::Init()
{
    if (sReady)
        return true;
    SceGxmInitializeParams params;
    memset(&params, 0, sizeof(params));
    params.displayQueueMaxPendingCount  = DISPLAY_BUFFERS - 1;
    params.displayQueueCallback         = DisplayCallback;
    params.displayQueueCallbackDataSize = sizeof(DisplayData);
    params.parameterBufferSize          = SCE_GXM_DEFAULT_PARAMETER_BUFFER_SIZE;
    int rc                              = sceGxmInitialize(&params);
    if (rc < 0) {
        DEV_LOG("gxm: sceGxmInitialize failed (0x%08x)", (unsigned)rc);
        return false;
    }
    sNotification  = sceGxmGetNotificationRegion();
    *sNotification = 0;

    sVdmRing      = Alloc(POOL_LPDDR, SCE_GXM_DEFAULT_VDM_RING_BUFFER_SIZE, SCE_GXM_MEMORY_ATTRIB_READ, "mania_vdm");
    sVertexRing   = Alloc(POOL_LPDDR, SCE_GXM_DEFAULT_VERTEX_RING_BUFFER_SIZE, SCE_GXM_MEMORY_ATTRIB_READ, "mania_vertex");
    sFragmentRing = Alloc(POOL_LPDDR, SCE_GXM_DEFAULT_FRAGMENT_RING_BUFFER_SIZE, SCE_GXM_MEMORY_ATTRIB_READ, "mania_fragment");
    unsigned fragmentUsseOffset = 0;
    sFragmentUsseRing           = AllocUsse(SCE_GXM_DEFAULT_FRAGMENT_USSE_RING_BUFFER_SIZE, true, &fragmentUsseOffset, "mania_fusse");
    sContextHost                = malloc(SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE);
    if (!sVdmRing.cpu || !sVertexRing.cpu || !sFragmentRing.cpu || !sFragmentUsseRing.cpu || !sContextHost)
        return false;
    SceGxmContextParams contextParams;
    memset(&contextParams, 0, sizeof(contextParams));
    contextParams.hostMem                       = sContextHost;
    contextParams.hostMemSize                   = SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE;
    contextParams.vdmRingBufferMem              = sVdmRing.cpu;
    contextParams.vdmRingBufferMemSize          = SCE_GXM_DEFAULT_VDM_RING_BUFFER_SIZE;
    contextParams.vertexRingBufferMem           = sVertexRing.cpu;
    contextParams.vertexRingBufferMemSize       = SCE_GXM_DEFAULT_VERTEX_RING_BUFFER_SIZE;
    contextParams.fragmentRingBufferMem         = sFragmentRing.cpu;
    contextParams.fragmentRingBufferMemSize     = SCE_GXM_DEFAULT_FRAGMENT_RING_BUFFER_SIZE;
    contextParams.fragmentUsseRingBufferMem     = sFragmentUsseRing.cpu;
    contextParams.fragmentUsseRingBufferMemSize = SCE_GXM_DEFAULT_FRAGMENT_USSE_RING_BUFFER_SIZE;
    contextParams.fragmentUsseRingBufferOffset  = fragmentUsseOffset;
    rc                                          = sceGxmCreateContext(&contextParams, &sContext);
    if (rc < 0) {
        DEV_LOG("gxm: sceGxmCreateContext failed (0x%08x)", (unsigned)rc);
        return false;
    }

    for (int i = 0; i < DISPLAY_BUFFERS; ++i) {
        sDisplay[i] = Alloc(POOL_CDRAM, 4 * kStride * DISPLAY_H, SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE, "mania_display");
        if (!sDisplay[i].cpu)
            return false;
        memset(sDisplay[i].cpu, 0, 4 * kStride * DISPLAY_H);
        sceGxmColorSurfaceInit(&sSurface[i], SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                               SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, DISPLAY_W, DISPLAY_H, kStride, sDisplay[i].cpu);
        sceGxmSyncObjectCreate(&sSync[i]);
    }
    const uint32_t depthW = (DISPLAY_W + SCE_GXM_TILE_SIZEX - 1) & ~(SCE_GXM_TILE_SIZEX - 1);
    const uint32_t depthH = (DISPLAY_H + SCE_GXM_TILE_SIZEY - 1) & ~(SCE_GXM_TILE_SIZEY - 1);
    sDepth = Alloc(POOL_LPDDR, 4 * depthW * depthH, SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE, "mania_depth");
    if (!sDepth.cpu)
        return false;
    sceGxmDepthStencilSurfaceInit(&sDepthSurface, SCE_GXM_DEPTH_STENCIL_FORMAT_S8D24, SCE_GXM_DEPTH_STENCIL_SURFACE_TILED, depthW, sDepth.cpu, nullptr);

    sPatcherBuffer = Alloc(POOL_LPDDR, kPatcherSize, SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE, "mania_patcher");
    unsigned vertexUsseOffset = 0, patcherFragmentUsseOffset = 0;
    sPatcherVertexUsse   = AllocUsse(kPatcherUsse, false, &vertexUsseOffset, "mania_patcher_vusse");
    sPatcherFragmentUsse = AllocUsse(kPatcherUsse, true, &patcherFragmentUsseOffset, "mania_patcher_fusse");
    if (!sPatcherBuffer.cpu || !sPatcherVertexUsse.cpu || !sPatcherFragmentUsse.cpu)
        return false;
    SceGxmShaderPatcherParams patcherParams;
    memset(&patcherParams, 0, sizeof(patcherParams));
    patcherParams.hostAllocCallback  = PatcherAlloc;
    patcherParams.hostFreeCallback   = PatcherFree;
    patcherParams.bufferMem          = sPatcherBuffer.cpu;
    patcherParams.bufferMemSize      = sPatcherBuffer.size;
    patcherParams.vertexUsseMem      = sPatcherVertexUsse.cpu;
    patcherParams.vertexUsseMemSize  = sPatcherVertexUsse.size;
    patcherParams.vertexUsseOffset   = vertexUsseOffset;
    patcherParams.fragmentUsseMem    = sPatcherFragmentUsse.cpu;
    patcherParams.fragmentUsseMemSize = sPatcherFragmentUsse.size;
    patcherParams.fragmentUsseOffset = patcherFragmentUsseOffset;
    rc                               = sceGxmShaderPatcherCreate(&patcherParams, &sPatcher);
    if (rc < 0) {
        DEV_LOG("gxm: sceGxmShaderPatcherCreate failed (0x%08x)", (unsigned)rc);
        return false;
    }

    for (int i = 0; i < ARENA_SLOTS; ++i) {
        sArena[i] = Alloc(POOL_LPDDR, kArenaSlotBytes, SCE_GXM_MEMORY_ATTRIB_READ, "mania_arena");
        if (!sArena[i].cpu)
            return false;
    }
    sReady = true;
    DEV_LOG("gxm: up, %dx%d, %d display buffers", DISPLAY_W, DISPLAY_H, DISPLAY_BUFFERS);
    return true;
}

void Gxm::Shutdown()
{
    if (!sReady)
        return;
    sceGxmFinish(sContext);
    sceGxmDisplayQueueFinish();
    sReady = false;
}

uint32_t Gxm::Submitted() { return sSubmitted; }
uint32_t Gxm::Completed() { return sNotification ? *sNotification : sSubmitted; }

void Gxm::WaitCompleted(uint32_t frame)
{
    while ((int32_t)(Completed() - frame) < 0) sceKernelDelayThread(100);
}

void Gxm::Finish()
{
    if (sReady)
        sceGxmFinish(sContext);
}

void *Gxm::FrameAlloc(size_t bytes, size_t align)
{
    size_t at = (sArenaUsed + align - 1) & ~(align - 1);
    if (at + bytes > sArena[sArenaSlot].size)
        return nullptr;
    sArenaUsed = at + bytes;
    return (uint8_t *)sArena[sArenaSlot].cpu + at;
}

SceGxmRenderTarget *Gxm::RenderTarget(uint32_t width, uint32_t height)
{
    for (int i = 0; i < sTargetCount; ++i)
        if (sTargets[i].w == width && sTargets[i].h == height)
            return sTargets[i].target;
    if (sTargetCount == (int)(sizeof(sTargets) / sizeof(sTargets[0])))
        return nullptr;
    SceGxmRenderTargetParams params;
    memset(&params, 0, sizeof(params));
    params.width           = (uint16_t)width;
    params.height          = (uint16_t)height;
    params.scenesPerFrame  = 4;
    params.multisampleMode = SCE_GXM_MULTISAMPLE_NONE;
    params.driverMemBlock  = -1;
    SceGxmRenderTarget *target = nullptr;
    const int rc               = sceGxmCreateRenderTarget(&params, &target);
    if (rc < 0) {
        DEV_LOG("gxm: render target %ux%u failed (0x%08x)", (unsigned)width, (unsigned)height, (unsigned)rc);
        return nullptr;
    }
    sTargets[sTargetCount++] = { width, height, target };
    return target;
}

SceGxmDepthStencilSurface *Gxm::DepthSurface() { return &sDepthSurface; }

void Gxm::BeginScene(const Target &target)
{
    sceGxmBeginScene(sContext, 0, RenderTarget(target.width, target.height), nullptr, nullptr, target.sync, target.color, target.depth);
}

void Gxm::EndScene()
{
    const unsigned long long t0 = VitaDev::gpuTime ? VitaDev::NowUs() : 0;
    sceGxmEndScene(sContext, nullptr, nullptr);
    if (t0) {
        sceGxmFinish(sContext);
        VitaDev::stageUs[VitaDev::STAGE_GPU] += VitaDev::NowUs() - t0;
    }
}

Gxm::Target Gxm::DisplayTarget()
{
    sceGxmDepthStencilSurfaceSetBackgroundDepth(&sDepthSurface, 1.f);
    Target t;
    t.color  = &sSurface[sBack];
    t.depth  = &sDepthSurface;
    t.width  = DISPLAY_W;
    t.height = DISPLAY_H;
    t.sync   = sSync[sBack];
    return t;
}

void Gxm::EndDisplayScene()
{
    const SceGxmNotification done = { sNotification, sSubmitted + 1 };
    const unsigned long long t0   = VitaDev::gpuTime ? VitaDev::NowUs() : 0;
    sceGxmEndScene(sContext, nullptr, &done);
    if (t0) {
        sceGxmFinish(sContext);
        VitaDev::stageUs[VitaDev::STAGE_GPUSHOW] += VitaDev::NowUs() - t0;
    }
    sceGxmPadHeartbeat(&sSurface[sBack], sSync[sBack]);
    const DisplayData data = { sDisplay[sBack].cpu };
    sceGxmDisplayQueueAddEntry(sSync[sFront], sSync[sBack], &data);
    sFront = sBack;
    sBack  = (sBack + 1) % DISPLAY_BUFFERS;
    ++sSubmitted;

    // The next frame's arena slot was last written for frame sSubmitted - ARENA_SLOTS + 1 (frames count from 1 in the
    // notification): wait until the GPU is past it.
    sArenaSlot = (int)(sSubmitted % ARENA_SLOTS);
    sArenaUsed = 0;
    if (sSubmitted >= ARENA_SLOTS)
        WaitCompleted(sSubmitted - ARENA_SLOTS + 1);
}

void Gxm::DialogFrame()
{
    // Nothing of ours is pending once the queue is done: the back buffer is free to clear by hand
    sceGxmFinish(sContext);
    sceGxmDisplayQueueFinish();
    memset(sDisplay[sBack].cpu, 0, 4 * kStride * DISPLAY_H);
    SceCommonDialogUpdateParam update;
    memset(&update, 0, sizeof(update));
    update.renderTarget.colorFormat      = SCE_GXM_COLOR_FORMAT_A8B8G8R8;
    update.renderTarget.surfaceType      = SCE_GXM_COLOR_SURFACE_LINEAR;
    update.renderTarget.width            = DISPLAY_W;
    update.renderTarget.height           = DISPLAY_H;
    update.renderTarget.strideInPixels   = kStride;
    update.renderTarget.colorSurfaceData = sDisplay[sBack].cpu;
    update.renderTarget.depthSurfaceData = sDepth.cpu;
    update.displaySyncObject             = sSync[sBack];
    sceCommonDialogUpdate(&update);
    const DisplayData data = { sDisplay[sBack].cpu };
    sceGxmDisplayQueueAddEntry(sSync[sFront], sSync[sBack], &data);
    sFront = sBack;
    sBack  = (sBack + 1) % DISPLAY_BUFFERS;
}

bool Gxm::MakeProgram(Program &program, const char *name, const char *vertexSource, const char *fragmentSource, const Attr *attrs, int attrCount,
                      uint16_t stride)
{
    return MakeProgramStreams(program, name, vertexSource, fragmentSource, attrs, attrCount, &stride, 1);
}

bool Gxm::MakeProgramStreams(Program &program, const char *name, const char *vertexSource, const char *fragmentSource, const Attr *attrs, int attrCount,
                             const uint16_t *strides, int streamCount)
{
    char vname[48], fname[48];
    snprintf(vname, sizeof(vname), "%s_v.cg", name);
    snprintf(fname, sizeof(fname), "%s_f.cg", name);
    program.vertexGxp   = LoadProgram(vname, vertexSource, false);
    program.fragmentGxp = LoadProgram(fname, fragmentSource, true);
    if (!program.vertexGxp || !program.fragmentGxp)
        return false;
    SceGxmShaderPatcherId vertexId;
    if (sceGxmShaderPatcherRegisterProgram(sPatcher, program.vertexGxp, &vertexId) < 0
        || sceGxmShaderPatcherRegisterProgram(sPatcher, program.fragmentGxp, &program.fragmentId) < 0) {
        DEV_LOG("gxm: %s: programs not registered", name);
        return false;
    }
    SceGxmVertexAttribute attributes[8];
    if (attrCount > 8)
        return false;
    for (int i = 0; i < attrCount; ++i) {
        const SceGxmProgramParameter *param = sceGxmProgramFindParameterByName(program.vertexGxp, attrs[i].name);
        if (!param) {
            DEV_LOG("gxm: %s: no vertex attribute %s", name, attrs[i].name);
            return false;
        }
        attributes[i].streamIndex    = attrs[i].stream;
        attributes[i].offset         = attrs[i].offset;
        attributes[i].format         = attrs[i].format;
        attributes[i].componentCount = attrs[i].count;
        attributes[i].regIndex       = (unsigned short)sceGxmProgramParameterGetResourceIndex(param);
    }
    SceGxmVertexStream streams[4];
    if (streamCount < 1 || streamCount > 4)
        return false;
    for (int i = 0; i < streamCount; ++i) {
        streams[i].stride      = strides[i];
        streams[i].indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT;
    }
    const int rc = sceGxmShaderPatcherCreateVertexProgram(sPatcher, vertexId, attributes, attrCount, streams, streamCount, &program.vertex);
    if (rc < 0) {
        DEV_LOG("gxm: %s: vertex program (0x%08x)", name, (unsigned)rc);
        return false;
    }
    return Fragment(program, BLEND_OPAQUE) != nullptr;
}

SceGxmFragmentProgram *Gxm::Fragment(Program &program, Blend blend)
{
    if (program.fragment[blend])
        return program.fragment[blend];
    SceGxmBlendInfo info;
    memset(&info, 0, sizeof(info));
    info.colorMask = SCE_GXM_COLOR_MASK_ALL;
    info.alphaFunc = SCE_GXM_BLEND_FUNC_ADD;
    info.alphaSrc  = SCE_GXM_BLEND_FACTOR_ZERO;
    info.alphaDst  = SCE_GXM_BLEND_FACTOR_ONE;
    switch (blend) {
        default:
        case BLEND_ALPHA:
            info.colorFunc = SCE_GXM_BLEND_FUNC_ADD;
            info.colorSrc  = SCE_GXM_BLEND_FACTOR_SRC_ALPHA;
            info.colorDst  = SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            break;
        case BLEND_ADD:
            info.colorFunc = SCE_GXM_BLEND_FUNC_ADD;
            info.colorSrc  = SCE_GXM_BLEND_FACTOR_SRC_ALPHA;
            info.colorDst  = SCE_GXM_BLEND_FACTOR_ONE;
            break;
        case BLEND_SUB:
            info.colorFunc = SCE_GXM_BLEND_FUNC_REVERSE_SUBTRACT;
            info.colorSrc  = SCE_GXM_BLEND_FACTOR_SRC_ALPHA;
            info.colorDst  = SCE_GXM_BLEND_FACTOR_ONE;
            break;
        case BLEND_MUL:
            info.colorFunc = SCE_GXM_BLEND_FUNC_ADD;
            info.colorSrc  = SCE_GXM_BLEND_FACTOR_ZERO;
            info.colorDst  = SCE_GXM_BLEND_FACTOR_SRC_COLOR;
            break;
        case BLEND_ONE_ONE:
            info.colorFunc = SCE_GXM_BLEND_FUNC_ADD;
            info.colorSrc  = SCE_GXM_BLEND_FACTOR_ONE;
            info.colorDst  = SCE_GXM_BLEND_FACTOR_ONE;
            break;
        case BLEND_NONE:
            info.colorMask = SCE_GXM_COLOR_MASK_NONE;
            info.colorFunc = SCE_GXM_BLEND_FUNC_ADD;
            info.colorSrc  = SCE_GXM_BLEND_FACTOR_ONE;
            info.colorDst  = SCE_GXM_BLEND_FACTOR_ZERO;
            break;
        case BLEND_OPAQUE: break;
    }
    SceGxmFragmentProgram *fragment = nullptr;
    const int rc = sceGxmShaderPatcherCreateFragmentProgram(sPatcher, program.fragmentId, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE,
                                                            blend == BLEND_OPAQUE ? nullptr : &info, program.vertexGxp, &fragment);
    if (rc < 0) {
        DEV_LOG("gxm: fragment program for blend %d (0x%08x)", (int)blend, (unsigned)rc);
        return nullptr;
    }
    program.fragment[blend] = fragment;
    return fragment;
}

const SceGxmProgramParameter *Gxm::VertexParam(const Program &program, const char *name)
{
    return sceGxmProgramFindParameterByName(program.vertexGxp, name);
}

const SceGxmProgramParameter *Gxm::FragmentParam(const Program &program, const char *name)
{
    return sceGxmProgramFindParameterByName(program.fragmentGxp, name);
}

void Gxm::SetViewport(float x, float y, float width, float height)
{
    const float halfW = width * 0.5f, halfH = height * 0.5f;
    sceGxmSetViewportEnable(sContext, SCE_GXM_VIEWPORT_ENABLED);
    sceGxmSetViewport(sContext, x + halfW, halfW, y + halfH, -halfH, 0.5f, 0.5f);
}

#endif
