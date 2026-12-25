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

#pragma once

#include <SDL3/SDL_gpu.h>
#include <SDL3/SDL_surface.h>

#include <Objectively/Data.h>
#include <Objectively/Object.h>
#include <Objectively/Resource.h>

#include <ObjectivelyGPU/Types.h>

/**
 * @file
 * @brief Texture wraps an `SDL_GPUTexture`, owning its handle and metadata.
 */

typedef struct RenderDevice RenderDevice;
typedef struct Texture Texture;
typedef struct TextureInterface TextureInterface;
typedef struct Fence Fence;

// Declared, and its header not included: on Windows that brings in <windows.h>, for all who include this one
typedef struct ThreadPool ThreadPool;

/**
 * @brief An `SDL_GPUTexture` and the metadata describing it.
 *
 * Texture owns its underlying `SDL_GPUTexture` and releases it in `dealloc`,
 * so a Texture is freed with `release` like any other Objectively object —
 * there is no separate device-level release call:
 *
 * @code
 *   Texture *texture = $(renderDevice, createTexture, &info, pixels);
 *   // ... use texture->texture, texture->size, texture->format ...
 *   release(texture);
 * @endcode
 *
 * The metadata fields are populated at initialization from the
 * `SDL_GPUTextureCreateInfo` and are immutable thereafter.
 *
 * @extends Object
 */
struct Texture {

  /**
   * @brief The superclass.
   */
  Object object;

  /**
   * @brief The interface type.
   * @protected
   */
  TextureInterface *interface[0];

  /**
   * @brief The underlying SDL texture.
   */
  SDL_GPUTexture *texture;

  /**
   * @brief The pixel format.
   */
  SDL_GPUTextureFormat format;

  /**
   * @brief The texture dimensions in pixels.
   */
  SDL_Size size;

  /**
   * @brief The texture type (2D, cube, 3D, array).
   */
  SDL_GPUTextureType type;

  /**
   * @brief The usage flags the texture was created with.
   */
  SDL_GPUTextureUsageFlags usage;

  /**
   * @brief The depth (3D) or layer count (array/cube), or 1.
   */
  Uint32 layerCountOrDepth;

  /**
   * @brief The number of mip levels.
   */
  Uint32 numLevels;

  /**
   * @brief The MSAA sample count.
   */
  SDL_GPUSampleCount sampleCount;

  /**
   * @brief The RenderDevice that owns this texture.
   * @remarks Weak: a resource MUST NOT outlive the device that owns it.
   * @private
   */
  RenderDevice *device;
  
  /**
   * @brief User data.
   */
  ident data;
};

/**
 * @brief The Texture interface.
 */
struct TextureInterface {

  /**
   * @brief The superclass interface.
   */
  ObjectInterface objectInterface;

  /**
   * @fn Texture *Texture::initWithDevice(Texture *self, RenderDevice *device, const SDL_GPUTextureCreateInfo *info, const void *pixels)
   * @brief Initializes this Texture, creating its `SDL_GPUTexture` and optionally uploading pixel data.
   * @details This is the designated initializer. When @p pixels is non-NULL, a
   *   temporary upload transfer buffer is allocated, @p pixels is copied into it,
   *   a copy pass is recorded and submitted, so the texture is GPU-resident before
   *   returning. The upload size is computed with `SDL_CalculateGPUTextureFormatSize`, so
   *   block-compressed formats (BCn, ASTC, …) are handled correctly; @p pixels must be
   *   tightly packed for @p info's format.
   *
   *   For most formats only mip level 0 is uploaded, and the caller generates the rest.
   *   A block-compressed format cannot be generated on the GPU, so for it @p pixels hold
   *   every level that `info->num_levels` names: each layer's levels, from large to small,
   *   one layer after another, the layout of a DDS file. A level is `max(1, size >> level)`
   *   texels on a side; one smaller than a block is stored as a whole block.
   * @param self The Texture.
   * @param device The RenderDevice used to create and release the texture. Retained.
   * @param info Texture creation parameters (format, type, dimensions, usage, etc.).
   * @param pixels Initial tightly-packed pixel data to upload, or `NULL` to leave the texture uninitialised.
   * @return The initialized Texture, or `NULL` on failure.
   * @memberof Texture
   */
  Texture *(*initWithDevice)(Texture *self, RenderDevice *device, const SDL_GPUTextureCreateInfo *info, const void *pixels);

