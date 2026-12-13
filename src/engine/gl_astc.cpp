// ASTC textures of the OpenGL ES 3.2 path (gl_astc.h). Everything here runs on the game's thread, which has the GL
// context; the encoder's worker threads and the cache's writer thread have their own locks.

#include "gl_astc.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include <SDL3/SDL_log.h>

#include "glad.h"
#include "AstcTextures.h"
#include "gl_texturecache.h"

namespace {

// Bump when what an upload makes of the same pixels changes in a way the encoder's revision does not tell: the
// footprints chosen, the alpha check, the record. Part of every texture's hash and every record's key.
const uint32_t D64_ASTC_VERSION = 1;

// The largest alpha error a texture with transparency may come out with: below a sixteenth, an alpha tested texel
// (the engine tests alpha > 0.2) of a 0 / 255 mask cannot flip, a blended one's opacity changes by 6% at most
const int MAX_ALPHA_ERROR = 16;

// The disk cache's limit: Doom 64's own textures come to some 30 MB of ASTC, mods add theirs
const uint64_t DISK_CACHE_BYTES = 1024ULL * 1024 * 1024;

// NG-GL4ES hands the driver's own string out for glGetString(name | 0x10000); its GL_VERSION is the desktop one
// it emulates
const GLenum GL4ES_DRIVER_STRING = 0x10000;

bool s_active = false;

// The launcher's setTextureCacheData (JNA, the java side's thread): the cache is started at its first use, here
std::atomic<bool> s_cacheEnabled{false};
std::mutex s_cacheDirMutex;
std::string s_cacheDir;

// A record by source: what the texture of a key is
struct SourceRecord {
    uint32_t version;       // D64_ASTC_VERSION
    int32_t width;
    int32_t height;
    uint32_t glFormat;      // 0: kept uncompressed (the alpha did not survive): no new attempt
    uint64_t chainHash;     // the texture in the cache
    uint32_t chainSize;
    uint32_t alphaClass;    // GLASTC_ALPHA_*
};

// the game thread's buffers
std::vector<uint8_t> s_astc;
std::vector<uint8_t> s_rgba;

struct LevelStats {
    unsigned bySource = 0, fromCache = 0, compressed = 0, retried = 0, uncompressed = 0, recorded = 0;
} s_stats;

bool CacheOn() {
    if (!s_cacheEnabled.load(std::memory_order_acquire)) {
        return false;
    }
    static std::once_flag started;
    std::call_once(started, []() {
        std::string dir;
        {
            std::lock_guard<std::mutex> lock(s_cacheDirMutex);
            dir = s_cacheDir;
        }
        TextureCache::Instance().Init(dir.c_str(), DISK_CACHE_BYTES);
    });
    return TextureCache::Instance().Initialized();
}

uint64_t MixHash(uint64_t hash, const void* data, size_t size) {
    const uint8_t* bytes = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < size; i++) {
        hash ^= bytes[i];
        hash *= 1099511628211ULL;
    }
    return hash;
}

// A texture from the RAM cache, else from the disk (and into RAM then)
bool GetCached(uint64_t hash, int width, int height, uint32_t glFormat, size_t size) {
    size_t got = 0;
    TextureCache& cache = TextureCache::Instance();
    if (cache.TryGetFromRamCache(hash, s_astc, &got) && got == size) {
        return true;
    }
    if (cache.TryGetCached(hash, width, height, static_cast<int>(glFormat), 1, s_astc, &got) && got == size) {
        cache.SaveToRamCache(hash, s_astc.data(), size, width, height, glFormat);
        return true;
    }
    return false;
}

// One level (the engine's textures have no mipmaps) into the texture bound to GL_TEXTURE_2D. A driver that refuses
// it turns ASTC off for the rest of the run: the textures go up uncompressed.
bool Upload(uint32_t glFormat, int width, int height, const uint8_t* data, size_t size) {
    for (int i = 0; i < 8 && glGetError() != GL_NO_ERROR; i++) {
    }
    glCompressedTexImage2D(GL_TEXTURE_2D, 0, glFormat, width, height, 0, static_cast<GLsizei>(size), data);
    const GLenum error = glGetError();
    if (error == GL_NO_ERROR) {
        return true;
    }
    SDL_Log("ASTC textures: glCompressedTexImage2D of a %dx%d texture, format 0x%04X, failed (GL error 0x%04X): "
            "the textures go up uncompressed from now on\n", width, height, glFormat, error);
    s_active = false;
    return false;
}

