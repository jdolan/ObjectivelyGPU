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
#include <math.h>
#include <string.h>

#include <Objectively/ThreadPool.h>

#include "bc7enc.h"
#include "CommandBuffer.h"
#include "CopyPass.h"
#include "Fence.h"
#include "RenderDevice.h"
#include "Texture.h"

#define _Class _Texture

#pragma mark - Object

/**
 * @see Object::dealloc(Object *)
 */
static void dealloc(Object *self) {

  Texture *this = (Texture *) self;

  if (this->device) {
    SDL_ReleaseGPUTexture(this->device->device, this->texture);
  }

  super(Object, self, dealloc);
}

#pragma mark - Texture

/**
 * @return True if @p format is block-compressed, which the GPU cannot generate mip levels for.
 * @details SDL has no query for it, but a 4x4 texel region takes sixteen times a texel's bytes
 *   in any other format, and takes one block, the same as a single texel does, in this one.
 */
static bool isCompressed(SDL_GPUTextureFormat format) {
  return SDL_CalculateGPUTextureFormatSize(format, 4, 4, 1) == SDL_CalculateGPUTextureFormatSize(format, 1, 1, 1);
}

/**
 * @return The size of one mip level of @p size texels, never less than a texel.
 */
static int levelSize(int size, Uint32 level) {
  return SDL_max(1, size >> level);
}

/**
 * @return The bytes of one layer's @p numLevels levels, packed from large to small.
 */
static Uint32 layerSize(SDL_GPUTextureFormat format, int w, int h, Uint32 numLevels) {

  Uint32 size = 0;
  for (Uint32 level = 0; level < numLevels; level++) {
    size += SDL_CalculateGPUTextureFormatSize(format, levelSize(w, level), levelSize(h, level), 1);
  }
  return size;
}

/**
 * @brief Uploads @p size bytes of pixel data into this texture.
 * @details The source data is laid out at @p pixelsPerRow pixels (texels) per row, so
 *   callers can pass strided data (e.g. an `SDL_Surface` with row padding) without first
 *   tightening it. The texture's dimensions and layer count come from its metadata, so
 *   this must be called after `initWithDevice` has populated them.
 *
 *   With @p numLevels above 1, @p pixels hold each layer's levels, from large to small, one
 *   layer after another, and @p pixelsPerRow is ignored: every level is tightly packed. A
 *   level is uploaded at its true size, even when that is smaller than a block, which
 *   Vulkan and Metal require. Row and layer strides are left 0, "as the region", which all
 *   three backends read as tightly packed; Metal reads no stride at all, and Direct3D 12
 *   repacks to its 256-byte rows itself.
 */
static void uploadPixels(Texture *self, const void *pixels, Uint32 size, Uint32 pixelsPerRow, Uint32 numLevels) {

  SDL_GPUDevice *device = self->device->device;

  SDL_GPUTransferBuffer *tbuf = SDL_CreateGPUTransferBuffer(device, &(SDL_GPUTransferBufferCreateInfo) {
    .usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD,
    .size = size,
  });
  GPU_Assert(tbuf, "SDL_CreateGPUTransferBuffer");

  void *mapped = SDL_MapGPUTransferBuffer(device, tbuf, false);
  GPU_Assert(mapped, "SDL_MapGPUTransferBuffer");

  memcpy(mapped, pixels, size);
  SDL_UnmapGPUTransferBuffer(device, tbuf);

  CommandBuffer *commands = $(self->device, acquireCommandBuffer);
  CopyPass *copyPass = $(commands, beginCopyPass);

  if (self->type == SDL_GPU_TEXTURETYPE_3D) {

    // A 3D texture's slices are addressed by depth (region.z / .d), not by layer,
    // so upload the whole volume in one region.
    $(copyPass, uploadTexture,
      &(SDL_GPUTextureTransferInfo) {
        .transfer_buffer = tbuf,
        .pixels_per_row = pixelsPerRow,
        .rows_per_layer = (Uint32) self->size.h,
      },
      &(SDL_GPUTextureRegion) {
        .texture = self->texture,
        .w = (Uint32) self->size.w,
        .h = (Uint32) self->size.h,
        .d = self->layerCountOrDepth,
      },
      false);
  } else {

    // Everything else (2D, 2D array, cube) is addressed by layer: upload one layer
    // per call from its layer-major slice of the transfer buffer. A single region
    // with d = layerCount only populates layer 0, so we must loop; a plain 2D
    // texture is simply one iteration.
    const Uint32 layers = self->layerCountOrDepth ? self->layerCountOrDepth : 1;
    const Uint32 layerBytes = size / layers;

    for (Uint32 layer = 0; layer < layers; layer++) {

      Uint32 offset = layer * layerBytes;

      for (Uint32 level = 0; level < numLevels; level++) {

        const Uint32 w = (Uint32) levelSize(self->size.w, level);
        const Uint32 h = (Uint32) levelSize(self->size.h, level);

        $(copyPass, uploadTexture,
          &(SDL_GPUTextureTransferInfo) {
            .transfer_buffer = tbuf,
            .offset = offset,
            .pixels_per_row = numLevels > 1 ? 0 : pixelsPerRow,
            .rows_per_layer = numLevels > 1 ? 0 : (Uint32) self->size.h,
          },
          &(SDL_GPUTextureRegion) {
            .texture = self->texture,
            .mip_level = level,
            .layer = layer,
            .w = w,
            .h = h,
            .d = 1,
          },
          false);

        offset += SDL_CalculateGPUTextureFormatSize(self->format, w, h, 1);
      }
    }
  }

  release(copyPass);
  $(commands, submit);
  release(commands);
  SDL_ReleaseGPUTransferBuffer(device, tbuf);
}

