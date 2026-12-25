struct RoadGraph
{
    using Edge = DistantTraffic::Edge;
    using Node = DistantTraffic::Node;
    static inline std::vector<std::vector<Edge>> links;
    static inline std::vector<Point> raisedBridges;
    static inline Point forward{};
    static bool Valid(const Edge& edge)
    {
        if (edge.to >= links.size())
            return false;
        for (auto bridge : raisedBridges)
        {
            float dx = bridge.x - edge.position.x, dz = bridge.z - edge.position.y;
            if (dx * dx + dz * dz < 65 * 65)
                return false;
        }
        return true;
    }
    static Node RandomNode(uint32_t value)
    {
        return links.empty() ? DistantTraffic::InvalidNode : value % static_cast<Node>(links.size());
    }
    static size_t Outgoing(Node from, std::array<Edge, 16>& out)
    {
        if (from >= links.size())
            return 0;
        size_t n = 0;
        for (const auto& edge : links[from])
            if (n < out.size() && Valid(edge))
                out[n++] = edge;
        return n;
    }
    static bool SpawnAllowed(const Edge&)
    {
        return true;
    }
    static void Hide(uint32_t)
    {
    }
};

struct VehicleAppearance
{
    float fade{};
    uint8_t paint{};
    bool appearanceSet{};
};
DistantTraffic::Simulation<RoadGraph, VehicleAppearance, true> traffic;
DistantTraffic::RealCars realCars;
std::vector<std::pair<Point, Point>> ships;

// A distant vehicle: the shape that the game itself shows of one of its models from far away, in metres,
// with x to the right, y up from the road or the water and z ahead
struct VehicleModel
{
    struct Corner
    {
        Point position, normal;
        float u, v;
        float glow;
    };
    struct Part
    {
        size_t batch;
        bool twoSided;
        std::vector<uint16_t> indices;
    };
    std::vector<Corner> corners;
    std::vector<Part> parts;
    std::vector<Point> headlamps, taillamps;
};
struct BodyVertex
{
    Vertex point;
    DWORD fog;
    float u, v, mirroredU, mirroredV;
};
constexpr DWORD bodyFormat = D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_SPECULAR | D3DFVF_TEX2;
// Everything that is drawn with one texture and, for the paint, one picture of the surroundings mirrored in it
struct BodyBatch
{
    Microsoft::WRL::ComPtr<IDirect3DTexture8> texture, surroundings;
    float shine;
    std::vector<BodyVertex> corners;
    std::vector<uint16_t> triangles;
    // An index has 16 bits: where they no longer reach, the counting of the corners starts anew
    struct Run
    {
        size_t corner, index;
    };
    std::vector<Run> runs;
};
std::vector<BodyBatch> bodies;
// The colors of one car model
struct CarType
{
    size_t first, count;
};
std::vector<VehicleModel> carModels;
std::vector<CarType> carTypes;
// Which car comes next on the game's own streets
std::array<int, 100> carOrder;
VehicleModel boatModel;
bool boatRead;
uintptr_t carPools;
uintptr_t modelCache;
// The city is made of tiles, each with its streets and houses. The game draws every tile that is less than this far
// from the place where it last looked for them.
CVector tileCentre{};
float tileDistance{};

// A course of the game's steamers through the harbor or the river, with room for a ship on it.
// Small boats go up and down along it wherever a mission has the steamers.
struct WaterRoute
{
    std::vector<CVector> points;
    float length{};

    explicit WaterRoute(std::span<const std::array<short, 2>> course)
    {
        for (const auto& p : course)
        {
            const CVector next{static_cast<float>(p[0]), static_cast<float>(p[1]), -9.99f};
            if (!points.empty())
                length += (next - points.back()).Magnitude();
            points.push_back(next);
        }
    }
    CVector At(float distance) const
    {
        for (size_t i = 1; i < points.size(); ++i)
        {
            const auto segment = points[i] - points[i - 1];
            const float size = segment.Magnitude();
            if (distance <= size || i + 1 == points.size())
                return points[i - 1] + segment * (distance / size);
            distance -= size;
        }
        return points.back();
    }
};

uintptr_t roadIdentity;
unsigned lastTrafficTick, lastSurvey;
size_t trafficDensity;
Point ambientColor{}, sunColor{}, sunDirection{};

CVector RoadPoint(Point p)
{
    return {p.x, p.z, p.y};
}
Point EnginePoint(CVector p)
{
    return {p.x, p.z, p.y};
}

struct MeshVertex
{
    Point position, normal;
    float u, v;
};
using Unlock = void(__stdcall*)(uintptr_t);

