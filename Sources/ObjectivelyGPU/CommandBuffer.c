/*
 * ObjectivelyGPU: Object oriented graphics framework for SDL3 and C.
 * Copyright (C) 2026 Jay Dolan <jay@jaydolan.com>
 *
 * This software is provided 'as-is', without any express or implied
 * warranty. In no event will the authors be held liable for any damages
 * arising from the use of this software.
 *
 * Permission is granted to anyone to use this software for any purpose,
 * including commercial applications, and to alter it and redistribute it
 * freely, subject to the following restrictions:
 *
 * 1. The origin of this software must not be misrepresented; you must not
 * claim that you wrote the original software. If you use this software
 * in a product, an acknowledgment in the product documentation would be
 * appreciated but is not required.
 *
 * 2. Altered source versions must be plainly marked as such, and must not be
 * misrepresented as being the original software.
 *
 * 3. This notice may not be removed or altered from any source distribution.
 */

#include <assert.h>
#include <stdlib.h>

#include "CommandBuffer.h"
#include "ComputePass.h"
#include "CopyPass.h"
#include "Fence.h"
#include "Framebuffer.h"
#include "RenderDevice.h"
#include "RenderPass.h"

#define _Class _CommandBuffer

#pragma mark - Object

/**
 * @brief Releases surface-download staging buffers that will not be submitted.
 */
static void clearSurfaceDownloads(CommandBuffer *self) {

  for (Uint32 i = 0; i < self->numSurfaceDownloads; i++) {
    self->surfaceDownloads[i].transferBuffer = release(self->surfaceDownloads[i].transferBuffer);
  }

  free(self->surfaceDownloads);
  self->surfaceDownloads = NULL;
  self->numSurfaceDownloads = 0;
  self->surfaceDownloadsCapacity = 0;
}

/**
 * @see Object::dealloc(Object *)
 */
static void dealloc(Object *self) {

  CommandBuffer *this = (CommandBuffer *) self;

  GPU_Assert(!this->pass, "command buffer released with an open pass");
  GPU_Assert(this->submitted, "command buffer released without submit or cancel");
  GPU_Assert(!this->numSurfaceDownloads, "command buffer released with pending surface downloads");

  super(Object, self, dealloc);
}

#pragma mark - CommandBuffer

/**
 * @fn bool CommandBuffer::acquireSwapchainTexture(const CommandBuffer *self, SwapchainTexture *swapchain)
 * @memberof CommandBuffer
 */
static bool acquireSwapchainTexture(const CommandBuffer *self, SwapchainTexture *swapchain) {

  assert(swapchain);

  Uint32 w = 0, h = 0;
  const bool ok = SDL_AcquireGPUSwapchainTexture(self->commands,
                                                 self->device->window,
                                                 &swapchain->texture,
                                                 &w, &h);
  if (!ok || swapchain->texture == NULL) {
    *swapchain = (SwapchainTexture) { 0 };
    return false;
  }

  swapchain->size = (SDL_Size) { (int) w, (int) h };
  swapchain->format = SDL_GetGPUSwapchainTextureFormat(self->device->device, self->device->window);

  return true;
}

/**
 * @fn ComputePass *CommandBuffer::beginComputePass(CommandBuffer *self, const SDL_GPUStorageTextureReadWriteBinding *storageTextures, Uint32 numStorageTextures, const SDL_GPUStorageBufferReadWriteBinding *storageBuffers, Uint32 numStorageBuffers)
 * @memberof CommandBuffer
 */
static ComputePass *beginComputePass(CommandBuffer *self, const SDL_GPUStorageTextureReadWriteBinding *storageTextures, Uint32 numStorageTextures, const SDL_GPUStorageBufferReadWriteBinding *storageBuffers, Uint32 numStorageBuffers) {

  GPU_Assert(!self->submitted, "command buffer already submitted");
  GPU_Assert(!self->pass, "a pass is already open");

  SDL_GPUComputePass *pass = SDL_BeginGPUComputePass(self->commands, storageTextures, numStorageTextures, storageBuffers, numStorageBuffers);
  GPU_Assert(pass, "SDL_BeginGPUComputePass");

  ComputePass *computePass = $(alloc(ComputePass), init, self, pass);
  self->pass = (Object *) computePass;

  return computePass;
}

