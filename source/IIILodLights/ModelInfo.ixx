module;
#include <cstdint>
#include "rw.h"
#include "injector/injector.hpp"
#include "Hooking.Patterns.h"

export module ModelInfo;

enum
{
    EFFECT_LIGHT,
    EFFECT_PARTICLE,
    EFFECT_ATTRACTOR
};

enum
{
    LIGHT_ON,
    LIGHT_ON_NIGHT,
    LIGHT_FLICKER,
    LIGHT_FLICKER_NIGHT,
    LIGHT_FLASH1,
    LIGHT_FLASH1_NIGHT,
    LIGHT_FLASH2,
    LIGHT_FLASH2_NIGHT,
    LIGHT_FLASH3,
    LIGHT_FLASH3_NIGHT,
    LIGHT_RANDOM_FLICKER,
    LIGHT_RANDOM_FLICKER_NIGHT,
    LIGHT_SPECIAL,
    LIGHT_BRIDGE_FLASH1,
    LIGHT_BRIDGE_FLASH2,
};

enum
{
    ATTRACTORTYPE_ICECREAM,
    ATTRACTORTYPE_STARE
};

enum
{
    LIGHTFLAG_LOSCHECK = 1,
    // same order as CPointLights flags, must start at 2
    LIGHTFLAG_FOG_NORMAL = 2, // can have light and fog
    LIGHTFLAG_FOG_ALWAYS = 4, // fog only
    LIGHTFLAG_FOG = (LIGHTFLAG_FOG_NORMAL | LIGHTFLAG_FOG_ALWAYS)
};

class C2dEffect
{
public:
    struct Light
    {
        float dist;
        float range; // of pointlight
        float size;
        float shadowSize;
        uint8_t lightType; // LIGHT_
        uint8_t roadReflection;
        uint8_t flareType;
        uint8_t shadowIntensity;
        uint8_t flags; // LIGHTFLAG_
        RwTexture* corona;
        RwTexture* shadow;
    };
    struct Particle
    {
        int particleType;
        CVector dir;
        float scale;
    };
    struct Attractor
    {
        CVector dir;
        int8_t type;
        uint8_t probability;
    };

    CVector pos;
    CRGBA col;
    uint8_t type;
    union
    {
        Light light;
        Particle particle;
        Attractor attractor;
    };

};

struct CColBox
{
    CVector min;
    CVector max;
    uint8_t surface;
    uint8_t piece;
};

struct CColSphere
{
    CVector center;
    float radius;
    uint8_t surface;
    uint8_t piece;
};

struct CColLine
{
    CVector p0;
    int pad0;
    CVector p1;
    int pad1;
};

struct CompressedVector
{
    float x, y, z;
};

struct CColTriangle
{
    uint16_t a;
    uint16_t b;
    uint16_t c;
    uint8_t surface;
};

struct CColTrianglePlane
{
    CVector normal;
    float dist;
    uint8_t dir;
};

struct CColModel
{
    CColSphere boundingSphere;
    CColBox boundingBox;
    int16_t numSpheres;
    int16_t numLines;
    int16_t numBoxes;
    int16_t numTriangles;
    int32_t level;
    bool ownsCollisionVolumes;
    CColSphere* spheres;
    CColLine* lines;
    CColBox* boxes;
    CompressedVector* vertices;
    CColTriangle* triangles;
    CColTrianglePlane* trianglePlanes;
};

#define MAX_MODEL_NAME (24)

export class CBaseModelInfo
{
    void* vmt;
public:
    char m_name[MAX_MODEL_NAME];
    CColModel* m_colModel;
    C2dEffect* m_twodEffects;
    int16_t m_objectId;
    uint16_t m_refCount;
    int16_t m_txdSlot;
    uint8_t m_type;
    uint8_t m_num2dEffects;
    bool m_bOwnsColModel;
};

export class CSimpleModelInfo : public CBaseModelInfo
{
public:
    void* m_atomics[3];
    float m_lodDistances[3];
    uint8_t m_numAtomics;
    uint8_t m_alpha;
    uint16_t m_firstDamaged : 2;
    uint16_t m_normalCull : 1;
    uint16_t m_isDamaged : 1;
    uint16_t m_isBigBuilding : 1;
    uint16_t m_noFade : 1;
    uint16_t m_drawLast : 1;
    uint16_t m_additive : 1;
    uint16_t m_isSubway : 1;
    uint16_t m_ignoreLight : 1;
    uint16_t m_noZwrite : 1;
};

export namespace CModelInfo
{
    CBaseModelInfo*** pp_modelInfoPtrs = nullptr;
    CBaseModelInfo* (__cdecl* GetModelInfo)(const char* name, int* id) = nullptr;
    C2dEffect* (__fastcall* Get2dEffect)(CBaseModelInfo* minfo, void* edx, int32_t i) = nullptr;

    struct LightPoolData
    {
        float size = 0.0f;
        float intensity = 0.0f;
        float depth = 15.0f;
        CRGBA colour = {};
        RwTexture* texture = nullptr;
    };

    void ReleasePoolTexture(RwTexture* texture)
    {
        static auto RwTextureDestroy = (int(__cdecl*)(RwTexture*))injector::GetBranchDestination(hook::get_pattern("59 5B C3 6A 10 E8", -0xF)).as_int();
        RwTextureDestroy(texture);
    }

    RwTexture* FindPoolTexture(const char* name)
    {
        static auto FindTxdSlot = (int(__cdecl*)(const char*))hook::get_pattern("8B 51 04 0F B6 1C 02", -0x2A);
        static auto PushCurrentTxd = (void(__cdecl*)())hook::get_pattern("C3 00 00 00 00 00 00 00 00 00 53 56 8B 35", -0x26);
        static auto SetCurrentTxd = (void(__cdecl*)(int))hook::get_pattern("03 1E 8B 03 50 E8", -0x2A);
        static auto PopCurrentTxd = (void(__cdecl*)())hook::get_pattern("8D 1C 5B 01 C3 03 1E FF 43 04", -0x45);
        static auto RwTexDictionaryGetCurrent = (void*(__cdecl*)())injector::GetBranchDestination(hook::get_pattern("83 EC 48 E8 ? ? ? ? 89 C6", 3)).as_int();
        static auto RwTexDictionaryFindNamedTexture = (RwTexture*(__cdecl*)(void*, const char*))injector::GetBranchDestination(hook::get_pattern("85 F6 74 0B 53 56 E8", 6)).as_int();

        const int slot{ FindTxdSlot("particle") };
        if (slot < 0)
            return nullptr;
        PushCurrentTxd();
        SetCurrentTxd(slot);
        void* dictionary{ RwTexDictionaryGetCurrent() };
        RwTexture* result{ dictionary ? RwTexDictionaryFindNamedTexture(dictionary, name) : nullptr };
        PopCurrentTxd();
        return result;
    }
}