std::vector<MeshVertex> LevelCorners(uintptr_t level)
{
    using Lock = MeshVertex*(__stdcall*)(uintptr_t, unsigned);
    const auto calls = Field<uintptr_t*>(level, 0);
    const auto* locked = reinterpret_cast<Lock>(calls[1])(level, 1);
    std::vector<MeshVertex> corners(locked, locked + Field<unsigned>(level, 8));
    reinterpret_cast<Unlock>(calls[2])(level);
    return corners;
}

std::vector<uint16_t> GroupFaces(uintptr_t group)
{
    using Lock = uint16_t*(__stdcall*)(uintptr_t);
    const auto calls = Field<uintptr_t*>(group, 0);
    const auto* locked = reinterpret_cast<Lock>(calls[3])(group);
    std::vector<uint16_t> faces(locked, locked + Field<unsigned>(group, 8) * 3);
    reinterpret_cast<Unlock>(calls[4])(group);
    return faces;
}

// A place on a road to look for the ground at
struct RoadSpot
{
    Point place;
    size_t from, link;
    bool ground;
};

// Some missions have the roads of the whole map, but the ground of only a part of it.
// A road with nothing under it is taken out, and cars dissolve where the ground ends.
void DropBareRoads(uintptr_t sector, std::vector<RoadSpot>& spots)
{
    constexpr float cell = 40.f;
    Point low{ FLT_MAX, 0.f, FLT_MAX }, high{ -FLT_MAX, 0.f, -FLT_MAX };
    for (const auto& spot : spots)
    {
        low = { std::min(low.x, spot.place.x), 0.f, std::min(low.z, spot.place.z) };
        high = { std::max(high.x, spot.place.x), 0.f, std::max(high.z, spot.place.z) };
    }
    auto column = [&](float x) { return static_cast<int>(std::floor((x - low.x) / cell)); };
    auto row = [&](float z) { return static_cast<int>(std::floor((z - low.z) / cell)); };
    const int columns = column(high.x) + 1, rows = row(high.z) + 1;
    std::vector<std::vector<RoadSpot*>> cells(columns * rows);
    for (auto& spot : spots)
        cells[row(spot.place.z) * columns + column(spot.place.x)].push_back(&spot);

    auto cover = [&](Point a, Point b, Point c)
    {
        const float area = (b.x - a.x) * (c.z - a.z) - (c.x - a.x) * (b.z - a.z);
        if (std::abs(area) < .0001f)
            return;
        const int firstColumn = std::max(0, column(std::min({ a.x, b.x, c.x }))), lastColumn = std::min(columns - 1, column(std::max({ a.x, b.x, c.x })));
        const int firstRow = std::max(0, row(std::min({ a.z, b.z, c.z }))), lastRow = std::min(rows - 1, row(std::max({ a.z, b.z, c.z })));
        for (int z = firstRow; z <= lastRow; ++z)
            for (int x = firstColumn; x <= lastColumn; ++x)
                for (auto* spot : cells[z * columns + x])
                {
                    const auto& p = spot->place;
                    const float u = ((p.x - a.x) * (c.z - a.z) - (c.x - a.x) * (p.z - a.z)) / area;
                    const float v = ((b.x - a.x) * (p.z - a.z) - (p.x - a.x) * (b.z - a.z)) / area;
                    if (u < -.001f || v < -.001f || u + v > 1.001f)
                        continue;
                    // The roads of the traffic run a little above or below the ground that they belong to
                    const float height = a.y + (b.y - a.y) * u + (c.y - a.y) * v - p.y;
                    if (height > -4.f && height < 3.f)
                        spot->ground = true;
                }
    };
    std::vector pending{ sector };
    while (!pending.empty())
    {
        const auto frame = pending.back();
        pending.pop_back();
        if (!(Field<unsigned>(frame, 0xAC) & 1))
            continue;
        for (auto child = Field<uintptr_t>(frame, 0x124); child; child = Field<uintptr_t>(child, 0x12C))
            pending.push_back(child);
        if (Field<unsigned>(frame, 0x110) != 1)
            continue;
        // Ordinary meshes and the ones with light maps
        const auto visual = Field<unsigned>(frame, 0x1D4);
        if (visual != 0x5F4A424F && visual != 0x50414D4C)
            continue;
        const auto mesh = Field<uintptr_t>(frame, 480);
        if (!mesh || !Field<unsigned>(mesh, 8))
            continue;
        if (!(Field<unsigned>(frame, 0xAC) & 0x20))
            updateWorld(frame);
        const auto level = Field<uintptr_t>(mesh, 12);
        auto corners = LevelCorners(level);
        // The engine moves the corners of what never moves to their places in the world
        if (!(Field<unsigned>(frame, 0x1D8) & 0x40))
            for (auto& corner : corners)
                corner.position = FramePoint(corner.position, &Field<float>(frame, 0x10));
        for (auto group = Field<uintptr_t>(level, 28); group; group = Field<uintptr_t>(group, 12))
        {
            const auto faces = GroupFaces(group);
            for (size_t i = 0; i < faces.size(); i += 3)
                cover(corners[faces[i]].position, corners[faces[i + 1]].position, corners[faces[i + 2]].position);
        }
    }

    // Two neighboring places without ground are more than a gap between two meshes
    for (size_t end = spots.size(); end;)
    {
        size_t begin = end - 1;
        while (begin && spots[begin - 1].from == spots[end - 1].from && spots[begin - 1].link == spots[end - 1].link)
            --begin;
        bool bare = end - begin == 1 && !spots[begin].ground;
        for (size_t i = begin + 1; i < end; ++i)
            bare |= !spots[i - 1].ground && !spots[i].ground;
        if (bare)
            RoadGraph::links[spots[begin].from][spots[begin].link].lanes = 0;
        end = begin;
    }
    for (auto& links : RoadGraph::links)
        std::erase_if(links, [](const DistantTraffic::Edge& edge) { return !edge.lanes; });
}