  /**
   * @fn Texture *Texture::initWithResource(Texture *self, RenderDevice *device, const Resource *resource)
   * @brief Initializes this Texture from a DDS file with a DX10 header, uploading every level.
   * @details The size, format, layer count and level count come from the file. Only 2D
   *   textures and 2D arrays are read, in the formats BC1 through BC7 and RGBA8 (UNORM and
   *   SRGB), and the texture is made for sampling. The file is untrusted: it may be cut
   *   short, or lie about its size, and every length is checked against the header before
   *   a byte is read.
   * @param self The Texture.
   * @param device The RenderDevice used to create and release the texture.
   * @param resource The resource to load. Not retained.
   * @return The initialized Texture, or `NULL` (and @p self is released) if @p resource is
   *   `NULL`, the file is not valid, or @p device cannot sample its format. The caller falls back.
   * @memberof Texture
   */
  Texture *(*initWithResource)(Texture *self, RenderDevice *device, const Resource *resource);

  /**
   * @fn Texture *Texture::initWithResourceName(Texture *self, RenderDevice *device, const char *name)
   * @brief Initializes this Texture from the named resource; see `Texture::initWithResource`.
   * @param self The Texture.
   * @param device The RenderDevice used to create and release the texture.
   * @param name The resource name, searched along the Resource paths.
   * @return The initialized Texture, or `NULL` (and @p self is released) on failure.
   * @memberof Texture
   */
  Texture *(*initWithResourceName)(Texture *self, RenderDevice *device, const char *name);

  /**
   * @fn Texture *Texture::initWithSurface(Texture *self, RenderDevice *device, SDL_Surface *surface, SDL_GPUTextureUsageFlags usage, bool generateMipmaps)
   * @brief Initializes this Texture from an `SDL_Surface`, uploading its pixels immediately.
   * @details Converts @p surface to `SDL_PIXELFORMAT_RGBA32` if needed, derives the
   *   dimensions from the surface, and uploads as `SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM`.
   *   The surface's row `pitch` is respected, so padded rows (alignment, or a sub-surface
   *   of an atlas) upload correctly. The surface is neither modified nor freed.
   * @param self The Texture.
   * @param device The RenderDevice used to create and release the texture. Retained.
   * @param surface The source surface. Must not be NULL.
   * @param usage Texture usage flags (e.g. `SDL_GPU_TEXTUREUSAGE_SAMPLER`).
   * @param mipmaps If true, a full mip chain is allocated (level count derived from the
   *   surface's smaller dimension) and generated after the base level upload; this adds
   *   `SDL_GPU_TEXTUREUSAGE_COLOR_TARGET` to @p usage, since mipmap generation is a blit.
   *   If false, only mip level 0 exists, matching prior behavior.
   * @return The initialized Texture, or `NULL` on failure.
   * @memberof Texture
   */
  Texture *(*initWithSurface)(Texture *self, RenderDevice *device, SDL_Surface *surface, SDL_GPUTextureUsageFlags usage, bool generateMipmaps);

