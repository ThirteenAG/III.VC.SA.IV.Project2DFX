module;

#define NOMINMAX
#include <windows.h>
#include <wrl/client.h>
#include <d3d8.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <span>
#include <string_view>
#include <unordered_map>
#include <vector>
#include "Hooking.Patterns.h"
#include "injector/injector.hpp"
#include "safetyhook.hpp"
#include "rw.h"
#include "../DistantTraffic.hpp"
#include "WaterCourses.hpp"

export module NativeGlows;

namespace
{
    template<class T>
    const T& Field(uintptr_t object, size_t offset)
    {
        return *reinterpret_cast<const T*>(object + offset);
    }

    struct Point { float x, y, z; };
    struct Light
    {
        Point position;
        float radius;
        DWORD color;
        uint16_t block = UINT16_MAX, placement = 0;
        Point normal{};
    };
    struct GameVector
    {
        uintptr_t unused, first, last, capacity;
        size_t Count(size_t stride) const { return first && last >= first ? (last - first) / stride : 0; }
        bool SameRange(const GameVector& other) const { return first == other.first && last == other.last; }
    };
    uintptr_t cityCache;
    GameVector cachedBlocks{}, cachedModels{};
    unsigned nightOffset;
    bool cachedNight;
    constexpr size_t blockStride = 0x74, modelStride = 0x14, placementStride = 0x44;
    const GameVector& Blocks() { return Field<GameVector>(cityCache, 0); }
    const GameVector& ModelSets() { return Field<GameVector>(cityCache, 0x10); }
    const GameVector& Placements(uintptr_t block) { return Field<GameVector>(block, 0x64); }
    bool CityOpen() { return cityCache && Field<bool>(cityCache, 0x24); }
    Point Cross(Point a, Point b)
    {
        return { a.y*b.z-a.z*b.y, a.z*b.x-a.x*b.z, a.x*b.y-a.y*b.x };
    }
    Point Place(Point local, uintptr_t placement)
    {
        const auto scale = Field<Point>(placement, 0x24);
        const auto pos = Field<Point>(placement, 8);
        const auto w = Field<float>(placement, 0x14);
        const auto axis = Field<Point>(placement, 0x18);
        const Point v{ local.x*scale.x, local.y*scale.y, local.z*scale.z };
        const auto c = Cross(axis, v);
        const auto r = Cross(axis, {c.x-w*v.x, c.y-w*v.y, c.z-w*v.z});
        return {pos.x+v.x+2*r.x, pos.y+v.y+2*r.y, pos.z+v.z+2*r.z};
    }
    struct Vertex { float x, y, z, rhw; DWORD color; };

    uintptr_t* currentScene;
    uintptr_t* currentCamera;
    uintptr_t* currentWorld;
    IDirect3DDevice8** currentDevice;
    void (__stdcall* updateBounds)(uintptr_t);
    void (__thiscall* updateWorld)(uintptr_t);
    SafetyHookMid passHook, closeHook, tileHook;
    std::atomic<bool> invalidate{ true };
    std::atomic<int> trafficMode{};
    std::atomic<bool> fixturesEnabled{}, signalsEnabled{};
    uintptr_t cachedScene, cachedPlayer, cachedSector;
    std::atomic<float> sizeScale{ 1.0f }, distanceScale{ 1.0f };
    std::vector<Light> lights;
    struct GlowVertex { Vertex point; float u, v; };
    std::vector<GlowVertex> glows;
    std::vector<GlowVertex> paneGlows;
    std::vector<Vertex> paneBacks;
    constexpr DWORD glowFormat = D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1;

    DWORD GlowColor(uintptr_t material)
    {
        auto texture = Field<uintptr_t>(material, 12);
        DWORD color = 0xFFFFFF;
        if (texture)
        {
            auto* image = Field<IDirect3DTexture8*>(texture, 8);
            D3DSURFACE_DESC desc{};
            D3DLOCKED_RECT pixels{};
            if (image && SUCCEEDED(image->GetLevelDesc(0, &desc)) &&
                (desc.Format == D3DFMT_A8R8G8B8 || desc.Format == D3DFMT_X8R8G8B8) &&
                SUCCEEDED(image->LockRect(0, &pixels, nullptr, D3DLOCK_READONLY)))
            {
                const auto* row = static_cast<const BYTE*>(pixels.pBits) + (desc.Height / 2) * pixels.Pitch;
                color = reinterpret_cast<const DWORD*>(row)[desc.Width / 2] & 0xFFFFFF;
                image->UnlockRect(0);
            }
        }
        const auto channel = [&](int shift, size_t offset)
        {
            return static_cast<DWORD>(((color >> shift) & 255) * std::clamp(Field<float>(material, offset), 0.0f, 1.0f));
        };
        return (channel(16, 32) << 16) | (channel(8, 36) << 8) | channel(0, 40);
    }

    Point Difference(Point a, Point b) { return {a.x-b.x, a.y-b.y, a.z-b.z}; }
    float Dot(Point a, Point b) { return a.x*b.x + a.y*b.y + a.z*b.z; }
    Point FramePoint(Point p, const float* m)
    {
        return {p.x*m[0]+p.y*m[4]+p.z*m[8]+m[12], p.x*m[1]+p.y*m[5]+p.z*m[9]+m[13],
                p.x*m[2]+p.y*m[6]+p.z*m[10]+m[14]};
    }