void BuildRoads(uintptr_t roads, uintptr_t sector)
{
    RoadGraph::links.clear();
    traffic.Clear();
    ships.clear();
    carModels.clear();
    carTypes.clear();
    boatModel = {};
    boatRead = false;
    carPools = 0;
    bodies.clear();
    lastSurvey = lastTrafficTick = 0;
    trafficDensity = 0;
    if (!roads)
        return;
    auto crossings = Field<GameVector>(roads, 4), nodes = Field<GameVector>(roads, 20);
    const auto nc = crossings.Count(236), nn = nodes.Count(24);
    if (!nc || nc >= 0x8000 || nn >= 0x8000)
        return;
    RoadGraph::links.resize(nc + nn);
    auto id = [&](uint16_t file) -> size_t { return file & 0x8000 ? nc + (file & 0x7fff) : file; };
    auto record = [&](size_t n) { return n < nc ? crossings.first + 236 * n : nodes.first + 24 * (n - nc); };
    std::vector<RoadSpot> spots;
    for (size_t cross = 0; cross < nc; ++cross)
    {
        auto start = record(cross);
        for (unsigned side = 0; side < 4; ++side)
        {
            auto lane = start + 28 + 52 * side;
            size_t destination = Field<uint16_t>(lane, 0);
            if (destination >= nc || destination == cross)
                continue;
            unsigned lanes = 0;
            float width = 4, inside = 0;
            for (unsigned l = 0; l < 4; ++l)
            {
                auto data = lane + 20 + l * 8;
                if (Field<uint8_t>(data, 2) == 2)
                {
                    ++lanes;
                    width = Field<float>(data, 4);
                }
                else if (!lanes && Field<uint8_t>(data, 2) == 1)
                    inside += Field<float>(data, 4);
            }
            if (!lanes || width < 1 || width > 10)
                continue;
            size_t from = cross, to = id(Field<uint16_t>(start, 20 + side * 2));
            for (size_t step = 0; step <= nn && to < nc + nn && from != to; ++step)
            {
                auto a = RoadPoint(Field<Point>(record(from), 0)), b = RoadPoint(Field<Point>(record(to), 0));
                auto dir = b - a;
                if (dir.Magnitude() < .01f)
                    break;
                dir.Normalise();
                DistantTraffic::Edge edge;
                edge.from = static_cast<uint32_t>(from);
                edge.to = static_cast<uint32_t>(to);
                edge.position = (a + b) * .5f;
                edge.direction = dir;
                edge.lanes = lanes;
                edge.laneWidth = width;
                edge.laneOffset = .5f + inside / width;
                edge.speed = std::clamp(Field<float>(start, 16), 4.f, 20.f);
                if (to == destination && Field<bool>(record(to), 12))
                    edge.signal = std::abs(dir.x) > std::abs(dir.y) ? 1 : 2;
                const auto way = b - a;
                const int count = std::max(1, static_cast<int>(way.Magnitude() / 10.f));
                for (int i = 0; i < count; ++i)
                    spots.emplace_back(EnginePoint(a + way * ((i + .5f) / count)), from, RoadGraph::links[from].size(), false);
                RoadGraph::links[from].push_back(edge);
                if (to < nc)
                    break;
                auto node = record(to);
                size_t p = id(Field<uint16_t>(node, 16)), q = id(Field<uint16_t>(node, 18));
                if (p != from && q != from)
                    break;
                size_t next = p == from ? q : p;
                from = to;
                to = next;
            }
        }
    }
    // The city is complete, but only the tiles near the camera are there
    if (!CityOpen() && !spots.empty())
        DropBareRoads(sector, spots);
}