/**
 * @fn CopyPass *CommandBuffer::beginCopyPass(CommandBuffer *self)
 * @memberof CommandBuffer
 */
static CopyPass *beginCopyPass(CommandBuffer *self) {

  GPU_Assert(!self->submitted, "command buffer already submitted");
  GPU_Assert(!self->pass, "a pass is already open");

  SDL_GPUCopyPass *pass = SDL_BeginGPUCopyPass(self->commands);
  GPU_Assert(pass, "SDL_BeginGPUCopyPass");

  CopyPass *copyPass = $(alloc(CopyPass), init, self, pass);
  self->pass = (Object *) copyPass;

  return copyPass;
}

/**
 * @fn RenderPass *CommandBuffer::beginRenderPass(CommandBuffer *self, const SDL_GPUColorTargetInfo *colorTargets, Uint32 numColorTargets, const SDL_GPUDepthStencilTargetInfo *depthStencil)
 * @memberof CommandBuffer
 */
static RenderPass *beginRenderPass(CommandBuffer *self, const SDL_GPUColorTargetInfo *colorTargets, Uint32 numColorTargets, const SDL_GPUDepthStencilTargetInfo *depthStencil) {

  GPU_Assert(!self->submitted, "command buffer already submitted");
  GPU_Assert(!self->pass, "a pass is already open");

  SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(self->commands, colorTargets, numColorTargets, depthStencil);
  GPU_Assert(pass, "SDL_BeginGPURenderPass");

  RenderPass *renderPass = $(alloc(RenderPass), init, self, pass);
  self->pass = (Object *) renderPass;

  return renderPass;
}

/**
 * @fn RenderPass *CommandBuffer::beginRenderPassWithFramebuffer(CommandBuffer *self, const Framebuffer *framebuffer, SDL_GPULoadOp loadOp, SDL_GPUStoreOp storeOp)
 * @memberof CommandBuffer
 */
static RenderPass *beginRenderPassWithFramebuffer(CommandBuffer *self, const Framebuffer *framebuffer, SDL_GPULoadOp loadOp, SDL_GPUStoreOp storeOp) {

  assert(framebuffer);

  SDL_GPUColorTargetInfo color[GPU_MAX_COLOR_TARGETS];
  for (Uint32 i = 0; i < framebuffer->numColorAttachments; i++) {
    color[i] = $(framebuffer, colorTargetInfo, i, loadOp, storeOp);
  }

  SDL_GPUDepthStencilTargetInfo depth;
  const SDL_GPUDepthStencilTargetInfo *depthStencil = NULL;
  if (framebuffer->depthAttachment.format != SDL_GPU_TEXTUREFORMAT_INVALID) {
    depth = $(framebuffer, depthTargetInfo, loadOp, storeOp);
    depthStencil = &depth;
  }

  return beginRenderPass(self, framebuffer->numColorAttachments ? color : NULL, framebuffer->numColorAttachments, depthStencil);
}

/**
 * @fn void CommandBuffer::blitTexture(const CommandBuffer *self, const SDL_GPUBlitInfo *info)
 * @memberof CommandBuffer
 */
static void blitTexture(const CommandBuffer *self, const SDL_GPUBlitInfo *info) {
  SDL_BlitGPUTexture(self->commands, info);
}

/**
 * @fn bool CommandBuffer::cancel(CommandBuffer *self)
 * @memberof CommandBuffer
 */
static bool cancel(CommandBuffer *self) {

  GPU_Assert(!self->submitted, "command buffer already submitted");
  GPU_Assert(!self->pass, "cannot cancel with an open pass");

  const bool ok = SDL_CancelGPUCommandBuffer(self->commands);
  GPU_Assert(ok, "SDL_CancelGPUCommandBuffer");

  self->submitted = true;
  clearSurfaceDownloads(self);

  return ok;
}

/**
 * @fn void CommandBuffer::generateMipmaps(const CommandBuffer *self, SDL_GPUTexture *texture)
 * @memberof CommandBuffer
 */