    // The night facades contain separate, indexed pairs of triangles for individual lit panes.
    // Accept only panes identified by both their topology and their emissive material.
    void CollectPanes(uintptr_t frame, uintptr_t level, uintptr_t group, uintptr_t material, std::vector<Light>& panes)
    {
        const auto emission = Field<Point>(material, 0x2C);
        const unsigned count = Field<unsigned>(level, 8), faces = Field<unsigned>(group, 8);
        if (Field<unsigned>(level, 24) != 1 || std::max({emission.x,emission.y,emission.z}) < 0.1f ||
            !count || count > UINT16_MAX || !faces || faces > UINT16_MAX)
            return;
        struct MeshVertex { Point position, normal; float u,v; };
        using LockVertices = MeshVertex* (__stdcall*)(uintptr_t, unsigned);
        using LockFaces = uint16_t* (__stdcall*)(uintptr_t);
        using Unlock = void (__stdcall*)(uintptr_t);
        const auto meshOps = Field<uintptr_t*>(level, 0), groupOps = Field<uintptr_t*>(group, 0);
        std::vector<MeshVertex> verts(count);
        std::vector<uint16_t> indices(faces*3);
        auto data = reinterpret_cast<LockVertices>(meshOps[1])(level, 1);
        if (!data) return;
        std::copy_n(data, count, verts.begin());
        reinterpret_cast<Unlock>(meshOps[2])(level);
        auto elements = reinterpret_cast<LockFaces>(groupOps[3])(group);
        if (!elements) return;
        std::copy_n(elements, indices.size(), indices.begin());
        reinterpret_cast<Unlock>(groupOps[4])(group);
        if (*std::max_element(indices.begin(),indices.end()) >= count) return;

        std::vector<unsigned> parent(count);
        for (unsigned i = 0; i < count; ++i) parent[i] = i;
        auto root = [&](unsigned i) {
            while (parent[i] != i) { parent[i] = parent[parent[i]]; i = parent[i]; }
            return i;
        };
        for (size_t i = 0; i < indices.size(); i += 3)
        {
            auto a = root(indices[i]);
            parent[root(indices[i+1])] = a;
            parent[root(indices[i+2])] = a;
        }
        struct Panel { unsigned faces{}, used{}; std::array<unsigned,4> v{}; };
        std::vector<Panel> parts(count);
        for (size_t i = 0; i < indices.size(); i += 3) ++parts[root(indices[i])].faces;
        for (unsigned i = 0; i < count; ++i)
        {
            auto& part = parts[root(i)];
            if (part.used < 4) part.v[part.used] = i;
            ++part.used;
        }
        const DWORD tint = GlowColor(material);
        // The texture supplies chromaticity. An emissive surface supplies its own intensity.
        const auto peak = std::max({tint >> 16, (tint >> 8) & 255uL, tint & 255uL});
        if (!peak) return;
        const auto channel = [&](int shift, float value) {
            return static_cast<DWORD>(255.0f * ((tint >> shift)&255) / peak * std::clamp(value,0.0f,1.0f)) << shift;
        };
        const auto color = channel(16,emission.x) | channel(8,emission.y) | channel(0,emission.z);
        const auto* local = &Field<float>(frame, 0x50);
        for (const auto& part : parts)
        {
            if (part.faces != 2 || part.used != 4) continue;
            Point center{};
            for (auto index : part.v)
            {
                auto p = FramePoint(verts[index].position, local);
                center.x+=p.x*.25f; center.y+=p.y*.25f; center.z+=p.z*.25f;
            }
            const auto corner = FramePoint(verts[part.v[0]].position, local);
            auto diagonal = Difference(center, corner);
            float radius = std::sqrt(Dot(diagonal,diagonal));
            if (radius < .10f || radius > 4.0f) continue;
            auto normal = Difference(FramePoint(verts[part.v[0]].normal,local),FramePoint({},local));
            if (Dot(normal,normal) < .001f) continue;
            panes.push_back({center,radius,color,UINT16_MAX,0,normal});
        }
    }

    void CollectCity(std::unordered_map<uintptr_t, DWORD>& colors)
    {
        const auto sets = ModelSets();
        const auto blocks = Blocks();
        std::vector<std::vector<Light>> templates(sets.Count(modelStride));
        for (size_t i = 0; i < templates.size(); ++i)
        {
            const auto copies = Field<GameVector>(sets.first + i*modelStride, 4);
            if (!copies.Count(8))
                continue;
            const auto model = Field<uintptr_t>(copies.first, 0);
            if (!model)
                continue;
            std::vector<Light> panes;
            // Cache models with a glow in City - Night have it directly under the model root.
            for (auto child = Field<uintptr_t>(model, 0x124); child; child = Field<uintptr_t>(child, 0x12C))
            {
                if (Field<unsigned>(child, 0x110) != 1 || !(Field<unsigned>(child, 0xAC) & 1))
                    continue;
                auto visual = Field<unsigned>(child, 0x1D4);
                if (visual != 0x44524242 && visual != 0x5F4A424F) continue;
                auto mesh = Field<uintptr_t>(child, 480);
                auto lod = mesh ? Field<uintptr_t>(mesh, 12) : 0;
                auto group = lod ? Field<uintptr_t>(lod, 28) : 0;
                auto material = group ? Field<uintptr_t>(group, 4) : 0;
                if (!material)
                    continue;
                if (visual == 0x5F4A424F)
                {
                    CollectPanes(child,lod,group,material,panes);
                    continue;
                }
                auto* name = Field<const char*>(child, 0x100);
                if (!name || !std::string_view(name).contains(".glow")) continue;
                auto [it, added] = colors.try_emplace(material);
                if (added)
                    it->second = GlowColor(material);
                templates[i].push_back({Field<Point>(child, 0x80), Field<float>(child, 464), it->second});
            }
            if (templates[i].empty()) templates[i] = std::move(panes);
        }
        for (size_t i = 0; i < blocks.Count(blockStride) && i < UINT16_MAX; ++i)
        {
            auto placements = Placements(blocks.first+i*blockStride);
            for (size_t j = 0; j < placements.Count(placementStride) && j < UINT16_MAX; ++j)
            {
                auto p = placements.first+j*placementStride;
                auto type = Field<uint16_t>(p, 2);
                if (type >= templates.size())
                    continue;
                for (auto head : templates[type])
                {
                    if (Dot(head.normal,head.normal) > 0.0f)
                    {
                        const auto scale = Field<Point>(p,0x24);
                        if (!scale.x || !scale.y || !scale.z) continue;
                        const Point inverse{head.normal.x/(scale.x*scale.x),head.normal.y/(scale.y*scale.y),
                                            head.normal.z/(scale.z*scale.z)};
                        head.normal = Difference(Place(inverse,p),Field<Point>(p,8));
                    }
                    head.position = Place(head.position, p);
                    head.block = static_cast<uint16_t>(i);
                    head.placement = static_cast<uint16_t>(j);
                    lights.push_back(head);
                }
            }
        }
    }