Point Turned(Point p, const float* m)
{
    return Difference(FramePoint(p, m), FramePoint({}, m));
}

void ReadMesh(uintptr_t frame, const auto& place, VehicleModel& model)
{
    // The last level of detail is the one for the greatest distance
    const auto mesh = Field<uintptr_t>(frame, 480);
    const auto level = Field<uintptr_t>(mesh, 12 + 4 * (Field<unsigned>(mesh, 8) - 1));
    auto source = LevelCorners(level);

    // The steering wheel and the like are smaller than a pixel
    Point low{ FLT_MAX, FLT_MAX, FLT_MAX }, high{ -FLT_MAX, -FLT_MAX, -FLT_MAX };
    const auto* matrix = &Field<float>(frame, 0x10);
    for (auto& corner : source)
    {
        corner.position = place(FramePoint(corner.position, matrix), true);
        corner.normal = place(Turned(corner.normal, matrix), false);
        const float length = std::sqrt(Dot(corner.normal, corner.normal));
        corner.normal = { corner.normal.x / length, corner.normal.y / length, corner.normal.z / length };
        const auto& p = corner.position;
        low = { std::min(low.x, p.x), std::min(low.y, p.y), std::min(low.z, p.z) };
        high = { std::max(high.x, p.x), std::max(high.y, p.y), std::max(high.z, p.z) };
    }
    const auto size = Difference(high, low);
    if (Dot(size, size) < 0.6f * 0.6f)
        return;

    for (auto group = Field<uintptr_t>(level, 28); group; group = Field<uintptr_t>(group, 12))
    {
        // A part that the game stops showing at a distance ends in a level without a material
        const auto material = Field<uintptr_t>(group, 4);
        const auto image = material ? Field<uintptr_t>(material, 12) : 0;
        auto* texture = image ? Field<IDirect3DTexture8*>(image, 8) : nullptr;
        if (!texture)
            continue;
        const bool mirror = (Field<unsigned>(material, 8) & 0x80700) == 0x80100;
        auto* surroundings = mirror ? Field<IDirect3DTexture8*>(Field<uintptr_t>(material, 16), 8) : nullptr;
        const float shine = mirror ? Field<float>(material, 0x3C) : 0.0f;
        auto batch = std::ranges::find_if(bodies, [&](const BodyBatch& b)
            { return b.texture.Get() == texture && b.surroundings.Get() == surroundings && b.shine == shine; });
        if (batch == bodies.end())
            batch = bodies.insert(bodies.end(), { texture, surroundings, shine });
        auto& part = model.parts.emplace_back(static_cast<size_t>(batch - bodies.begin()), (Field<unsigned>(material, 8) & 0x10000000) != 0);
        part.indices = GroupFaces(group);
        // The glass of the lamps has a light of its own
        const float glow = Field<float>(material, 0x2C) * 2.0f;
        std::vector<uint16_t> moved(source.size(), UINT16_MAX);
        for (auto& index : part.indices)
        {
            if (moved[index] == UINT16_MAX)
            {
                moved[index] = static_cast<uint16_t>(model.corners.size());
                const auto& from = source[index];
                model.corners.push_back({ from.position, from.normal, from.u, from.v, glow });
            }
            index = moved[index];
        }
    }
}

void ReadVehicle(uintptr_t root, const auto& place, VehicleModel& model)
{
    auto pending = std::vector{ Field<uintptr_t>(root, 0x124) };
    while (!pending.empty())
    {
        const auto frame = pending.back();
        pending.pop_back();
        if (!frame)
            continue;
        pending.push_back(Field<uintptr_t>(frame, 0x12C));
        const auto type = Field<unsigned>(frame, 0x110);
        // The people inside are models of their own
        if (type == 9 || !(Field<unsigned>(frame, 0xAC) & 1))
            continue;
        pending.push_back(Field<uintptr_t>(frame, 0x124));
        if (!(Field<unsigned>(frame, 0xAC) & 0x20))
            updateWorld(frame);
        if (type == 1)
        {
            if (Field<unsigned>(frame, 0x1D4) == 0x5F4A424F && Field<uintptr_t>(frame, 480))
                ReadMesh(frame, place, model);
            continue;
        }
        const auto* label = Field<const char*>(frame, 0x100);
        const std::string_view name{ label ? label : "" };
        const auto lamp = place(Field<Point>(frame, 0x40), true);
        if (name.contains("LIGHTRE") && lamp.z > 0.0f)
            model.headlamps.push_back(lamp);
        else if ((name.contains("LIGHTBI") || name.contains("LIGHTBR")) && lamp.z < 0.0f)
            model.taillamps.push_back(lamp);
    }
}