#pragma mark - DDS

/**
 * The file that `compress` writes and `initWithResource` reads, as a DDS with a DX10 header,
 * little-endian: the magic, the 124 byte header, the 20 byte DX10 header, and then each
 * layer's levels from large to small. These are the byte offsets of the fields that matter;
 * the rest are zero.
 */
#define DDS_MAGIC 0x20534444 // "DDS "
#define DDS_FOURCC_DX10 0x30315844 // "DX10"
#define DDS_SIZE 4 // 124
#define DDS_FLAGS 8 // caps | height | width | pixel format | mip map count | linear size
#define DDS_HEIGHT 12
#define DDS_WIDTH 16
#define DDS_LINEAR_SIZE 20 // of level 0, as the flag says
#define DDS_DEPTH 24
#define DDS_MIP_MAP_COUNT 28
#define DDS_PF_SIZE 76 // 32
#define DDS_PF_FLAGS 80 // four character code
#define DDS_PF_FOURCC 84
#define DDS_CAPS 108 // texture | mip map | complex
#define DDS_CAPS2 112 // 0x200000, a volume
#define DDS_DXGI_FORMAT 128
#define DDS_RESOURCE_DIMENSION 132 // 3, 2D
#define DDS_MISC_FLAG 136 // 4, a cube
#define DDS_ARRAY_SIZE 140
#define DDS_DATA 148

#define DDS_CAPS2_VOLUME 0x200000
#define DDS_MISC_CUBE 4
#define DDS_DIMENSION_2D 3

/**
 * Limits on what a file may claim, before anything is allocated for it. They keep a small file
 * from asking for gigabytes, and keep the pixels within the 32 bit sizes of SDL's transfer buffers.
 */
#define DDS_MAX_SIZE 16384
#define DDS_MAX_LAYERS 2048
#define DDS_MAX_BYTES (1u << 30)

/**
 * The DXGI formats that are read, and what they are on the GPU.
 */
static const struct {
  Uint32 dxgi;
  SDL_GPUTextureFormat format;
} ddsFormats[] = {
  { 28, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM },
  { 29, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM_SRGB },
  { 71, SDL_GPU_TEXTUREFORMAT_BC1_RGBA_UNORM },
  { 72, SDL_GPU_TEXTUREFORMAT_BC1_RGBA_UNORM_SRGB },
  { 74, SDL_GPU_TEXTUREFORMAT_BC2_RGBA_UNORM },
  { 75, SDL_GPU_TEXTUREFORMAT_BC2_RGBA_UNORM_SRGB },
  { 77, SDL_GPU_TEXTUREFORMAT_BC3_RGBA_UNORM },
  { 78, SDL_GPU_TEXTUREFORMAT_BC3_RGBA_UNORM_SRGB },
  { 80, SDL_GPU_TEXTUREFORMAT_BC4_R_UNORM },
  { 83, SDL_GPU_TEXTUREFORMAT_BC5_RG_UNORM },
  { 95, SDL_GPU_TEXTUREFORMAT_BC6H_RGB_UFLOAT },
  { 96, SDL_GPU_TEXTUREFORMAT_BC6H_RGB_FLOAT },
  { 98, SDL_GPU_TEXTUREFORMAT_BC7_RGBA_UNORM },
  { 99, SDL_GPU_TEXTUREFORMAT_BC7_RGBA_UNORM_SRGB },
};