    bool IsVisible(const Light& lamp, const GameVector& blocks)
    {
        if (lamp.block == UINT16_MAX)
            return true;
        if (lamp.block >= blocks.Count(blockStride))
            return false;
        const auto placements = Placements(blocks.first+lamp.block*blockStride);
        return lamp.placement < placements.Count(placementStride) &&
            Field<bool>(placements.first+lamp.placement*placementStride, 0x34);
    }

    void Collect(uintptr_t sector, bool declaredNight)
    {
        lights.clear();
        float ambient = 1.0f, sunlight = 0.0f;
        bool hasAmbient = false, hasLitFixture = false;
        std::vector<Light> illumination;
        std::unordered_map<uintptr_t, DWORD> colors;
        const bool city = CityOpen();
        std::vector<uintptr_t> pending{ sector };
        while (!pending.empty())
        {
            auto frame = pending.back();
            pending.pop_back();
            const auto type = Field<unsigned>(frame, 0x110);
            const bool enabled = (Field<unsigned>(frame, 0xAC) & 1) != 0;
            const bool exteriorPoint = type == 2 && Field<uintptr_t>(frame, 0x120) == sector &&
                Field<unsigned>(frame, 0x154) == 1;
            if (!enabled)
                continue;
            for (auto child = Field<uintptr_t>(frame, 0x124); child; child = Field<uintptr_t>(child, 0x12C))
                pending.push_back(child);
            const auto* name = Field<const char*>(frame, 0x100);
            if (!name)
                continue;
            std::string_view label{ name };
            if (type == 2 && enabled && Field<uintptr_t>(frame, 0x120) == sector)
            {
                const auto kind = Field<unsigned>(frame, 0x154);
                const float luminance = Field<float>(frame, 0x158) *
                    (0.2126f * Field<float>(frame, 0x15C) + 0.7152f * Field<float>(frame, 0x160) +
                     0.0722f * Field<float>(frame, 0x164));
                if (kind == 4)
                {
                    ambient = std::min(ambient, luminance);
                    hasAmbient = true;
                }
                else if (kind == 3)
                    sunlight = std::max(sunlight, luminance);
            }
            if (enabled && type == 1 && label.ends_with(".glow"))
                hasLitFixture = true;
            if (exteriorPoint && !label.empty())
            {
                const float power = Field<float>(frame, 0x158);
                const float range = Field<float>(frame, 0x16C);
                if (power > 0.0f && range > 0.0f)
                {
                    if (!(Field<unsigned>(frame, 0xAC) & 0x20))
                        updateWorld(frame);
                    const auto channel = [&](size_t offset)
                    {
                        const float value = std::max(0.0f, power * Field<float>(frame, offset));
                        return static_cast<DWORD>(255.0f * (1.0f - std::exp(-value)));
                    };
                    illumination.push_back({ Field<Point>(frame, 0x40), std::sqrt(range) * 0.65f,
                        channel(0x15C) << 16 | channel(0x160) << 8 | channel(0x164) });
                }
            }
            // A single-image lens named .glow is the emitting bulb. Multi-image lenses can
            // also contain camera ghosts and are unsuitable as world-space light sources.
            if (type == 1 && Field<unsigned>(frame, 0x1D4) == 0x534E454C &&
                label.ends_with(".glow") && Field<unsigned>(frame, 612) == 1)
            {
                auto images = Field<uintptr_t>(frame, 604);
                auto material = images ? Field<uintptr_t>(images, 4) : 0;
                if (material)
                {
                    if (!(Field<unsigned>(frame, 0xAC) & 0x20))
                        updateWorld(frame);
                    auto [it, added] = colors.try_emplace(material);
                    if (added)
                        it->second = GlowColor(material);
                    lights.push_back({Field<Point>(frame, 0x40), Field<float>(frame, 464), it->second});
                }
                continue;
            }
            if (type != 1 || Field<unsigned>(frame, 0x1D4) != 0x44524242 || !label.contains(".glow"))
                continue;
            if (city && label.starts_with("off") && label.contains("seg"))
                continue;
            auto mesh = Field<uintptr_t>(frame, 480);
            auto level = mesh ? Field<uintptr_t>(mesh, 12) : 0;
            auto group = level ? Field<uintptr_t>(level, 28) : 0;
            auto material = group ? Field<uintptr_t>(group, 4) : 0;
            if (!material)
                continue;
            auto [entry, added] = colors.try_emplace(material);
            if (added)
                entry->second = GlowColor(material);
            if (!(Field<unsigned>(frame, 472) & 0x40000))
                updateBounds(frame);
            lights.push_back({ Field<Point>(frame, 412), Field<float>(frame, 424), entry->second });
        }
        if (!declaredNight && (!hasAmbient || ambient > 0.38f || sunlight > 0.75f || (!hasLitFixture && illumination.empty())))
        {
            lights.clear();
            return;
        }
        if (city)
            CollectCity(colors);
        const auto billboardCount = lights.size();
        for (const auto& light : illumination)
        {
            bool matched = false;
            for (size_t i = 0; i != billboardCount; ++i)
            {
                auto& glow = lights[i];
                if (Dot(glow.normal,glow.normal) > 0.0f) continue;
                const float dx = light.position.x - glow.position.x, dy = light.position.y - glow.position.y;
                const float dz = light.position.z - glow.position.z;
                if (dx * dx + dy * dy + dz * dz < 16.0f)
                {
                    glow.color = light.color;
                    matched = true;
                }
            }
            if (!matched)
                lights.push_back(light);
        }

    }