// The game keeps the cars of its own traffic loaded for the whole mission, a pool of them for each model
void ReadCars(uintptr_t streets)
{
    carPools = Field<uintptr_t>(streets, 0x7C);
    const auto sizes = Field<uintptr_t>(streets, 0x80), names = Field<uintptr_t>(streets, 0x234);
    carOrder = Field<std::array<int, 100>>(streets, 0x84);
    carModels.clear();
    carTypes.clear();
    for (int type = 0; type < Field<int>(streets, 0x238); ++type)
    {
        // The pool goes through the colors in turn
        const int colors = std::min(Field<int>(sizes, type * 4), Field<int>(names, type * 0x20 + 0x18));
        carTypes.push_back({ carModels.size(), static_cast<size_t>(colors) });
        for (int color = 0; color < colors; ++color)
        {
            const auto car = Field<uintptr_t>(Field<uintptr_t>(carPools, type * 4), color * 0x158 + 4);
            if (!(Field<unsigned>(car, 0xAC) & 0x20))
                updateWorld(car);
            const auto side = Field<Point>(car, 0x10), up = Field<Point>(car, 0x20), ahead = Field<Point>(car, 0x30),
                       origin = Field<Point>(car, 0x40);
            const auto place = [&](Point p, bool position)
            {
                if (position)
                    p = Difference(p, origin);
                return Point{ Dot(p, side), Dot(p, up), Dot(p, ahead) };
            };
            ReadVehicle(car, place, carModels.emplace_back());
        }
    }
}

// The motorboat of the game lies along x with its bow at the negative end and floats a little below its middle.
// The river would not hide what is under water, so the hull ends there.
void ReadBoat()
{
    using Create = int(__thiscall*)(uintptr_t, const char*, uintptr_t*, uintptr_t, uintptr_t);
    using Release = int(__stdcall*)(uintptr_t);
    boatRead = true;
    uintptr_t boat = 0;
    reinterpret_cast<Create>(Field<uintptr_t*>(modelCache, 0)[2])(modelCache, "xclun.i3d", &boat, 0, 0);
    if (!boat)
        return;
    const auto place = [](Point p, bool position) { return Point{ p.z, position ? std::max(p.y + .1f, 0.f) : p.y, -p.x }; };
    ReadVehicle(boat, place, boatModel);
    reinterpret_cast<Release>(Field<uintptr_t*>(boat, 0)[0])(boat);
}

void SurveyTraffic(uintptr_t sector, uintptr_t roads, uintptr_t game)
{
    realCars.positions.clear();
    ships.clear();
    RoadGraph::raisedBridges.clear();
    ambientColor = {};
    sunColor = {};
    // Only the lights that reach outdoors: the inside of a building has an ambient light of its own
    const auto lights = Field<uintptr_t*>(sector, 0x144);
    for (const auto light : std::span(lights, Field<unsigned>(sector, 0x14C)))
    {
        if (!(Field<unsigned>(light, 0xAC) & 1))
            continue;
        const auto kind = Field<unsigned>(light, 0x154);
        const float power = Field<float>(light, 0x158);
        const auto color = Field<Point>(light, 0x15C);
        const Point shine{color.x * power, color.y * power, color.z * power};
        if (kind == 4)
            ambientColor = {ambientColor.x + shine.x, ambientColor.y + shine.y, ambientColor.z + shine.z};
        if (kind == 3)
        {
            sunColor = shine;
            sunDirection = Field<Point>(light, 0x30);
        }
    }
    for (auto frame = Field<uintptr_t>(sector, 0x124); frame; frame = Field<uintptr_t>(frame, 0x12c))
    {
        if (!(Field<unsigned>(frame, 0xac) & 1))
            continue;
        auto type = Field<unsigned>(frame, 0x110);
        if (type != 9)
            continue;
        auto* n = Field<const char*>(frame, 0x100);
        if (!n)
            continue;
        std::string_view name(n);
        if (name != "traffic_element" && name != "most_parnik")
            continue;
        if (!(Field<unsigned>(frame, 0xac) & 0x20))
            updateWorld(frame);
        auto location = Field<Point>(frame, 0x40);
        if (name == "most_parnik")
            ships.emplace_back(location, Field<Point>(frame, 0x30));
        else
            realCars.positions.push_back(RoadPoint(location));
    }
    const auto actors = Field<GameVector>(game, 0xec);
    for (auto i = actors.first; i < actors.last; i += 4)
    {
        auto actor = Field<uintptr_t>(i, 0);
        if (!actor)
            continue;
        const auto type = Field<int>(actor, 16);
        if (type == 4)
            realCars.positions.push_back(RoadPoint(Field<Point>(actor, 0x24)));
        if (type == 12 && Field<uintptr_t>(actor, 0x7C) && Field<uintptr_t>(actor, 0x7C) != carPools)
            ReadCars(actor);
        if (type == 20)
        {
            auto leaf = Field<uintptr_t>(actor, 0x68);
            if (leaf)
            {
                auto p = Field<Point>(leaf, 0x40);
                if (Field<int>(actor, 0x144) != 0)
                    RoadGraph::raisedBridges.push_back(p);
            }
        }
    }
    const auto crossings = Field<GameVector>(roads, 4);
    trafficDensity = 0;
    for (auto cross = crossings.first; cross < crossings.last; cross += 236)
        for (unsigned j = 0; j < 4; ++j)
            trafficDensity += std::max<int>(0, Field<int16_t>(cross, 28 + j * 52 + 16));
}