static Uint32 get32(const uint8_t *bytes) {
  return bytes[0] | bytes[1] << 8 | bytes[2] << 16 | (Uint32) bytes[3] << 24;
}

static void put32(uint8_t *bytes, Uint32 value) {
  bytes[0] = value & 0xff;
  bytes[1] = value >> 8 & 0xff;
  bytes[2] = value >> 16 & 0xff;
  bytes[3] = value >> 24;
}

/**
 * @return The number of levels in a full chain, which ends at 1x1.
 */
static Uint32 fullChain(Uint32 w, Uint32 h) {

  Uint32 levels = 1;
  for (Uint32 size = SDL_max(w, h); size > 1; size >>= 1) {
    levels++;
  }
  return levels;
}

/**
 * @brief Reads the header of a DDS file that `initWithResource` can load.
 * @details The file is untrusted. Every field is checked before it is used, and the size of
 *   the pixels is computed from the header in 64 bits, from sizes already limited so that it
 *   cannot overflow, and compared with the bytes that are there.
 * @param bytes The file.
 * @param length The length of @p bytes.
 * @param info Receives what to create. Its `usage` is sampling.
 * @param size Receives the length of the pixels, all layers and levels, which begin at `DDS_DATA`.
 * @return True if the file is whole and describes a 2D texture or 2D array in a known format.
 */
static bool readDDS(const uint8_t *bytes, size_t length, SDL_GPUTextureCreateInfo *info, Uint32 *size) {

  if (bytes == NULL || length < DDS_DATA) {
    return false;
  }

  if (get32(bytes) != DDS_MAGIC || get32(bytes + DDS_SIZE) != 124 ||
      get32(bytes + DDS_PF_SIZE) != 32 || (get32(bytes + DDS_PF_FLAGS) & 0x4) == 0 ||
      get32(bytes + DDS_PF_FOURCC) != DDS_FOURCC_DX10) {
    return false;
  }

  if (get32(bytes + DDS_CAPS2) & DDS_CAPS2_VOLUME || get32(bytes + DDS_MISC_FLAG) & DDS_MISC_CUBE ||
      get32(bytes + DDS_RESOURCE_DIMENSION) != DDS_DIMENSION_2D) {
    return false;
  }

  const Uint32 w = get32(bytes + DDS_WIDTH);
  const Uint32 h = get32(bytes + DDS_HEIGHT);
  const Uint32 layers = get32(bytes + DDS_ARRAY_SIZE);
  const Uint32 levels = get32(bytes + DDS_FLAGS) & 0x20000 ? get32(bytes + DDS_MIP_MAP_COUNT) : 1;

  if (w == 0 || h == 0 || w > DDS_MAX_SIZE || h > DDS_MAX_SIZE) {
    return false;
  }

  if (layers == 0 || layers > DDS_MAX_LAYERS || levels == 0 || levels > fullChain(w, h)) {
    return false;
  }

  Uint32 i = 0;
  while (i < SDL_arraysize(ddsFormats) && ddsFormats[i].dxgi != get32(bytes + DDS_DXGI_FORMAT)) {
    i++;
  }
  if (i == SDL_arraysize(ddsFormats)) {
    return false;
  }

  const SDL_GPUTextureFormat format = ddsFormats[i].format;

  // Direct3D's rule for level 0 of a block-compressed texture
  if (isCompressed(format) && (w % 4 || h % 4)) {
    return false;
  }

  // a layer is at most 1.4 GiB, so this cannot overflow
  const uint64_t bytesNeeded = (uint64_t) layers * layerSize(format, w, h, levels);
  if (bytesNeeded > DDS_MAX_BYTES || length - DDS_DATA < bytesNeeded) {
    return false;
  }

  *info = (SDL_GPUTextureCreateInfo) {
    .type = layers > 1 ? SDL_GPU_TEXTURETYPE_2D_ARRAY : SDL_GPU_TEXTURETYPE_2D,
    .format = format,
    .usage = SDL_GPU_TEXTUREUSAGE_SAMPLER,
    .width = w,
    .height = h,
    .layer_count_or_depth = layers,
    .num_levels = levels,
    .sample_count = SDL_GPU_SAMPLECOUNT_1,
  };

  *size = (Uint32) bytesNeeded;
  return true;
}