    void Project(const Light& light, const float* matrix, const float* projection, const D3DVIEWPORT8& view, float fogStart, float fogRange, float size, float limit)
    {
        const auto coord = [&](int i)
        {
            return light.position.x * matrix[i] + light.position.y * matrix[i + 4] +
                light.position.z * matrix[i + 8] + matrix[i + 12];
        };
        float w = coord(3);
        if (w <= 95.0f || w >= limit)
            return;
        float z = coord(2) / w;
        float x = coord(0) / w, y = coord(1) / w;
        if (z <= 0.0f || z >= 1.0f || std::abs(x) > 1.02f || std::abs(y) > 1.02f)
            return;
        float t = std::clamp((w - 95.0f) / 85.0f, 0.0f, 1.0f);
        float attenuation = std::exp(-std::max(0.0f, w - fogStart) / fogRange);
        const float farFade = std::clamp((limit - w) / (limit * 0.15f), 0.0f, 1.0f);
        auto alpha = static_cast<DWORD>(255.0f * t * t * (3.0f - 2.0f * t) * farFade * std::sqrt(attenuation));
        if (!alpha)
            return;
        x = view.X + (x + 1.0f) * view.Width * 0.5f - 0.5f;
        y = view.Y + (1.0f - y) * view.Height * 0.5f - 0.5f;
        // In front of the lamp's own housing, which would cut into the glow
        const float shell = light.radius + 1.0f;
        const float sceneDepth = z;
        z += projection[14] * (1.0f / (w-shell) - 1.0f / w);
        const float depthScale = view.MaxZ - view.MinZ;
        z = view.MinZ + z * depthScale;
        // The glow grows with the distance, so a far lamp still covers a few pixels
        const bool pane = Dot(light.normal, light.normal) > 0.0f;
        const float growth = std::clamp((w - 95.0f) / 705.0f, 0.0f, 1.0f);
        const float reach = (pane ? 0.8f : 1.3f) * std::clamp(light.radius, 0.7f, 1.6f) * (1.0f + 3.0f * growth);
        const float pixels = std::abs(projection[5]) * 540.0f * reach / w;
        const float radius = size * std::clamp(pixels, pane ? 5.0f : 9.0f, 26.0f) * view.Height / 1080.0f;
        // A water reflection uses an oblique near plane. Keep the rasterized depth on that
        // plane as the vertical highlight widens. The water shader distorts this reflected image.
        const bool reflection = std::abs(projection[6]) > 0.0001f;
        const float depthX = depthScale * 2.0f * projection[2] / (view.Width * projection[0]);
        const float depthY = -depthScale * 2.0f * projection[6] / (view.Height * projection[5]);
        // The water turns bright lights white: warmer and dimmer there, so a lamp keeps its colour
        const auto color = !reflection ? light.color :
            (light.color >> 16 & 0xFF) / 2 << 16 | (light.color >> 8 & 0xFF) * 2 / 5 << 8 | (light.color & 0xFF) / 4;
        const auto corner = [&](float u, float v, float depth)
        {
            const float dx = radius * (u * 2.0f - 1.0f);
            const float dy = radius * (v * 2.0f - 1.0f) * (reflection ? 3.0f : 1.0f);
            return GlowVertex{ { x + dx, y + dy, depth + dx * depthX + dy * depthY, 1.0f / w, color | (alpha << 24) }, u, v };
        };
        const auto quad = [&](float depth)
        {
            const auto a = corner(0, 0, depth), b = corner(1, 0, depth), c = corner(0, 1, depth), d = corner(1, 1, depth);
            return std::array{ a, b, c, c, b, d };
        };
        const auto front = quad(z);
        if (!pane)
        {
            glows.insert(glows.end(), front.begin(), front.end());
            return;
        }
        paneGlows.insert(paneGlows.end(), front.begin(), front.end());
        const float behind = sceneDepth + std::abs(projection[14]) * (1.0f / w - 1.0f / (w + 3.0f));
        for (auto& vertex : quad(view.MinZ + behind * depthScale))
        {
            vertex.point.z = std::min(view.MaxZ, vertex.point.z);
            paneBacks.push_back(vertex.point);
        }
    }

#include "Traffic.hpp"