void RecordSource(uint64_t key, int width, int height, uint32_t glFormat, uint64_t chainHash, size_t chainSize,
                  int alphaClass) {
    if (key == 0) {
        return;
    }
    SourceRecord record;
    memset(&record, 0, sizeof(record));
    record.version = D64_ASTC_VERSION;
    record.width = width;
    record.height = height;
    record.glFormat = glFormat;
    record.chainHash = chainHash;
    record.chainSize = static_cast<uint32_t>(chainSize);
    record.alphaClass = static_cast<uint32_t>(alphaClass);
    TextureCache::Instance().SaveSourceRecordAsync(key, &record, sizeof(record));
    s_stats.recorded++;
}

}  // namespace

extern "C" {

// JNA (the launcher's thread): the cache on or off, and its folder (a null or empty folder: off)
__attribute__((used)) __attribute__((visibility("default")))
void setTextureCacheData(const int enableTextureCache, const char* pathToTextureCacheDir) {
    {
        std::lock_guard<std::mutex> lock(s_cacheDirMutex);
        s_cacheDir = pathToTextureCacheDir != nullptr ? pathToTextureCacheDir : "";
    }
    s_cacheEnabled.store(enableTextureCache != 0, std::memory_order_release);
}

void GL_AstcInit(int useGLES2_0) {
    if (useGLES2_0) {
        s_active = false;
        SDL_Log("ASTC textures: off, the OpenGL ES 2.0 path uploads the PNG textures as before\n");
        return;
    }
    // the driver behind NG-GL4ES: ASTC LDR is core in OpenGL ES 3.2, an extension below
    const char* version = reinterpret_cast<const char*>(glGetString(GL_VERSION | GL4ES_DRIVER_STRING));
    const char* extensions = reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS | GL4ES_DRIVER_STRING));
    int major = 0, minor = 0;
    const bool parsed = version != nullptr && std::sscanf(version, "OpenGL ES %d.%d", &major, &minor) == 2;
    s_active = parsed && astctex::ContextDecodesASTC(major, minor, true, extensions) &&
               glad_glCompressedTexImage2D != nullptr;
    for (int i = 0; i < 8 && glGetError() != GL_NO_ERROR; i++) {
    }
    SDL_Log("ASTC textures: %s (driver: %s)\n", s_active ? "on" : "off, the textures go up uncompressed",
            version != nullptr ? version : "no version string");
    if (s_active) {
        SDL_Log("%s; textures with transparency 4x4, alpha error at most %d\n", astctex::Describe(), MAX_ALPHA_ERROR);
    }
}

int GL_AstcActive(void) {
    return s_active ? 1 : 0;
}

int GL_AstcCacheOn(void) {
    return s_active && CacheOn() ? 1 : 0;
}

uint64_t GL_AstcSourceKey(uint64_t pngKey, int kind) {
    if (!s_active || !CacheOn()) {
        return 0;
    }
    uint64_t key = 14695981039346656037ULL;
    const uint32_t parts[] = {D64_ASTC_VERSION, astctex::EncoderRevision(), static_cast<uint32_t>(kind)};
    key = MixHash(key, parts, sizeof(parts));
    key = MixHash(key, &pngKey, sizeof(pngKey));
    return key != 0 ? key : 1;
}

int GL_AstcBySource(uint64_t key, int upload, glastc_info_t* info) {
    if (key == 0 || !s_active) {
        return 0;
    }
    std::vector<uint8_t> data;
    if (!TextureCache::Instance().TryGetSourceRecord(key, data) || data.size() != sizeof(SourceRecord)) {
        return 0;
    }
    SourceRecord record;
    memcpy(&record, data.data(), sizeof(record));
    if (record.version != D64_ASTC_VERSION || record.width <= 0 || record.width > 8192 || record.height <= 0 ||
        record.height > 8192) {
        return 0;
    }
    if (info != nullptr) {
        info->width = record.width;
        info->height = record.height;
        info->alphaClass = static_cast<int>(record.alphaClass);
    }
    if (record.glFormat == 0) {
        return 2;
    }
    if (!upload) {
        return 1;
    }
    astctex::Footprint footprint;
    if (!astctex::FromGLFormat(record.glFormat, &footprint, nullptr) ||
        astctex::LevelSize(record.width, record.height, footprint) != record.chainSize ||
        !GetCached(record.chainHash, record.width, record.height, record.glFormat, record.chainSize) ||
        !Upload(record.glFormat, record.width, record.height, s_astc.data(), record.chainSize)) {
        return 0;    // (evicted from the cache: decoded and compressed again, and recorded again)
    }
    s_stats.bySource++;
    return 1;
}