#pragma mark - Compression

/**
 * @brief Linear error weights, not perceptual: layers hold normals with height in alpha, and
 *   specular maps with gloss in alpha, and none of it is a color to the eye.
 * @details Set by hand, because the header's `inline` initializers have no definition in C
 *   to link against.
 *
 *   No partitions, and the fastest search: on a 2048x2048 map with its levels that is 0.12 s
 *   against 0.75 s with all 64 on a diffuse map, and 0.14 s against 1.5 s on a normal map,
 *   for 2 to 3 dB of PSNR. The encoder's slower searches add 0.5 dB at most.
 */
static bc7enc_compress_block_params encoderParams(void) {

  return (bc7enc_compress_block_params) {
    .m_max_partitions_mode = 0,
    .m_weights = { 1, 1, 1, 1 },
    .m_uber_level = 0,
    .m_perceptual = BC7ENC_FALSE,
    .m_try_least_squares = BC7ENC_TRUE,
    .m_mode_partition_estimation_filterbank = BC7ENC_TRUE,
    .m_use_mode5_for_alpha = BC7ENC_TRUE,
    .m_use_mode7_for_alpha = BC7ENC_TRUE,
  };
}

/**
 * @brief Averages each 2x2 of @p src into @p dst, all four channels in their stored values.
 * @details Where @p src is odd, or a single texel wide or tall, its last texel stands in for
 *   the missing one.
 */
static void downsample(const uint8_t *src, int sw, int sh, uint8_t *dst, int dw, int dh) {

  for (int y = 0; y < dh; y++) {
    const uint8_t *row0 = src + 4 * sw * SDL_min(2 * y, sh - 1);
    const uint8_t *row1 = src + 4 * sw * SDL_min(2 * y + 1, sh - 1);

    for (int x = 0; x < dw; x++) {
      const int x0 = 4 * SDL_min(2 * x, sw - 1);
      const int x1 = 4 * SDL_min(2 * x + 1, sw - 1);

      for (int c = 0; c < 4; c++) {
        *dst++ = (row0[x0 + c] + row0[x1 + c] + row1[x0 + c] + row1[x1 + c] + 2) / 4;
      }
    }
  }
}

/**
 * @brief Encodes one row of blocks, the unit that may be spread over threads.
 * @param level The RGBA8 pixels of a level, @p w by @p h, tightly packed.
 * @param row The row of blocks, from the top.
 * @param out Receives the blocks of the row, `ceil(w / 4)` of them.
 * @details A block that reaches past the level repeats its last row and column.
 */
static void compressRow(const uint8_t *level, int w, int h, int row, const bc7enc_compress_block_params *params, uint8_t *out) {

  for (int x = 0; x < w; x += 4, out += BC7ENC_BLOCK_SIZE) {

    uint8_t block[16][4];

    for (int j = 0; j < 4; j++) {
      for (int i = 0; i < 4; i++) {
        memcpy(block[j * 4 + i], level + 4 * (w * SDL_min(row * 4 + j, h - 1) + SDL_min(x + i, w - 1)), 4);
      }
    }

    bc7enc_compress_block(out, block, params);
  }
}

/**
 * @brief A share of one level's rows of blocks, the unit that a ThreadPool is given.
 */
typedef struct {
  const uint8_t *level;
  int w, h;
  int row, rows;
  const bc7enc_compress_block_params *params;
  uint8_t *out;
} CompressJob;

/**
 * @brief Encodes the rows of one CompressJob. The jobs of a file write to bytes of their own.
 */
static void compressRows(const CompressJob *job) {

  const size_t rowBytes = (size_t) ((job->w + 3) / 4) * BC7ENC_BLOCK_SIZE;

  for (int row = 0; row < job->rows; row++) {
    compressRow(job->level, job->w, job->h, job->row + row, job->params, job->out + row * rowBytes);
  }
}