void VehicleBody(const VehicleModel& model, Point origin, CVector dir, Point eye, float fade, float fog,
                 const float* matrix, const D3DVIEWPORT8& view)
{
    const auto right = Point{dir.y, 0, -dir.x};
    const auto forward = EnginePoint(dir);
    // Everything that is the same for the whole vehicle is worked out once, in the vehicle's own space.
    const Point sun{ Dot(right, sunDirection), sunDirection.y, Dot(forward, sunDirection) };
    float across[4], up[4], along[4], base[4];
    for (int k = 0; k < 4; ++k)
    {
        across[k] = right.x * matrix[k] + right.z * matrix[k + 8];
        up[k] = matrix[k + 4];
        along[k] = forward.x * matrix[k] + forward.y * matrix[k + 4] + forward.z * matrix[k + 8];
        base[k] = origin.x * matrix[k] + origin.y * matrix[k + 4] + origin.z * matrix[k + 8] + matrix[k + 12];
    }
    const float ambient[3]{ ambientColor.x, ambientColor.y, ambientColor.z }, direct[3]{ sunColor.x, sunColor.y, sunColor.z };
    const DWORD clear = static_cast<DWORD>(255 * (1.f - fog)) << 24;
    // The far away camera sees all of the vehicle from the same direction
    const auto way = Difference(eye, origin);
    const float distance = std::sqrt(Dot(way, way));
    const Point toEye{ Dot(way, right) / distance, way.y / distance, Dot(way, forward) / distance };
    const DWORD alpha = static_cast<DWORD>(255 * fade) << 24;
    const float width = view.Width * .5f, height = view.Height * .5f, depth = view.MaxZ - view.MinZ;
    static std::vector<Vertex> projected;
    projected.resize(model.corners.size());
    for (size_t i = 0; i < projected.size(); ++i)
    {
        const auto& v = model.corners[i].position;
        auto coord = [&](int k) { return v.x * across[k] + v.y * up[k] + v.z * along[k] + base[k]; };
        const float w = coord(3);
        if (w < 1)
            return;
        const float over = 1 / w;
        projected[i] = {view.X + (1 + coord(0) * over) * width - .5f, view.Y + (1 - coord(1) * over) * height - .5f,
                        view.MinZ + coord(2) * over * depth, over, 0};
    }
    // Clockwise triangles face the camera, and the other way round in the mirror image of the water
    const float mirrorSign = across[0] * (up[1] * along[3] - up[3] * along[1]) - across[1] * (up[0] * along[3] - up[3] * along[0]) +
                             across[3] * (up[0] * along[1] - up[1] * along[0]) > 0.f ? 1.f : -1.f;
    // Only the corners of the triangles that can be seen are lit
    static std::vector<uint16_t> placed;
    placed.assign(projected.size(), UINT16_MAX);
    for (const auto& part : model.parts)
    {
        auto& batch = bodies[part.batch];
        if (batch.runs.empty() || batch.corners.size() - batch.runs.back().corner + projected.size() > UINT16_MAX)
            batch.runs.push_back({ batch.corners.size(), batch.triangles.size() });
        auto put = [&](uint16_t index)
        {
            if (placed[index] == UINT16_MAX)
            {
                placed[index] = static_cast<uint16_t>(batch.corners.size() - batch.runs.back().corner);
                const auto& v = model.corners[index];
                const float diffuse = std::max(0.f, -Dot(v.normal, sun));
                auto& corner = batch.corners.emplace_back(projected[index], clear, v.u, v.v, 0.f, 0.f);
                // Half the light: the textures are drawn at twice their brightness, as the game does
                corner.point.color = alpha;
                for (int c = 0; c < 3; ++c)
                {
                    const float light = std::clamp((ambient[c] + direct[c] * diffuse + v.glow) * .5f, 0.f, 1.f);
                    corner.point.color |= static_cast<DWORD>(static_cast<int>(255.f * light)) << (16 - 8 * c);
                }
                if (batch.surroundings)
                {
                    const float turn = 2.f * Dot(v.normal, toEye);
                    const Point mirrored{ turn * v.normal.x - toEye.x, turn * v.normal.y - toEye.y, turn * v.normal.z - toEye.z };
                    const float sphere = 1.f / std::sqrt(8.f * std::max(mirrored.y + 1.f, .001f));
                    corner.mirroredU = .5f + (mirrored.x * right.x + mirrored.z * forward.x) * sphere;
                    corner.mirroredV = .5f + (mirrored.x * right.z + mirrored.z * forward.z) * sphere;
                }
            }
            batch.triangles.push_back(placed[index]);
        };
        for (size_t i = 0; i < part.indices.size(); i += 3)
        {
            const auto &a = projected[part.indices[i]], &b = projected[part.indices[i + 1]], &c = projected[part.indices[i + 2]];
            const float area = (b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y);
            if (area * mirrorSign <= 0.f && !part.twoSided)
                continue;
            put(part.indices[i]);
            put(part.indices[i + 1]);
            put(part.indices[i + 2]);
        }
    }
}