int GL_AstcUpload(const unsigned char* pixels, int width, int height, int channels, int kind, uint64_t key,
                  glastc_info_t* info) {
    if (!s_active || pixels == nullptr || width <= 0 || height <= 0 || (channels != 3 && channels != 4)) {
        return 0;
    }
    const size_t texels = static_cast<size_t>(width) * static_cast<size_t>(height);
    const uint8_t* rgba = pixels;
    if (channels == 3) {
        // (an image without alpha: opaque)
        s_rgba.resize(texels * 4);
        for (size_t i = 0; i < texels; i++) {
            s_rgba[i * 4 + 0] = pixels[i * 3 + 0];
            s_rgba[i * 4 + 1] = pixels[i * 3 + 1];
            s_rgba[i * 4 + 2] = pixels[i * 3 + 2];
            s_rgba[i * 4 + 3] = 255;
        }
        rgba = s_rgba.data();
    }
    int alphaClass = 0;
    for (size_t i = 0; i < texels && alphaClass != (GLASTC_ALPHA_ZERO | GLASTC_ALPHA_FULL | GLASTC_ALPHA_BETWEEN); i++) {
        const uint8_t a = rgba[i * 4 + 3];
        alphaClass |= a == 0 ? GLASTC_ALPHA_ZERO : a == 255 ? GLASTC_ALPHA_FULL : GLASTC_ALPHA_BETWEEN;
    }
    if (info != nullptr) {
        info->width = width;
        info->height = height;
        info->alphaClass = alphaClass;
    }
    const bool transparent = (alphaClass & (GLASTC_ALPHA_ZERO | GLASTC_ALPHA_BETWEEN)) != 0;

    // the interface 1:1 and whatever is transparent at 4x4, the rest at the launcher's block size
    const astctex::Footprint footprint =
            kind == GLASTC_GFX || transparent ? astctex::DetailFootprint() : astctex::WorldFootprint();
    const uint32_t glFormat = astctex::GLFormat(footprint, false);
    const size_t size = astctex::LevelSize(width, height, footprint);

    const bool cached = CacheOn();
    uint64_t hash = 0;
    bool have = false;
    if (cached) {
        hash = ComputeTextureHash(rgba, texels * 4, width, height, static_cast<int>(glFormat));
        hash ^= FNV1a_Hash(&D64_ASTC_VERSION, sizeof(D64_ASTC_VERSION)) * 131;
        have = GetCached(hash, width, height, glFormat, size);
    }
    if (have) {
        s_stats.fromCache++;
    } else {
        s_astc.resize(size);
        bool ok;
        if (transparent) {
            bool retried = false;
            ok = astctex::EncodeCheckedAlpha(rgba, width, height, 0, astctex::Order::RGBA, footprint, MAX_ALPHA_ERROR,
                                             s_astc.data(), nullptr, &retried);
            s_stats.retried += retried ? 1 : 0;
            if (!ok) {
                // its transparency would not survive: uncompressed, and so the next loads without trying again
                s_stats.uncompressed++;
                RecordSource(key, width, height, 0, 0, 0, alphaClass);
                return 0;
            }
        } else {
            ok = astctex::Encode(rgba, width, height, 0, astctex::Order::RGBA, footprint, astctex::Content::Color,
                                 true, s_astc.data());
            if (!ok) {
                return 0;
            }
        }
        s_stats.compressed++;
        if (cached) {
            TextureCache::Instance().SaveToRamCache(hash, s_astc.data(), size, width, height, glFormat);
            TextureCache::Instance().SaveToCacheAsync(hash, width, height, static_cast<int>(glFormat), 1,
                                                      s_astc.data(), size);
        }
    }
    if (!Upload(glFormat, width, height, s_astc.data(), size)) {
        return 0;
    }
    if (cached) {
        RecordSource(key, width, height, glFormat, hash, size, alphaClass);
    }
    return 1;
}

void GL_AstcLevelLoaded(void) {
    if (!s_active) {
        return;
    }
    const LevelStats stats = s_stats;
    s_stats = LevelStats();
    const astctex::Stats encoder = astctex::TakeStats();
    if (stats.bySource + stats.fromCache + stats.compressed + stats.uncompressed > 0) {
        SDL_Log("ASTC textures: %u taken by source, %u from the cache, %u compressed (%u again at medium for their "
                "alpha), %u kept uncompressed, %u recorded; the encoder: %u images, %.2f Mtexels, %.0f ms\n",
                stats.bySource, stats.fromCache, stats.compressed, stats.retried, stats.uncompressed, stats.recorded,
                encoder.images, encoder.texels / 1e6, encoder.ms);
    }
    // the level is loaded: the encoder's codec contexts (~10 MB each) go back, and the buffers here
    astctex::ReleaseMemory();
    std::vector<uint8_t>().swap(s_rgba);
    if (s_astc.capacity() > 1024 * 1024) {
        std::vector<uint8_t>().swap(s_astc);
    }
}

}  // extern "C"