/**
 * @see ThreadFunction
 */
static ident compressJob(Thread *thread) {

  compressRows(thread->data);
  return NULL;
}

/**
 * @brief The rows of blocks in a job. A level of no more rows than this is encoded on the
 *   calling thread, and needs no job of its own.
 */
#define COMPRESS_JOB_ROWS 16

/**
 * @fn Data *Texture::compress(const SDL_GPUTextureCreateInfo *info, const void *pixels, ThreadPool *threadPool)
 * @memberof Texture
 */
static Data *compress(const SDL_GPUTextureCreateInfo *info, const void *pixels, ThreadPool *threadPool) {

  static Once once;
  do_once(&once, bc7enc_compress_block_init());

  if (info == NULL || pixels == NULL) {
    return NULL;
  }

  if (info->format != SDL_GPU_TEXTUREFORMAT_BC7_RGBA_UNORM &&
      info->format != SDL_GPU_TEXTUREFORMAT_BC7_RGBA_UNORM_SRGB) {
    return NULL;
  }

  if (info->type != SDL_GPU_TEXTURETYPE_2D && info->type != SDL_GPU_TEXTURETYPE_2D_ARRAY) {
    return NULL;
  }

  const Uint32 w = info->width, h = info->height;
  const Uint32 layers = info->type == SDL_GPU_TEXTURETYPE_2D ? 1 : info->layer_count_or_depth;
  const Uint32 levels = info->num_levels;

  if (w == 0 || h == 0 || w % 4 || h % 4 || w > DDS_MAX_SIZE || h > DDS_MAX_SIZE) {
    return NULL;
  }

  if (layers == 0 || layers > DDS_MAX_LAYERS || levels == 0 || levels > fullChain(w, h)) {
    return NULL;
  }

  const SDL_GPUTextureFormat rgbaFormat = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
  const size_t layerBytes = layerSize(info->format, w, h, levels);
  const size_t rgbaBytes = (size_t) w * h * 4;
  const size_t chainBytes = layerSize(rgbaFormat, w, h, levels) - rgbaBytes;

  const uint64_t bytes = DDS_DATA + (uint64_t) layers * layerBytes;
  if (bytes > DDS_MAX_BYTES || (uint64_t) layers * rgbaBytes > DDS_MAX_BYTES) {
    return NULL;
  }

  // levels 1 and up, of every layer; level 0 is the caller's own pixels
  uint8_t *file = calloc(1, bytes);
  uint8_t *chain = malloc(SDL_max(layers * chainBytes, 1));
  if (file == NULL || chain == NULL) {
    free(file);
    free(chain);
    return NULL;
  }

  put32(file, DDS_MAGIC);
  put32(file + DDS_SIZE, 124);
  put32(file + DDS_FLAGS, 0x1 | 0x2 | 0x4 | 0x1000 | 0x20000 | 0x80000);
  put32(file + DDS_HEIGHT, h);
  put32(file + DDS_WIDTH, w);
  put32(file + DDS_LINEAR_SIZE, SDL_CalculateGPUTextureFormatSize(info->format, w, h, 1));
  put32(file + DDS_DEPTH, 1);
  put32(file + DDS_MIP_MAP_COUNT, levels);
  put32(file + DDS_PF_SIZE, 32);
  put32(file + DDS_PF_FLAGS, 0x4);
  put32(file + DDS_PF_FOURCC, DDS_FOURCC_DX10);
  put32(file + DDS_CAPS, 0x1000 | 0x400000 | 0x8);
  put32(file + DDS_DXGI_FORMAT, info->format == SDL_GPU_TEXTUREFORMAT_BC7_RGBA_UNORM ? 98 : 99);
  put32(file + DDS_RESOURCE_DIMENSION, DDS_DIMENSION_2D);
  put32(file + DDS_ARRAY_SIZE, layers);

  // the smaller levels first, from the one above each, which is cheap beside the encoding
  for (Uint32 layer = 0; layer < layers; layer++) {

    const uint8_t *above = (const uint8_t *) pixels + layer * rgbaBytes;
    uint8_t *next = chain + layer * chainBytes;

    for (Uint32 l = 1; l < levels; l++) {
      const int lw = levelSize(w, l), lh = levelSize(h, l);
      downsample(above, levelSize(w, l - 1), levelSize(h, l - 1), next, lw, lh);
      above = next;
      next += 4 * lw * lh;
    }
  }

  const bc7enc_compress_block_params params = encoderParams();

  // Then the rows of blocks. A level of more than COMPRESS_JOB_ROWS rows is cut into jobs, which
  // the pool takes; the small ones are encoded here, meanwhile.
  size_t numJobs = 0;
  for (Uint32 l = 0; l < levels; l++) {
    const int rows = (levelSize(h, l) + 3) / 4;
    numJobs += rows > COMPRESS_JOB_ROWS ? (rows + COMPRESS_JOB_ROWS - 1) / COMPRESS_JOB_ROWS : 0;
  }
  numJobs *= layers;

  CompressJob *jobs = malloc(SDL_max(numJobs, 1) * sizeof(*jobs));
  ThreadPoolWork **works = threadPool ? malloc(SDL_max(numJobs, 1) * sizeof(*works)) : NULL;
  if (jobs == NULL || (threadPool && works == NULL)) {
    free(jobs);
    free(works);
    free(file);
    free(chain);
    return NULL;
  }

  size_t job = 0;
  for (Uint32 layer = 0; layer < layers; layer++) {

    const uint8_t *next = chain + layer * chainBytes;
    uint8_t *out = file + DDS_DATA + layer * layerBytes;

    for (Uint32 l = 0; l < levels; l++) {

      const int lw = levelSize(w, l), lh = levelSize(h, l);
      const int rows = (lh + 3) / 4;
      const size_t rowBytes = (size_t) ((lw + 3) / 4) * BC7ENC_BLOCK_SIZE;

      const uint8_t *level = l ? next : (const uint8_t *) pixels + layer * rgbaBytes;
      const CompressJob whole = { level, lw, lh, 0, rows, &params, out };

      if (rows <= COMPRESS_JOB_ROWS) {
        compressRows(&whole);
      } else {
        for (int row = 0; row < rows; row += COMPRESS_JOB_ROWS) {
          jobs[job] = whole;
          jobs[job].row = row;
          jobs[job].rows = SDL_min(COMPRESS_JOB_ROWS, rows - row);
          jobs[job].out = out + row * rowBytes;
          if (works) {
            works[job] = $(threadPool, execute, compressJob, &jobs[job]);
          } else {
            compressRows(&jobs[job]);
          }
          job++;
        }
      }

      out += rowBytes * rows;
      if (l) {
        next += 4 * lw * lh;
      }
    }
  }

  // wait runs a job that is still queued on this thread, so the caller takes a share too
  for (size_t i = 0; works && i < job; i++) {
    $(threadPool, wait, works[i]);
  }

  free(works);
  free(jobs);
  free(chain);

  return $$(Data, dataWithMemory, file, bytes);
}

