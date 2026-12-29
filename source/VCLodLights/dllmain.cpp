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
    { "bldngst2mesh", "bldngst2meshdam" },
    { "od_wtsign", "od_chariot" },
    { "lodd_buildnew", "lodchariot" },
    { "ml_tarbrush", "ml_tarbrushdamage" },
    { "build1", "buildblown" },
    { "hdrugfactoryint", "hdrugfactorypol" },
    { "lodld1", "lodldblown" },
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
}

bool ExteriorView()
{
    // CCutsceneMgr::ms_running
    static bool* cutsceneRunning = *hook::get_pattern<bool*>("59 80 3D ? ? ? ? 00 74 18", 3);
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
    EXPLOSION_BOAT,
    EXPLOSION_HELI,
    EXPLOSION_HELI2,
    EXPLOSION_MINE,
    EXPLOSION_BARREL,
    EXPLOSION_TANK_GRENADE,
    EXPLOSION_HELI_BOMB
};

SafetyHookInline shAddExplosion = {};
bool __cdecl AddExplosion(CEntity* explodingEntity, CEntity* culprit, eExplosionType type, const CVector* pos, uint32_t lifetime, bool makeSound)
{
    //1,3,4,5 - barrel crash
    static const eExplosionType allTypes[] = {
        EXPLOSION_GRENADE,
        //EXPLOSION_MOLOTOV,
        EXPLOSION_ROCKET,
        //EXPLOSION_CAR,
        //EXPLOSION_CAR_QUICK,
        //EXPLOSION_BOAT,
        //EXPLOSION_HELI,
        //EXPLOSION_HELI2,
        EXPLOSION_MINE,
        EXPLOSION_BARREL,
        EXPLOSION_TANK_GRENADE,
        EXPLOSION_HELI_BOMB,
    };

    if (!std::any_of(std::begin(allTypes), std::end(allTypes), [type](eExplosionType t) { return t == type; }))
        return shAddExplosion.unsafe_ccall<bool>(explodingEntity, culprit, type, pos, lifetime, makeSound);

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
        shAddExplosion.unsafe_ccall<bool>(explodingEntity, culprit, shuffled[i], pos, lifetime, false);
    }

    return shAddExplosion.unsafe_ccall<bool>(explodingEntity, culprit, type, pos, lifetime, makeSound);
}

void (__cdecl* AddParticle)(int16_t type, CVector const* vecPos, CVector const* vecDir, CEntity* pEntity, float fSize, int32_t nRotationSpeed, int32_t nRotation, int32_t nCurFrame, int32_t nLifeSpan) = nullptr;

SafetyHookInline shAddTrace = {};
void __cdecl AddTrace(CVector* start, CVector* end, float thickness, uint32_t lifeTime, uint8_t visibility)
{
    CVector tracerDir = (*end - *start);
    float tracerLen = tracerDir.Magnitude();
    if (tracerLen > 0.001f)
    {
        constexpr auto PARTICLE_HELI_ATTACK = 56;
        float speed = 0.1f + thickness * 0.05f;
        auto dir = tracerDir * speed;
        AddParticle(PARTICLE_HELI_ATTACK, start, &dir, nullptr, 0.0f, 0, 0, 0, 0);
    }

    shAddTrace.unsafe_ccall(start, end, 0.0f, 0, 0);
}