    void ProjectSignals(uintptr_t game, uintptr_t camera, bool night, const D3DVIEWPORT8& view,
                        float fogStart, float fogRange, float size, float limit)
    {
        // C_game owns all the mission's signal heads, including those outside the streamed blocks.
        // TickSemaphores switches the three mesh frames. Fetch the live entries for this pass.
        const auto heads = Field<GameVector>(game, 0x1A4);
        constexpr std::array<DWORD, 3> dark{0xFF2515, 0xFFB32A, 0x38DE34};
        constexpr std::array<DWORD, 3> day{0x942016, 0x977125, 0x27872A};
        for (auto entry = heads.first; entry < heads.last; entry += 0x14)
        {
            for (size_t i = 0; i < dark.size(); ++i)
            {
                auto lens = Field<uintptr_t>(entry, 4+i*4);
                if (!lens || !(Field<unsigned>(lens, 0xAC) & 1))
                    continue;
                auto model = Field<uintptr_t>(lens, 0x120);
                auto bulb = Field<uintptr_t>(lens, 0x124);
                if (!model || !bulb || !(Field<unsigned>(model, 0xAC) & Field<unsigned>(bulb, 0xAC) & 1))
                    continue;
                if (!(Field<unsigned>(bulb, 0xAC) & 0x20))
                    updateWorld(bulb);
                const auto position = Field<Point>(bulb, 0x40);
                const auto back = Field<Point>(lens, 0x30);
                if (Dot(back, Difference(Field<Point>(camera, 0x40), position)) >= 0.0f)
                    continue;
                Project({position, 2.0f, night ? dark[i] : day[i]}, &Field<float>(camera, 0x1E4),
                        &Field<float>(camera, 0x1A4), view, fogStart, fogRange, size, limit);
            }
        }
    }

    // A small hot core in a soft halo that turns warmer outwards. Drawn at twice its brightness, so the core is white.
    Microsoft::WRL::ComPtr<IDirect3DTexture8> glowTexture;
    IDirect3DTexture8* GlowTexture(IDirect3DDevice8* device)
    {
        auto& texture = glowTexture;
        static IDirect3DDevice8* owner;
        if (owner == device && texture)
            return texture.Get();
        constexpr int size = 64;
        owner = device;
        D3DLOCKED_RECT pixels{};
        if (FAILED(device->CreateTexture(size, size, 1, 0, D3DFMT_X8R8G8B8, D3DPOOL_MANAGED, texture.ReleaseAndGetAddressOf())) ||
            FAILED(texture->LockRect(0, &pixels, nullptr, 0)))
            return nullptr;
        for (int y = 0; y < size; ++y)
        {
            auto* row = reinterpret_cast<DWORD*>(static_cast<BYTE*>(pixels.pBits) + y * pixels.Pitch);
            for (int x = 0; x < size; ++x)
            {
                const float r = std::min(1.0f, std::hypot(x + 0.5f - size * 0.5f, y + 0.5f - size * 0.5f) / (size * 0.5f));
                const float core = std::exp(-r * r / 0.05f);
                const float halo = 0.22f * (1.0f - r) * (1.0f - r);
                const auto channel = [&](float warmth) { return static_cast<DWORD>(255.0f * std::min(1.0f, core * std::sqrt(warmth) + halo * warmth) + 0.5f); };
                row[x] = channel(1.0f) << 16 | channel(0.80f) << 8 | channel(0.52f);
            }
        }
        texture->UnlockRect(0);
        return texture.Get();
    }

    // The engine keeps its own copy of the device's states: every one that is changed here goes back
    class DeviceStates
    {
    public:
        explicit DeviceStates(IDirect3DDevice8* device) : device(device)
        {
            device->GetVertexShader(&vertexShader);
            device->GetPixelShader(&pixelShader);
            for (size_t i = 0; i < std::size(renderStates); ++i)
                device->GetRenderState(renderStates[i], &renderValues[i]);
            for (DWORD stage = 0; stage < stages; ++stage)
            {
                device->GetTexture(stage, &textures[stage]);
                for (size_t i = 0; i < std::size(stageStates); ++i)
                    device->GetTextureStageState(stage, stageStates[i], &stageValues[stage][i]);
            }
            device->GetTextureStageState(2, D3DTSS_COLOROP, &thirdStage);
            device->GetStreamSource(0, &corners, &stride);
            device->GetIndices(&indices, &firstCorner);
        }
        ~DeviceStates()
        {
            for (size_t i = 0; i < std::size(renderStates); ++i)
                device->SetRenderState(renderStates[i], renderValues[i]);
            for (DWORD stage = 0; stage < stages; ++stage)
            {
                for (size_t i = 0; i < std::size(stageStates); ++i)
                    device->SetTextureStageState(stage, stageStates[i], stageValues[stage][i]);
                device->SetTexture(stage, textures[stage].Get());
            }
            device->SetTextureStageState(2, D3DTSS_COLOROP, thirdStage);
            device->SetPixelShader(pixelShader);
            device->SetVertexShader(vertexShader);
            device->SetStreamSource(0, corners.Get(), stride);
            device->SetIndices(indices.Get(), firstCorner);
        }
        DeviceStates(const DeviceStates&) = delete;
        DeviceStates& operator=(const DeviceStates&) = delete;

    private:
        static constexpr D3DRENDERSTATETYPE renderStates[]{ D3DRS_ZENABLE, D3DRS_ZWRITEENABLE, D3DRS_ZFUNC, D3DRS_ZBIAS,
            D3DRS_CULLMODE, D3DRS_FOGENABLE, D3DRS_ALPHATESTENABLE, D3DRS_ALPHABLENDENABLE, D3DRS_SRCBLEND, D3DRS_DESTBLEND,
            D3DRS_BLENDOP, D3DRS_SHADEMODE, D3DRS_COLORWRITEENABLE, D3DRS_STENCILENABLE, D3DRS_STENCILFUNC, D3DRS_STENCILREF,
            D3DRS_STENCILMASK, D3DRS_STENCILWRITEMASK, D3DRS_STENCILPASS, D3DRS_STENCILFAIL, D3DRS_STENCILZFAIL,
            D3DRS_LIGHTING, D3DRS_SPECULARENABLE, D3DRS_CLIPPING, D3DRS_ALPHAFUNC, D3DRS_ALPHAREF,
            D3DRS_FOGTABLEMODE, D3DRS_FOGVERTEXMODE, D3DRS_TEXTUREFACTOR };
        static constexpr D3DTEXTURESTAGESTATETYPE stageStates[]{ D3DTSS_COLOROP, D3DTSS_COLORARG1, D3DTSS_COLORARG2, D3DTSS_ALPHAOP,
            D3DTSS_ALPHAARG1, D3DTSS_ALPHAARG2, D3DTSS_TEXCOORDINDEX, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTSS_MINFILTER, D3DTSS_MAGFILTER,
            D3DTSS_MIPFILTER, D3DTSS_ADDRESSU, D3DTSS_ADDRESSV };
        static constexpr DWORD stages = 2;
        IDirect3DDevice8* device;
        DWORD vertexShader{}, pixelShader{}, thirdStage{};
        Microsoft::WRL::ComPtr<IDirect3DBaseTexture8> textures[stages];
        Microsoft::WRL::ComPtr<IDirect3DVertexBuffer8> corners;
        Microsoft::WRL::ComPtr<IDirect3DIndexBuffer8> indices;
        UINT stride{}, firstCorner{};
        DWORD renderValues[std::size(renderStates)]{}, stageValues[stages][std::size(stageStates)]{};
    };