static void generateMipmaps(const CommandBuffer *self, SDL_GPUTexture *texture) {


  SDL_GenerateMipmapsForGPUTexture(self->commands, texture);
}

/**
 * @fn CommandBuffer *CommandBuffer::initWithCommandBuffer(CommandBuffer *self, const RenderDevice *device, SDL_GPUCommandBuffer *commands)
 * @memberof CommandBuffer
 */
static CommandBuffer *initWithCommandBuffer(CommandBuffer *self, const RenderDevice *device, SDL_GPUCommandBuffer *commands) {

  self = (CommandBuffer *) super(Object, self, init);
  if (self) {
    assert(device);
    self->device = (RenderDevice *) device;
    self->commands = commands;
    assert(self->commands);
  }

  return self;
}

/**
 * @fn void CommandBuffer::insertDebugLabel(const CommandBuffer *self, const char *text)
 * @memberof CommandBuffer
 */
static void insertDebugLabel(const CommandBuffer *self, const char *text) {
  SDL_InsertGPUDebugLabel(self->commands, text);
}

/**
 * @fn void CommandBuffer::popDebugGroup(const CommandBuffer *self)
 * @memberof CommandBuffer
 */
static void popDebugGroup(const CommandBuffer *self) {
  SDL_PopGPUDebugGroup(self->commands);
}

/**
 * @fn void CommandBuffer::pushComputeUniformData(const CommandBuffer *self, Uint32 slot, const void *data, Uint32 length)
 * @memberof CommandBuffer
 */
static void pushComputeUniformData(const CommandBuffer *self, Uint32 slot, const void *data, Uint32 length) {
  SDL_PushGPUComputeUniformData(self->commands, slot, data, length);
}

/**
 * @fn void CommandBuffer::pushDebugGroup(const CommandBuffer *self, const char *name)
 * @memberof CommandBuffer
 */
static void pushDebugGroup(const CommandBuffer *self, const char *name) {
  SDL_PushGPUDebugGroup(self->commands, name);
}

/**
 * @fn void CommandBuffer::pushFragmentUniformData(const CommandBuffer *self, Uint32 slot, const void *data, Uint32 length)
 * @memberof CommandBuffer
 */
static void pushFragmentUniformData(const CommandBuffer *self, Uint32 slot, const void *data, Uint32 length) {
  SDL_PushGPUFragmentUniformData(self->commands, slot, data, length);
}

/**
 * @fn void CommandBuffer::pushVertexUniformData(const CommandBuffer *self, Uint32 slot, const void *data, Uint32 length)
 * @memberof CommandBuffer
 */
static void pushVertexUniformData(const CommandBuffer *self, Uint32 slot, const void *data, Uint32 length) {
  SDL_PushGPUVertexUniformData(self->commands, slot, data, length);
}

/**
 * @fn void CommandBuffer::pushUniformData(const CommandBuffer *self, Uint32 slot, const void *data, Uint32 length)
 * @memberof CommandBuffer
 */
static void pushUniformData(const CommandBuffer *self, Uint32 slot, const void *data, Uint32 length) {
  SDL_PushGPUVertexUniformData(self->commands, slot, data, length);
  SDL_PushGPUFragmentUniformData(self->commands, slot, data, length);
}

/**
 * @fn bool CommandBuffer::submit(CommandBuffer *self)
 * @memberof CommandBuffer
 */
static bool submit(CommandBuffer *self) {

  GPU_Assert(!self->submitted, "command buffer already submitted");
  GPU_Assert(!self->pass, "cannot submit with an open pass");
  GPU_Assert(!self->numSurfaceDownloads, "surface downloads require submitAndFence");

  const bool ok = SDL_SubmitGPUCommandBuffer(self->commands);
  GPU_Assert(ok, "SDL_SubmitGPUCommandBuffer");

  self->submitted = true;

  return ok;
}

/**
 * @fn Fence *CommandBuffer::submitAndFence(CommandBuffer *self)
 * @memberof CommandBuffer
 */