void ApplyMemoryPatches()
{
    auto pattern = hook::pattern("E8 ? ? ? ? 0F BF 43 ? 59 8B 0C 85 ? ? ? ? 89 CF");
    CWorld::hbAdd.fun = injector::MakeCALL(pattern.get_first(), CWorld::Add, true).get();

    pattern = hook::pattern("E8 ? ? ? ? 0F BF 56");
    CWorld::hbAdd.fun = injector::MakeCALL(pattern.get_first(), CWorld::Add, true).get();

    pattern = hook::pattern("E8 ? ? ? ? 83 C4 ? E8 ? ? ? ? E8 ? ? ? ? E8 ? ? ? ? E8");
    static auto CGameInitialiseHook = safetyhook::create_mid(pattern.get_first(), [](SafetyHookContext& regs)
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

            for (auto entity : CWorld::aBigBuildings)
                PossiblyAddThisEntity(entity);

            RegisterCustomCoronas();
            m_bCatchLamppostsNow = false;
            m_Lampposts.shrink_to_fit();
            FileContent.clear();
            CWorld::aBigBuildings.clear();
        }

        bOnce = true;
    });

    pattern = hook::pattern("C7 05 ? ? ? ? ? ? ? ? C7 05 ? ? ? ? ? ? ? ? C7 05 ? ? ? ? ? ? ? ? 31 ED");
    static auto CMovingThingsInitHook = safetyhook::create_mid(pattern.get_first(), [](SafetyHookContext& regs)
    {
        CMovingThings::InitDistantCarImpostors();
    });

    pattern = hook::pattern("31 FF 31 ED BE ? ? ? ? 90");
    static auto CMovingThingsUpdateHook = safetyhook::create_mid(pattern.get_first(), [](SafetyHookContext& regs)
    {
        if (bRenderLodLights)
            CLODLights::RegisterLODLights();
        if (nDistantTraffic > 0)
            CMovingThings::UpdateDistantCarImpostors();
    });

    pattern = hook::pattern("59 59 6A ? 6A ? E8 ? ? ? ? 59 59 6A ? 6A ? E8 ? ? ? ? 59 59 E8 ? ? ? ? E8 ? ? ? ? E8");
    static auto distantCarsSceneHook = safetyhook::create_mid(pattern.get_first(), [](SafetyHookContext&)
    {
        if (nDistantTraffic > 0)
            CMovingThings::RenderDistantCarImpostors();
    });

    pattern = hook::pattern("F6 C4 45 75 68 31 DB");
    static auto CMovingThingsRenderHook = safetyhook::create_mid(pattern.get_first(0x42), [](SafetyHookContext& regs)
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

    pattern = hook::pattern("83 7C 24 04 16 7C 9C");
    static auto CMovingThingsShutdownHook = safetyhook::create_mid(pattern.get_first(7), [](SafetyHookContext& regs)
    {
        CMovingThings::ShutdownDistantCarImpostors();
        CLODLights::Shutdown();
    });

    // Shadows: the game's distances times ShadowDistance, the intensities Project2DFX was tuned with
    {
        ProtectedGameRef<float> trafficLights(*hook::get_pattern<float*>("D8 0D ? ? ? ? FF 35 ? ? ? ? D8 0D ? ? ? ? D9 7C 24 40 8B 44 24 40 80 4C 24 41 0C D9 6C 24 40 89 44 24 40 8A 44 24 20", -0xA));
        trafficLights = trafficLights * fShadowDistance;
        ProtectedGameRef<float> staticShadows(*hook::get_pattern<float*>("6A 05 FF 35 ? ? ? ? FF 35", 4));
        staticShadows = staticShadows * fShadowDistance;
    }
    auto processLightsForEntity = hook::get_pattern<uint8_t>("50 03 C2 10 00 53 56", 5);
    static float fStaticShadowsDrawDistance = **(float**)(processLightsForEntity + 0x7A4 + 2) * fShadowDistance;
    injector::WriteMemory(processLightsForEntity + 0x7A4 + 2, &fStaticShadowsDrawDistance, true);
    injector::WriteMemory(processLightsForEntity + 0x8D5 + 2, &fStaticShadowsDrawDistance, true);

    auto poolColour = *hook::get_pattern<float*>("51 50 D8 0D ? ? ? ? D9 1C 24", 4);
    if (fStaticShadowsIntensity)
        injector::WriteMemory<float>(poolColour, fStaticShadowsIntensity, true);

    // The game's lamp coronas and light pools, which the distant ones hand over to
    CLODLights::ConfigureLightVolumes(*hook::get_pattern<uintptr_t>("A1 ? ? ? ? 8D 4C 2D 00 53", 1));
    static auto lightVolumeRenderHook = safetyhook::create_mid(hook::get_pattern("83 EC 58 6A 00 E8", -0x36), [](SafetyHookContext&)
    {
        if (bRenderLodLights)
            CLODLights::RenderPools();
    });

    GameLights::fTrafficRange = 300.0f;
    GameLights::fPoolRange = fStaticShadowsDrawDistance;
    GameLights::fPoolColour = *poolColour;
    static auto ProcessLightsForEntityHook = safetyhook::create_mid(processLightsForEntity, [](SafetyHookContext& regs)
    {
        LampEntities::MarkProcessed(reinterpret_cast<CEntity*>(regs.ecx)->GetPosition());
    });
    if (fStaticShadowsIntensity)
        injector::WriteMemory<int>(hook::get_pattern("56 50 6A 02 57 E8", -0x1C), 255, true);
    if (fTrafficLightsShadowsIntensity)
    {
        auto displayTrafficLights = hook::get_pattern<uint8_t>("00 53 56 57 55 81 EC A8 02 00 00", 1);
        for (auto offset : { 0x7E9, 0x82E, 0x873, 0xF4F, 0xF94, 0xFD7, 0x18CE, 0x1913, 0x1956 })
            injector::WriteMemory(displayTrafficLights + offset + 2, &fTrafficLightsShadowsIntensity, true);
    }

    // Ped shadows: full strength up to 6.5 m, gone at 13 m; both times ShadowDistance
    {
        ProtectedGameRef<float> squaredRange(*hook::get_pattern<float*>("A5 D9 44 24 14 BF", 0x29));
        squaredRange = squaredRange * fShadowDistance * fShadowDistance;
        ProtectedGameRef<float> fadeStart(*hook::get_pattern<float*>("D8 1D ? ? ? ? DF E0 80 E4 05 80 FC 01 75 08 66 A1", 2));
        fadeStart = fadeStart * fShadowDistance;
        ProtectedGameRef<float> fadeRate(*hook::get_pattern<float*>("D9 C0 D8 25 ? ? ? ? 0F BF 05 ? ? ? ? D8 0D ? ? ? ? 89 44 24 08 D8 2D", 17));
        fadeRate = fadeRate / fShadowDistance;
    }

    if (bIncreasePedsCarsShadowsDrawDistance)
    {
        //Car Shadows
        injector::WriteMemory<unsigned char>(hook::get_pattern("DE C1 D9 46 08 DD DC", 0x31), 0x85u, true); //headlight twitching fix
        injector::WriteMemory<unsigned char>(hook::get_pattern("74 0F 66 83 FF 25 74 09", 6), 0x75u, true); //headlight on far distance
        injector::WriteMemory<unsigned char>(hook::get_pattern("DD DB 74 14 D9 05", 2), 0x75u, true); //shadow on far distance
        auto rgb = hook::get_pattern<uint8_t>("6A 2D 6A 2D 6A 2D 50", 1);
        for (auto offset : { 0, 2, 4 })
            injector::WriteMemory<unsigned char>(rgb + offset, 0x55u, true);
    }

    auto cameraProcess = hook::get_pattern<uint8_t>("E8 ? ? ? ? E8 ? ? ? ? 84 C0 74 ? B9 ? ? ? ? E8 ? ? ? ? E8");
    ViewDistance::InstallWaterRange(hook::get_pattern("D9 5C 24 28 D9 44 24 28 D8 C8", 4), 0x28);
    ViewDistance::InstallCamera(cameraProcess + 19);
    ViewDistance::InstallTimecycle(cameraProcess);

    // Detail distance: the 300 m the renderer draws non-LOD objects to
    static float* normalObjectsDistance = *hook::get_pattern<float*>("D8 25 ? ? ? ? D8 44 24 08", 2);
    OnSettingsApplied = []
    {
        ProtectedGameRef<float> normalObjects(normalObjectsDistance);
        normalObjects = fMaxDrawDistanceForNormalObjects;
    };
    OnSettingsApplied();

    if (bRandomExplosionEffects)
    {
        pattern = hook::pattern("E8 ? ? ? ? 8B 46 ? 83 C4 ? 85 C0 74 ? 50 E8 ? ? ? ? 59");
        shAddExplosion = safetyhook::create_inline(injector::GetBranchDestination(pattern.get_first()).as_int(), AddExplosion);
    }

    if (bReplaceSmokeTrailWithBulletTrail)
    {
        pattern = hook::pattern("E8 ? ? ? ? 83 C4 ? 83 C4 ? 5D 5E 5B C3 ? ? EB");
        shAddTrace = safetyhook::create_inline(injector::GetBranchDestination(pattern.get_first()).as_int(), AddTrace);
    }

    injector::WriteMemory<char>(hook::get_pattern("83 7C 24 0C 14 DD D1", 4), 127, true); // sun reflection
    injector::WriteMemory<float>(*hook::get_pattern<float*>("D9 C2 D8 E2 D9 E0 EB 04", 0x18), 300.0f, true); // Traffic lights coronas draw distance
}

