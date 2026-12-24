#include "callbacks.h"
#include "asi_settings/asi_settings.hpp"

import NativeGlows;

namespace
{
    asi_settings::Plugin settings;
    constexpr char trafficSetting[] = "LIGHTS.DistantTraffic";
    constexpr char signalSetting[] = "LIGHTS.TrafficLights";
    constexpr char lightsSetting[] = "LIGHTS.DistantLights";
}

ASI_SETTINGS_EXPORT(settings)

extern "C" __declspec(dllexport) void InitializeASI()
{
    static std::once_flag initialized;
    std::call_once(initialized, []
    {
        if (!settings.Load())
            return;
        asi_settings::LiveLink::Start();
        for (auto name : { L"LS3DF.dll", L"LSV11.dll", L"LSV10.dll" })
        {
            CallbackHandler::RegisterCallback(name, [name]
            {
                auto scales = [] { SetGlowScales(settings.Float("LIGHTS.DistantLightSize"), settings.Float("LIGHTS.DistantLightRange")); };
                scales();
                settings.OnChange("LIGHTS.DistantLightSize", scales);
                settings.OnChange("LIGHTS.DistantLightRange", scales);
                FindGlowRenderer(GetModuleHandleW(name));
                auto render = [] { SetExtendedGlows(settings.Int(lightsSetting) != 0, settings.Int(signalSetting) != 0, settings.Int(trafficSetting)); };
                settings.OnChange(lightsSetting, render);
                settings.OnChange(signalSetting, render);
                settings.OnChange(trafficSetting, render);
                render();
            });
        }
    });
}