    template<class T> void Draw(IDirect3DDevice8* device, const std::vector<T>& triangles)
    {
        if (!triangles.empty())
            device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, static_cast<UINT>(triangles.size() / 3), triangles.data(), sizeof(T));
    }

    bool HasStencil(IDirect3DDevice8* device)
    {
        Microsoft::WRL::ComPtr<IDirect3DSurface8> depth;
        D3DSURFACE_DESC desc{};
        return SUCCEEDED(device->GetDepthStencilSurface(&depth)) && depth && SUCCEEDED(depth->GetDesc(&desc)) &&
            (desc.Format == D3DFMT_D24S8 || desc.Format == D3DFMT_D15S1 || desc.Format == D3DFMT_D24X4S4);
    }

    // A window needs its wall right behind it as well as a clear view in front: the house may not be drawn that far away.
    // The first bit of the stencil marks where there is something behind the windows.
    void DrawPanes(IDirect3DDevice8* device)
    {
        if (paneGlows.empty() || !HasStencil(device))
            return;
        const auto mark = [&](DWORD ref, D3DCMPFUNC depth)
        {
            device->SetVertexShader(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
            device->SetRenderState(D3DRS_COLORWRITEENABLE, 0);
            device->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_ALWAYS);
            device->SetRenderState(D3DRS_STENCILREF, ref);
            device->SetRenderState(D3DRS_STENCILPASS, D3DSTENCILOP_REPLACE);
            device->SetRenderState(D3DRS_ZFUNC, depth);
            Draw(device, paneBacks);
        };
        device->SetRenderState(D3DRS_STENCILENABLE, TRUE);
        device->SetRenderState(D3DRS_STENCILMASK, 1);
        device->SetRenderState(D3DRS_STENCILWRITEMASK, 1);
        device->SetRenderState(D3DRS_STENCILFAIL, D3DSTENCILOP_KEEP);
        device->SetRenderState(D3DRS_STENCILZFAIL, D3DSTENCILOP_KEEP);
        mark(0, D3DCMP_ALWAYS);
        mark(1, D3DCMP_GREATER);

        device->SetVertexShader(glowFormat);
        device->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
        device->SetRenderState(D3DRS_STENCILFUNC, D3DCMP_EQUAL);
        device->SetRenderState(D3DRS_STENCILPASS, D3DSTENCILOP_KEEP);
        device->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
        Draw(device, paneGlows);
        mark(0, D3DCMP_ALWAYS);
    }

    void Render(SafetyHookContext&)
    {
        auto scene = *currentScene, camera = *currentCamera, world = *currentWorld;
        auto* device = *currentDevice;
        uintptr_t game = world ? Field<uintptr_t>(world, 0x24) : 0;
        uintptr_t player = game ? Field<uintptr_t>(game, 0xE4) : 0;
        if (!scene || !camera || !device || !player || scene != Field<uintptr_t>(world, 0x10))
        {
            if (!player || !world || !game)
            {
                lights.clear();
                glows.clear();
                BuildRoads(0, 0);
                roadIdentity = 0;
                cachedScene = cachedPlayer = cachedSector = 0;
                invalidate.store(true);
            }
            return;
        }
        auto sector = Field<uintptr_t>(scene, 0x210);
        if (!sector)
            return;
        const bool night = nightOffset && Field<bool>(game, nightOffset);
        const bool city = CityOpen();
        const auto blocks = city ? Blocks() : GameVector{};
        const auto models = city ? ModelSets() : GameVector{};
        if (invalidate.exchange(false) || scene != cachedScene || player != cachedPlayer || sector != cachedSector ||
            !blocks.SameRange(cachedBlocks) || !models.SameRange(cachedModels) || night != cachedNight)
        {
            if (scene != cachedScene || player != cachedPlayer || sector != cachedSector || !blocks.SameRange(cachedBlocks))
                roadIdentity = 0;
            lights.clear();
            if (fixturesEnabled.load())
                Collect(sector, night);
            cachedNight = night;
            cachedScene = scene;
            cachedPlayer = player;
            cachedSector = sector;
            cachedBlocks = blocks;
            cachedModels = models;
        }
        const bool signals = signalsEnabled.load();
        int mode = trafficMode.load();
        if (lights.empty() && !signals && !mode)
            return;
        D3DVIEWPORT8 view{};
        if (FAILED(device->GetViewport(&view)))
            return;
        DWORD start = 0, end = 0;
        device->GetRenderState(D3DRS_FOGSTART, &start);
        device->GetRenderState(D3DRS_FOGEND, &end);
        float fogStart = std::bit_cast<float>(start), fogEnd = std::bit_cast<float>(end);
        const bool fog = std::isfinite(fogStart) && std::isfinite(fogEnd) && fogEnd > fogStart + 1.0f;
        glows.clear();
        paneGlows.clear();
        paneBacks.clear();
        const float size = sizeScale.load(std::memory_order_relaxed);
        const float limit = 1600.0f * distanceScale.load(std::memory_order_relaxed);
        const auto eye = Field<Point>(camera, 0x40), ahead = Field<Point>(camera, 0x30);
        for (const auto& light : lights)
        {
            const auto toCamera = Difference(eye, light.position);
            const float distance = Dot(toCamera, toCamera);
            if (distance < 80.0f * 80.0f || Dot(toCamera, ahead) > 0.0f || Dot(light.normal, toCamera) < 0.0f || !IsVisible(light, blocks))
                continue;
            Project(light, &Field<float>(camera, 0x1E4), &Field<float>(camera, 0x1A4), view, fog ? fogStart : 10000.0f,
                fog ? fogEnd - fogStart : 10000.0f, size, limit);
        }
        if (signals)
            ProjectSignals(game, camera, night, view, fog ? fogStart : 10000.0f,
                           fog ? fogEnd - fogStart : 10000.0f, size, limit);
        for (auto& batch : bodies)
        {
            batch.corners.clear();
            batch.triangles.clear();
            batch.runs.clear();
        }
        if (mode)
        {
            ProjectTraffic(world,game,sector,camera,night,mode,view,fog ? fogStart : 10000.f,
                           fog ? fogEnd-fogStart : 10000.f,size,limit);
        }
        const bool anyBody = std::ranges::any_of(bodies, [](const BodyBatch& batch) { return !batch.triangles.empty(); });
        if (glows.empty() && !anyBody && paneGlows.empty())
            return;

        auto* glow = GlowTexture(device);
        if (!glow)
            return;
        const DeviceStates states(device);
        device->SetPixelShader(0);
        device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE2X);
        device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
        device->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_TEXTURE);
        device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
        device->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_TEXTURE);
        device->SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
        device->SetTextureStageState(0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
        device->SetTextureStageState(0, D3DTSS_MINFILTER, D3DTEXF_LINEAR);
        device->SetTextureStageState(0, D3DTSS_MAGFILTER, D3DTEXF_LINEAR);
        device->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
        device->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
        device->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
        device->SetRenderState(D3DRS_ZBIAS, 0);
        device->SetRenderState(D3DRS_STENCILENABLE, FALSE);
        device->SetRenderState(D3DRS_LIGHTING, FALSE);
        device->SetRenderState(D3DRS_SPECULARENABLE, FALSE);
        device->SetRenderState(D3DRS_CLIPPING, TRUE);
        device->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
        device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        device->SetRenderState(D3DRS_FOGENABLE, FALSE);
        device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
        device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
        device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
        device->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
        device->SetRenderState(D3DRS_SHADEMODE, D3DSHADE_GOURAUD);
        if (anyBody)
        {
            device->SetVertexShader(bodyFormat);
            device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
            device->SetTextureStageState(0, D3DTSS_MIPFILTER, D3DTEXF_LINEAR);
            device->SetTextureStageState(0, D3DTSS_ADDRESSU, D3DTADDRESS_WRAP);
            device->SetTextureStageState(0, D3DTSS_ADDRESSV, D3DTADDRESS_WRAP);
            device->SetTextureStageState(1, D3DTSS_COLORARG1, D3DTA_TEXTURE);
            device->SetTextureStageState(1, D3DTSS_COLORARG2, D3DTA_CURRENT);
            device->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_SELECTARG2);
            device->SetTextureStageState(1, D3DTSS_ALPHAARG2, D3DTA_CURRENT);
            device->SetTextureStageState(1, D3DTSS_TEXCOORDINDEX, 1);
            device->SetTextureStageState(1, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
            device->SetTextureStageState(1, D3DTSS_MINFILTER, D3DTEXF_LINEAR);
            device->SetTextureStageState(1, D3DTSS_MAGFILTER, D3DTEXF_LINEAR);
            device->SetTextureStageState(1, D3DTSS_MIPFILTER, D3DTEXF_LINEAR);
            device->SetTextureStageState(2, D3DTSS_COLOROP, D3DTOP_DISABLE);
            // The vertices bring their own fog
            device->SetRenderState(D3DRS_FOGENABLE, fog);
            device->SetRenderState(D3DRS_FOGTABLEMODE, D3DFOG_NONE);
            device->SetRenderState(D3DRS_FOGVERTEXMODE, D3DFOG_NONE);
            device->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
            device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
            // The gaps between the spokes of a wheel must not hide what is behind them
            device->SetRenderState(D3DRS_ALPHATESTENABLE, TRUE);
            device->SetRenderState(D3DRS_ALPHAFUNC, D3DCMP_GREATER);
            device->SetRenderState(D3DRS_ALPHAREF, 0);
            for (const auto& batch : bodies)
            {
                if (batch.triangles.empty())
                    continue;
                device->SetTexture(0, batch.texture.Get());
                device->SetTexture(1, batch.surroundings.Get());
                device->SetTextureStageState(1, D3DTSS_COLOROP, batch.surroundings ? D3DTOP_BLENDFACTORALPHA : D3DTOP_DISABLE);
                device->SetRenderState(D3DRS_TEXTUREFACTOR, static_cast<DWORD>(batch.shine * 255.0f) << 24);
                for (size_t i = 0; i < batch.runs.size(); ++i)
                {
                    const auto from = batch.runs[i];
                    const auto to = i + 1 < batch.runs.size() ? batch.runs[i + 1] : BodyBatch::Run{ batch.corners.size(), batch.triangles.size() };
                    if (to.index > from.index)
                        device->DrawIndexedPrimitiveUP(D3DPT_TRIANGLELIST, 0, static_cast<UINT>(to.corner - from.corner),
                            static_cast<UINT>((to.index - from.index) / 3), batch.triangles.data() + from.index, D3DFMT_INDEX16,
                            batch.corners.data() + from.corner, sizeof(BodyVertex));
                }
            }
        }
        device->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
        device->SetRenderState(D3DRS_FOGENABLE, FALSE);
        device->SetVertexShader(glowFormat);
        device->SetTexture(0, glow);
        device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
        device->SetTextureStageState(0, D3DTSS_MIPFILTER, D3DTEXF_NONE);
        device->SetTextureStageState(0, D3DTSS_ADDRESSU, D3DTADDRESS_CLAMP);
        device->SetTextureStageState(0, D3DTSS_ADDRESSV, D3DTADDRESS_CLAMP);
        device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
        device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
        device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ONE);
        Draw(device, glows);
        DrawPanes(device);
    }
}