/**
 * @fn Texture *Texture::initWithDevice(Texture *self, RenderDevice *device, const SDL_GPUTextureCreateInfo *info, const void *pixels)
 * @memberof Texture
 */
static Texture *initWithDevice(Texture *self, RenderDevice *device, const SDL_GPUTextureCreateInfo *info, const void *pixels) {

  assert(device);
  assert(info);

  self = (Texture *) super(Object, self, init);
  if (self) {

    self->device = device;

    self->texture = SDL_CreateGPUTexture(device->device, info);
    GPU_Assert(self->texture, "SDL_CreateGPUTexture");

    self->format = info->format;
    self->size = MakeSize((int) info->width, (int) info->height);
    self->type = info->type;
    self->usage = info->usage;
    self->layerCountOrDepth = info->layer_count_or_depth;
    self->numLevels = info->num_levels;
    self->sampleCount = info->sample_count;

    if (pixels) {

      // the GPU cannot make the smaller levels of a block-compressed texture, so they come with it
      const bool chain = isCompressed(info->format) && info->type != SDL_GPU_TEXTURETYPE_3D;
      const Uint32 numLevels = chain ? info->num_levels : 1;
      const Uint32 layers = info->type == SDL_GPU_TEXTURETYPE_3D ? 1 : SDL_max(info->layer_count_or_depth, 1u);

      const Uint32 size = info->type == SDL_GPU_TEXTURETYPE_3D
        ? SDL_CalculateGPUTextureFormatSize(info->format, info->width, info->height, info->layer_count_or_depth)
        : layers * layerSize(info->format, self->size.w, self->size.h, numLevels);

      uploadPixels(self, pixels, size, info->width, numLevels);
    }
  }

  return self;
}

