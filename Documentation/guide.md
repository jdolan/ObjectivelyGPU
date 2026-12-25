ObjectivelyGPU User Guide {#guide}
=========================

A tour of drawing with ObjectivelyGPU.

[TOC]

## Object oriented GPU programming in C

ObjectivelyGPU is built on [Objectively](https://github.com/jdolan/Objectively), a lightweight object oriented framework for C. The raw SDL3 GPU API is a bag of opaque handles that you create, track, and destroy by hand; ObjectivelyGPU wraps them in reference-counted objects with strongly typed methods, so resources clean up after themselves and the API guides you toward correct usage.

Everything starts with a `RenderDevice`, created for the window you intend to draw to:

```c
RenderDevice *renderDevice = $(alloc(RenderDevice), initWithWindow, window, NULL);
```

The device claims the GPU, configures the swapchain for that window, and becomes the factory for every other resource.

## The render device owns the swapchain

ObjectivelyGPU draws to a `Framebuffer` and lets the `RenderDevice` manage the swapchain for you. Each frame is bracketed by `beginFrame` and `endFrame`:

```c
CommandBuffer *commands = $(renderDevice, beginFrame);
if (commands) {
  // ... record passes against `commands` ...
  $(renderDevice, endFrame);
}
```

`beginFrame` acquires the swapchain texture and returns a `CommandBuffer`, or `NULL` if the swapchain is unavailable this frame (e.g. the window is minimized) — just skip the frame. `endFrame` resolves the active multisampled `Framebuffer`, blits it to the swapchain, and submits. Applications that would rather render straight to the swapchain can ignore this loop entirely and drive the `CommandBuffer` themselves — `beginFrame` / `endFrame` are a convenience, not a requirement.

## Resource objects with automatic lifecycle

Buffers, textures, samplers, shaders, and pipelines are all objects, created through the device and released when you are done. Reference counting means `release` returns `NULL`, so the `foo = release(foo)` idiom keeps dangling pointers from biting you.

```c
Buffer *vertexBuffer = $(renderDevice, createBufferWithConstMem,
    SDL_GPU_BUFFERUSAGE_VERTEX, vertices, sizeof(vertices));

Shader *vertexShader = $(renderDevice, loadShader, "Hello.vert", &(SDL_GPUShaderCreateInfo) {
  .stage = SDL_GPU_SHADERSTAGE_VERTEX,
  .num_uniform_buffers = 1,
});

Shader *fragmentShader = $(renderDevice, loadShader, "Hello.frag", &(SDL_GPUShaderCreateInfo) {
  .stage = SDL_GPU_SHADERSTAGE_FRAGMENT,
});

// ... build a pipeline from the shaders, then ...

vertexShader = release(vertexShader);
fragmentShader = release(fragmentShader);
```

The underlying SDL handle is always reachable as a field (`vertexBuffer->buffer`, `shader->shader`) for the places SDL still wants one — you get encapsulation without losing access to the metal.

## Compressed textures

A BC7 texture takes a quarter of the memory of RGBA8, and every desktop GPU reads it directly. Compress once, save the file, and load it by name from then on:

```c
SDL_GPUTextureCreateInfo info = {
  .type = SDL_GPU_TEXTURETYPE_2D, .format = SDL_GPU_TEXTUREFORMAT_BC7_RGBA_UNORM,
  .usage = SDL_GPU_TEXTUREUSAGE_SAMPLER, .width = 1024, .height = 1024,
  .layer_count_or_depth = 1, .num_levels = 11,
};

// slow, needs no GPU, and is safe on any thread; give it a ThreadPool to share the work, or NULL
Data *dds = $$(Texture, compress, &info, rgbaPixels, threadPool);
$(dds, writeToFile, "wall.dds");

Texture *texture = $(alloc(Texture), initWithResourceName, renderDevice, "wall.dds");
if (texture == NULL) {
  // the file is missing, wrong, or this GPU cannot sample its format: fall back
}
```

`compress` makes the smaller levels itself, because a GPU cannot generate them for a block-compressed format, and the file carries all of them. A size that is not a multiple of 4 is refused. With a `ThreadPool` the caller's thread takes a share of the rows too, and the file is the same, byte for byte, as with `NULL`; `compress` may itself run as a job of that pool. `initWithResource` reads 2D textures and 2D arrays in the formats BC1 through BC7 and RGBA8 from a DDS file with a DX10 header, and treats the file as untrusted: a file that is cut short or lies about its size gives `NULL`. `Texture::initWithDevice` takes the same layout, each layer's levels from large to small, for any block-compressed format.

## Framebuffers, MSAA, and automatic resolve

A `Framebuffer` bundles one or more color targets, an optional depth target, and a sample count. Create one through the device with a `GPU_FramebufferCreateInfo`, then make it the device's active framebuffer:

```c
const SDL_GPUTextureFormat colorFormat = $(renderDevice, getSwapchainTextureFormat);

Framebuffer *framebuffer = $(renderDevice, createFramebuffer, &(GPU_FramebufferCreateInfo) {
  .size = MakeSize(w, h),
  .colorAttachments = {
    { .format = colorFormat, .clearColor = { 0.1f, 0.1f, 0.2f, 1.f } },
  },
  .numColorTargets = 1,
  .depthAttachment = { .format = SDL_GPU_TEXTUREFORMAT_D16_UNORM, .clearDepth = 1.f },
  .sampleCount = SDL_GPU_SAMPLECOUNT_4,
});

$(renderDevice, setFramebuffer, framebuffer);
```

When `sampleCount` is greater than one, the framebuffer allocates the resolve targets and promotes your `STORE` operations to `RESOLVE_AND_STORE` automatically. You ask for target descriptors with `colorTargetInfo` and `depthTargetInfo` — each attachment clears to the `clearColor`/`clearDepth` given at creation time, so there's nothing further to pass at draw time; the MSAA bookkeeping is handled for you, and `endFrame` presents the resolved result.

Building the matching `GraphicsPipeline` needs the same formats, but as an `SDL_GPUGraphicsPipelineTargetInfo` rather than render-pass target info — `pipelineTargetInfo` derives that from the Framebuffer too, given one blend state per color attachment:

```c
SDL_GPUColorTargetDescription descriptions[1];
SDL_GPUGraphicsPipelineTargetInfo targetInfo;
$(framebuffer, pipelineTargetInfo, &GPU_BlendStateOpaque, descriptions, &targetInfo);

SDL_GPUGraphicsPipelineCreateInfo info = GPU_GraphicsPipeline3D;
info.vertex_shader = vertexShader->shader;
info.fragment_shader = fragmentShader->shader;
info.target_info = targetInfo;

GraphicsPipeline *pipeline = $(renderDevice, createGraphicsPipeline, &info);
```

## Typed passes with lifecycle validation

A `CommandBuffer` vends three kinds of pass — `RenderPass`, `ComputePass`, and `CopyPass` — each a distinct type exposing only the methods that are legal within it. The framework asserts on misuse (recording into a finished buffer, leaving a pass open, submitting twice), turning a class of silent GPU errors into immediate, located failures.

```c
const SDL_GPUColorTargetInfo color = $(framebuffer, colorTargetInfo, 0, SDL_GPU_LOADOP_CLEAR, SDL_GPU_STOREOP_STORE);
const SDL_GPUDepthStencilTargetInfo depth = $(framebuffer, depthTargetInfo, SDL_GPU_LOADOP_CLEAR, SDL_GPU_STOREOP_DONT_CARE);

RenderPass *pass = $(commands, beginRenderPass, &color, 1, &depth);
$(pass, bindPipeline, pipeline);
$(pass, bindVertexBuffers, 0, &(SDL_GPUBufferBinding) { .buffer = vertexBuffer->buffer }, 1);
$(pass, drawPrimitives, 36, 1, 0, 0);
pass = release(pass);
```

Per-frame uniform data goes through the command buffer — for example, pushing a model-view-projection matrix to vertex uniform slot 0:

```c
$(commands, pushVertexUniformData, 0, modelViewProjection.f, sizeof(modelViewProjection));
```

## Shaders in any language

ObjectivelyGPU loads compiled shaders in whatever format the active backend expects — SPIR-V for Vulkan, MSL for Metal, DXIL for Direct3D 12 — through the Objectively `Resource` system. `loadShader` looks the blob up by name and selects the right variant for the running backend, so your code names a shader once and runs everywhere.

How you *author* those shaders is entirely up to you. Write GLSL, HLSL, or Metal; hand-write the target language; or cross-compile a single source with [SDL_shadercross](https://github.com/libsdl-org/SDL_shadercross). ObjectivelyGPU has no opinion — it only consumes the compiled result.

## Examples

- [Hello](https://github.com/jdolan/ObjectivelyGPU/blob/main/Examples/Hello.c) — a spinning, multisampled 3D cube, start to finish: device, framebuffer, pipeline, and the frame loop.
- [HelloCompute](https://github.com/jdolan/ObjectivelyGPU/blob/main/Examples/HelloCompute.c) — a compute shader animates a particle system that is then drawn as points.
