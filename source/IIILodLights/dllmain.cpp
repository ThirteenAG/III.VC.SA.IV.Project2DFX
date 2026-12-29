#define NOMINMAX
#include "stdafx.h"
#include <ranges>
#include <deque>
#include "asi_settings/asi_settings.hpp"
#include <iterator>
#include <string>

import ComVars;
import LamppostInfo;
import LODLights;
import Game;
import Timer;
import ModelInfo;
import Camera;
import Clock;
import Entity;
import Sprite;
import Misc;
import SearchLightCone;
import Timecycle;
import ModelInfo;
import Heli;
import PointLights;
import DistantCars;
import DistantCarRenderer;
import WaterLevel;

#include "TrafficLights.hpp"

using RwV3D = RwV3d;

void RegisterCustomCoronas()
{
    unsigned short nModelID = 65534;
    auto itEnd = FileContent.upper_bound(PackKey(nModelID, 0xFFFF));
    for (auto it = FileContent.lower_bound(PackKey(nModelID, 0)); it != itEnd; it++)
        m_Lampposts.push_back(CLamppostInfo(it->second.vecLocalPos, { 0.0f, 0.0f, 0.0f }, it->second.colour, it->second.fCustomSizeMult, it->second.nCoronaShowMode, it->second.nNoDistance, it->second.nDrawSearchlight, 0.0f, 0.0f, it->second.pPredicate));
}

// --------------------------------------------------------------------------
// Model swaps (03B6 COMMAND_SWAP_NEAREST_BUILDING_MODEL). Swapped models 
// never reach the lamppost collection. Each entry is a unique pair of models 
// that swap each other:
// for an entity of either model we additionally insert lampposts using the
// other model's 2dfx data. Both sets coexist in m_Lampposts and predicates
// decide which one is visible.
// --------------------------------------------------------------------------
static const std::pair<const char*, const char*> aModelSwaps[] =
{
    { "indhelix_barrier", "lod_land014" },
    { "nbbridgcabls01", "nbbridgfk2" },
    { "nbbridgerdb", "damgbridgerdb" },
    { "nbbridgerda", "damgbbridgerda" },
    { "lodridgcabls01", "lodridgfk2" },
    { "lodridgerdb", "lodgbridgerdb" },
    { "lodridgerda", "lodgbbrridgerda" },
    { "fishfctory", "fshfctry_dstryd" },
    { "rustship_structure", "lod_land014" },
    { "boatramp1", "lod_land014" },
    { "police_celhole", "police_cell_wall" },
    { "convstore01", "convstre_dmge01" },
};

// --------------------------------------------------------------------------
// CTheScripts::BuildingSwapArray — ground truth for which models are
// currently swapped.
// --------------------------------------------------------------------------
struct CBuildingSwap
{
    CEntity* pBuilding;
    int32_t nNewModel;
    int32_t nOldModel;
};

static CBuildingSwap* BuildingSwapArray = nullptr; // address set in GetMemoryAddresses()
static constexpr int MAX_NUM_BUILDING_SWAPS = 25;

// Model is currently swapped out (replaced by another model) right now.
static bool IsModelSwappedOut(int nModelID)
{
    for (int i = 0; i < MAX_NUM_BUILDING_SWAPS; i++)
    {
        if (BuildingSwapArray[i].pBuilding && BuildingSwapArray[i].nOldModel == nModelID)
            return true;
    }
    return false;
}

// Model is currently the active replacement of a swapped building.
static bool IsActiveReplacement(int nModelID)
{
    for (int i = 0; i < MAX_NUM_BUILDING_SWAPS; i++)
    {
        if (BuildingSwapArray[i].pBuilding && BuildingSwapArray[i].nNewModel == nModelID)
            return true;
    }
    return false;
}

// Install per-model corona predicates for every swap pair:
// - swapped out right now  -> hidden
// - active replacement     -> visible
// - no swap for this pair  -> only the default (first) variant is visible
// Called once before LoadDatFile, when model info is already available.
void SetupSwapCoronaPredicates()
{
    for (const auto& pair : aModelSwaps)
    {
        bool bIsDefaultVariant = true;

        for (const char* szName : { pair.first, pair.second })
        {
            int nID = -1;
            CModelInfo::GetModelInfo(szName, &nID);

            CCoronaVisibility::SetModelPredicate((std::string("%") + szName).c_str(), [nID, bIsDefaultVariant]() -> bool
            {
                if (nID < 0)
                    return true;
                if (IsModelSwappedOut(nID))
                    return false;
                if (IsActiveReplacement(nID))
                    return true;
                return bIsDefaultVariant;
            });

            bIsDefaultVariant = false;
        }
    }
}