void ProjectTraffic(uintptr_t world, uintptr_t game, uintptr_t sector, uintptr_t camera, bool night, int mode,
                    const D3DVIEWPORT8& view, float fogStart, float fogRange, float size, float limit)
{
    const auto roads = Field<uintptr_t>(world, 0x30);
    const auto tick = Field<unsigned>(game, 0x2b0c);
    if (roadIdentity != roads || tick < lastTrafficTick)
    {
        BuildRoads(roads, sector);
        roadIdentity = roads;
    }
    if (!roads || RoadGraph::links.empty())
        return;
    const auto eye = Field<Point>(camera, 0x40);
    RoadGraph::forward = Field<Point>(camera, 0x30);
    if (!lastSurvey || tick - lastSurvey > 250)
    {
        SurveyTraffic(sector, roads, game);
        lastSurvey = tick;
    }
    if (tick != lastTrafficTick)
    {
        const auto heads = Field<GameVector>(game, 0x1a4);
        std::array<bool, 2> stopped{};
        for (auto e = heads.first; e < heads.last; e += 20)
        {
            auto phase = Field<uintptr_t>(e, 16), green = Field<uintptr_t>(e, 12);
            if (green && (phase == game + 0x19c || phase == game + 0x1a0))
                stopped[phase == game + 0x1a0] = !(Field<unsigned>(green, 0xac) & 1);
        }
        traffic.SetSignals(stopped[0], stopped[1]);
        traffic.Update(std::min(tick - lastTrafficTick, 200u) * .001f, 400, std::min(1.f, trafficDensity / 32.f),
                       RoadPoint(eye), std::min(limit, 1000.f));
        lastTrafficTick = tick;
    }
    const auto* matrix = &Field<float>(camera, 0x1e4);
    const auto* proj = &Field<float>(camera, 0x1a4);
    const float farDistance = Field<float>(camera, 0x148);
    const bool tiles = CityOpen();
    // Nothing drives where the ground is not drawn: vehicles dissolve before they get there
    auto grounded = [&](CVector location, float dist)
    {
        // With this little ground there is no room to come into view and to dissolve again
        if (tiles && tileDistance < 260.f)
            return 0.f;
        float left = farDistance - dist;
        if (tiles)
            left = std::min(left, tileDistance - std::max((tileCentre - location).Magnitude2D(), (RoadPoint(eye) - location).Magnitude2D()));
        return std::clamp(left / 60.f, 0.f, 1.f);
    };
    auto draw = [&](const VehicleModel& model, CVector location, CVector dir, bool boat, float opacity)
    {
        auto p = EnginePoint(location);
        auto coord = [&](int i)
        { return p.x * matrix[i] + p.y * matrix[i + 4] + p.z * matrix[i + 8] + matrix[i + 12]; };
        float w = coord(3);
        if (w < 100 || w > limit || std::abs(coord(0)) > w * 1.04f || std::abs(coord(1)) > w * 1.04f)
            return;
        float dist = (RoadPoint(eye) - location).Magnitude();
        // The game's own cars drive up to about 160 m away
        const float nearDistance = boat ? 120.f : 160.f, nearFade = boat ? 90.f : 40.f;
        float fade =
            opacity * std::clamp((dist - nearDistance) / nearFade, 0.f, 1.f) * std::clamp((limit - dist) / 100.f, 0.f, 1.f);
        fade *= grounded(location, dist);
        if (!boat)
            fade *= realCars.Fade(location);
        if (fade < .01f)
            return;
        // The water mirrors the view from below, where the banks and the bridges hide the cars but not their lamps
        const bool reflection = std::abs(proj[6]) > 0.0001f;
        if (mode == 2 && (!reflection || (boat && w < 350.f)))
            VehicleBody(model, p, dir, eye, fade, std::clamp((w - fogStart) / fogRange, 0.f, 1.f), matrix, view);
        if (!night)
            return;
        auto lamp = [&](Point at, DWORD tint, float strength)
        {
            const Point lens{p.x + dir.x * at.z + dir.y * at.x, p.y + at.y, p.z + dir.y * at.z - dir.x * at.x};
            auto scaled = [&](unsigned shift) { return static_cast<DWORD>(((tint >> shift) & 255) * strength) << shift; };
            Project({lens, 1, scaled(16) | scaled(8) | scaled(0)}, matrix, proj, view, fogStart, fogRange, size * .55f,
                    limit);
        };
        const float facing = ((eye.x - p.x) * dir.x + (eye.z - p.z) * dir.y) / dist;
        if (boat)
        {
            // A white light at the stern seen from all around, red to port and green to starboard, each seen from
            // ahead and from its own side
            const float side = ((eye.x - p.x) * dir.y - (eye.z - p.z) * dir.x) / dist;
            const float ahead = fade * std::clamp((facing + .4f) * 5.f, 0.f, 1.f);
            lamp({0.f, 1.4f, -3.f}, 0xDDC79A, fade);
            lamp({-.6f, .7f, 2.2f}, 0x9B2416, ahead * std::clamp(.5f - side * 5.f, 0.f, 1.f));
            lamp({.6f, .7f, 2.2f}, 0x1E8A3C, ahead * std::clamp(.5f + side * 5.f, 0.f, 1.f));
            return;
        }
        const float lampFade = fade * std::clamp(std::abs(facing) * 2.0f, 0.0f, 1.0f);
        for (const auto& lens : facing > 0.f ? model.headlamps : model.taillamps)
            lamp(lens, facing > 0.f ? 0xDDBD8A : 0x9B2416, lampFade);
    };
    if (trafficDensity && !carModels.empty())
        for (const auto& car : traffic.cars)
        {
            if (!car.m_bActive)
                continue;
            auto pos = traffic.RenderPosition(car);
            pos.z -= .55f;
            // A car keeps its model and color for as long as it drives
            const uint32_t key = (car.m_nCoronaId * 2654435761u) >> 12;
            const auto& type = carTypes[carOrder[key % carOrder.size()]];
            draw(carModels[type.first + key / carOrder.size() % type.count], pos, traffic.RenderDirection(car), false,
                 car.m_visual.fade);
        }
    if (ships.empty())
        return;
    if (mode == 2 && !boatRead)
        ReadBoat();
    static const std::array routes{WaterRoute(WaterCourses::river), WaterRoute(WaterCourses::harbor)};
    constexpr float spacing = 320.f, speed = 4.f, lane = 5.f;
    const float way = std::fmod(tick * .001f * speed, spacing * 1024.f);
    for (const auto& route : routes)
    {
        const int count = static_cast<int>(route.length / spacing);
        const float loop = count * spacing;
        for (int i = 0; i < count * 2; ++i)
        {
            // Boats go both ways and keep to the right
            const float side = i & 1 ? -1.f : 1.f;
            const float start = (i / 2) * spacing + (i * 73 % 110);
            float along = std::fmod(start + side * way, loop);
            if (along < 0.f)
                along += loop;
            const auto place = route.At(along);
            if ((place - RoadPoint(eye)).Magnitude() > limit)
                continue;
            auto heading = route.At(std::min(along + 8.f, loop)) - route.At(std::max(along - 8.f, 0.f));
            heading = heading * side;
            heading.Normalise();
            const CVector position = place + CVector{heading.y, -heading.x, 0.f} * lane;
            float opacity = std::clamp(std::min(along, loop - along) / 60.f, 0.f, 1.f);
            // A steamer is 95 m long
            for (const auto& ship : ships)
                opacity = std::min(opacity, std::clamp(((position - RoadPoint(ship.first)).Magnitude2D() - 70.f) / 30.f, 0.f, 1.f));
            if (opacity > 0.f)
                draw(boatModel, position, heading, true, opacity);
        }
    }
}