/**
 * @fn Texture *Texture::initWithResource(Texture *self, RenderDevice *device, const Resource *resource)
 * @memberof Texture
 */
static Texture *initWithResource(Texture *self, RenderDevice *device, const Resource *resource) {

  assert(device);

  SDL_GPUTextureCreateInfo info;
  Uint32 size;

  if (resource == NULL || resource->data == NULL ||
      !readDDS(resource->data->bytes, resource->data->length, &info, &size) ||
      !$(device, textureSupportsFormat, info.format, info.type, info.usage)) {

    return release(self);
  }

  const uint8_t *pixels = resource->data->bytes + DDS_DATA;

  if (isCompressed(info.format)) {
    // its levels go up with it, in the same layout
    return $(self, initWithDevice, device, &info, pixels);
  }

  self = $(self, initWithDevice, device, &info, NULL);
  if (self) {
    uploadPixels(self, pixels, size, 0, info.num_levels);
  }

  return self;
}

/**
 * @fn Texture *Texture::initWithResourceName(Texture *self, RenderDevice *device, const char *name)
 * @memberof Texture
 */
static Texture *initWithResourceName(Texture *self, RenderDevice *device, const char *name) {

  assert(name);

  Resource *resource = $$(Resource, resourceWithName, name);
  if (resource == NULL) {
    return release(self);
  }

  self = $(self, initWithResource, device, resource);

  release(resource);

  return self;
}

/**
 * @fn Texture *Texture::initWithSurface(Texture *self, RenderDevice *device, SDL_Surface *surface, SDL_GPUTextureUsageFlags usage, bool generateMipmaps)
 * @memberof Texture
 */
static Texture *initWithSurface(Texture *self, RenderDevice *device, SDL_Surface *surface, SDL_GPUTextureUsageFlags usage, bool generateMipmaps) {

  assert(device);
  assert(surface);

  SDL_Surface *rgba = surface->format == SDL_PIXELFORMAT_RGBA32
    ? surface
    : SDL_ConvertSurface(surface, SDL_PIXELFORMAT_RGBA32);
  GPU_Assert(rgba, "SDL_ConvertSurface");

  const Uint32 numLevels = generateMipmaps ? (Uint32) (floorf(log2f((float) SDL_min(rgba->w, rgba->h))) + 1) : 1;
  if (generateMipmaps) {
    usage |= SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
  }

  // Create the texture empty, then upload respecting the surface's row pitch — an
  // SDL_Surface's pitch is often larger than width * bytesPerPixel (alignment, or a
  // sub-surface of an atlas), so assuming tightly-packed rows would skew the image.
  self = $(self, initWithDevice, device, &(SDL_GPUTextureCreateInfo) {
    .type = SDL_GPU_TEXTURETYPE_2D,
    .format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
    .usage = usage,
    .width = (Uint32) rgba->w,
    .height = (Uint32) rgba->h,
    .layer_count_or_depth = 1,
    .num_levels = numLevels,
    .sample_count = SDL_GPU_SAMPLECOUNT_1,
  }, NULL);

  if (self) {
    const Uint32 bytesPerPixel = SDL_BYTESPERPIXEL(rgba->format);
    uploadPixels(self, rgba->pixels,
      (Uint32) rgba->pitch * (Uint32) rgba->h,
      (Uint32) rgba->pitch / bytesPerPixel, 1);

    if (generateMipmaps) {
      // Mipmap generation is not a copy-pass operation and must run outside any pass,
      // so it gets its own one-shot command buffer after the base level upload above.
      CommandBuffer *commands = $(device, acquireCommandBuffer);
      $(commands, generateMipmaps, self->texture);
      $(commands, submit);
      release(commands);
    }
  }

  if (rgba != surface) {
    SDL_DestroySurface(rgba);
  }

  return self;
}

/**
 * @fn void Texture::setName(Texture *self, const char *name)
 * @memberof Texture
 */
static void setName(Texture *self, const char *name) {

  assert(self);

  SDL_SetGPUTextureName(self->device->device, self->texture, name);
}

/**
 * @fn void *Texture::downloadPixels(const Texture *self)
 * @memberof Texture
 */