static int anModelSwapIDs[std::size(aModelSwaps)][2];

void ResolveModelSwapIDs()
{
    static bool bResolved = false;
    if (bResolved)
        return;
    bResolved = true;

    for (size_t i = 0; i < std::size(aModelSwaps); i++)
    {
        int nFrom = -1, nTo = -1;
        CModelInfo::GetModelInfo(aModelSwaps[i].first, &nFrom);
        CModelInfo::GetModelInfo(aModelSwaps[i].second, &nTo);
        anModelSwapIDs[i][0] = nFrom;
        anModelSwapIDs[i][1] = nTo;
    }
}

bool IsModelASwapSource(unsigned short nModelID)
{
    ResolveModelSwapIDs();
    for (auto& pair : anModelSwapIDs)
    {
        if ((pair[0] == nModelID && pair[1] >= 0) || (pair[1] == nModelID && pair[0] >= 0))
            return true;
    }
    return false;
}

void InsertLamppostsForModel(CEntity* pObj, unsigned short nModelID)
{
    auto foundElements = FileContent | std::views::filter([minKey = PackKey(nModelID, 0), maxKey = PackKey(nModelID, 0xFFFF)](const auto& kv)
    {
        return kv.first >= minKey && kv.first <= maxKey;
    });

    auto ms_modelInfoPtrs = *CModelInfo::pp_modelInfoPtrs;
    auto modelInfo = (CSimpleModelInfo*)ms_modelInfoPtrs[nModelID];

    // Get bounding box height from model info
    float objectHeight = 0.0f;
    if (modelInfo && modelInfo->m_colModel)
    {
        // Get height from bounding box
        objectHeight = modelInfo->m_colModel->boundingBox.max.z - modelInfo->m_colModel->boundingBox.min.z;
    }

    float heading = atan2(-pObj->GetMatrix().GetRight().y, pObj->GetMatrix().GetRight().x);
    const size_t firstLamp = m_Lampposts.size();
    for (const auto& [key, data] : foundElements)
    {
        CVector worldPos = pObj->GetMatrix() * data.vecLocalPos;
        m_Lampposts.push_back(CLamppostInfo(
            worldPos,
            data.vecLocalPos,
            data.colour,
            data.fCustomSizeMult,
            data.nCoronaShowMode,
            data.nNoDistance,
            data.nDrawSearchlight ? static_cast<int>(objectHeight) : 0,
            heading,
            std::min(data.fObjectDrawDistance, modelInfo->m_lodDistances[2]),
            data.pPredicate
        ));
        m_Lampposts.back().fGameCoronaRange = data.fObjectDrawDistance;
        m_Lampposts.back().pool = data.pool;
        if (modelInfo && modelInfo->m_colModel)
        {
            const CVector base{ pObj->GetMatrix() * CVector(data.vecLocalPos.x, data.vecLocalPos.y, modelInfo->m_colModel->boundingBox.min.z) };
            m_Lampposts.back().fPoolBaseZ = base.z;
        }
        m_Lampposts.back().poolTexture = data.poolTexture;
        if (data.fCustomSizeMult == .45f)
            m_Lampposts.back().nTrafficLightType = CTrafficLights::Type(pObj, pObj->GetMatrix().GetForward());
    }
    LampEntities::Attach(firstLamp, pObj->GetPosition(), 0.0f, nModelID);
}

void RegisterLamppost(CEntity* pObj)
{
    // Regular lampposts for the entity's own model
    InsertLamppostsForModel(pObj, pObj->GetModelIndex());

    // Each swap pair swaps with each other, so for either side of a pair we
    // also insert the other side's 2dfx data. Predicates pick which side is
    // visible at any given time.
    ResolveModelSwapIDs();
    unsigned short nModelID = pObj->GetModelIndex();
    for (auto& pair : anModelSwapIDs)
    {
        if (pair[0] == nModelID && pair[1] >= 0 && pair[1] <= 0xFFFF)
            InsertLamppostsForModel(pObj, static_cast<unsigned short>(pair[1]));
        else if (pair[1] == nModelID && pair[0] >= 0 && pair[0] <= 0xFFFF)
            InsertLamppostsForModel(pObj, static_cast<unsigned short>(pair[0]));
    }
}