  /**
   * @static
   * @fn Data *Texture::compress(const SDL_GPUTextureCreateInfo *info, const void *pixels, ThreadPool *threadPool)
   * @brief Compresses RGBA8 pixels to BC7 and returns them as a DDS file with a DX10 header.
   * @details Needs no GPU and may be called from any thread. It is slow, and synchronous. The result
   *   loads with `Texture::initWithResource`, and its levels are in the layout that
   *   `Texture::initWithDevice` takes for a block-compressed format.
   *
   *   The smaller levels are made here, each from the level above it, by averaging every
   *   2x2 texels of all four channels in their stored values: no gamma, and no
   *   renormalising of normals, as the GPU's linear blit does it. A level smaller than a
   *   block is padded by repeating its last row and column. Error is weighed in R, G, B
   *   and A equally, because layers hold normals with height in alpha, and specular maps
   *   with gloss in it.
   * @param info The target. `format` must be `SDL_GPU_TEXTUREFORMAT_BC7_RGBA_UNORM` or its
   *   `_SRGB`; `type` 2D, or 2D array with `layer_count_or_depth` layers; `num_levels`
   *   from 1 to the full chain, which ends at 1x1. `width` and `height` MUST be multiples of 4.
   * @param pixels RGBA8, tightly packed, level 0 only, one layer after another. They MUST NOT
   *   change until `compress` returns.
   * @param threadPool A ThreadPool to share the encoding with, or `NULL` to do it all on the
   *   calling thread. The caller's thread takes a share too, and `compress` returns when all of
   *   it is done, retaining nothing. The file is the same, byte for byte, with any pool and with
   *   none. A caller MAY run `compress` as a job of the pool that it passes, and from several
   *   jobs at once: ThreadPool::wait runs a queued job on the thread that waits, so a job that
   *   waits for its own pool's work does not deadlock.
   * @return The file, or `NULL` if @p info is not as above or memory runs out.
   * @memberof Texture
   */
  Data *(*compress)(const SDL_GPUTextureCreateInfo *info, const void *pixels, ThreadPool *threadPool);

  /**
   * @fn void Texture::setName(Texture *self, const char *name)
   * @brief Assigns a debug label to this texture, visible in GPU capture tools.
   * @param self The Texture.
   * @param name A null-terminated debug name string.
   * @memberof Texture
   */
  void (*setName)(Texture *self, const char *name);

  /**
   * @fn void *Texture::downloadPixels(const Texture *self)
   * @brief Downloads mip level 0, layer 0 of this texture to a newly allocated buffer.
   * @details Blocks until the download completes (records a copy pass, submits it with
   *   a fence, and waits on that fence), so this is not suited to per-frame use. The
   *   returned buffer is tightly packed in @p self's native `format` and sized per
   *   `SDL_CalculateGPUTextureFormatSize`; the caller is responsible for interpreting
   *   the pixel format and freeing the buffer with `free`.
   * @param self The Texture.
   * @return A newly allocated buffer of downloaded pixel data. GPU_Asserts on failure.
   * @memberof Texture
   */
  void *(*downloadPixels)(const Texture *self);

  /**
   * @fn void Texture::downloadSurface(const Texture *self, SDL_Surface *surface)
   * @brief Downloads this texture into an SDL surface and blocks until it completes.
   * @details Records a surface download, submits it with a fence, and waits for the
   *   fence before returning. The surface must remain valid and unmodified until
   *   this method returns. Only 2D 8-bit RGBA/BGRA textures are supported, and the
   *   surface dimensions must not exceed the texture dimensions.
   * @param self The Texture.
   * @param surface The destination surface. Must not be NULL.
   * @memberof Texture
   */
  void (*downloadSurface)(const Texture *self, SDL_Surface *surface);

  /**
   * @fn Fence *Texture::downloadSurfaceAsync(const Texture *self, SDL_Surface *surface)
   * @brief Begins downloading this texture into an SDL surface.
   * @details Returns a fence that completes the download when it signals. The
   *   surface must remain valid and unmodified until the fence signals. Only 2D
   *   8-bit RGBA/BGRA textures are supported, and the surface dimensions must not
   *   exceed the texture dimensions. The returned Fence must be released by the
   *   caller.
   * @param self The Texture.
   * @param surface The destination surface. Must not be NULL.
   * @return A new Fence, retained. GPU_Asserts on failure.
   * @memberof Texture
   */
  Fence *(*downloadSurfaceAsync)(const Texture *self, SDL_Surface *surface);
};

/**
 * @fn Class *Texture::_Texture(void)
 * @brief The Texture archetype.
 * @return The Texture Class.
 * @memberof Texture
 */
OBJECTIVELYGPU_EXPORT Class *_Texture(void);