void GetMemoryAddresses()
{
    CModelInfo::GetModelInfo = (decltype(CModelInfo::GetModelInfo))hook::get_pattern("31 FF 55 8B 6C 24 14", -0x7);
    CTimer::m_snTimeInMilliseconds.SetAddress(*hook::get_pattern<unsigned int*>("A1 ? ? ? ? 83 C0 32 DD D8", 1));
    CTimer::EffectsTime = &CTimer::m_snTimeInMilliseconds;
    CTrafficLights::LightForCars1 = &LocalTrafficLights::LightForCars1;
    CTrafficLights::LightForCars2 = &LocalTrafficLights::LightForCars2;
    CTrafficLights::FindTrafficLightType = &LocalTrafficLights::FindTrafficLightType;
    CTrafficLights::LightForCars1_Visual = &LocalTrafficLights::LightForCars1_Visual;
    CTrafficLights::LightForCars2_Visual = &LocalTrafficLights::LightForCars2_Visual;
    LocalTrafficLights::Wind = *hook::get_pattern<float*>("EB 5E D9 05 ? ? ? ? D8 1D", 4); // CWeather::Wind
    LocalTrafficLights::bGreenLightsCheat = *hook::get_pattern<bool*>("30 C0 EB 31 80 3D ? ? ? ? 00", 6);
    CTimer::ms_fTimeStep.SetAddress(*hook::get_pattern<float*>("DE CB D9 05 ? ? ? ? DD 05", 4));
    TheCamera.SetAddress(*hook::get_pattern<CCamera*>("53 74 26 B9 ? ? ? ? 31 DB", 4));

    CWeather::Rain.SetAddress(*hook::get_pattern<float*>("EB 1A D9 05 ? ? ? ? D8 1D", 4));
    CWeather::Foggyness.SetAddress(*hook::get_pattern<float*>("D8 1D ? ? ? ? 29 C3 DF E0", 2));
    gpCoronaTexture = *hook::get_pattern<RwTexture**>("83 3C B5 ? ? ? ? 00 75 11", 3);

    CSprite::CalcScreenCoorsMax = (decltype(CSprite::CalcScreenCoorsMax))hook::get_pattern("83 C4 0C D9 EE D9 00", -0x3E);
    CSprite::FlushSpriteBuffer = (decltype(CSprite::FlushSpriteBuffer))injector::GetBranchDestination(hook::get_pattern("39 74 24 1C 74 13 E8", 6)).as_int();
    CSprite::RenderOneXLUSprite_Rotate_Aspect = (decltype(CSprite::RenderOneXLUSprite_Rotate_Aspect))hook::get_pattern("D9 44 24 78 D9 44 24 74", -0xC);
    CSprite::RenderBufferedOneXLUSprite_Rotate_Aspect = (decltype(CSprite::RenderBufferedOneXLUSprite_Rotate_Aspect))hook::get_pattern("D9 44 24 64 D9 44 24 48", -0xF);

    CDraw::ms_fNearClipZ.SetAddress(*hook::get_pattern<float*>("D9 EE D9 05 ? ? ? ? DD DD", 4));
    CDraw::ms_fFarClipZ.SetAddress(*hook::get_pattern<float*>("D9 1D ? ? ? ? 80 7B 59 01", 2));

    CSprite::m_f2DNearScreenZ.SetAddress(*hook::get_pattern<float*>("24 0C D9 05 ? ? ? ? D9 05", 4));
    CSprite::m_f2DFarScreenZ.SetAddress(*hook::get_pattern<float*>("D9 1D ? ? ? ? C3 00 00 E8", 2));

    Scene.SetAddress(*hook::get_pattern<CScene*>("85 C0 59 A3 ? ? ? ? 75 1C", 4));
    RwEngineInstance.SetAddress(*hook::get_pattern<RwGlobals**>("8B 35 ? ? ? ? C1 E0 05 50", 2));

    DistantCarRenderer::fNightAmbient = .38f;
    CWaterLevel::GetWaterLevelNoWaves = (decltype(CWaterLevel::GetWaterLevelNoWaves))hook::get_pattern("8B 4C 24 08 D8 05", -0x3E);

    RwIm3DTransform = (decltype(RwIm3DTransform))hook::get_pattern("6A 01 66 89 44 11 38", -0x46);
    RwIm3DRenderIndexedPrimitive = (decltype(RwIm3DRenderIndexedPrimitive))hook::get_pattern("83 EC 08 8B 54 08 3C", -0xB);
    RwIm3DEnd = (decltype(RwIm3DEnd))hook::get_pattern("85 C0 75 04 33 C0 5E", -0x11);

    CGame::currArea.SetAddress(*hook::get_pattern<int*>("83 3D ? ? ? ? 00 59 75 3D", 2));

    CWorld::FindGroundZFor3DCoordCR = (decltype(CWorld::FindGroundZFor3DCoordCR))hook::get_pattern("00 00 00 00 00 00 53 56 55 83 EC 78", 6);
    CClock::GetIsTimeInRange = (decltype(CClock::GetIsTimeInRange))hook::get_pattern("38 C1 77 14 38 0D", -0x8);

    CClock::ms_nGameClockHours.SetAddress(*hook::get_pattern<uint8_t*>("77 14 38 0D ? ? ? ? 72 1F", 4));
    CClock::ms_nGameClockMinutes.SetAddress(*hook::get_pattern<uint8_t*>("80 FA 18 A2 ? ? ? ? 88 D1", 4));

    CTimeCycle::m_fCurrentFarClip.SetAddress(*hook::get_pattern<float*>("DD D9 D9 15 ? ? ? ? D9 EE A1", 4));
    CTimeCycle::m_fCurrentFogStart.SetAddress(*hook::get_pattern<float*>("59 D9 98 88 00 00 00", -0xA));

    CModelInfo::pp_modelInfoPtrs = hook::get_pattern<CBaseModelInfo**>("50 8B 6C 24 18 E8", -0x35);

    CModelInfo::Get2dEffect = (decltype(CModelInfo::Get2dEffect))hook::get_pattern("0F BF 53 20 83 C0 04", -0xF);

    CRenderer::ms_lodDistScale.SetAddress(*hook::get_pattern<float*>("D9 1D ? ? ? ? 80 7D 26 FD", 2));

    CTimeCycle::m_fCurrentSpriteBrightness.SetAddress(*hook::get_pattern<float*>("D1 F9 D8 0D ? ? ? ? 6A 01", 4));
    CTimeCycle::m_fCurrentSpriteSize.SetAddress(*hook::get_pattern<float*>("89 44 24 10 0F BF 05", -0x8));
    GameLights::FOV.SetAddress(*hook::get_pattern<float*>("D8 0D ? ? ? ? 8A 44 24 30", 2));
    RwRasterCreate = (decltype(RwRasterCreate))hook::get_pattern("3B F0 74 5E 8B 0D", -0x1E);
    RwRasterLock = (decltype(RwRasterLock))hook::get_pattern("8D 54 24 08 50 A1", -0x16);
    RwRasterUnlock = (decltype(RwRasterUnlock))hook::get_pattern("6A 00 FF 90 88 00 00 00", -0xD);

    RwRenderStateSet = (decltype(RwRenderStateSet))hook::get_pattern("83 38 00 75 26 6A 10", -0x8);
    RwRenderStateGet = (decltype(RwRenderStateGet))hook::get_pattern("FF 62 24 90 90 90 90", -0x6);

    RwIm2DRenderIndexedPrimitive = (decltype(RwIm2DRenderIndexedPrimitive))hook::get_pattern("FF E0 90 90 90 90 90", -0x8);
    RwIm2DRenderPrimitive = (decltype(RwIm2DRenderPrimitive))hook::get_pattern("8B 40 34 FF E0 90 90", -0x15);

    pHelis = *hook::get_pattern<CHeli**>("90 8B 14 AD ? ? ? ? 85 D2", 4);
    pNumRandomHelis = *hook::get_pattern<int16_t*>("6A 00 66 FF 05 ? ? ? ? E8", 5);

    CPointLights::AddLightWithoutEntity = (decltype(CPointLights::AddLightWithoutEntity))hook::get_pattern("DD DB D9 44 24 28 BA", -0x13);

    AddParticle = (decltype(AddParticle))hook::get_pattern("52 50 8B 44 24 2C 51", -0x35);

    CTheZones::GetZoneInfoForTimeOfDay = (decltype(CTheZones::GetZoneInfoForTimeOfDay))hook::get_pattern("57 8B 5C 24 2C E8", -0xC);

    BuildingSwapArray = *hook::get_pattern<CBuildingSwap*>("31 ED 8B 8D ? ? ? ? 85 C9", 4);
}

void Init()
{
    // CStreaming::Init: mov ms_memoryAvailable, imm32
    auto memoryAvailable = hook::get_pattern<uint8_t>("83 0D ? ? ? ? FF E8 ? ? ? ? 59 59", -0x36);
    if (*(uint16_t*)memoryAvailable == 0x05C7)
        pGameStreamingMemory = (uint32_t*)(memoryAvailable + 6);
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
        CallbackHandler::RegisterCallbackAtGetSystemTimeAsFileTime(Init, hook::pattern("E8 ? ? ? ? 68 ? ? ? ? 68 ? ? ? ? E8 ? ? ? ? 89 C5 59 85 ED 59 74"));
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