CEntity* PossiblyAddThisEntity(CEntity* pEntity)
{
    if (pEntity && m_bCatchLamppostsNow && (IsModelALamppost(pEntity->GetModelIndex()) || IsModelASwapSource(pEntity->GetModelIndex())))
        RegisterLamppost(pEntity);
    return pEntity;
}

namespace CWorld
{
    std::vector<CEntity*> aBigBuildings;
    injector::hook_back<void(__cdecl*)(CEntity*)> hbAdd;
    void __cdecl Add(CEntity* entity)
    {
        aBigBuildings.emplace_back(entity);
        hbAdd.fun(entity);
    }

    SafetyHookInline shRepositionCertainDynamicObjects = {};
    void __cdecl RepositionCertainDynamicObjects()
    {
        static bool bOnce = false;

        if (!bOnce)
        {
            // Install per-model corona predicates here, before LoadDatFile.
            // Both swapped model variants are inserted into the lamppost
            // array; the game's BuildingSwapArray decides which side is
            // actually present, so each predicate hides the model that is
            // currently swapped out.
            SetupSwapCoronaPredicates();
            LoadDatFile();
            if (!m_bCatchLamppostsNow)
            {
                bRenderLodLights = 0;
                bRenderSearchlightEffects = 0;
            }

            CLODLights::Init(numCoronas);
        }

        shRepositionCertainDynamicObjects.unsafe_ccall();

        if (!bOnce)
        {
            for (auto entity : CWorld::aBigBuildings)
                PossiblyAddThisEntity(entity);

            RegisterCustomCoronas();
            m_bCatchLamppostsNow = false;
            m_Lampposts.shrink_to_fit();
            FileContent.clear();
            CWorld::aBigBuildings.clear();
        }

        bOnce = true;
    }
}

bool ExteriorView()
{
    // CCutsceneMgr::ms_running
    static bool* cutsceneRunning = *hook::get_pattern<bool*>("59 75 43 80 3D ? ? ? ? 00", 5);
    return CGame::currArea == 0 && !*cutsceneRunning;
}

#include "../ViewDistance.hpp"

enum eExplosionType
{
    EXPLOSION_GRENADE,
    EXPLOSION_MOLOTOV,
    EXPLOSION_ROCKET,
    EXPLOSION_CAR,
    EXPLOSION_CAR_QUICK,
    EXPLOSION_HELI,
    EXPLOSION_MINE,
    EXPLOSION_BARREL,
    EXPLOSION_TANK_GRENADE,
    EXPLOSION_HELI_BOMB
};

SafetyHookInline shAddExplosion = {};
bool __cdecl AddExplosion(CEntity* explodingEntity, CEntity* culprit, eExplosionType type, const CVector* pos, uint32_t lifetime)
{
    //1,3,4,5 - barrel crash
    static const eExplosionType allTypes[] = {
        EXPLOSION_GRENADE,
        //EXPLOSION_MOLOTOV,
        //EXPLOSION_ROCKET,
        //EXPLOSION_CAR,
        //EXPLOSION_CAR_QUICK,
        //EXPLOSION_HELI,
        EXPLOSION_MINE,
        EXPLOSION_BARREL,
        EXPLOSION_TANK_GRENADE,
        EXPLOSION_HELI_BOMB,
    };

    if (!std::any_of(std::begin(allTypes), std::end(allTypes), [type](eExplosionType t) { return t == type; }))
        return shAddExplosion.unsafe_ccall<bool>(explodingEntity, culprit, type, pos, lifetime);

    constexpr int typeCount = sizeof(allTypes) / sizeof(allTypes[0]);

    eExplosionType shuffled[typeCount];
    for (int i = 0; i < typeCount; i++) shuffled[i] = allTypes[i];

    for (int i = typeCount - 1; i > 0; i--)
    {
        int j = CGeneral::GetRandomNumberInRange(0, i + 1);
        eExplosionType tmp = shuffled[i];
        shuffled[i] = shuffled[j];
        shuffled[j] = tmp;
    }

    for (int i = 0; i < typeCount; i++)
    {
        if (shuffled[i] == type)
            break;
        shAddExplosion.unsafe_ccall<bool>(explodingEntity, culprit, shuffled[i], pos, lifetime);
    }

    return shAddExplosion.unsafe_ccall<bool>(explodingEntity, culprit, type, pos, lifetime);
}