// The game asks for every tile of the city whether it is near enough to be drawn
void WatchTiles(SafetyHookContext& regs)
{
    tileCentre = { Field<float>(regs.esp, 8), Field<float>(regs.esp, 12), 0.0f };
    tileDistance = Field<float>(regs.esp, 16);
}

// The engine is about to give up the device, which has to go before the plugin does
void ReleaseDeviceObjects(SafetyHookContext&)
{
    BuildRoads(0, 0);
    roadIdentity = 0;
    glowTexture.Reset();
}

export void FindGlowRenderer(HMODULE engine)
{
    auto cache = hook::pattern("B9 ? ? ? ? E9 ? ? ? ? 90 90 90 90 90 90 51 8A 54 24 03 8B C1 8A 4C 24 03 88 08 33 C9 89 48 04");
    if (cache.size() == 1)
        cityCache = *cache.get_first<uintptr_t>(1);
    auto nightSetter = hook::pattern("8A 44 24 04 88 81 ? ? 00 00 C2 04 00 90 90 90 8B 44 24 04 8B 54 24 08 89 81");
    if (nightSetter.size() == 1)
        nightOffset = *nightSetter.get_first<unsigned>(6);
    auto world = hook::pattern("8B 0D ? ? ? ? E8 ? ? ? ? EB ? A1 ? ? ? ? 8B 48 24 83 C1 4C E8");
    currentWorld = *world.get_first<uintptr_t*>(2);
    // The cache of the models that the game loads, looked through where the traffic gets its cars. Its list starts 8 bytes in.
    auto cars = hook::pattern("6A 09 50 8B 08 FF 51 ? 8B 56 7C 8B 0C AA 89 44 39 04 8B 56 7C 8B 0D");
    modelCache = *cars.get_first<uintptr_t>(23) - 8;
    auto tile = hook::pattern("8B 44 24 04 83 EC 18 55 8B E9 8D 0C C5 00 00 00 00 56 2B C8 57 8B 7D 04 8D 34 88 C1 E6 02");
    tileHook = safetyhook::create_mid(tile.get_first(), WatchTiles, SafetyHookMid::StartDisabled);
    auto state = hook::module_pattern(engine, "C6 05 ? ? ? ? 01 89 35 ? ? ? ? 8B 8E 3C 01 00 00 89 0D ? ? ? ? 8B 8E 3C 01 00 00 41 89 8E 3C 01 00 00 8B C1 A3 ? ? ? ? 8B 8E 7C 01 00 00 85 C9 89 0D");
    currentScene = *state.get_first<uintptr_t*>(9);
    currentCamera = *state.get_first<uintptr_t*>(55);
    updateBounds = reinterpret_cast<decltype(updateBounds)>(GetProcAddress(engine, "?UpdateWBoundProc@I3D_visual@@AAGXXZ"));
    updateWorld = reinterpret_cast<decltype(updateWorld)>(GetProcAddress(engine, "?UpdateWMatrixProc@I3D_frame@@AAEXXZ"));
    auto pass = hook::module_pattern(engine, "C6 05 ? ? ? ? 00 0F 85 ? ? ? ? A1 ? ? ? ? B9 04 00 00 00 3B C1 74 ? A1 ? ? ? ? 51 51");
    // The windows need a stencil buffer: of the depth formats the engine tries, the one with a stencil comes first
    auto depthFormats = hook::module_pattern(engine, "B9 4D 00 00 00 B8 47 00 00 00");
    injector::WriteMemory<uint32_t>(depthFormats.get_first(6), D3DFMT_D24S8, true);
    currentDevice = *pass.get_first<IDirect3DDevice8**>(28);
    auto close = hook::module_pattern(engine, "53 33 DB 53 FF 15 ? ? ? ? F7 05 ? ? ? ? 00 00 10 00");
    closeHook = safetyhook::create_mid(close.get_first(), ReleaseDeviceObjects);
    passHook = safetyhook::create_mid(pass.get_first(), Render, SafetyHookMid::StartDisabled);
}

export void SetExtendedGlows(bool fixtures, bool signals, int mode)
{
    invalidate.store(true);
    fixturesEnabled.store(fixtures);
    signalsEnabled.store(signals);
    trafficMode.store(mode);
    if (fixtures || signals || mode)
        (void)passHook.enable();
    else
        (void)passHook.disable();
    if (mode)
        (void)tileHook.enable();
    else
        (void)tileHook.disable();
}

export void SetGlowScales(float size, float distance)
{
    sizeScale.store(size, std::memory_order_relaxed);
    distanceScale.store(distance, std::memory_order_relaxed);
}