static void *downloadPixels(const Texture *self) {

  assert(self);

  SDL_GPUDevice *device = self->device->device;

  const Uint32 size = SDL_CalculateGPUTextureFormatSize(self->format, (Uint32) self->size.w, (Uint32) self->size.h, 1);

  SDL_GPUTransferBuffer *tbuf = SDL_CreateGPUTransferBuffer(device, &(SDL_GPUTransferBufferCreateInfo) {
    .usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD,
    .size = size,
  });
  GPU_Assert(tbuf, "SDL_CreateGPUTransferBuffer");

  CommandBuffer *commands = $(self->device, acquireCommandBuffer);
  CopyPass *copyPass = $(commands, beginCopyPass);

  $(copyPass, downloadTexture,
    &(SDL_GPUTextureRegion) {
      .texture = self->texture,
      .w = (Uint32) self->size.w,
      .h = (Uint32) self->size.h,
      .d = 1,
    },
    &(SDL_GPUTextureTransferInfo) {
      .transfer_buffer = tbuf,
      .pixels_per_row = (Uint32) self->size.w,
      .rows_per_layer = (Uint32) self->size.h,
    });

  release(copyPass);

  // Downloads are asynchronous: block on a fence before mapping the transfer
  // buffer, so the caller always sees complete data. Not suited to per-frame use.
  Fence *fence = $(commands, submitAndFence);
  release(commands);
  $(fence, wait);
  release(fence);

  void *mapped = SDL_MapGPUTransferBuffer(device, tbuf, false);
  GPU_Assert(mapped, "SDL_MapGPUTransferBuffer");

  void *pixels = malloc(size);
  memcpy(pixels, mapped, size);

  SDL_UnmapGPUTransferBuffer(device, tbuf);
  SDL_ReleaseGPUTransferBuffer(device, tbuf);

  return pixels;
}

/**
 * @fn Fence *Texture::downloadSurfaceAsync(const Texture *self, SDL_Surface *surface)
 * @memberof Texture
 */
static Fence *downloadSurfaceAsync(const Texture *self, SDL_Surface *surface) {

  assert(self);
  assert(surface);

  CommandBuffer *commands = $(self->device, acquireCommandBuffer);
  CopyPass *copyPass = $(commands, beginCopyPass);

  $(copyPass, downloadSurface, self, surface);
  release(copyPass);

  Fence *fence = $(commands, submitAndFence);
  release(commands);

  return fence;
}

/**
 * @fn void Texture::downloadSurface(const Texture *self, SDL_Surface *surface)
 * @memberof Texture
 */
static void downloadSurface(const Texture *self, SDL_Surface *surface) {

  Fence *fence = downloadSurfaceAsync(self, surface);
  GPU_Assert($(fence, wait), "Fence::wait");
  release(fence);
}

#pragma mark - Class lifecycle

/**
 * @see Class::initialize(Class *)
 */
static void initialize(Class *clazz) {

  ((ObjectInterface *) clazz->interface)->dealloc = dealloc;

  ((TextureInterface *) clazz->interface)->compress = compress;
  ((TextureInterface *) clazz->interface)->initWithDevice = initWithDevice;
  ((TextureInterface *) clazz->interface)->initWithResource = initWithResource;
  ((TextureInterface *) clazz->interface)->initWithResourceName = initWithResourceName;
  ((TextureInterface *) clazz->interface)->initWithSurface = initWithSurface;
  ((TextureInterface *) clazz->interface)->setName = setName;
  ((TextureInterface *) clazz->interface)->downloadPixels = downloadPixels;
  ((TextureInterface *) clazz->interface)->downloadSurface = downloadSurface;
  ((TextureInterface *) clazz->interface)->downloadSurfaceAsync = downloadSurfaceAsync;
}

/**
 * @fn Class *Texture::_Texture(void)
 * @memberof Texture
 */
Class *_Texture(void) {
  static Class *clazz;
  static Once once;

  do_once(&once, {
    clazz = _initialize(&(const ClassDef) {
      .name            = "Texture",
      .superclass      = _Object(),
      .instanceSize    = sizeof(Texture),
      .interfaceSize   = sizeof(TextureInterface),
      .initialize      = initialize,
    });
  });

  return clazz;
}

#undef _Class