void (__cdecl* AddParticle)(int16_t type, CVector const* vecPos, CVector const* vecDir, CEntity* pEntity, float fSize, int32_t nRotationSpeed, int32_t nRotation, int32_t nCurFrame, int32_t nLifeSpan) = nullptr;

SafetyHookInline shAddTrace = {};
void __cdecl AddTrace(CVector* start, CVector* end)
{
    CVector tracerDir = *end - *start;
    float tracerDist = tracerDir.Magnitude();
    if (tracerDist > 0.0f)
    {
        constexpr auto PARTICLE_HELI_ATTACK = 47;
        tracerDir *= (1.0f / tracerDist);
        auto dir = tracerDir * 2.0f;
        AddParticle(PARTICLE_HELI_ATTACK, start, &dir, nullptr, 0.0f, 0, 0, 0, 0);
    }

    shAddTrace.unsafe_ccall(start, end, 0.0f, 0, 0);
}

void ApplyMemoryPatches()
{
    auto pattern = hook::pattern("E8 ? ? ? ? 59 53 E8 ? ? ? ? 59 81 C4 ? ? ? ? 5D");
    CWorld::hbAdd.fun = injector::MakeCALL(pattern.get_first(), CWorld::Add, true).get();

    pattern = hook::pattern("E8 ? ? ? ? 66 8B 45 ? 59");
    CWorld::hbAdd.fun = injector::MakeCALL(pattern.get_first(), CWorld::Add, true).get();

    pattern = hook::pattern("E8 ? ? ? ? 6A ? 68 ? ? ? ? 68 ? ? ? ? E8 ? ? ? ? 83 C4 ? E8 ? ? ? ? E8 ? ? ? ? E8 ? ? ? ? E8");
    CWorld::shRepositionCertainDynamicObjects = safetyhook::create_inline(injector::GetBranchDestination(pattern.get_first()).as_int(), CWorld::RepositionCertainDynamicObjects);

    pattern = hook::pattern("C7 05 ? ? ? ? ? ? ? ? 66 C7 05 ? ? ? ? ? ? C7 05 ? ? ? ? ? ? ? ? C7 05 ? ? ? ? ? ? ? ? 8D 44 20");
    static auto CMovingThingsInitHook = safetyhook::create_mid(pattern.get_first(), [](SafetyHookContext& regs)
    {
        CMovingThings::InitDistantCarImpostors();
    });

    pattern = hook::pattern("01 C2 89 C8 01 D6");
    static auto CMovingThingsUpdateHook = safetyhook::create_mid(pattern.get_first(), [](SafetyHookContext& regs)
    {
        if (bRenderLodLights)
            CLODLights::RegisterLODLights();
        if (nDistantTraffic > 0)
            CMovingThings::UpdateDistantCarImpostors();
    });

    pattern = hook::pattern("E8 ? ? ? ? 59 59 E8 ? ? ? ? E8 ? ? ? ? E8 ? ? ? ? C3");
    static auto distantCarsSceneHook = safetyhook::create_mid(pattern.get_first(), [](SafetyHookContext&)
    {
        if (nDistantTraffic > 0)
            CMovingThings::RenderDistantCarImpostors();
    });

    pattern = hook::pattern("BE ? ? ? ? 8D 80 00 00 00 00");
    static auto CMovingThingsRenderHook = safetyhook::create_mid(pattern.get_first(), [](SafetyHookContext& regs)
    {
        if (bRenderLodLights)
        {
            CLODLights::RenderBuffered();
        }

        if (bRenderSearchlightEffects)
        {
            RenderAllSearchLights();

            if (pHelis)
            {
                auto NumOfHelisRequired = *pNumRandomHelis;
                if (NumOfHelisRequired)
                {
                    Pre_SearchLightCone();
                    for (auto i = 0; i < NumOfHelisRequired; i++)
                    {
                        auto heli = pHelis[i];
                        if (heli && heli->m_nLastShotTime)
                        {
                            RwV3D EndPoint = { heli->m_fSearchLightX, heli->m_fSearchLightY, heli->GetPosition().z };
                            if (EndPoint.x && EndPoint.y)
                            {
                                EndPoint.z = CWorld::FindGroundZFor3DCoord(EndPoint.x, EndPoint.y, EndPoint.z, nullptr, nullptr);
                                SearchLightCone(heli->GetPosition(), EndPoint, 13.0f, 0.1f, CRGBA(255, 255, 255, 255), 1.0f, true);
                            }
                        }
                    }
                    Post_SearchLightCone();
                }
            }
        }
    });

    pattern = hook::pattern("C6 05 ? ? ? ? ? C6 05 ? ? ? ? ? C6 04 C5");
    static auto CMovingThingsShutdownHook = safetyhook::create_mid(pattern.get_first(), [](SafetyHookContext& regs)
    {
        CMovingThings::ShutdownDistantCarImpostors();
        CLODLights::Shutdown();
    });

    // Shadows: the game's distances times ShadowDistance, the intensities Project2DFX was tuned with
    auto trafficLightsDistance = hook::get_pattern<float*>("D9 01 D8 0A 83 C4 44", 0x45);
    static float fTrafficLightsShadowsDrawDistance = **trafficLightsDistance * fShadowDistance;
    injector::WriteMemory(trafficLightsDistance, &fTrafficLightsShadowsDrawDistance, true);
    injector::WriteMemory(hook::get_pattern("8B 44 24 68 50 56 E9", 0x29), &fTrafficLightsShadowsDrawDistance, true);

    auto poolDistance = *hook::get_pattern<float*>("89 44 24 28 FF 35", 0x12);
    for (auto address : { *hook::get_pattern<float*>("DB 44 24 38 FF 35", 0x14), *hook::get_pattern<float*>("FF 35 ? ? ? ? D8 4C 24 1C", 2), poolDistance })
    {
        ProtectedGameRef<float> distance(address);
        distance = distance * fShadowDistance;
    }

    auto poolColour = *hook::get_pattern<float*>("6A 01 6A 02 D8 0D", 6);
    if (fStaticShadowsIntensity)
        injector::WriteMemory<float>(poolColour, fStaticShadowsIntensity, true);

    // The game's lamp coronas and light pools, which the distant ones hand over to
    CLODLights::ConfigureLightVolumes(*hook::get_pattern<uintptr_t>("5F 5E 5B C3 A1 ? ? ? ? 53", 5));
    static auto lightVolumeRenderHook = safetyhook::create_mid(hook::get_pattern("E8 ? ? ? ? C3 00 00 00 00 00 00 00 00 00 00 00 00 00 E8", -0x14), [](SafetyHookContext&)
    {
        if (bRenderLodLights)
            CLODLights::RenderPools();
    });

    GameLights::fTrafficRange = fTrafficLightsShadowsDrawDistance;
    GameLights::fPoolRange = *poolDistance;
    GameLights::fPoolColour = *poolColour;
    static auto ProcessLightsForEntityHook = safetyhook::create_mid(hook::get_pattern("C3 D9 45 2C D8 1D", -0x24), [](SafetyHookContext& regs)
    {
        LampEntities::MarkProcessed(reinterpret_cast<CEntity*>(regs.ecx)->GetPosition());
    });
    if (fStaticShadowsIntensity)
        injector::WriteMemory<int>(hook::get_pattern("50 68 80 00 00 00 50", 2), 255, true);
    if (fTrafficLightsShadowsIntensity)
        injector::WriteMemory<float>(*hook::get_pattern<float*>("DB 44 24 48 FF 35", 0x13), fTrafficLightsShadowsIntensity, true);

    // Ped shadows: full strength up to 6.5 m, gone at 13 m; both times ShadowDistance
    {
        ProtectedGameRef<float> squaredRange(*hook::get_pattern<float*>("8D 7C 24 14 89 D8 8D 30", 0x35));
        squaredRange = squaredRange * fShadowDistance * fShadowDistance;
        ProtectedGameRef<float> fadeStart(*hook::get_pattern<float*>("D8 1D ? ? ? ? DF E0 80 E4 05 80 FC 01 75 08 66 A1", 2));
        fadeStart = fadeStart * fShadowDistance;
        ProtectedGameRef<float> fadeRate(*hook::get_pattern<float*>("D9 C0 D8 25 ? ? ? ? 0F BF 05 ? ? ? ? D8 0D", 17));
        fadeRate = fadeRate / fShadowDistance;
    }

    if (bIncreasePedsCarsShadowsDrawDistance)
    {
        injector::WriteMemory<unsigned char>(hook::get_pattern("74 0F 66 83 F9 25 74 09", 6), 0x75u, true); //headlight on far distance
        injector::WriteMemory<unsigned char>(hook::get_pattern("DD DC 74 14 D9 05", 2), 0x75u, true); //shadow on far distance
        auto rgb = hook::get_pattern<uint8_t>("6A 2D 6A 2D 6A 2D 50", 1);
        for (auto offset : { 0, 2, 4 })
            injector::WriteMemory<unsigned char>(rgb + offset, 0x55u, true);
        injector::WriteMemory(hook::get_pattern("A1 ? ? ? ? 8D 94 24 14 02 00 00", 1), *hook::get_pattern<uint32_t>("DE D9 50 A1 ? ? ? ? 6A 00", 4), true);
    }

    auto cameraProcess = hook::get_pattern<uint8_t>("E8 ? ? ? ? E8 ? ? ? ? 84 C0 74 ? B9 ? ? ? ? E8 ? ? ? ? E8");
    ViewDistance::InstallWaterRange(hook::get_pattern("D9 5C 24 68 D9 44 24 68 D8 C8", 4), 0x68);
    ViewDistance::InstallCamera(cameraProcess + 19);
    ViewDistance::InstallTimecycle(cameraProcess);

    // Detail distance: the 300 m the renderer draws non-LOD objects to
    auto scanWorld = hook::get_pattern<uint8_t>("D9 5B 04 D9 44 24 30");
    for (auto offset : { 0x26, 0x3B, 0x4E, 0x83, 0x96, 0xA9, 0xF7, 0x10C, 0x11F, 0x154, 0x167, 0x17A,
                         0x31B })
        injector::WriteMemory(scanWorld + offset, &fMaxDrawDistanceForNormalObjects, true);

    auto requestObjects = hook::get_pattern<uint8_t>("D9 59 04 D9 44 24 30");
    for (auto offset : { 0x26, 0x3B, 0x4E, 0x83, 0x96, 0xA9, 0xF7, 0x10C, 0x11F, 0x154, 0x167, 0x17A })
        injector::WriteMemory(requestObjects + offset, &fMaxDrawDistanceForNormalObjects, true);

    if (bRandomExplosionEffects)
    {
        pattern = hook::pattern("E8 ? ? ? ? 8B 46 ? 83 C4 ? 50");
        shAddExplosion = safetyhook::create_inline(injector::GetBranchDestination(pattern.get_first()).as_int(), AddExplosion);
    }

    if (bReplaceSmokeTrailWithBulletTrail)
    {
        pattern = hook::pattern("E8 ? ? ? ? 83 BC 24 ? ? ? ? ? 59 59 74 ? E8");
        shAddTrace = safetyhook::create_inline(injector::GetBranchDestination(pattern.get_first()).as_int(), AddTrace);
    }
}

