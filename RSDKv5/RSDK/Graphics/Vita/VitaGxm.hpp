#ifndef VITA_GXM_HPP
#define VITA_GXM_HPP

// The Vita's SceGxm device (after the owner's VitaWaker, vita/gfx/vita_gxm.cpp): GPU memory, the context, the display
// buffers and their queue, render targets, the shader patcher, a per-frame scratch arena, and Cg programs.
//
// Programs. LoadProgram looks for a compiled program by the hash of its source: first among the ones shipped in the
// VPK (app0:shaders/<hash>.gxp), then the ones compiled before (ux0:data/SonicMania/shaders/<hash>.gxp); only then
// does it compile the source on the console with the system's shader compiler (ur0:data/libshacccg.suprx, which the
// player may not have) and keeps the result in the second folder. A build that ships every program needs no compiler.
//
// Frames. Every frame ends with the display's scene (EndDisplayScene), whose fragment notification writes the frame's
// number: Completed() reads it back. The scratch arena has one slot per frame in flight; a slot is reused once the GPU
// is done with the frame that wrote it.

#if RETRO_PLATFORM == RETRO_VITA

#include <stddef.h>
#include <stdint.h>

#include <psp2/gxm.h>

namespace RSDK
{
namespace Gxm
{

enum { DISPLAY_W = 960, DISPLAY_H = 544 };

enum Pool { POOL_CDRAM, POOL_LPDDR };
struct Block {
    void *cpu   = nullptr;
    size_t size = 0;
    int uid     = -1;
};
// GPU-mapped memory (`attribs`: SceGxmMemoryAttribFlags); null cpu when neither pool could give it.
Block Alloc(Pool pool, size_t size, unsigned attribs, const char *name);
void Free(Block &block);

bool Init(); // false (logged) when SceGxm could not start
bool Ready();
void Shutdown();
SceGxmContext *Context();
SceGxmShaderPatcher *Patcher();

// A compiled program for `source` (malloc'd, kept for the session), from the caches or compiled on the console; NULL
// when neither (the compiler's messages are logged).
SceGxmProgram *LoadProgram(const char *name, const char *source, bool fragment);
// Whether a program could be compiled on the console if it is not in the caches.
bool CompilerAvailable();

// Frames handed to the display queue, and of those the GPU has finished.
uint32_t Submitted();
uint32_t Completed();
void WaitCompleted(uint32_t frame); // until Completed() >= frame
void Finish();                      // until the GPU has done everything submitted

// Scratch memory for this frame (vertices, uniforms, palettes); 16-byte aligned or more. NULL when the slot is full.
void *FrameAlloc(size_t bytes, size_t align = 16);

struct Target {
    SceGxmColorSurface *color         = nullptr;
    SceGxmDepthStencilSurface *depth = nullptr;
    uint32_t width = 0, height = 0;
    SceGxmSyncObject *sync = nullptr; // the display buffer's: null for other targets
};
SceGxmRenderTarget *RenderTarget(uint32_t width, uint32_t height);
void BeginScene(const Target &target);
void EndScene();
// The display's back buffer (its depth and stencil cleared every frame).
Target DisplayTarget();
// Closes the display scene and queues the buffer; the frame counts as submitted and the next frame's arena slot is
// made ready.
void EndDisplayScene();
// One display frame for a system dialog (a common dialog, such as the trophy setup's): black, the system draws its
// dialog over it. Between frames of ours only (it waits for the GPU and the display queue).
void DialogFrame();

// The display's depth/stencil surface (as large as the screen); other scenes may use it too, nothing is kept.
SceGxmDepthStencilSurface *DepthSurface();

void SetViewport(float x, float y, float width, float height);

// ---- programs: a vertex program and its fragment program, one fragment variant per blend mode (made on first use)
enum Blend {
    BLEND_OPAQUE,  // src
    BLEND_ALPHA,   // src * a + dst * (1 - a)
    BLEND_ADD,     // dst + src * a
    BLEND_SUB,     // dst - src * a
    BLEND_MUL,     // dst * src (colour)
    BLEND_ONE_ONE, // dst + src
    BLEND_NONE,    // no colour written (stencil passes)
    BLEND_COUNT
};
struct Attr {
    const char *name;
    SceGxmAttributeFormat format;
    uint8_t count;
    uint16_t offset;
    uint8_t stream; // (0 when left out) the vertex stream it is read from (MakeProgramStreams)
};
struct Program {
    SceGxmProgram *vertexGxp = nullptr, *fragmentGxp = nullptr;
    SceGxmShaderPatcherId fragmentId = nullptr;
    SceGxmVertexProgram *vertex      = nullptr;
    SceGxmFragmentProgram *fragment[BLEND_COUNT] = {};
};
// One vertex stream of `stride` bytes with `attrs`, u16 indices.
bool MakeProgram(Program &program, const char *name, const char *vertexSource, const char *fragmentSource, const Attr *attrs, int attrCount,
                 uint16_t stride);
// The same with `streamCount` vertex streams (each attribute names its stream; strides[i] is stream i's), all indexed
// by the same u16 indices (the 3D models: two animation frames and the colours, each its own buffer).
bool MakeProgramStreams(Program &program, const char *name, const char *vertexSource, const char *fragmentSource, const Attr *attrs, int attrCount,
                        const uint16_t *strides, int streamCount);
SceGxmFragmentProgram *Fragment(Program &program, Blend blend); // null (logged once) if the patcher refused it
const SceGxmProgramParameter *VertexParam(const Program &program, const char *name);
const SceGxmProgramParameter *FragmentParam(const Program &program, const char *name);

} // namespace Gxm
} // namespace RSDK

#endif

#endif