static Fence *submitAndFence(CommandBuffer *self) {

  GPU_Assert(!self->submitted, "command buffer already submitted");
  GPU_Assert(!self->pass, "cannot submit with an open pass");

  SDL_GPUFence *fence = SDL_SubmitGPUCommandBufferAndAcquireFence(self->commands);
  GPU_Assert(fence, "SDL_SubmitGPUCommandBufferAndAcquireFence");

  self->submitted = true;

  Fence *result = $(alloc(Fence), initWithDevice, self->device, fence,
                    self->surfaceDownloads, self->numSurfaceDownloads);

  self->surfaceDownloads = NULL;
  self->numSurfaceDownloads = 0;
  self->surfaceDownloadsCapacity = 0;

  return result;
}

/**
 * @fn bool CommandBuffer::waitAndAcquireSwapchainTexture(const CommandBuffer *self, SwapchainTexture *swapchain)
 * @memberof CommandBuffer
 */
static bool waitAndAcquireSwapchainTexture(const CommandBuffer *self, SwapchainTexture *swapchain) {

  assert(swapchain);

  Uint32 w = 0, h = 0;
  const bool ok = SDL_WaitAndAcquireGPUSwapchainTexture(self->commands,
                                                        self->device->window,
                                                        &swapchain->texture,
                                                        &w, &h);

  if (!ok || swapchain->texture == NULL) {
    *swapchain = (SwapchainTexture) { 0 };
    return false;
  }

  swapchain->size = (SDL_Size) { (int) w, (int) h };
  swapchain->format = SDL_GetGPUSwapchainTextureFormat(self->device->device, self->device->window);

  return true;
}

#pragma mark - Class lifecycle

/**
 * @see Class::initialize(Class *)
 */
static void initialize(Class *clazz) {

  ((ObjectInterface *) clazz->interface)->dealloc = dealloc;

  ((CommandBufferInterface *) clazz->interface)->acquireSwapchainTexture = acquireSwapchainTexture;
  ((CommandBufferInterface *) clazz->interface)->beginComputePass = beginComputePass;
  ((CommandBufferInterface *) clazz->interface)->beginCopyPass = beginCopyPass;
  ((CommandBufferInterface *) clazz->interface)->beginRenderPass = beginRenderPass;
  ((CommandBufferInterface *) clazz->interface)->beginRenderPassWithFramebuffer = beginRenderPassWithFramebuffer;
  ((CommandBufferInterface *) clazz->interface)->blitTexture = blitTexture;
  ((CommandBufferInterface *) clazz->interface)->cancel = cancel;
  ((CommandBufferInterface *) clazz->interface)->generateMipmaps = generateMipmaps;
  ((CommandBufferInterface *) clazz->interface)->initWithCommandBuffer = initWithCommandBuffer;
  ((CommandBufferInterface *) clazz->interface)->insertDebugLabel = insertDebugLabel;
  ((CommandBufferInterface *) clazz->interface)->popDebugGroup = popDebugGroup;
  ((CommandBufferInterface *) clazz->interface)->pushComputeUniformData = pushComputeUniformData;
  ((CommandBufferInterface *) clazz->interface)->pushDebugGroup = pushDebugGroup;
  ((CommandBufferInterface *) clazz->interface)->pushFragmentUniformData = pushFragmentUniformData;
  ((CommandBufferInterface *) clazz->interface)->pushUniformData = pushUniformData;
  ((CommandBufferInterface *) clazz->interface)->pushVertexUniformData = pushVertexUniformData;
  ((CommandBufferInterface *) clazz->interface)->submit = submit;
  ((CommandBufferInterface *) clazz->interface)->submitAndFence = submitAndFence;
  ((CommandBufferInterface *) clazz->interface)->waitAndAcquireSwapchainTexture = waitAndAcquireSwapchainTexture;
}

/**
 * @fn Class *CommandBuffer::_CommandBuffer(void)
 * @memberof CommandBuffer
 */
Class *_CommandBuffer(void) {
  static Class *clazz;
  static Once once;

  do_once(&once, {
    clazz = _initialize(&(const ClassDef) {
      .name            = "CommandBuffer",
      .superclass      = _Object(),
      .instanceSize    = sizeof(CommandBuffer),
      .interfaceSize   = sizeof(CommandBufferInterface),
      .initialize      = initialize,
    });
  });

  return clazz;
}

#undef _Class