void GetMemoryAddresses()
{
    CModelInfo::GetModelInfo = (decltype(CModelInfo::GetModelInfo))hook::get_pattern("8D 68 04 8B 74 24 24", -0x1F);
    CTimer::m_snTimeInMilliseconds.SetAddress(*hook::get_pattern<unsigned int*>("81 3D ? ? ? ? D0 07 00 00", 2));
    CTimer::EffectsTime = &CTimer::m_snTimeInMilliseconds;
    CTrafficLights::LightForCars1 = &LocalTrafficLights::LightForCars1;
    CTrafficLights::LightForCars2 = &LocalTrafficLights::LightForCars2;
    CTrafficLights::FindTrafficLightType = &LocalTrafficLights::FindTrafficLightType;
    CTimer::ms_fTimeStep.SetAddress(*hook::get_pattern<float*>("D8 0D ? ? ? ? D8 E9 DD D1", 2));
    TheCamera.SetAddress(*hook::get_pattern<CCamera*>("83 C4 0C B9 ? ? ? ? 53 E8", 4));

    CWeather::Rain.SetAddress(*hook::get_pattern<float*>("74 72 D9 05 ? ? ? ? D8 DA", 4));
    CWeather::Foggyness.SetAddress(*hook::get_pattern<float*>("D8 1D ? ? ? ? 29 C3 DF E0", 2));
    gpCoronaTexture = *hook::get_pattern<RwTexture**>("83 3C B5 ? ? ? ? 00 75 11", 3);

    CSprite::CalcScreenCoorsMax = (decltype(CSprite::CalcScreenCoorsMax))hook::get_pattern("83 EC 18 8B 44 24 28", -0x9);
    CSprite::FlushSpriteBuffer = (decltype(CSprite::FlushSpriteBuffer))hook::get_pattern("74 32 6A 00 6A 06 E8", -0x10);
    CSprite::RenderOneXLUSprite_Rotate_Aspect = (decltype(CSprite::RenderOneXLUSprite_Rotate_Aspect))hook::get_pattern("8B 6C 24 5C 80 E4 05", -0x27);
    CSprite::RenderBufferedOneXLUSprite_Rotate_Aspect = (decltype(CSprite::RenderBufferedOneXLUSprite_Rotate_Aspect))hook::get_pattern("D9 44 24 64 D9 44 24 48", -0xF);


    CDraw::ms_fNearClipZ.SetAddress(*hook::get_pattern<float*>("D9 C4 D9 1D ? ? ? ? 31 C0", 4));
    CDraw::ms_fFarClipZ.SetAddress(*hook::get_pattern<float*>("D9 C3 D9 1D ? ? ? ? D9 C4", 4));

    CSprite::m_f2DNearScreenZ.SetAddress(*hook::get_pattern<float*>("D8 25 ? ? ? ? DE C9 D8 0D", 2));
    CSprite::m_f2DFarScreenZ.SetAddress(*hook::get_pattern<float*>("E8 ? ? ? ? D9 1D ? ? ? ? C3 00 00", 7));

    Scene.SetAddress(*hook::get_pattern<CScene*>("85 C0 59 A3 ? ? ? ? 75 1C", 4));
    RwEngineInstance.SetAddress(*hook::get_pattern<RwGlobals**>("8B 3D ? ? ? ? C1 E0 05 50", 2));

    DistantCarRenderer::bLegacyIm3D = true;
    CWaterLevel::GetWaterLevelNoWaves = (decltype(CWaterLevel::GetWaterLevelNoWaves))hook::get_pattern("8B 4C 24 08 D8 0D", -0x3E);
    DistantCarRenderer::fNightAmbient = .38f;
    RwIm3DTransform = (decltype(RwIm3DTransform))injector::GetBranchDestination(hook::get_pattern("40 01 C0 50 68 ? ? ? ? E8", 9)).as_int();
    RwIm3DRenderIndexedPrimitive = (decltype(RwIm3DRenderIndexedPrimitive))injector::GetBranchDestination(hook::get_pattern("6A 06 68 ? ? ? ? 6A 03 E8", 9)).as_int();
    RwIm3DEnd = (decltype(RwIm3DEnd))injector::GetBranchDestination(hook::get_pattern("E8 ? ? ? ? 43 45 83 FB 05")).as_int();

    static int currArea = 0;
    CGame::currArea.SetAddress(&currArea);

    CWorld::FindGroundZFor3DCoordCR = (decltype(CWorld::FindGroundZFor3DCoordCR))hook::get_pattern("50 E8 ? ? ? ? 83 C4 2C 84 C0 75 12", -0x41);
    CClock::GetIsTimeInRange = (decltype(CClock::GetIsTimeInRange))hook::get_pattern("38 C1 77 14 38 0D", -0x8);

    CClock::ms_nGameClockHours.SetAddress(*hook::get_pattern<uint8_t*>("77 14 38 0D ? ? ? ? 72 1F", 4));
    CClock::ms_nGameClockMinutes.SetAddress(*hook::get_pattern<uint8_t*>("8A 44 24 08 A2 ? ? ? ? C3", 5));

    CTimeCycle::m_fCurrentFarClip.SetAddress(*hook::get_pattern<float*>("D9 C1 D9 1D ? ? ? ? 8B 15", 4));
    CTimeCycle::m_fCurrentFogStart.SetAddress(*hook::get_pattern<float*>("59 D9 98 88 00 00 00", -0xA));

    CModelInfo::pp_modelInfoPtrs = hook::get_pattern<CBaseModelInfo**>("8B 2C 85 ? ? ? ? 89 E9 8B 31", 3);

    CModelInfo::Get2dEffect = (decltype(CModelInfo::Get2dEffect))hook::get_pattern("01 D0 C2 04 00 31 C0", -0xE);

    CRenderer::ms_lodDistScale.SetAddress(*hook::get_pattern<float*>("89 E9 D9 1D ? ? ? ? DD D8", 4));

    CTimeCycle::m_fCurrentSpriteBrightness.SetAddress(*hook::get_pattern<float*>("D8 0D ? ? ? ? 8D 44 24 60", 2));
    CTimeCycle::m_fCurrentSpriteSize.SetAddress(*hook::get_pattern<float*>("8B 44 24 68 50 56 E9", 0x13));
    GameLights::FOV.SetAddress(*hook::get_pattern<float*>("D8 0D ? ? ? ? 53 83 EC 20", 2));
    RwRasterCreate = (decltype(RwRasterCreate))injector::GetBranchDestination(hook::get_pattern("6A 02 6A 00 55 56 E8", 6)).as_int();
    // Through the engine's own tables: the wrappers around them are not the same code in every version of the game
    RwRasterLock = [](RwRaster* raster, uint8_t level, int lockMode) -> uint8_t*
    {
        uint8_t* pixels = nullptr;
        constexpr auto rwSTANDARDRASTERLOCK = 15;
        auto lock = (int32_t(__cdecl*)(void*, void*, int32_t))RwEngineInstance->stdFunc[rwSTANDARDRASTERLOCK].func;
        return lock(&pixels, raster, (level << 8) + lockMode) ? pixels : nullptr;
    };
    RwRasterUnlock = [](RwRaster* raster) -> RwRaster*
    {
        constexpr auto rwSTANDARDRASTERUNLOCK = 16;
        auto unlock = (int32_t(__cdecl*)(void*, void*, int32_t))RwEngineInstance->stdFunc[rwSTANDARDRASTERUNLOCK].func;
        unlock(nullptr, raster, 0);
        return raster;
    };

    RwRenderStateSet = (decltype(RwRenderStateSet))injector::GetBranchDestination(hook::get_pattern("C3 6A 00 6A 08 E8", 5)).as_int();
    RwRenderStateGet = [](RwRenderState state, void* value) -> bool
    {
        return RwEngineInstance->dOpenDevice.fpRenderStateGet(state, value) != 0;
    };
    RwIm2DRenderIndexedPrimitive = (decltype(RwIm2DRenderIndexedPrimitive))injector::GetBranchDestination(hook::get_pattern("6A 04 68 ? ? ? ? 6A 03 E8", 9)).as_int();
    RwIm2DRenderPrimitive = (decltype(RwIm2DRenderPrimitive))injector::GetBranchDestination(hook::get_pattern("6A 08 68 ? ? ? ? 6A 05 E8", 9)).as_int();

    pHelis = *hook::get_pattern<CHeli**>("8B 1C 85 ? ? ? ? 8A 53 52", 3);
    pNumRandomHelis = *hook::get_pattern<int16_t*>("66 FF 05 ? ? ? ? 6A 00 E8", 3);

    CPointLights::AddLightWithoutEntity = (decltype(CPointLights::AddLightWithoutEntity))hook::get_pattern("DD DB D9 44 24 28 BA", -0x13);

    AddParticle = (decltype(AddParticle))hook::get_pattern("52 50 8B 44 24 2C 51", -0x35);

    CTheZones::GetZoneInfoForTimeOfDay = (decltype(CTheZones::GetZoneInfoForTimeOfDay))hook::get_pattern("57 8B 5C 24 2C E8", -0xC);

    CStats::IndustrialPassed.SetAddress(*hook::get_pattern<int*>("BF ? ? ? ? 8D B3 C8 00 00 00", 1));

    BuildingSwapArray = *hook::get_pattern<CBuildingSwap*>("EB 12 39 95 ? ? ? ? 75 06", 4);
}

void Init()
{
    ReadSettings();
    GetMemoryAddresses();
    ApplyMemoryPatches();
}

ASI_SETTINGS_EXPORT(Settings())

extern "C" __declspec(dllexport) void InitializeASI()
{
    static std::once_flag flag;
    std::call_once(flag, []()
    {
        CallbackHandler::RegisterCallbackAtGetSystemTimeAsFileTime(Init, hook::pattern("E8 ? ? ? ? 8B 15 ? ? ? ? ? ? 68"));
    });
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID lpReserved)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        if (!IsUALPresent()) { InitializeASI(); }
    }
    return TRUE;
}
